// src/prefabs/preset_registry.cpp
// 预设库与放置实例管理：扫描预设元数据、创建/编辑/删除场景中的预制体实例，以及场景状态（预设与相机）的JSON存取。
#include "pch.h"
#include "prefabs/preset_registry.h"
#include "prefabs/prefab_factory.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "resources/material.h"
#include "loaders/model_initer.h"

namespace Cubewright {
    extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::Prefabs {

namespace fs = std::filesystem;

string PresetName(const PresetEntry& entry) {
    // 内置项用语言键（以"preset."开头），自定义模型直接用json的name
    if (entry.nameKey.rfind("preset.", 0) == 0) return L(entry.nameKey.c_str());
    return entry.nameKey;
}

// 读取config.json中的向量/标量参数（支持单个数字或 [x,y,z] 数组）
static vec3 ReadConfigVec3(const json& j, const char* key, const vec3& def) {
    if (!j.contains(key)) return def;
    const json& v = j[key];
    if (v.is_number()) {
        const float s = v.get<float>();
        return vec3(s);
    }
    if (v.is_array() && v.size() >= 3 && v[0].is_number() && v[1].is_number() && v[2].is_number()) {
        return vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
    }
    return def;
}

// 扫描resources/prefabs下的自定义模型预制体（只读json元数据，不加载模型资源）
static void ScanCustomPresets(std::vector<PresetEntry>& presets) {
    const fs::path root(PREFAB_PATH);
    std::error_code ec;
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) return;

    for (const auto& dir : fs::directory_iterator(root, ec)) {
        if (ec) break;
        if (!dir.is_directory(ec)) continue;

        const fs::path dirPath = dir.path();
        const string dirName = dirPath.filename().string();

        // 找配置文件：优先<目录名>.json，否则取目录内第一个json
        fs::path configPath;
        const fs::path preferred = dirPath / (dirName + ".json");
        if (fs::exists(preferred, ec)) configPath = preferred;
        else {
            for (const auto& f : fs::directory_iterator(dirPath, ec)) {
                if (f.is_regular_file(ec) && f.path().extension() == ".json") {
                    configPath = f.path();
                    break;
                }
            }
        }
        if (configPath.empty()) continue;

        // 解析json
        std::ifstream ifs(configPath);
        if (!ifs.is_open()) continue;
        nlohmann::json j;
        try { ifs >> j; } catch (...) { continue; }

        const string id = j.value("id", dirName);
        const string type = j.value("type", string("prefab.model.") + dirName);
        const string name = j.value("name", id);
        const string relPath = j.value("path", id + ".obj");
        const string iconRel = j.value("icon_path", string("preview.png"));
        const string desc = j.value("description", "");

        // 必须有模型文件才作为有效预制体
        if (!fs::exists(dirPath / relPath, ec)) continue;

        // 模型基础调整：scale为缩放倍率（数字或 [x,y,z]，与放置参数相乘），
        // rotation为旋转偏移（角度 [x,y,z] 或标量，与放置参数相加）
        const vec3 adjustScale = ReadConfigVec3(j, "scale", vec3(1.0f));
        const vec3 adjustRotation = ReadConfigVec3(j, "rotation", vec3(0.0f));

        PresetEntry e;
        e.id = id;
        e.nameKey = name;
        e.category = 3; // 自定义模型
        e.type = PresetType::CustomModel;
        e.modelPath = (dirPath / relPath).generic_string();
        e.iconPath = fs::exists(dirPath / iconRel, ec) ? (dirPath / iconRel).generic_string() : string();
        e.description = desc;
        e.adjustScale = adjustScale;
        e.adjustRotation = adjustRotation;
        presets.push_back(std::move(e));
    }
}

const std::vector<PresetEntry>& AllPresets() {
    static const std::vector<PresetEntry> presets = []{
        std::vector<PresetEntry> v = {
            {"cube",        "preset.preset_0", 1, PresetType::Primitive, PrimitiveKind::Cube},
            {"sphere",      "preset.preset_1", 1, PresetType::Primitive, PrimitiveKind::Sphere},
            {"tetrahedron", "preset.preset_2", 1, PresetType::Primitive, PrimitiveKind::Tetrahedron},
            {"dir_light",   "preset.preset_3", 2, PresetType::DirLight,   PrimitiveKind::Cube},
            {"spot_light",  "preset.preset_4", 2, PresetType::SpotLight,  PrimitiveKind::Cube},
            {"point_light", "preset.preset_5", 2, PresetType::PointLight, PrimitiveKind::Cube},
            {"area_light",  "preset.preset_6", 2, PresetType::AreaLight,  PrimitiveKind::Cube},
        };
        ScanCustomPresets(v); // 追加prefabs目录里的自定义模型（仅元数据，懒加载）
        return v;
    }();
    return presets;
}

// 场景是否有未保存的改动
static bool s_Dirty = false;
bool IsProjectDirty() { return s_Dirty; }
void MarkProjectDirty(bool dirty) { s_Dirty = dirty; }

// 最近放置的对象（供“应用设置”修改）
static PlacedHandle s_LastPlaced;
// 所有已放置的实例（供编辑面板预制体列表）
static std::vector<PlacedInstance> s_Instances;

PlacedHandle LastPlaced() { return s_LastPlaced; }
std::vector<PlacedInstance>& GetInstances() { return s_Instances; }
void ClearInstances() { s_Instances.clear(); s_LastPlaced = PlacedHandle{}; }

bool UpdateInstance(size_t index, const PresetParams& params) {
    if (index >= s_Instances.size()) return false;
    // 先拷贝传入参数：调用方可能直接传入inst.params的引用（自身别名），
    // 否则与旧值比较时永远相等，外观变更（基础颜色/自发光/强度等）会被漏掉。
    const PresetParams next = params;
    auto& inst = s_Instances[index];
    // 外观字段（颜色/自发光/强度/尺寸）变化时才重传纹理与VBO。
    // 仅transform/位置变化时走轻量路径，让三维控件拖动每帧实时更新不卡顿。
    const PresetParams& old = inst.params;
    const bool visualChanged =
        old.baseColor != next.baseColor ||
        old.emission != next.emission ||
        old.emissionStrength != next.emissionStrength ||
        old.intensity != next.intensity ||
        old.lightSize != next.lightSize ||
        old.metallic != next.metallic ||
        old.roughness != next.roughness ||
        old.specular != next.specular ||
        old.transmission != next.transmission ||
        old.ior != next.ior ||
        old.clearcoat != next.clearcoat ||
        old.sheen != next.sheen ||
        old.fur != next.fur;
    if (!ApplyParams(inst.handle, next, visualChanged)) return false;
    inst.params = next;
    s_Dirty = true;
    return true;
}

// 相机前方固定距离取放置点
static vec3 PlacePoint(Camera* camera, const vec3& paramPos) {
    if (!camera) return paramPos;
    return camera->Position + camera->direction.front * 4.0f + paramPos;
}

// 由欧拉角(度)计算朝向：默认朝-Z，旋转Y(水平)与X(俯仰)
static vec3 RotationToDirection(const vec3& rotationDeg) {
    vec3 r = glm::radians(rotationDeg);
    vec3 dir = vec3(0.0f, 0.0f, -1.0f);
    dir = glm::rotateX(dir, r.x);
    dir = glm::rotateY(dir, r.y);
    dir = glm::rotateZ(dir, r.z);
    return glm::normalize(dir);
}

// 光源朝向：旋转角为0时用相机前方，否则用旋转角计算
static vec3 LightDirection(const vec3& rotationDeg, Camera* camera) {
    if (rotationDeg.x == 0.0f && rotationDeg.y == 0.0f && rotationDeg.z == 0.0f)
        return camera ? camera->direction.front : vec3(0.0f, -1.0f, 0.0f);
    return RotationToDirection(rotationDeg);
}

// 预制体实例id必须符合场景文件标识规范：小写字母开头，仅含小写字母/数字/下划线/点
static string MakePrefabInstanceId(const string& base) {
    string out;
    out.reserve(base.size() + 2);
    for (char ch : base) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalnum(uc)) out.push_back(static_cast<char>(std::tolower(uc)));
        else out.push_back('_');
    }
    if (out.empty()) out = "prefab";
    if (!(out[0] >= 'a' && out[0] <= 'z')) out.insert(out.begin(), 'p');
    return out;
}

