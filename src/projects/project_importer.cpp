// src/projects/project_importer.cpp
// 项目文件（.cwproj）导入：解析项目数据 → 收集资源文件（assets或整目录）→ 复制到
// 项目根目录/<新id>/ → 写入 <新id>.cwproj → 用ProjectArchive校验 → 输出新项目id。
#include "pch.h"
#include "projects/project_importer.h"
#include "projects/project_archive.h"

namespace Cubewright::Projects {

namespace {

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
    return LowerAscii(c.generic_string());
}

string NormalizeJsonPath(string s) {
    for (char& c : s) if (c == '\\') c = '/';
    while (s.rfind("./", 0) == 0) s.erase(0, 2);
    return s;
}

// 由场景名称/文件名生成目录id：小写ASCII字母数字与下划线
string SlugifyProjectId(const string& name) {
    string slug;
    for (unsigned char ch : name) {
        if (ch < 128 && std::isalnum(ch)) {
            slug.push_back(static_cast<char>(std::tolower(ch)));
        } else if (!slug.empty() && slug.back() != '_') {
            slug.push_back('_');
        }
    }
    while (!slug.empty() && slug.back() == '_') slug.pop_back();
    if (slug.empty()) return {};
    if (!(slug[0] >= 'a' && slug[0] <= 'z')) slug = "project_" + slug;
    return slug;
}

// 可作为场景目录名的id（小写字母/数字/下划线，字母开头）
bool IsSafeDirId(const string& s) {
    if (s.empty() || !(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

} // namespace

bool ImportProjectPackage(const string& manifestFile, const string& projectsRoot,
                        ProjectImportResult& out, string& error) {
    out = ProjectImportResult{};
    error.clear();

    fs::path src(manifestFile);
    if (!IsRegularFile(src)) {
        error = "项目文件不存在: " + manifestFile;
        return false;
    }
    src = AbsNorm(src);
    if (LowerAscii(src.extension().string()) != ".cwproj") {
        error = "请选择 .cwproj 项目文件（当前: " + src.filename().generic_string() + "）";
        return false;
    }
    string text;
    if (!ReadWholeText(src, text)) {
        error = "无法读取项目文件: " + src.generic_string();
        return false;
    }
    json doc;
    try {
        doc = json::parse(text);
    } catch (const std::exception& e) {
        error = string("项目文件 JSON 解析失败: ") + e.what();
        return false;
    }
    if (!doc.is_object()) {
        error = "项目文件根节点应为 JSON 对象";
        return false;
    }

    // ---- schema ----
    if (!doc.contains("schema") || !doc["schema"].is_string()) {
        error = string("项目文件缺少必填字段 \"schema\"（应为 ") + PROJECT_SCHEMA + "）";
        return false;
    }
    const string schema = doc["schema"].get<string>();
    const string schemaPrefix = PROJECT_SCHEMA;
    const bool schemaOk = schema == schemaPrefix ||
                          (schema.rfind(schemaPrefix, 0) == 0 && schema.size() > schemaPrefix.size() && schema[schemaPrefix.size()] == '.');
    if (!schemaOk) {
        error = "不支持的项目文件版本 \"" + schema + "\"（当前支持 " + std::string(PROJECT_SCHEMA) + "）";
        return false;
    }

    // ---- meta ----
    if (!doc.contains("meta") || !doc["meta"].is_object()) {
        error = "项目文件缺少 \"meta\" 对象（至少包含项目名称等基本信息）";
        return false;
    }
    const json& metaIn = doc["meta"];
    for (const char* key : {"name", "author", "description", "version", "preview"}) {
        if (metaIn.contains(key) && !metaIn[key].is_string()) {
            error = string("meta.") + key + " 应为字符串";
            return false;
        }
    }
    auto metaStr = [&](const char* key) -> string {
        return (metaIn.contains(key) && metaIn[key].is_string()) ? metaIn[key].get<string>() : string();
    };
    const string manifestStem = src.stem().generic_string();
    string name = TrimCopy(metaStr("name"));
    if (name.empty()) name = manifestStem;
    const string author = metaStr("author");
    const string desc = metaStr("description");
    string version = TrimCopy(metaStr("version"));
    if (version.empty()) version = "1.0.0";
    const string previewRelRaw = NormalizeJsonPath(TrimCopy(metaStr("preview")));

    json metaOut = json::object();
    metaOut["name"] = name;
    metaOut["author"] = author;
    metaOut["description"] = desc;
    metaOut["version"] = version;
    if (metaIn.contains("tags")) {
        if (!metaIn["tags"].is_array()) {
            error = "meta.tags 应为字符串数组";
            return false;
        }
        for (size_t i = 0; i < metaIn["tags"].size(); ++i) {
            if (!metaIn["tags"][i].is_string()) {
                error = "meta.tags[" + std::to_string(i) + "] 应为字符串";
                return false;
            }
        }
        metaOut["tags"] = metaIn["tags"];
    }
    metaOut["preview"] = previewRelRaw;

    // ---- 目标目录id（唯一）----
    std::error_code ec;
    const fs::path root(projectsRoot);
    fs::create_directories(root, ec);
    if (ec) {
        error = "无法创建项目目录: " + root.generic_string();
        return false;
    }
    string baseId;
    if (doc.contains("id") && doc["id"].is_string()) {
        baseId = TrimCopy(doc["id"].get<string>());
        if (!IsSafeDirId(baseId)) baseId.clear(); // 忽略不合法的id，退回名称生成
    }
    if (baseId.empty()) baseId = SlugifyProjectId(name);
    if (baseId.empty()) baseId = SlugifyProjectId(manifestStem);
    if (baseId.empty()) baseId = "project";
    if (!IsSafeDirId(baseId)) baseId = "project";
    string destId = baseId;
    for (int n = 2; fs::exists(root / destId, ec); ++n) destId = baseId + "_" + std::to_string(n);
    const fs::path destDir = root / destId;

    // ---- 收集需复制的文件（目标相对路径 -> 源绝对路径）----
    const fs::path manifestDir = src.parent_path();
    const string manifestKey = PathKey(src);
    std::map<string, fs::path> files; // 有序，复制顺序确定

    auto addFileRel = [&](const string& rawRel, bool required, const string& context, string& failMsg) -> bool {
        string rel = NormalizeJsonPath(TrimCopy(rawRel));
        if (rel.empty()) {
            if (required) { failMsg = context + " 路径为空"; return false; }
            return true;
        }
        fs::path p(rel);
        if (p.is_absolute() || p.has_root_name() || rel[0] == '/') {
            failMsg = context + " 必须为相对清单目录的路径: \"" + rawRel + "\"";
            return false;
        }
        for (const auto& part : p) {
            const string s = part.generic_string();
            if (s == "..") {
                failMsg = context + " 路径不能越出项目目录（不允许 \"..\"）: \"" + rawRel + "\"";
                return false;
            }
        }
        // 忽略清单自身
        const fs::path abs = (manifestDir / p).lexically_normal();
        if (PathKey(abs) == manifestKey) return true;
        std::error_code fec;
        if (!fs::is_regular_file(abs, fec) || fec) {
            if (required) {
                failMsg = context + " 指向的文件不存在: " + rel;
                return false;
            }
            return true;
        }
        files[rel] = AbsNorm(abs);
        return true;
    };

    const bool hasAssetsField = doc.contains("assets");
    if (hasAssetsField) {
        if (!doc["assets"].is_array()) {
            error = "字段 \"assets\" 应为字符串数组（相对清单目录的文件列表）";
            return false;
        }
        for (size_t i = 0; i < doc["assets"].size(); ++i) {
            if (!doc["assets"][i].is_string()) {
                error = "assets[" + std::to_string(i) + "] 应为字符串";
                return false;
            }
            string failMsg;
            if (!addFileRel(doc["assets"][i].get<string>(), true, "assets[" + std::to_string(i) + "]", failMsg)) {
                error = failMsg;
                return false;
            }
        }
    }

    // 自动纳入清单引用的必需文件：meta.preview / models[].path / models[].icon_path
    auto requireRef = [&](const string& rel, const string& what) -> bool {
        if (TrimCopy(rel).empty()) return true;
        string failMsg;
        if (!addFileRel(rel, true, what, failMsg)) {
            error = failMsg;
            return false;
        }
        return true;
    };
    if (!requireRef(previewRelRaw, "meta.preview")) return false;
    if (doc.contains("models") && doc["models"].is_array()) {
        for (size_t i = 0; i < doc["models"].size(); ++i) {
            const json& m = doc["models"][i];
            if (!m.is_object()) continue;
            const bool isPrefabRef = m.contains("prefab") && m["prefab"].is_string() &&
                                     !TrimCopy(m["prefab"].get<string>()).empty();
            if (!isPrefabRef && m.contains("path") && m["path"].is_string() &&
                !requireRef(m["path"].get<string>(), "models[" + std::to_string(i) + "].path")) return false;
            if (m.contains("icon_path") && m["icon_path"].is_string() &&
                !requireRef(m["icon_path"].get<string>(), "models[" + std::to_string(i) + "].icon_path")) return false;
        }
    }
    // 项目脚本入口与模块列表同样属于必需资源，导出/导入项目时一并收集
    if (doc.contains("scripts") && doc["scripts"].is_object()) {
        const json& sc = doc["scripts"];
        if (sc.contains("entry") && sc["entry"].is_string() &&
            !requireRef(sc["entry"].get<string>(), "scripts.entry")) return false;
        if (sc.contains("modules") && sc["modules"].is_array()) {
            for (size_t i = 0; i < sc["modules"].size(); ++i) {
                if (!sc["modules"][i].is_string()) continue;
                if (!requireRef(sc["modules"][i].get<string>(),
                                "scripts.modules[" + std::to_string(i) + "]")) return false;
            }
        }
    }

    // 项目脚本与项目专用动画目录：整目录纳入导出/导入（组件脚本数量不定，按目录自动收集）
    for (const char* sub : {"scripts", "animations"}) {
        const fs::path dir = manifestDir / sub;
        std::error_code sec;
        if (!fs::exists(dir, sec) || !fs::is_directory(dir, sec) || sec) continue;
        std::error_code itEc;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, itEc), end;
             !itEc && it != end; it.increment(itEc)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) continue;
            std::error_code relEc;
            const fs::path rel = fs::relative(it->path(), manifestDir, relEc);
            if (relEc || rel.empty()) continue;
            const string relStr = rel.generic_string();
            if (relStr.empty() || relStr == ".." || relStr.rfind("../", 0) == 0) continue;
            if (!requireRef(relStr, relStr)) return false;
        }
    }

