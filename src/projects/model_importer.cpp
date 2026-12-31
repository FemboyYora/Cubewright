// src/projects/model_importer.cpp
// 模型导入：直接选择模型文件后自动扫描依赖（OBJ→MTL/贴图、glTF→bin/贴图、同目录/ textures图片），
// 将模型、附属文件、贴图与预览图复制进场景models/<id>/，并追加到场景文件（.cwproj）的models[]。
#include "pch.h"
#include "projects/model_importer.h"
#include "projects/project_archive.h"
#include "projects/project_library.h"
#include "loaders/image.h"
#include "loaders/resource.h"
#include "stb/stb_image_write.h"

namespace Cubewright::Projects {

namespace {

const std::vector<string> kModelExts = {"obj", "fbx", "gltf", "glb", "dae", "stl", "ply"};
const std::vector<string> kImageExts = {"png", "jpg", "jpeg", "bmp", "tga", "webp"};
constexpr size_t kMaxAutoTextures = 1024;

string TrimCopy(string s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

string LowerAscii(string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

string ExtNoDot(const fs::path& p) {
    string e = LowerAscii(p.extension().string());
    if (!e.empty() && e[0] == '.') e.erase(0, 1);
    return e;
}

bool IsModelExt(const fs::path& p) {
    const string e = ExtNoDot(p);
    return std::find(kModelExts.begin(), kModelExts.end(), e) != kModelExts.end();
}

bool IsImageExt(const fs::path& p) {
    const string e = ExtNoDot(p);
    return std::find(kImageExts.begin(), kImageExts.end(), e) != kImageExts.end();
}

bool IsRegularFile(const fs::path& p) {
    std::error_code ec;
    return !p.empty() && fs::is_regular_file(p, ec) && !ec;
}

bool ReadWholeText(const fs::path& p, string& out) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

fs::path AbsNorm(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    if (!ec && !c.empty()) return c;
    fs::path a = fs::absolute(p, ec);
    return ec ? p.lexically_normal() : a.lexically_normal();
}

string PathKey(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    if (ec || c.empty()) c = p.lexically_normal();
    return c.generic_string();
}

// 相对baseDir的目标子路径（保持子目录结构；越出baseDir时退回文件名）
string DstRelFromBase(const fs::path& baseDir, const fs::path& file) {
    std::error_code ec;
    fs::path rel = fs::relative(file, baseDir, ec);
    if (ec || rel.empty()) return file.filename().generic_string();
    const string s = rel.generic_string();
    if (s.empty() || s == ".." || s.rfind("../", 0) == 0 || s[0] == '/') return file.filename().generic_string();
    return s;
}

bool IsSafeDstRel(const string& rel) {
    if (rel.empty()) return false;
    fs::path p(rel);
    if (p.is_absolute() || p.has_root_name()) return false;
    for (const auto& part : p) {
        const string s = part.generic_string();
        if (s.empty() || s == "..") return false;
    }
    return true;
}

// 收集模型包依赖文件：负责去重、目标相对路径、贴图重名/缺失提示
struct DepCollector {
    ModelPackage& pkg;
    const fs::path& modelDir;
    std::unordered_set<string> auxKeys;
    std::unordered_set<string> texKeys;
    std::unordered_map<string, string> texByDst;
    std::unordered_set<string> skipKeys;

    DepCollector(ModelPackage& p, const fs::path& md) : pkg(p), modelDir(md) {}

    void AddAux(const fs::path& src, const string& dstRelRaw) {
        if (!IsRegularFile(src)) return;
        const string key = PathKey(src);
        if (!auxKeys.insert(key).second) return;
        string dst = dstRelRaw;
        if (!IsSafeDstRel(dst)) dst = src.filename().generic_string();
        if (dst == pkg.modelFileName) dst = "aux/" + src.filename().generic_string();
        pkg.auxFiles.push_back({src.generic_string(), dst});
    }

    bool AddTexture(const fs::path& src, const string& rawForMsg, bool warnMissing) {
        if (!IsRegularFile(src)) {
            if (warnMissing) pkg.warnings.push_back(LF("import_model.warn_tex_missing", rawForMsg));
            return false;
        }
        const string key = PathKey(src);
        if (skipKeys.count(key)) return false;
        if (!texKeys.insert(key).second) return true; // 已收集
        const string name = src.filename().generic_string();
        if (name.empty()) return false;
        const string dst = "textures/" + name;
        auto it = texByDst.find(dst);
        if (it != texByDst.end()) {
            if (it->second != key) pkg.warnings.push_back(LF("import_model.warn_tex_duplicate", name));
            return false;
        }
        if (pkg.textureFiles.size() >= kMaxAutoTextures) {
            pkg.warnings.push_back(LF("import_model.warn_tex_limit", name));
            return false;
        }
        texByDst[dst] = key;
        pkg.textureFiles.push_back({src.generic_string(), dst});
        return true;
    }

    // 在若干基准目录中查找文件（先按完整相对路径，再按文件名）
    fs::path ResolveIn(const std::vector<fs::path>& bases, const string& raw) const {
        string clean = raw;
        if (clean.size() >= 2 && ((clean.front() == '"' && clean.back() == '"') || (clean.front() == '\'' && clean.back() == '\'')))
            clean = clean.substr(1, clean.size() - 2);
        for (char& c : clean) if (c == '\\') c = '/';
        if (clean.empty()) return {};
        fs::path rel(clean);
        if (rel.is_absolute()) return IsRegularFile(rel) ? rel : fs::path();
        for (const auto& base : bases) {
            if (base.empty()) continue;
            const fs::path cand = base / rel;
            if (IsRegularFile(cand)) return cand;
        }
        const string baseName = rel.filename().generic_string();
        if (!baseName.empty() && baseName != clean) {
            for (const auto& base : bases) {
                if (base.empty()) continue;
                const fs::path cand = base / baseName;
                if (IsRegularFile(cand)) return cand;
            }
        }
        return {};
    }
};

bool IsTextureMapKey(const string& lowerKey) {
    if (lowerKey.rfind("map_", 0) == 0) return true;
    return lowerKey == "bump" || lowerKey == "norm" || lowerKey == "disp" || lowerKey == "decal" ||
           lowerKey == "refl" || lowerKey == "texture";
}

// 解析MTL中的贴图引用（map_Kd/map_Ks/norm/bump等）
void ParseMtlTextures(DepCollector& dc, const fs::path& mtlPath) {
    string text;
    if (!ReadWholeText(mtlPath, text)) return;
    const fs::path mtlDir = mtlPath.parent_path();
    const std::vector<fs::path> bases = {mtlDir, dc.modelDir};
    std::istringstream iss(text);
    string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const string t = TrimCopy(line);
        if (t.empty() || t[0] == '#') continue;
        size_t sp = 0;
        while (sp < t.size() && !std::isspace(static_cast<unsigned char>(t[sp]))) ++sp;
        const string key = LowerAscii(t.substr(0, sp));
        if (!IsTextureMapKey(key)) continue;
        string rest = TrimCopy(t.substr(sp));
        if (rest.empty()) continue;
        fs::path resolved = dc.ResolveIn(bases, rest);
        if (resolved.empty()) {
            // 贴图选项（-bm 1.0等）或以空格分隔的文件名：从后往前尝试候选token
            std::istringstream rs(rest);
            std::vector<string> toks;
            string tok;
            while (rs >> tok) toks.push_back(tok);
            for (int i = static_cast<int>(toks.size()) - 1; i >= 0 && resolved.empty(); --i) {
                if (toks[i].empty() || toks[i][0] == '-') continue;
                resolved = dc.ResolveIn(bases, toks[i]);
            }
        }
        if (!resolved.empty()) dc.AddTexture(AbsNorm(resolved), rest, false);
        else dc.pkg.warnings.push_back(LF("import_model.warn_mtl_tex_missing", rest));
    }
}

// 解析OBJ的mtllib引用：复制MTL并继续收集其贴图
// 注意：大模型OBJ可达数百MB，逐行流式读取而不是整文件读入内存
void ParseObjDeps(DepCollector& dc, const fs::path& objPath) {
    std::ifstream ifs(objPath, std::ios::binary);
    if (!ifs.is_open()) return;
    const std::vector<fs::path> bases = {dc.modelDir};
    string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("mtllib", 0) != 0) continue;
        if (line.size() <= 6 || !std::isspace(static_cast<unsigned char>(line[6]))) continue;
        const string rest = TrimCopy(line.substr(6));
        if (rest.empty()) continue;
        std::vector<string> mtls;
        if (!dc.ResolveIn(bases, rest).empty()) {
            mtls.push_back(rest); // 文件名内含空格
        } else {
            std::istringstream rs(rest);
            string tok;
            while (rs >> tok) mtls.push_back(tok);
        }
        for (const string& m : mtls) {
            fs::path mtl = dc.ResolveIn(bases, m);
            if (mtl.empty()) {
                dc.pkg.warnings.push_back(LF("import_model.warn_obj_mtl_missing", m));
                continue;
            }
            mtl = AbsNorm(mtl);
            dc.AddAux(mtl, DstRelFromBase(dc.modelDir, mtl));
            ParseMtlTextures(dc, mtl);
        }
    }
}

// 解析.gltf的外部缓冲（.bin）与外部贴图URI
void ParseGltfDeps(DepCollector& dc, const fs::path& gltfPath) {
    string text;
    if (!ReadWholeText(gltfPath, text)) return;
    json doc;
    try {
        doc = json::parse(text);
    } catch (...) {
        dc.pkg.warnings.push_back(L("import_model.warn_gltf_parse"));
        return;
    }
    if (!doc.is_object()) return;
    if (doc.contains("buffers") && doc["buffers"].is_array()) {
        for (const auto& b : doc["buffers"]) {
            if (!b.is_object() || !b.contains("uri") || !b["uri"].is_string()) continue;
            const string uri = b["uri"].get<string>();
            if (uri.rfind("data:", 0) == 0) continue;
            fs::path f = dc.ResolveIn({dc.modelDir}, uri);
            if (f.empty()) {
                dc.pkg.warnings.push_back(LF("import_model.warn_gltf_buffer_missing", uri));
                continue;
            }
            f = AbsNorm(f);
            dc.AddAux(f, DstRelFromBase(dc.modelDir, f));
        }
    }
    if (doc.contains("images") && doc["images"].is_array()) {
        for (const auto& im : doc["images"]) {
            if (!im.is_object() || !im.contains("uri") || !im["uri"].is_string()) continue;
            const string uri = im["uri"].get<string>();
            if (uri.rfind("data:", 0) == 0) continue; // 内嵌data uri贴图暂不复制
            fs::path f = dc.ResolveIn({dc.modelDir}, uri);
            if (!f.empty()) dc.AddTexture(AbsNorm(f), uri, false);
            else dc.pkg.warnings.push_back(LF("import_model.warn_gltf_tex_missing", uri));
        }
    }
}

// 扫描目录中的图片文件（textures子目录与模型目录），补充未被引用但属于模型的贴图
void ScanImages(DepCollector& dc, const std::vector<fs::path>& dirs) {
    std::vector<fs::path> files;
    std::unordered_set<string> seenDirs;
    for (const auto& dir : dirs) {
        if (dir.empty()) continue;
        const string key = PathKey(dir);
        if (!seenDirs.insert(key).second) continue;
        std::error_code ec;
        if (!fs::is_directory(dir, ec) || ec) continue;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            std::error_code fec;
            if (!entry.is_regular_file(fec) || fec) continue;
            const fs::path& p = entry.path();
            if (IsImageExt(p)) files.push_back(p);
        }
    }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        return a.filename().generic_string() < b.filename().generic_string();
    });
    for (const auto& f : files) dc.AddTexture(AbsNorm(f), f.filename().generic_string(), false);
}