// 把已创建好的对象登记为“已放置实例”（供同步放置与异步放置完成回调共用）
static bool RegisterPlacedInstance(const PresetEntry& entry, const PresetParams& p,
                                   const vec3& pos, const vec3& finalDir,
                                   int presetIndex, const PlacedHandle& handle) {
    if (!handle) return false;
    // 追加实例记录（按类型自动编号）
    static int s_InstanceCounter = 0;
    // 类型名用引擎风格标识（与模型的model.character一致），显示名另存中文
    string typeId;
    if (entry.type == PresetType::Primitive) {
        typeId = "prefab.geometry." + entry.id;
    } else if (entry.type == PresetType::CustomModel) {
        typeId = "prefab.model." + entry.id;
    } else {
        const char* sub = entry.type == PresetType::DirLight ? "dir" :
                          entry.type == PresetType::SpotLight ? "spot" :
                          entry.type == PresetType::PointLight ? "point" : "area";
        typeId = string("prefab.light.") + sub;
    }
    const string typeName = typeId;
    // 统计同类型已有数量以生成"点光"、"点光2"...（显示名用中文）
    int sameTypeCount = 0;
    for (const auto& inst : s_Instances) if (inst.type == entry.type) ++sameTypeCount;
    const string displayName = PresetName(entry);
    string name = displayName + (sameTypeCount == 0 ? "" : std::to_string(sameTypeCount + 1));
    PlacedInstance inst;
    inst.id = MakePrefabInstanceId(entry.id) + "_" + std::to_string(++s_InstanceCounter);
    inst.name = name;
    inst.typeName = typeName;
    inst.type = entry.type;
    inst.presetIndex = presetIndex;
    inst.handle = handle;
    // 编辑面板显示/编辑的是真实世界坐标，不能用相对相机的偏移量
    PresetParams stored = p;
    stored.position = pos;
    stored.absolutePos = true;
    if (entry.type != PresetType::Primitive && entry.type != PresetType::CustomModel) stored.lightDirection = finalDir;
    inst.params = stored;
    inst.initialParams = stored;
    s_Instances.push_back(std::move(inst));
    s_LastPlaced = handle;
    s_Dirty = true;
    return true;
}

static PrimitiveMaterialParams MakePrimitiveMaterial(const PresetParams& p) {
    PrimitiveMaterialParams mp;
    mp.baseColor = vec3(p.baseColor);
    mp.opacity = p.baseColor.a;
    mp.metallic = p.metallic;
    mp.roughness = p.roughness;
    mp.specular = vec3(p.specular);
    mp.transmission = vec3(p.transmission);
    mp.ior = p.ior;
    mp.clearcoat = p.clearcoat;
    mp.sheen = p.sheen;
    mp.fur = p.fur;
    return mp;
}