    // 未提供assets：视为“项目文件所在目录即项目包”，递归复制其中全部普通文件（跳过其它.cwproj项目文件）
    if (!hasAssetsField) {
        const string dirKey = PathKey(manifestDir);
        const string rootKey = PathKey(root);
        if (dirKey == rootKey || dirKey.rfind(rootKey + "/", 0) == 0 || rootKey.rfind(dirKey + "/", 0) == 0) {
            error = "未提供 assets 字段时，.cwproj 不能直接放在项目根目录内（避免把全部项目一并复制）；请把项目包放在其他目录，或显式提供 assets 列表";
            return false;
        }
        std::error_code itEc;
        for (auto it = fs::recursive_directory_iterator(manifestDir, fs::directory_options::skip_permission_denied, itEc);
             !itEc && it != fs::recursive_directory_iterator(); it.increment(itEc)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) continue;
            const fs::path abs = it->path();
            if (LowerAscii(abs.extension().string()) == ".cwproj") continue;
            if (PathKey(abs) == manifestKey) continue;
            std::error_code relEc;
            const fs::path rel = fs::relative(abs, manifestDir, relEc);
            if (relEc || rel.empty()) continue;
            const string relStr = rel.generic_string();
            if (relStr.empty() || relStr == ".." || relStr.rfind("../", 0) == 0) continue;
            files[relStr] = AbsNorm(abs);
            if (files.size() > 20000) {
                error = "项目目录文件数量过多（超过 20000 个），请使用 assets 字段精确列出需要导入的文件";
                return false;
            }
        }
    }

    // ---- 组装目标项目数据（schema = cubewright.cwproj/1）----
    json projectDoc = json::object();
    projectDoc["schema"] = PROJECT_SCHEMA;
    projectDoc["id"] = destId;
    projectDoc["meta"] = metaOut;
    for (const char* key : {"defaults", "models", "lights", "volumes", "entities", "prefabs", "scripts"}) {
        if (doc.contains(key)) projectDoc[key] = doc[key];
    }
    if (!projectDoc.contains("models")) projectDoc["models"] = json::array();
    if (!projectDoc.contains("lights")) projectDoc["lights"] = json::array();

    // ---- 复制文件并写入项目文件<destId>.cwproj ----
    if (!fs::create_directories(destDir, ec) || ec) {
        error = "无法创建项目目录: " + destDir.generic_string();
        return false;
    }
    const auto cleanup = [&]() {
        std::error_code rec;
        fs::remove_all(destDir, rec);
    };

    int copied = 0;
    for (const auto& [relStr, absSrc] : files) {
        const fs::path dst = destDir / fs::path(relStr);
        std::error_code ce;
        if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ce);
        if (ce) {
            cleanup();
            error = "无法创建目录: " + dst.parent_path().generic_string();
            return false;
        }
        fs::copy_file(absSrc, dst, fs::copy_options::overwrite_existing, ce);
        if (ce) {
            cleanup();
            error = "无法复制文件: " + absSrc.generic_string() + " -> " + dst.generic_string();
            return false;
        }
        ++copied;
    }
    {
        string saveErr;
        if (!SaveProjectFile(destDir.generic_string(), projectDoc, saveErr)) {
            cleanup();
            error = "无法写入项目文件: " + saveErr;
            return false;
        }
    }

    // ---- 校验导入结果（字段合法、模型文件存在、id唯一等）----
    {
        const auto archive = ProjectArchive::Load(destDir.generic_string());
        if (!archive || !archive->valid) {
            cleanup();
            error = "导入后的项目校验失败:";
            int shown = 0;
            if (archive) {
                for (const auto& e : archive->errors) {
                    if (shown++ >= 3) { error += "\n  ..."; break; }
                    error += "\n  " + e.ToString();
                }
            }
            return false;
        }
    }

    out.projectId = destId;
    out.projectDir = destDir.generic_string();
    out.filesCopied = copied;
    std::cout << "[ProjectImport] 已导入项目: " << destId << "（文件 " << copied
              << " 个，来源 " << src.generic_string() << "）" << std::endl;
    return true;
}

} // namespace Cubewright::Projects