fs::path FindAutoPreview(const fs::path& modelDir, const string& stem) {
    const std::vector<string> names = {
        stem + "_preview.png", stem + "_preview.jpg", stem + "_preview.jpeg",
        "preview.png", "preview.jpg", "preview.jpeg"
    };
    std::error_code ec;
    if (modelDir.empty() || !fs::is_directory(modelDir, ec) || ec) return {};
    for (const string& n : names) {
        const fs::path p = modelDir / n;
        if (IsRegularFile(p)) return AbsNorm(p);
    }
    return {};
}

// ------------------------------------------------------------------ 写入场景

// 由显示名生成模型id：仅保留ASCII字母数字；无法生成时返回fallback（空串表示由调用方决定）
string SlugifyModelId(const string& name, const string& fallback) {
    string slug;
    for (unsigned char ch : name) {
        if (ch < 128 && std::isalnum(ch)) {
            slug.push_back(static_cast<char>(std::tolower(ch)));
        } else if (!slug.empty() && slug.back() != '_') {
            slug.push_back('_');
        }
    }
    while (!slug.empty() && slug.back() == '_') slug.pop_back();
    if (slug.empty()) slug = fallback;
    if (slug.empty()) return {};
    if (!(slug[0] >= 'a' && slug[0] <= 'z')) slug = "model_" + slug;
    return slug;
}