bool PlacePreset(const PresetEntry& entry, const PresetParams& p, Camera* camera,
                 ::Cubewright::Model* preloadedModel, bool asyncCustomModel) {
    auto* project = Projects::Library().Current();
    if (!project) {
        std::cerr << "[Preset] 当前没有可编辑的项目" << std::endl;
        return false;
    }
    const vec3 basePos = camera ? (camera->Position + camera->direction.front * 4.0f) : vec3(0.0f);
    // 绝对坐标模式直接用position，否则按相机前方偏移
    const vec3 pos = p.absolutePos ? p.position : (basePos + p.position);
    const float intenScale = p.intensity / 10.0f; // UI 10~100-> 1.0~10.0
    // 光源朝向：优先用保存的实际方向；未设置时才按旋转/相机计算
    const vec3 finalDir = (p.lightDirection.x == 0.0f && p.lightDirection.y == 0.0f && p.lightDirection.z == 0.0f)
                        ? LightDirection(p.rotation, camera) : glm::normalize(p.lightDirection);

    switch (entry.type) {
        case PresetType::Primitive: {
            const vec3 emission = vec3(p.emission) * p.emissionStrength;
            TexturePtr tex = nullptr;
            // 继承场景中第一个模型的着色器，使预制体光照与场景一致
            ::Cubewright::Model* shaderSource = ModelRegistry::All().empty() ? nullptr : ModelRegistry::All()[0];
            const PrimitiveMaterialParams mp = MakePrimitiveMaterial(p);
            auto* model = SpawnPrimitive(entry.primitive, pos, p.rotation, p.scale,
                                         mp, emission, &tex, shaderSource);
            if (!model) return false;
            std::cout << "[Preset] 放置 " << entry.id
                      << " 颜色(" << p.baseColor.r << "," << p.baseColor.g << "," << p.baseColor.b
                      << "," << p.baseColor.a << ")"
                      << " 自发光(" << emission.r << "," << emission.g << "," << emission.b << ")"
                      << " 位置(" << pos.x << "," << pos.y << "," << pos.z << ")" << std::endl;
            s_LastPlaced = PlacedHandle{entry.type, model, tex, basePos};
            break;
        }
        case PresetType::DirLight: {
            auto* light = new DL();
            light->name = "方向光";
            light->position = pos;
            light->direction = finalDir;
            light->color = vec3(p.baseColor);
            // 环境项：可用lightAmbient系数覆盖默认比例（新场景默认太阳光需要更亮的天空补光）
            const bool customAmbient = (p.lightAmbient.x != 0.0f || p.lightAmbient.y != 0.0f || p.lightAmbient.z != 0.0f);
            light->ambient = (customAmbient ? p.lightAmbient : vec3(0.1f)) * intenScale;
            light->diffuse = vec3(p.baseColor) * intenScale;
            light->specular = vec3(0.3f);
            light->intensity = intenScale;
            light->sourceRadius = 0.5f;
            light->sourceSoftness = 0.2f;
            light->atmosphereThickness = 0.5f;
            light->skyColor = vec3(0.4f, 0.6f, 0.8f);
            light->Init();
            project->AddDirLight(light);
            s_LastPlaced = PlacedHandle{entry.type, light, nullptr, basePos};
            break;
        }
        case PresetType::SpotLight: {
            auto* light = new SL();
            light->name = "聚光";
            light->position = pos;
            light->direction = finalDir;
            light->color = vec3(p.baseColor);
            light->ambient = vec3(0.05f) * intenScale;
            light->diffuse = vec3(p.baseColor) * intenScale;
            light->specular = vec3(0.3f);
            light->intensity = intenScale;
            light->constant = p.lightConstant;
            light->linear = p.lightLinear;
            light->quadratic = p.lightQuadratic;
            light->cutOff = p.spotCutOff;
            light->outerCutOff = p.spotOuterCutOff;
            light->Init();
            project->AddSpotLight(light);
            s_LastPlaced = PlacedHandle{entry.type, light, nullptr, basePos};
            break;
        }
        case PresetType::PointLight: {
            auto* light = new PL();
            light->name = "点光";
            light->position = pos;
            light->direction = finalDir;
            light->color = vec3(p.baseColor);
            light->ambient = vec3(0.05f) * intenScale;
            light->diffuse = vec3(p.baseColor) * intenScale;
            light->specular = vec3(0.3f);
            light->intensity = intenScale;
            light->constant = p.lightConstant;
            light->linear = p.lightLinear;
            light->quadratic = p.lightQuadratic;
            light->Init();
            project->AddPointLight(light);
            s_LastPlaced = PlacedHandle{entry.type, light, nullptr, basePos};
            break;
        }
        case PresetType::AreaLight: {
            auto* light = new AL();
            light->name = "面光";
            light->position = pos;
            light->direction = finalDir;
            light->right = camera ? camera->direction.right : vec3(1.0f, 0.0f, 0.0f);
            light->up = camera ? camera->direction.up : vec3(0.0f, 1.0f, 0.0f);
            light->halfSize = p.lightSize;
            light->color = vec3(p.baseColor);
            light->intensity = intenScale;
            light->Init();
            project->AddAreaLight(light);
            s_LastPlaced = PlacedHandle{entry.type, light, nullptr, basePos};
            break;
        }
        case PresetType::CustomModel: {
            if (preloadedModel) {
                // 场景加载阶段已并行预加载完成，直接使用，避免收尾同步读盘/解码
                s_LastPlaced = PlacedHandle{entry.type, preloadedModel, nullptr, basePos};
                break;
            }
            // 按需加载自定义模型预制体（元数据已在启动时扫描，资源此时才加载）
            Utils::ModelConfig cfg;
            cfg.id = entry.id + "_" + std::to_string(reinterpret_cast<uintptr_t>(&entry));
            cfg.name = PresetName(entry);
            cfg.type = entry.id; // 用于实例类型标识
            cfg.path = entry.modelPath;
            cfg.icon_path = entry.iconPath;
            cfg.description = entry.description;
            cfg.position = pos;
            cfg.rotation = glm::radians(p.rotation + entry.adjustRotation);
            cfg.scale = p.scale * entry.adjustScale;
            // 继承场景着色器
            if (!ModelRegistry::All().empty() && ModelRegistry::All()[0]) {
                cfg.vsh_path = ModelRegistry::All()[0]->GetVshPath();
                cfg.fsh_path = ModelRegistry::All()[0]->GetFshPath();
            }
            if (asyncCustomModel) {
                // 运行期点击放置：投递异步加载任务立即返回，加载完成后在主线程回调里登记实例，
                // 避免在UI帧中同步等待Assimp解析/大贴图解码造成明显卡顿。
                const PresetEntry entryCopy = entry;
                const PresetParams paramsCopy = p;
                const vec3 baseCopy = basePos;
                const vec3 posCopy = pos;
                const vec3 dirCopy = finalDir;
                const int presetIdx = static_cast<int>(&entry - AllPresets().data());
                Loaders::ModelIniter::LoadPrefabModelAsync(entry.modelPath, cfg,
                    [entryCopy, paramsCopy, baseCopy, posCopy, dirCopy, presetIdx](::Cubewright::Model* model) {
                        if (!model) {
                            std::cerr << "[Preset] 自定义预制体模型加载失败: " << entryCopy.modelPath << std::endl;
                            return;
                        }
                        PlacedHandle handle{entryCopy.type, model, nullptr, baseCopy};
                        handle.adjustScale = entryCopy.adjustScale;
                        handle.adjustRotation = entryCopy.adjustRotation;
                        RegisterPlacedInstance(entryCopy, paramsCopy, posCopy, dirCopy, presetIdx, handle);
                        if (DEBUG_INFO_LV > 0) {
                            std::cout << "[Preset] 放置 " << entryCopy.id << " (异步加载完成) 位置("
                                      << posCopy.x << "," << posCopy.y << "," << posCopy.z << ")" << std::endl;
                        }
                    });
                return true;
            }
            const size_t before = ModelRegistry::All().size();
            Loaders::ModelIniter::LoadPrefabModel(entry.modelPath, cfg);
            if (ModelRegistry::All().size() <= before) return false;
            auto* model = ModelRegistry::All().back();
            model->SetPrefabInstance(true); // 归预制体列表管理，不进入模型列表/存档models段
            s_LastPlaced = PlacedHandle{entry.type, model, nullptr, basePos};
            break;
        }
    }
    if (!s_LastPlaced) return false;
    if (entry.type == PresetType::CustomModel) {
        s_LastPlaced.adjustScale = entry.adjustScale;
        s_LastPlaced.adjustRotation = entry.adjustRotation;
    }
    const int presetIdx = static_cast<int>(&entry - AllPresets().data());
    return RegisterPlacedInstance(entry, p, pos, finalDir, presetIdx, s_LastPlaced);
}

