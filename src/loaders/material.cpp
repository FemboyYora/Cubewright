// src/loaders/material.cpp
// 材质处理：从Assimp网格提取材质参数与贴图，管理异步贴图加载批次（回调、日志与等待完成）。
#include "pch.h"
#include "loaders/material.h"
#include "loaders/texture.h"
#include "resources/material.h"

// 别名
using MaL = Cubewright::Loaders::Material;
using TLS = Cubewright::Texture::LoadState;

namespace Cubewright {

// 异步贴图加载完成回调：汇总本批次结果，最后一个完成后兑现promise
void MaL::OnTextureLoaded(const std::shared_ptr<AsyncTextureBatch>& batch,
                          const string& path, TexturePtr tex) {
    std::lock_guard<std::mutex> lock(batch->mutex);
    LogTextureState(tex, path);
    batch->loadedTextures.push_back(tex);

    if (batch->pendingCount.fetch_sub(1) == 1) {
        *batch->output = batch->loadedTextures;
        batch->completionPromise.set_value();
        std::cout << "[TEXTURE] 全部纹理加载完成\n";
    }
}

void MaL::LogTextureState(TexturePtr tex, const string& path) {
    if (!tex) return;
    switch (tex->State.load()) {
        case TLS::Ready:
            std::cout << "[Success] 加载完成: " << path << std::endl;
            break;
        case TLS::Placeholder:
            std::cout << "[Warning] 使用占位纹理: " << path << std::endl;
            break;
        case TLS::Failed:
            std::cerr << "[Error] 最终加载失败: " << path << std::endl;
            break;
        default:
        case TLS::Uninited:
            std::cout << "[Warning] 状态异常, 未能成功初始化: " << path << std::endl;
            break;
    }
}

namespace {
// 当前加载模型所属MTL的扩展参数表（按材质名索引；工作线程各自持有）
thread_local std::unordered_map<string, std::unordered_map<string, std::vector<float>>> t_MtlExt;
// MTL中的map_*指令表：材质名 -> (指令名 -> 贴图文件名)，用于区分map_Bump是法线图还是灰度高程图
thread_local std::unordered_map<string, std::unordered_map<string, string>> t_MtlMapCmds;
} // namespace

void MaL::LoadMtlExtensions(const string& assetPath) {
    t_MtlExt.clear();
    t_MtlMapCmds.clear();
    std::ifstream obj(assetPath);
    if (!obj.is_open()) return;
    string line, mtlRel;
    while (std::getline(obj, line)) {
        if (line.rfind("mtllib ", 0) == 0) { mtlRel = line.substr(7); if (!mtlRel.empty() && mtlRel.back() == '\r') mtlRel.pop_back(); break; }
    }
    if (mtlRel.empty()) return;
    fs::path mtlPath = fs::path(assetPath).parent_path() / mtlRel;
    std::ifstream mtl(mtlPath);
    if (!mtl.is_open()) return;
    string cur;
    while (std::getline(mtl, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("newmtl ", 0) == 0) { cur = line.substr(7); continue; }
        if (!cur.empty() && (line.rfind("map_", 0) == 0 || line.rfind("bump ", 0) == 0)) {
            std::istringstream miss(line);
            string cmd, tok, file;
            miss >> cmd;
            while (miss >> tok) file = tok;
            if (!cmd.empty() && !file.empty()) t_MtlMapCmds[cur][cmd] = file;
            continue;
        }
        if (cur.empty() || line.rfind("# CW_", 0) != 0) continue;
        std::istringstream iss(line.substr(5));
        string key; iss >> key;
        std::vector<float> vals;
        float v;
        while (iss >> v) vals.push_back(v);
        if (!key.empty() && !vals.empty()) t_MtlExt[cur][key] = vals;
    }
}

string MaL::BuildTexPath(const char* aiPath) const {
    return this->Directory + "/textures/" + fs::path(aiPath).filename().string();
}

void MaL::WaitForCompletion(const std::shared_ptr<AsyncTextureBatch>& batch) {
    auto future = batch->completionPromise.get_future();
    // 带超时等待：若某纹理回调缺失导致计数不归零，避免永久卡死工作线程
    auto status = future.wait_for(seconds(20));
    if (status != std::future_status::ready) {
        std::cerr << "[TEXTURE] WaitForCompletion 超时，剩余待加载="
            << batch->pendingCount.load() << std::endl;
    }
}
void MaL::ProcMaterial(aiMesh** mesh, const aiScene** project, TexPtrArray& textures, bool is_aync) {

    // 同步加载模式的材质索引检查
    if (is_aync && (*mesh)->mMaterialIndex < 0 || (*mesh)->mMaterialIndex >= (*project)->mNumMaterials) {
        std::cerr << "无效的材质索引: " << (*mesh)->mMaterialIndex << std::endl;
        return;
    }

    aiMaterial* material = (*project)->mMaterials[(*mesh)->mMaterialIndex];
    // 加载策略：类型+后备类型
    // MTL贴图映射：map_Kd/map_Ks/map_Ka/map_Ke/map_d/map_Bump(法线或高程)/map_refl/map_Pr(粗糙度)
    // 各类型独立加载，避免旧版把SHININESS回退成镜面贴图导致map_Pr被误当作map_Ks。
    const std::vector<std::tuple<aiTextureType, aiTextureType, string>> strategies = {
        {aiTextureType_DIFFUSE, aiTextureType_BASE_COLOR, "texture_diffuse"},
        {aiTextureType_SPECULAR, aiTextureType_NONE, "texture_specular"},
        {aiTextureType_AMBIENT, aiTextureType_NONE, "texture_ambient"},
        {aiTextureType_EMISSIVE, aiTextureType_NONE, "texture_emissive"},
        {aiTextureType_OPACITY, aiTextureType_NONE, "texture_opacity"},
        {aiTextureType_NORMALS, aiTextureType_HEIGHT, "texture_normal"},
        {aiTextureType_REFLECTION, aiTextureType_NONE, "texture_reflection"},
        {aiTextureType_DIFFUSE_ROUGHNESS, aiTextureType_SHININESS, "texture_roughness"}
    };

    for (const auto& [primaryType, fallbackType, type_name] : strategies) {
        auto maps = LoadTex(material, primaryType, type_name, is_aync);
        if (maps.empty() && fallbackType != aiTextureType_NONE) {
            maps = LoadTex(material, fallbackType, type_name, is_aync);
        }
        textures.insert(textures.end(), maps.begin(), maps.end());
    }

    // Assimp会忽略MTL的map_refl指令：从LoadMtlExtensions解析出的原始指令表兜底加载反射贴图
    bool hasReflection = false;
    for (const TexturePtr& tex : textures) {
        if (tex && tex->Type == "texture_reflection") { hasReflection = true; break; }
    }
    if (!hasReflection) {
        aiString matName;
        if (material->Get(AI_MATKEY_NAME, matName) == AI_SUCCESS) {
            auto mit = t_MtlMapCmds.find(matName.C_Str());
            if (mit != t_MtlMapCmds.end()) {
                string reflFile;
                for (const auto& kv : mit->second) {
                    string cmd = kv.first;
                    std::transform(cmd.begin(), cmd.end(), cmd.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (cmd == "map_refl" || cmd == "refl") { reflFile = kv.second; break; }
                }
                if (!reflFile.empty()) {
                    const string path = BuildTexPath(reflFile.c_str());
                    TexPtrArray extra;
                    if (is_aync) {
                        auto batch = std::make_shared<AsyncTextureBatch>();
                        batch->output = &extra;
                        batch->pendingCount.store(1);
                        TL::LoadAsync(path, "texture_reflection", [batch, path](TexturePtr tex) {
                            Material::OnTextureLoaded(batch, path, tex);
                        });
                        WaitForCompletion(batch);
                    } else {
                        if (auto tex = TL::LoadSync(path, "texture_reflection")) extra.push_back(tex);
                    }
                    textures.insert(textures.end(), extra.begin(), extra.end());
                }
            }
        }
    }
}

// 加载入口(根据是否是异步模式选择)
TexPtrArray MaL::LoadTex(aiMaterial* mat, aiTextureType type, const string& type_name, bool is_async) {
    if (is_async) {
        return LoadTextures(mat, type, type_name, [](const string& path, const string& type, auto&& cb) {
            TL::LoadAsync(path, type, std::forward<decltype(cb)>(cb));
        });
    } else {
        return LoadTextures(mat, type, type_name, [](const string& path, const string& type) {
            return TL::LoadSync(path, type);
        });
    }
}

MaterialPtr MaL::CreateMaterial(aiMaterial* aiMat, const TexPtrArray* textures) {
    auto material = std::make_shared<Cubewright::Material>();

    // 统一PBR材质默认值（线性空间）
    material->baseColor = vec3(0.8f, 0.8f, 0.8f);
    material->specular = vec3(0.5f, 0.5f, 0.5f);
    material->emission = vec3(0.0f, 0.0f, 0.0f);
    material->metallic = 0.0f;
    material->roughness = Cubewright::Material::RoughnessFromShininess(32.0f);
    material->opacity = 1.0f;

    aiColor3D color(0.f, 0.f, 0.f);
    // 基础色（MTL Kd / glTF baseColorFactor）
    if (aiMat->Get(AI_MATKEY_COLOR_DIFFUSE, color) == AI_SUCCESS) {
        material->baseColor = vec3(color.r, color.g, color.b);
    } else if (aiMat->Get(AI_MATKEY_BASE_COLOR, color) == AI_SUCCESS) {
        material->baseColor = vec3(color.r, color.g, color.b);
    }
    // 镜面颜色（Ks）
    if (aiMat->Get(AI_MATKEY_COLOR_SPECULAR, color) == AI_SUCCESS) {
        material->specular = vec3(color.r, color.g, color.b);
    }
    // 自发光颜色（Ke）
    if (aiMat->Get(AI_MATKEY_COLOR_EMISSIVE, color) == AI_SUCCESS) {
        material->emission = vec3(color.r, color.g, color.b);
    }

    // 光泽度（Ns）→ 粗糙度兜底；若资产显式带glTF粗糙度因子则优先
    float shininess = 32.0f;
    bool hasShininess = false;
    if (aiMat->Get(AI_MATKEY_SHININESS, shininess) == AI_SUCCESS) {
        material->roughness = Cubewright::Material::RoughnessFromShininess(shininess);
        hasShininess = true;
    }
    float roughnessFactor = 0.0f;
    if (aiMat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughnessFactor) == AI_SUCCESS) {
        material->roughness = std::clamp(roughnessFactor, 0.04f, 1.0f);
    } else if (!hasShininess) {
        material->roughness = 0.5f;
    }
    float metallicFactor = 0.0f;
    if (aiMat->Get(AI_MATKEY_METALLIC_FACTOR, metallicFactor) == AI_SUCCESS) {
        material->metallic = std::clamp(metallicFactor, 0.0f, 1.0f);
    }
    float opacity = 1.0f;
    if (aiMat->Get(AI_MATKEY_OPACITY, opacity) == AI_SUCCESS) {
        material->opacity = std::clamp(opacity, 0.0f, 1.0f);
    }
    // 注意：Assimp的MTL加载器会把缺省的AI_MATKEY_REFRACTI返回1.0、透射相关键返回1.0，
    // 直接读取会让所有不透明材质误判成玻璃；因此透射率与折射率统一从MTL显式扩展键读取。
    // MTL注释中的扩展键（Assimp不解析的绒面/清漆/各向异性/毛绒与显式Tf/Ni）
    aiString matName;
    if (aiMat->Get(AI_MATKEY_NAME, matName) == AI_SUCCESS) {
        auto it = t_MtlExt.find(matName.C_Str());
        if (it != t_MtlExt.end()) {
            const auto& ext = it->second;
            auto get1 = [&](const char* k, float& out, float lo, float hi) {
                auto f = ext.find(k);
                if (f != ext.end() && !f->second.empty()) out = std::clamp(f->second[0], lo, hi);
            };
            auto itTf = ext.find("Tf");
            if (itTf != ext.end() && itTf->second.size() >= 3) {
                material->transmission = glm::clamp(vec3(itTf->second[0], itTf->second[1], itTf->second[2]), vec3(0.0f), vec3(1.0f));
            }
            get1("Ni", material->ior, 1.0f, 2.5f);
            get1("Xc", material->sheen, 0.0f, 1.0f);
            get1("Xcr", material->sheenRoughness, 0.05f, 1.0f);
            get1("Xcc", material->clearcoat, 0.0f, 1.0f);
            get1("Xccr", material->clearcoatRoughness, 0.01f, 1.0f);
            get1("Xan", material->anisotropy, 0.0f, 1.0f);
            get1("Xanr", material->anisotropyRotation, -6.2832f, 6.2832f);
            get1("Xfur", material->fur, 0.0f, 1.0f);
            // 各向异性角度以度存储，这里转弧度
            material->anisotropyRotation = glm::radians(material->anisotropyRotation);
        }
    }
    // 将ProcMaterial按类型加载的贴图挂到统一材质上（多贴图映射）
    if (textures) {
        for (const TexturePtr& tex : *textures) {
            if (!tex) continue;
            const string& t = tex->Type;
            if (t.rfind("texture_diffuse", 0) == 0) { if (!material->baseColorMap) material->baseColorMap = tex; }
            else if (t == "texture_specular") { if (!material->specularMap) material->specularMap = tex; }
            else if (t == "texture_normal") { if (!material->normalMap) material->normalMap = tex; }
            else if (t == "texture_opacity") { if (!material->opacityMap) material->opacityMap = tex; }
            else if (t == "texture_roughness") { if (!material->roughnessMap) material->roughnessMap = tex; }
            else if (t == "texture_ambient") { if (!material->ambientMap) material->ambientMap = tex; }
            else if (t == "texture_reflection") { if (!material->reflectionMap) material->reflectionMap = tex; }
            else if (t == "texture_emissive") { if (!material->emissiveMap) material->emissiveMap = tex; }
        }
    }
    // 判断map_Bump贴图语义：文件名含NRM/Normal/Nor即切线空间法线图，否则按灰度高程/凹凸图处理
    if (material->normalMap) {
        material->normalMapIsHeight = false;
        aiString matNameBump;
        if (aiMat->Get(AI_MATKEY_NAME, matNameBump) == AI_SUCCESS) {
            auto itm = t_MtlMapCmds.find(matNameBump.C_Str());
            if (itm != t_MtlMapCmds.end()) {
                for (const auto& kv : itm->second) {
                    string cmd = kv.first;
                    std::transform(cmd.begin(), cmd.end(), cmd.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (cmd == "bump" || cmd == "map_bump") {
                        string f = kv.second;
                        std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        const bool looksNormal = f.find("nrm") != string::npos || f.find("normal") != string::npos ||
                                                 f.find("_nor") != string::npos || f.find("nor.") != string::npos;
                        material->normalMapIsHeight = !looksNormal;
                        break;
                    }
                }
            }
        }
    }
    return material;
}
}