bool WriteJsonFile(const fs::path& path, const json& j) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs << j.dump(2) << "\n";
    return ofs.good();
}

bool ReadJsonArrayFile(const fs::path& path, json& out) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;
    try {
        ifs >> out;
    } catch (...) {
        return false;
    }
    return out.is_array();
}

json Vec3ToJson(const vec3& v) {
    return json::array({v.x, v.y, v.z});
}

// 模型数组条目：ArchiveModel -> 场景文件models[]的JSON对象
json ArchiveModelToJson(const ArchiveModel& am) {
    json entry = {
        {"id", am.id},
        {"name", am.name},
        {"type", am.type},
        {"path", am.path},
        {"description", am.description},
        {"shaders", {{"vertex", am.vertexShader}, {"fragment", am.fragmentShader}}},
        {"transform", {
            {"position", Vec3ToJson(am.position)},
            {"rotation", Vec3ToJson(am.rotation)},
            {"scale", Vec3ToJson(am.scale)},
        }},
    };
    if (!am.iconPath.empty()) entry["icon_path"] = am.iconPath;
    return entry;
}

} // namespace

bool BuildModelPackage(const string& sourceFile, ModelPackage& out, string& error) {
    out = ModelPackage{};
    error.clear();
    if (TrimCopy(sourceFile).empty()) {
        error = L("import_model.err_no_source");
        return false;
    }
    fs::path src(sourceFile);
    if (!IsRegularFile(src)) {
        error = LF("import_model.err_file_not_found", sourceFile);
        return false;
    }
    src = AbsNorm(src);
    if (!IsModelExt(src)) {
        error = LF("import_model.err_unsupported_type", src.extension().generic_string());
        return false;
    }
    const fs::path modelDir = src.parent_path();
    out.sourceFile = src.generic_string();
    out.modelFile = src.generic_string();
    out.modelFileName = src.filename().generic_string();
    out.name = src.stem().generic_string();
    out.previewFile = FindAutoPreview(modelDir, out.name).generic_string();

    DepCollector dc(out, modelDir);
    if (!out.previewFile.empty()) dc.skipKeys.insert(PathKey(fs::path(out.previewFile)));
    const string ext = ExtNoDot(src);
    if (ext == "obj") ParseObjDeps(dc, src);
    else if (ext == "gltf") ParseGltfDeps(dc, src);
    ScanImages(dc, {modelDir / "textures", modelDir});
    return true;
}