bool ApplyParams(const PlacedHandle& handle, const PresetParams& p, bool updateVisual) {
    if (!handle) return false;
    const vec3 emission = vec3(p.emission) * p.emissionStrength;
    const float intenScale = p.intensity / 10.0f;
    const vec3 newPos = p.absolutePos ? p.position : (handle.basePos + p.position);
    const bool hasDir = !(p.lightDirection.x == 0.0f && p.lightDirection.y == 0.0f && p.lightDirection.z == 0.0f);
    const vec3 applyDir = hasDir ? glm::normalize(p.lightDirection) : LightDirection(p.rotation, nullptr);

    switch (handle.type) {
        case PresetType::Primitive:
        case PresetType::CustomModel: {
            auto* model = static_cast<::Cubewright::Model*>(handle.object);
            // 位置=放置基准点+当前参数偏移（不随相机移动而跳变）
            // 自定义模型需叠加config.json的基础旋转/缩放调整
            model->SetTransform(newPos, glm::radians(p.rotation + handle.adjustRotation),
                                p.scale * handle.adjustScale);
            // 外观（颜色纹理/自发光VBO）较重，仅在外观参数变化时重传。
            // 拖拽位置/旋转/缩放时走updateVisual=false，保持每帧轻量实时更新。
            if (updateVisual) {
                if (handle.solidTexture) {
                    UpdateSolidTexture(handle.solidTexture, vec3(p.baseColor), 1.0f);
                }
                for (auto& mesh : model->GetMeshes()) {
                    mesh.UpdateEmitColor(emission);
                    // 同步材质参数：光栅化读取顶点自发光/纯色贴图；路径追踪快照读取材质副本
                    if (auto mat = mesh.GetMaterial()) {
                        const PrimitiveMaterialParams mp = MakePrimitiveMaterial(p);
                        mat->emission = emission;
                        mat->baseColor = mp.baseColor;
                        mat->opacity = mp.opacity;
                        mat->metallic = glm::clamp(mp.metallic, 0.0f, 1.0f);
                        mat->roughness = glm::clamp(mp.roughness, 0.04f, 1.0f);
                        mat->specular = glm::clamp(mp.specular, vec3(0.0f), vec3(1.0f));
                        mat->transmission = glm::clamp(mp.transmission, vec3(0.0f), vec3(1.0f));
                        mat->ior = glm::clamp(mp.ior, 1.0f, 2.5f);
                        mat->clearcoat = glm::clamp(mp.clearcoat, 0.0f, 1.0f);
                        mat->clearcoatRoughness = glm::clamp(mp.clearcoatRoughness, 0.01f, 1.0f);
                        mat->sheen = glm::clamp(mp.sheen, 0.0f, 1.0f);
                        mat->sheenRoughness = glm::clamp(mp.sheenRoughness, 0.05f, 1.0f);
                        mat->fur = glm::clamp(mp.fur, 0.0f, 1.0f);
                    }
                }
            }
            return true;
        }
        case PresetType::DirLight: {
            auto* light = static_cast<DL*>(handle.object);
            light->position = newPos;
            light->direction = applyDir;
            light->color = vec3(p.baseColor);
            const bool customAmbient = (p.lightAmbient.x != 0.0f || p.lightAmbient.y != 0.0f || p.lightAmbient.z != 0.0f);
            light->ambient = (customAmbient ? p.lightAmbient : vec3(0.1f)) * intenScale;
            light->diffuse = vec3(p.baseColor) * intenScale;
            light->intensity = intenScale;
            return true;
        }
        case PresetType::SpotLight: {
            auto* light = static_cast<SL*>(handle.object);
            light->position = newPos;
            light->direction = applyDir;
            light->color = vec3(p.baseColor);
            light->ambient = vec3(0.05f) * intenScale;
            light->diffuse = vec3(p.baseColor) * intenScale;
            light->intensity = intenScale;
            light->constant = p.lightConstant;
            light->linear = p.lightLinear;
            light->quadratic = p.lightQuadratic;
            light->cutOff = p.spotCutOff;
            light->outerCutOff = p.spotOuterCutOff;
            return true;
        }
        case PresetType::PointLight: {
            auto* light = static_cast<PL*>(handle.object);
            light->position = newPos;
            light->direction = applyDir;
            light->color = vec3(p.baseColor);
            light->ambient = vec3(0.05f) * intenScale;
            light->diffuse = vec3(p.baseColor) * intenScale;
            light->intensity = intenScale;
            light->constant = p.lightConstant;
            light->linear = p.lightLinear;
            light->quadratic = p.lightQuadratic;
            return true;
        }
        case PresetType::AreaLight: {
            auto* light = static_cast<AL*>(handle.object);
            light->position = newPos;
            light->direction = applyDir;
            light->color = vec3(p.baseColor);
            light->intensity = intenScale;
            light->halfSize = p.lightSize;
            return true;
        }
    }
    return false;
}