struct ModelImportJob {
    std::atomic<float> progress{0.0f};
    std::atomic<bool> done{false};
    bool success = false;
    string error;
    ArchiveModel entry;
    string projectDir;
    string modelId;
    fs::path destDir;
};

bool IsImportJobDone(const ModelImportJob& job) {
    return job.done.load(std::memory_order_acquire);
}

float GetImportJobProgress(const ModelImportJob& job) {
    return job.progress.load(std::memory_order_relaxed);
}

bool GetImportJobResult(const ModelImportJob& job, bool& success, string& error) {
    if (!job.done.load(std::memory_order_acquire)) return false;
    success = job.success;
    error = job.error;
    return true;
}

namespace {

// 分块复制单个文件并汇报进度（大模型/大贴图复制期间保持界面响应与进度条更新）
bool CopyFileChunked(const fs::path& src, const fs::path& dst, std::atomic<float>& progress,
                     uint64_t& copiedBytes, uint64_t totalBytes, string& error) {
    std::error_code ec;
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
    if (ec) {
        error = LF("import_model.err_mkdir", dst.parent_path().generic_string());
        return false;
    }
    std::ifstream ifs(src, std::ios::binary);
    if (!ifs.is_open()) {
        error = LF("import_model.err_open_read", src.generic_string());
        return false;
    }
    std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        error = LF("import_model.err_open_write", dst.generic_string());
        return false;
    }
    constexpr size_t kChunk = 4u * 1024u * 1024u;
    std::vector<char> buf(kChunk);
    while (ifs) {
        ifs.read(buf.data(), static_cast<std::streamsize>(kChunk));
        const std::streamsize got = ifs.gcount();
        if (got <= 0) break;
        ofs.write(buf.data(), got);
        if (!ofs.good()) {
            error = LF("import_model.err_write", dst.generic_string());
            return false;
        }
        copiedBytes += static_cast<uint64_t>(got);
        if (totalBytes > 0) {
            progress.store(0.95f * std::clamp(static_cast<float>(copiedBytes) / static_cast<float>(totalBytes), 0.0f, 1.0f),
                           std::memory_order_relaxed);
        }
    }
    if (!ifs.eof() && ifs.fail()) {
        error = LF("import_model.err_read", src.generic_string());
        return false;
    }
    return true;
}

} // namespace