bool DeleteInstance(size_t index) {
    if (index >= s_Instances.size()) return false;
    auto& inst = s_Instances[index];
    if (inst.handle.type == PresetType::Primitive || inst.handle.type == PresetType::CustomModel) {
        if (inst.handle.object) static_cast<::Cubewright::Model*>(inst.handle.object)->Unload();
    } else {
        auto* project = Projects::Library().Current();
        if (project && inst.handle.object) project->RemoveLight(inst.handle.object);
    }
    if (index == 0 || s_LastPlaced.object == inst.handle.object) s_LastPlaced = PlacedHandle{};
    s_Instances.erase(s_Instances.begin() + index);
    s_Dirty = true;
    return true;
}

bool ForgetModelInstance(::Cubewright::Model* model) {
    if (!model) return false;
    bool removed = false;
    for (auto it = s_Instances.begin(); it != s_Instances.end();) {
        const bool modelInstance = it->handle.type == PresetType::Primitive ||
                                   it->handle.type == PresetType::CustomModel;
        if (modelInstance && it->handle.object == model) {
            if (s_LastPlaced.object == model) s_LastPlaced = PlacedHandle{};
            it = s_Instances.erase(it);
            removed = true;
            s_Dirty = true;
        } else {
            ++it;
        }
    }
    return removed;
}

bool CloneInstance(size_t index) {
    if (index >= s_Instances.size()) return false;
    const auto& inst = s_Instances[index];
    if (inst.presetIndex < 0 || inst.presetIndex >= (int)AllPresets().size()) return false;
    // 复制参数新建（PlacePreset会自动编号、继承场景着色器）
    PresetParams p = inst.params;
    p.absolutePos = true; // 克隆保持原坐标
    return PlacePreset(AllPresets()[inst.presetIndex], p, Camera::GetCamera());
}

bool TeleportInstanceToCamera(size_t index, Camera* camera) {
    if (index >= s_Instances.size() || !camera) return false;
    auto& inst = s_Instances[index];
    PresetParams p = inst.params;
    p.absolutePos = true;
    p.position = camera->Position + camera->direction.front * 4.0f;
    return UpdateInstance(index, p);
}

bool TeleportCameraToInstance(size_t index, Camera* camera) {
    if (index >= s_Instances.size() || !camera) return false;
    auto& inst = s_Instances[index];
    if (!inst.handle.object) return false;
    vec3 pos;
    if (inst.handle.type == PresetType::Primitive || inst.handle.type == PresetType::CustomModel) {
        pos = static_cast<::Cubewright::Model*>(inst.handle.object)->GetPosition();
    } else {
        // 光源按类型取位置
        switch (inst.handle.type) {
            case PresetType::DirLight:   pos = static_cast<DL*>(inst.handle.object)->position; break;
            case PresetType::SpotLight:  pos = static_cast<SL*>(inst.handle.object)->position; break;
            case PresetType::PointLight: pos = static_cast<PL*>(inst.handle.object)->position; break;
            case PresetType::AreaLight:  pos = static_cast<AL*>(inst.handle.object)->position; break;
            default: return false;
        }
    }
    camera->TeleportTo(pos, 4.5f);
    return true;
}

// 序列化PresetParams
static json ParamsToJson(const PresetParams& p) {
    return json{
        {"position", {p.position.x, p.position.y, p.position.z}},
        {"absolutePos", p.absolutePos},
        {"rotation", {p.rotation.x, p.rotation.y, p.rotation.z}},
        {"lightDirection", {p.lightDirection.x, p.lightDirection.y, p.lightDirection.z}},
        {"scale", {p.scale.x, p.scale.y, p.scale.z}},
        {"baseColor", {p.baseColor.x, p.baseColor.y, p.baseColor.z, p.baseColor.w}},
        {"emission", {p.emission.x, p.emission.y, p.emission.z}},
        {"emissionStrength", p.emissionStrength},
        {"intensity", p.intensity},
        {"lightSize", {p.lightSize.x, p.lightSize.y}},
        {"lightConstant", p.lightConstant},
        {"lightLinear", p.lightLinear},
        {"lightQuadratic", p.lightQuadratic},
        {"spotCutOff", p.spotCutOff},
        {"spotOuterCutOff", p.spotOuterCutOff},
        {"lightAmbient", {p.lightAmbient.x, p.lightAmbient.y, p.lightAmbient.z}},
        {"metallic", p.metallic},
        {"roughness", p.roughness},
        {"specular", p.specular},
        {"transmission", p.transmission},
        {"ior", p.ior},
        {"clearcoat", p.clearcoat},
        {"sheen", p.sheen},
        {"fur", p.fur},
    };
}
static PresetParams ParamsFromJson(const json& j) {
    PresetParams p;
    auto getV3 = [&j](const char* key, vec3 def) -> vec3 {
        if (!j.contains(key) || !j[key].is_array() || j[key].size() < 3) return def;
        return vec3(j[key][0].get<float>(), j[key][1].get<float>(), j[key][2].get<float>());
    };
    p.position = getV3("position", p.position);
    p.rotation = getV3("rotation", p.rotation);
    p.lightDirection = getV3("lightDirection", p.lightDirection);
    p.scale = getV3("scale", p.scale);
    p.emission = getV3("emission", p.emission);
    if (j.contains("absolutePos")) p.absolutePos = j["absolutePos"].get<bool>();
    if (j.contains("baseColor") && j["baseColor"].is_array() && j["baseColor"].size() >= 4) {
        p.baseColor = vec4(j["baseColor"][0].get<float>(), j["baseColor"][1].get<float>(),
                           j["baseColor"][2].get<float>(), j["baseColor"][3].get<float>());
    }
    if (j.contains("emissionStrength")) p.emissionStrength = j["emissionStrength"].get<float>();
    if (j.contains("intensity")) p.intensity = j["intensity"].get<float>();
    if (j.contains("lightSize") && j["lightSize"].is_array() && j["lightSize"].size() >= 2) {
        p.lightSize = vec2(j["lightSize"][0].get<float>(), j["lightSize"][1].get<float>());
    }
    auto getF = [&j](const char* key, float def) -> float {
        return (j.contains(key) && j[key].is_number()) ? j[key].get<float>() : def;
    };
    p.lightConstant = getF("lightConstant", p.lightConstant);
    p.lightLinear = getF("lightLinear", p.lightLinear);
    p.lightQuadratic = getF("lightQuadratic", p.lightQuadratic);
    p.spotCutOff = getF("spotCutOff", p.spotCutOff);
    p.spotOuterCutOff = getF("spotOuterCutOff", p.spotOuterCutOff);
    p.lightAmbient = getV3("lightAmbient", p.lightAmbient);
    p.metallic = getF("metallic", p.metallic);
    p.roughness = getF("roughness", p.roughness);
    p.specular = getF("specular", p.specular);
    p.transmission = getF("transmission", p.transmission);
    p.ior = getF("ior", p.ior);
    p.clearcoat = getF("clearcoat", p.clearcoat);
    p.sheen = getF("sheen", p.sheen);
    p.fur = getF("fur", p.fur);
    return p;
}

// 读/写场景存档文件（保存编辑器状态用）
static bool ReadArchiveJsonFile(const fs::path& path, json& out) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;
    try { ifs >> out; return true; } catch (...) { return false; }
}
static bool WriteArchiveJsonFile(const fs::path& path, const json& j) {
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    std::ofstream ofs(path);
    if (!ofs.is_open()) return false;
    ofs << j.dump(2) << "\n";
    return ofs.good();
}