std::shared_ptr<ModelImportJob> StartImportModelPackage(
    const string& projectDir, const ModelPackage& pkg,
    const string& displayName, const string& description,
    const vec3& worldPosition, string& error) {
    error.clear();
    ProjectArchive* archive = Library().ArchiveByDirMutable(projectDir);
    if (!archive || !archive->valid || !archive->raw.is_object()) {
        error = L("import_model.err_archive_invalid");
        return nullptr;
    }
    const string name = TrimCopy(displayName);
    if (name.empty()) {
        error = L("import_model.err_name_empty");
        return nullptr;
    }
    const fs::path modelSrc(pkg.modelFile);
    if (!IsRegularFile(modelSrc)) {
        error = LF("import_model.err_model_missing", pkg.modelFile);
        return nullptr;
    }
    if (pkg.modelFileName.empty()) {
        error = L("import_model.err_model_filename_empty");
        return nullptr;
    }

    std::error_code ec;
    const fs::path projectRoot(projectDir);
    const fs::path modelsRoot = projectRoot / "models";
    fs::create_directories(modelsRoot, ec);
    if (ec) {
        error = LF("import_model.err_models_dir", modelsRoot.generic_string());
        return nullptr;
    }

    // ---- 唯一id（与场景内模型/灯光/体积/实体同一命名空间；与目录名保持同步）----
    std::unordered_set<string> usedIds;
    for (const auto& m : archive->models) usedIds.insert(m.id);
    for (const auto& l : archive->lights) usedIds.insert(l.id);
    for (const auto& v : archive->volumes) usedIds.insert(v.id);
    for (const auto& e : archive->entities) usedIds.insert(e.id);
    // 中文等无ASCII名称时，退回模型文件名生成id（如cube、pyramid）
    const string baseId = !SlugifyModelId(name, "").empty()
        ? SlugifyModelId(name, "")
        : SlugifyModelId(fs::path(pkg.modelFileName).stem().generic_string(), "model");
    string modelId = baseId;
    for (int n = 2; usedIds.count(modelId) || fs::exists(modelsRoot / modelId, ec); ++n) {
        modelId = baseId + "_" + std::to_string(n);
    }
    const fs::path destDir = modelsRoot / modelId;
    fs::create_directories(destDir, ec);
    if (ec) {
        error = LF("import_model.err_model_dir", destDir.generic_string());
        return nullptr;
    }

    // ---- 显示名去重（避免与已有模型同名导致列表卡片合并、重新加载定位歧义）----
    string finalName = name;
    {
        auto nameUsed = [&](const string& nm) {
            for (const auto& m : archive->models) {
                if (m.name == nm || m.id == nm) return true;
            }
            return false;
        };
        if (nameUsed(finalName)) {
            for (int n = 2; ; ++n) {
                const string cand = name + " " + std::to_string(n);
                if (!nameUsed(cand)) { finalName = cand; break; }
            }
        }
    }

    // 复制清单：模型本体+附属文件（MTL/glTF .bin等） +贴图（统一到textures/<basename>）
    std::vector<PackageFile> copies;
    copies.push_back({pkg.modelFile, pkg.modelFileName});
    for (const auto& f : pkg.auxFiles) {
        if (IsSafeDstRel(f.dstRel)) copies.push_back(f);
    }
    for (const auto& f : pkg.textureFiles) {
        if (IsSafeDstRel(f.dstRel)) copies.push_back(f);
    }
    uint64_t totalBytes = 0;
    for (const auto& f : copies) {
        std::error_code sec;
        const auto sz = fs::file_size(fs::path(f.src), sec);
        if (!sec) totalBytes += static_cast<uint64_t>(sz);
    }

    const string modelRel = "models/" + modelId + "/" + pkg.modelFileName;
    ArchiveModel am;
    am.id = modelId;
    am.name = finalName;
    am.type = "model.project";
    am.path = modelRel;
    am.description = description;
    am.vertexShader = "model/generic.slang";
    am.fragmentShader = "model/generic.slang";
    am.position = worldPosition;
    am.rotation = vec3(0.0f);
    am.scale = vec3(1.0f);

    auto job = std::make_shared<ModelImportJob>();
    job->entry = am;
    job->projectDir = projectDir;
    job->modelId = modelId;
    job->destDir = destDir;

    // 捕获值/共享指针，交给IO线程执行（不访问主线程GUI/场景存档）
    const string previewFile = pkg.previewFile;
    RL::EnqueueIOJob([job, copies, destDir, previewFile, totalBytes]() {
        try {
            uint64_t copied = 0;
            for (const auto& f : copies) {
                string err;
                if (!CopyFileChunked(fs::path(f.src), destDir / fs::path(f.dstRel),
                                     job->progress, copied, totalBytes, err)) {
                    job->error = err;
                    job->success = false;
                    std::error_code rec;
                    fs::remove_all(destDir, rec);
                    job->done.store(true, std::memory_order_release);
                    return;
                }
            }
            // 预览图：统一写为真PNG（preview.png）
            if (!previewFile.empty()) {
                try {
                    ImagePtr img = IL::Load(previewFile);
                    if (img && img->data && img->width > 0 && img->height > 0) {
                        const string outPng = (destDir / "preview.png").string();
                        // IL::Load保留源通道数（RGB为3通道）：按实际通道数写出，步长不能固定为RGBA
                        const int channels = (img->channels == 3 || img->channels == 4) ? img->channels : 4;
                        if (stbi_write_png(outPng.c_str(), img->width, img->height, channels,
                                           img->data.get(), img->width * channels) != 0) {
                            job->entry.iconPath = "models/" + job->modelId + "/preview.png";
                        }
                    }
                    if (job->entry.iconPath.empty()) {
                        std::cerr << "[ModelImport] 预览图无法解码，已跳过: " << previewFile << std::endl;
                    }
                } catch (...) {
                    job->entry.iconPath.clear();
                }
            }
            job->success = true;
            job->progress.store(1.0f, std::memory_order_relaxed);
        } catch (const std::exception& e) {
            job->success = false;
            job->error = e.what();
            std::error_code rec;
            fs::remove_all(destDir, rec);
        } catch (...) {
            job->success = false;
            job->error = L("import_model.err_unknown");
            std::error_code rec;
            fs::remove_all(destDir, rec);
        }
        job->done.store(true, std::memory_order_release);
    });
    return job;
}