// 项目编辑状态持久化：保存当前所有模型变换+预制体实例到项目文件（<projectDir>/<目录名>.cwproj）
//   - models[]中对应实例的transform写回（段落可为$ref拆分文件，此时写回被引用文件）
//   - prefabs[]写为当前放置的预制体实例列表
//   - 同步更新内存中的ProjectArchive，便于“重置场景”从已保存状态重新加载
bool SaveProjectState(const string& projectDir) {
    if (projectDir.empty()) return false;
    Projects::ProjectArchive* archive = Projects::Library().ArchiveByDirMutable(projectDir);
    if (!archive || !archive->raw.is_object()) {
        std::cerr << "[Preset] 保存失败: 未找到项目存档 (" << projectDir << ")" << std::endl;
        return false;
    }
    auto fail = [](const string& msg) {
        std::cerr << "[Preset] 保存失败: " << msg << std::endl;
        return false;
    };

    // 收集运行时状态
    json runtimeTransforms = json::object(); // id -> {position, rotation, scale}
    std::unordered_set<string> loadedIds;    // 当前运行时存在的模型（未卸载）：写入models[].loaded
    for (auto* m : ModelRegistry::All()) {
        if (!m || m->IsPrefabInstance()) continue;
        loadedIds.insert(m->GetID());
        const vec3 pos = m->GetPosition(), rot = m->GetRotation(), scl = m->GetScale();
        runtimeTransforms[m->GetID()] = json{
            {"position", {pos.x, pos.y, pos.z}},
            {"rotation", {rot.x, rot.y, rot.z}},
            {"scale", {scl.x, scl.y, scl.z}},
        };
    }
    json prefabs = json::array();
    for (const auto& inst : s_Instances) {
        prefabs.push_back(json{
            {"id", inst.id}, {"name", inst.name}, {"type", inst.typeName},
            {"presetIndex", inst.presetIndex},
            {"params", ParamsToJson(inst.params)},
        });
    }

    // 写回磁盘：先更新副本，成功后再替换内存raw/archive
    json root = archive->raw;
    const fs::path manifestPath(Projects::ProjectFilePath(projectDir));

    // ---- models段落 ----
    if (!root.contains("models")) return fail("项目文件缺少 models 段落");
    auto applyModels = [&](json& arr) -> bool {
        if (!arr.is_array()) return false;
        for (auto& mj : arr) {
            if (!mj.is_object()) continue;
            const string id = mj.value("id", "");
            // 卸载状态持久化：loaded=false表示该模型当前处于已卸载状态（下次加载场景时跳过）
            mj["loaded"] = (loadedIds.find(id) != loadedIds.end());
            if (!runtimeTransforms.contains(id)) continue;
            mj["transform"] = runtimeTransforms[id];
        }
        return true;
    };
    if (root["models"].is_array()) {
        if (!applyModels(root["models"])) return fail("models 段落不是数组");
    } else if (root["models"].is_object() && root["models"].contains("$ref") && root["models"]["$ref"].is_string()) {
        const string rel = root["models"]["$ref"].get<string>();
        const fs::path refPath = fs::path(projectDir) / rel;
        json arr;
        if (!ReadArchiveJsonFile(refPath, arr) || !applyModels(arr)) return fail("无法更新 $ref 模型段落: " + rel);
        if (!WriteArchiveJsonFile(refPath, arr)) return fail("无法写入: " + refPath.generic_string());
    } else {
        return fail("models 段落格式无效");
    }

    // ---- prefabs段落（编辑器放置的预制体实例）----
    if (root.contains("prefabs") && root["prefabs"].is_object() && root["prefabs"].contains("$ref") &&
        root["prefabs"]["$ref"].is_string()) {
        const string rel = root["prefabs"]["$ref"].get<string>();
        const fs::path refPath = fs::path(projectDir) / rel;
        if (!WriteArchiveJsonFile(refPath, prefabs)) return fail("无法写入 $prefabs 文件: " + rel);
    } else {
        root["prefabs"] = prefabs;
    }
    {
        string saveErr;
        if (!Projects::SaveProjectFile(projectDir, root, saveErr)) {
            return fail(saveErr.empty() ? "无法写入项目文件" : saveErr);
        }
    }

    // 同步内存存档（含每模型loaded状态，便于“重置场景/重载当前场景”直接使用更新后的存档）
    size_t unloadedCount = 0;
    for (auto& am : archive->models) {
        am.loaded = (loadedIds.find(am.id) != loadedIds.end());
        if (!am.loaded) ++unloadedCount;
        if (!runtimeTransforms.contains(am.id)) continue;
        const auto& t = runtimeTransforms[am.id];
        const auto& p = t["position"]; const auto& r = t["rotation"]; const auto& sc = t["scale"];
        am.position = vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>());
        am.rotation = vec3(r[0].get<float>(), r[1].get<float>(), r[2].get<float>());
        am.scale = vec3(sc[0].get<float>(), sc[1].get<float>(), sc[2].get<float>());
    }
    archive->prefabs = prefabs;
    archive->raw = root;

    s_Dirty = false;
    std::cout << "[Preset] 项目已保存: " << manifestPath.generic_string()
              << " (models " << runtimeTransforms.size() << " 已加载, " << unloadedCount
              << " 已卸载，预制体 " << s_Instances.size() << " 个)" << std::endl;
    return true;
}