bool CommitImportModelPackage(const string& projectDir, const std::shared_ptr<ModelImportJob>& job,
                              ArchiveModel& outEntry, string& error) {
    error.clear();
    if (!job) {
        error = L("import_model.err_job_invalid");
        return false;
    }
    bool success = false;
    string jobErr;
    if (!GetImportJobResult(*job, success, jobErr)) {
        error = L("import_model.err_job_pending");
        return false;
    }
    if (!success) {
        error = jobErr.empty() ? L("import_model.err_copy_failed") : jobErr;
        return false;
    }
    ProjectArchive* archive = Library().ArchiveByDirMutable(projectDir);
    const fs::path projectRoot(projectDir);
    const auto cleanup = [&]() {
        std::error_code rec;
        fs::remove_all(job->destDir, rec);
    };
    if (!archive || !archive->valid || !archive->raw.is_object()) {
        cleanup();
        error = L("import_model.err_archive_invalid");
        return false;
    }

    const ArchiveModel& am = job->entry;
    const json entry = ArchiveModelToJson(am);

    // ---- 追加到场景文件的models[]（支持$ref外链段落）----
    json newRaw = archive->raw;
    if (!newRaw.contains("models") || newRaw["models"].is_null()) newRaw["models"] = json::array();
    json& modelsSec = newRaw["models"];
    bool isRef = false;
    fs::path refPath;
    json refArr;
    if (modelsSec.is_object() && modelsSec.contains("$ref") && modelsSec["$ref"].is_string()) {
        isRef = true;
        refPath = projectRoot / modelsSec["$ref"].get<string>();
        if (!ReadJsonArrayFile(refPath, refArr)) {
            cleanup();
            error = LF("import_model.err_models_ref", refPath.generic_string());
            return false;
        }
        refArr.push_back(entry);
    } else if (modelsSec.is_array()) {
        modelsSec.push_back(entry);
    } else {
        cleanup();
        error = L("import_model.err_models_section");
        return false;
    }

    if (isRef) {
        if (!WriteJsonFile(refPath, refArr)) {
            cleanup();
            error = LF("import_model.err_write_path", refPath.generic_string());
            return false;
        }
    }
    {
        string saveErr;
        if (!SaveProjectFile(projectDir, newRaw, saveErr)) {
            cleanup();
            error = saveErr.empty() ? LF("import_model.err_write_path", ProjectFilePath(projectDir)) : saveErr;
            return false;
        }
    }
    archive->raw = std::move(newRaw);
    archive->models.push_back(am);
    outEntry = am;
    std::cout << "[ModelImport] 已导入模型: " << am.name << " (id=" << am.id << ", path=" << am.path
              << (am.iconPath.empty() ? ", 无预览图" : ", 含预览图") << ")" << std::endl;
    return true;
}