// 收集场景存档中“自定义模型预制体”的预加载任务（场景文件prefabs[]）：
// 与场景模型一起在加载阶段异步加载，恢复预制体实例时直接取用预加载结果。
std::vector<CustomPrefabPreload> CollectCustomPrefabLoads(const string& projectDir) {
    std::vector<CustomPrefabPreload> out;
    if (projectDir.empty()) return out;
    const Projects::ProjectArchive* archive = Projects::Library().ArchiveByDir(projectDir);
    if (!archive || !archive->prefabs.is_array()) return out;

    // 继承场景模型着色器（取场景文件models[]首个模型）
    Utils::ModelConfig shaderSrc;
    if (!archive->models.empty()) {
        if (!archive->models[0].vertexShader.empty()) shaderSrc.vsh_path = archive->models[0].vertexShader;
        if (!archive->models[0].fragmentShader.empty()) shaderSrc.fsh_path = archive->models[0].fragmentShader;
    }

    const auto& presets = AllPresets();
    const auto& prefabs = archive->prefabs;
    for (size_t pi = 0; pi < prefabs.size(); ++pi) {
        const auto& pj = prefabs[pi];
        if (!pj.is_object()) continue;
        const int idx = pj.value("presetIndex", -1);
        if (idx < 0 || idx >= static_cast<int>(presets.size())) continue;
        const PresetEntry& entry = presets[idx];
        if (entry.type != PresetType::CustomModel) continue;

        const PresetParams params = ParamsFromJson(pj.value("params", json::object()));
        CustomPrefabPreload spec;
        spec.key = pj.value("id", string()) + "@" + std::to_string(pi);
        spec.modelPath = entry.modelPath;

        Utils::ModelConfig cfg;
        cfg.id = entry.id + "_" + std::to_string(reinterpret_cast<uintptr_t>(&entry));
        cfg.name = PresetName(entry);
        cfg.type = entry.id;
        cfg.path = entry.modelPath;
        cfg.icon_path = entry.iconPath;
        cfg.description = entry.description;
        cfg.position = params.position;
        cfg.rotation = glm::radians(params.rotation + entry.adjustRotation);
        cfg.scale = params.scale * entry.adjustScale;
        cfg.vsh_path = shaderSrc.vsh_path;
        cfg.fsh_path = shaderSrc.fsh_path;
        spec.config = cfg;
        out.push_back(std::move(spec));
    }
    return out;
}

// 载入场景编辑状态：恢复场景文件models[]的变换，并按prefabs[]重建预制体实例
bool LoadProjectState(const string& projectDir) {
    if (projectDir.empty()) return false;
    const Projects::ProjectArchive* archive = Projects::Library().ArchiveByDir(projectDir);
    if (!archive) return false;

    // 恢复模型变换（场景文件models[]即场景的已保存状态）
    for (const auto& am : archive->models) {
        for (auto* m : ModelRegistry::All()) {
            if (!m || m->IsPrefabInstance() || m->GetID() != am.id) continue;
            m->SetTransform(am.position, am.rotation, am.scale);
            break;
        }
    }

    // 重建预制体实例
    if (archive->prefabs.is_array()) {
        const auto& presets = AllPresets();
        const auto& prefabs = archive->prefabs;
        for (size_t pi = 0; pi < prefabs.size(); ++pi) {
            const auto& pj = prefabs[pi];
            const int idx = pj.value("presetIndex", -1);
            if (idx < 0 || idx >= (int)presets.size()) continue;
            PresetParams p = ParamsFromJson(pj.value("params", json::object()));
            ::Cubewright::Model* preloaded = nullptr;
            if (presets[idx].type == PresetType::CustomModel) {
                const string key = pj.value("id", string()) + "@" + std::to_string(pi);
                preloaded = Loaders::ModelIniter::TakePreloadedPrefabModel(key);
            }
            // 加载收尾恢复阶段不走异步（需要立即登记实例）；预加载缺失时同步兜底加载
            if (!PlacePreset(presets[idx], p, Camera::GetCamera(), preloaded, false)) continue;
            // 恢复保存时的名字与id
            if (!s_Instances.empty()) {
                auto& inst = s_Instances.back();
                inst.name = pj.value("name", inst.name);
                inst.id = pj.value("id", inst.id);
                if (inst.handle.object && PresetType::DirLight <= inst.handle.type &&
                    inst.handle.type <= PresetType::AreaLight) {
                    vec3 dir(0.0f);
                    switch (inst.handle.type) {
                        case PresetType::DirLight:   dir = static_cast<DL*>(inst.handle.object)->direction; break;
                        case PresetType::SpotLight:  dir = static_cast<SL*>(inst.handle.object)->direction; break;
                        case PresetType::PointLight: dir = static_cast<PL*>(inst.handle.object)->direction; break;
                        case PresetType::AreaLight:  dir = static_cast<AL*>(inst.handle.object)->direction; break;
                        default: break;
                    }
                    inst.params.lightDirection = dir;
                }
            }
        }
    }
    s_Dirty = false;
    std::cout << "[Preset] 项目状态已恢复: " << Projects::ProjectFilePath(projectDir) << std::endl;
    return true;
}

// 读取场景文件defaults.camera并重置相机到初始视角
bool ResetCameraForProject(const string& projectDir, Camera* camera) {
    if (projectDir.empty() || !camera) return false;
    const Projects::ProjectArchive* archive = Projects::Library().ArchiveByDir(projectDir);
    if (!archive || !archive->camera.present) return false;
    camera->ResetTo(archive->camera.position, archive->camera.yaw, archive->camera.pitch);
    camera->attribute.movementSpeed = archive->camera.movementSpeed;
    camera->attribute.mouseSensvty = archive->camera.mouseSensitivity;
    return true;
}

} // namespace Cubewright::Prefabs