bool AddModelEntryToProject(const string& projectDir, const ArchiveModel& am, string& error) {
    error.clear();
    ProjectArchive* archive = Library().ArchiveByDirMutable(projectDir);
    if (!archive || !archive->valid || !archive->raw.is_object()) {
        error = L("import_model.err_archive_invalid");
        return false;
    }
    const fs::path projectRoot(projectDir);
    json newRaw = archive->raw;
    if (!newRaw.contains("models") || newRaw["models"].is_null()) newRaw["models"] = json::array();
    json& modelsSec = newRaw["models"];
    const json entry = ArchiveModelToJson(am);
    if (modelsSec.is_object() && modelsSec.contains("$ref") && modelsSec["$ref"].is_string()) {
        const fs::path refPath = projectRoot / modelsSec["$ref"].get<string>();
        json refArr;
        if (!ReadJsonArrayFile(refPath, refArr)) {
            error = LF("import_model.err_models_ref", refPath.generic_string());
            return false;
        }
        refArr.push_back(entry);
        if (!WriteJsonFile(refPath, refArr)) {
            error = LF("import_model.err_write_path", refPath.generic_string());
            return false;
        }
    } else if (modelsSec.is_array()) {
        modelsSec.push_back(entry);
    } else {
        error = L("import_model.err_models_section");
        return false;
    }
    string saveErr;
    if (!SaveProjectFile(projectDir, newRaw, saveErr)) {
        error = saveErr;
        return false;
    }
    archive->raw = std::move(newRaw);
    archive->models.push_back(am);
    return true;
}

bool RemoveModelEntryFromProject(const string& projectDir, const string& modelId, string& error) {
    error.clear();
    ProjectArchive* archive = Library().ArchiveByDirMutable(projectDir);
    if (!archive || !archive->valid || !archive->raw.is_object()) {
        error = L("import_model.err_archive_invalid");
        return false;
    }
    const fs::path projectRoot(projectDir);
    json newRaw = archive->raw;
    if (!newRaw.contains("models") || newRaw["models"].is_null()) {
        error = L("import_model.err_models_section");
        return false;
    }
    auto eraseById = [&](json& arr) -> int {
        if (!arr.is_array()) return -1;
        int removed = 0;
        for (auto it = arr.begin(); it != arr.end();) {
            if (it->is_object() && it->value("id", string()) == modelId) {
                it = arr.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        return removed;
    };

    json& modelsSec = newRaw["models"];
    int removed = 0;
    if (modelsSec.is_object() && modelsSec.contains("$ref") && modelsSec["$ref"].is_string()) {
        const fs::path refPath = projectRoot / modelsSec["$ref"].get<string>();
        json refArr;
        if (!ReadJsonArrayFile(refPath, refArr)) {
            error = LF("import_model.err_models_ref", refPath.generic_string());
            return false;
        }
        removed = eraseById(refArr);
        if (removed <= 0) {
            error = L("import_model.err_model_entry_missing");
            return false;
        }
        if (!WriteJsonFile(refPath, refArr)) {
            error = LF("import_model.err_write_path", refPath.generic_string());
            return false;
        }
    } else if (modelsSec.is_array()) {
        removed = eraseById(modelsSec);
        if (removed <= 0) {
            error = L("import_model.err_model_entry_missing");
            return false;
        }
    } else {
        error = L("import_model.err_models_section");
        return false;
    }
    string saveErr;
    if (!SaveProjectFile(projectDir, newRaw, saveErr)) {
        error = saveErr;
        return false;
    }
    archive->raw = std::move(newRaw);
    archive->models.erase(std::remove_if(archive->models.begin(), archive->models.end(),
                                         [&](const ArchiveModel& m) { return m.id == modelId; }),
                          archive->models.end());
    return true;
}

} // namespace Cubewright::Projects
