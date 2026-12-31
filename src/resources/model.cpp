// src/resources/model.cpp
// 模型资源：模型变换与属性、包围球/LOD、材质贴图、着色器绑定、绘制调用及模型延迟删除。
#include "pch.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "resources/material.h"
#include "loaders/model.h"
#include "projects/project_library.h"
#include "utils/defines.h"
#include "graphics/vk.h"
#include <cstdlib>

using ML = Cubewright::Loaders::Model;

namespace Cubewright {

extern unsigned int DEBUG_INFO_LV;
extern bool DEBUG_LOD_ENABLED;

// Model构造函数传递路径到Loaders:Model类
Model::Model(const string& path)
    : m_Path(path) {}

void Model::Init() {
}

// 根据屏幕空间覆盖率选级。覆盖率近似=半径/距离/tan(fov/2)，
// 再乘以一个经验系数以匹配阈值；带滞回防止阈值边界来回跳变。
int Model::SelectLOD(Camera* camera) {
    // 未启用/无简化层级/无相机：恒为LOD0
    if (!DEBUG_LOD_ENABLED || !m_LODConfig.enabled || m_Meshes.empty())
        return 0;

    bool hasAnyLOD = false;
    for (const auto& mesh : m_Meshes) { if (mesh.HasLODs()) { hasAnyLOD = true; break; } }
    if (!hasAnyLOD || camera == nullptr) return 0;

    // 世界空间包围球中心与半径（含模型矩阵缩放）
    const vec3 worldCenter = vec3(m_ModelMatrix * vec4(bounds.Center, 1.0f));
    const vec3 scaleAbs = abs(m_Scale);
    const float maxScale = std::max({scaleAbs.x, scaleAbs.y, scaleAbs.z});
    const float worldRadius = bounds.Rad * maxScale;

    const float distance = std::max(glm::length(camera->Position - worldCenter), 0.001f);
    const float tanHalfFov = std::max(std::tan(glm::radians(camera->attribute.zoom) * 0.5f), 0.01f);
    // 屏幕半径占比（1.0约等于半屏高）
    const float coverage = worldRadius / (distance * tanHalfFov);

    const auto& thresholds = m_LODConfig.thresholds;
    const int maxLevel = static_cast<int>(thresholds.size());

    // 基于当前级平滑推进：变粗糙需低于阈值下界，变精细需高于阈值上界。
    // 这样在两个方向都保留±15%滞回带，避免边界处反复跳变。
    int level = m_CurrentLOD;
    const float HYST = 0.15f;
    while (level < maxLevel && coverage < thresholds[level] * (1.0f - HYST))
        ++level;
    while (level > 0 && coverage > thresholds[level - 1] * (1.0f + HYST))
        --level;
    level = std::clamp(level, 0, maxLevel);

    // 确保选中的层级至少有一个网格具备该几何；否则回退到可用最高级
    while (level > 0) {
        bool available = false;
        for (const auto& mesh : m_Meshes) {
            if (static_cast<size_t>(level) <= mesh.LODCount()) { available = true; break; }
        }
        if (available) break;
        --level;
    }
    m_CurrentLOD = level;
    return level;
}

// 绘制函数.判断是否符合条件，若符合条件则调用NormalDraw来更进一步地绘制网格
void Model::DrawCall(Camera* camera, bool is_mainloop_draw) {
    // 主循环渲染跳过Lua setVisible(false) 隐藏的模型；编辑器/详情预览(is_mainloop_draw=false)不受影响
    if (is_mainloop_draw && !m_visible) return;
    // 主循环绘制时确保模型着色器处于激活状态；预览渲染传false，
    // 由调用方自行激活预览着色器，这里不能覆盖。
    if (is_mainloop_draw && ModelShader) ModelShader->Use();

    // 模型绘制循环
    if (!IsReady()) {
        std::cout << "[Render] 模型未就绪: " << this << std::endl;
        return;
    }
    // 视椎体裁剪判断
    // if (IsReady() &&camera->isSphereVsble(bounds.Center,bounds.Rad)) { ... }
    // 预览面板强制LOD0（保证编辑时看到原始精度）
    const int lod = is_mainloop_draw ? SelectLOD(camera) : 0;
    NormalDraw(is_mainloop_draw, lod);
}
// 普通模式绘制模型
void Model::NormalDraw(bool is_mainloop_draw, int lod) {

    if(is_mainloop_draw) ModelShader->SetMat4("model", m_ModelMatrix);

    if(m_isLoading.load() || m_Meshes.empty() ) return; // 加载中不绘制
    // 绘制该模型中的所有网格（共享纹理/材质，仅几何按LOD切换）。
    // 材质参数写入当前激活的着色器：主循环为ModelShader，模型详情预览为预览着色器，
    // 这样预览窗口也能读到统一材质字段与贴图开关（否则预览只能拿到全零材质）。
    Shader* active = VK::GetActiveShader();
    Shader* drawShader = active ? active : ModelShader;
    const std::vector<vec4>* skinRows =
        (m_skeleton.valid && !m_skeleton.skinRows.empty()) ? &m_skeleton.skinRows : nullptr;
    for (const Mesh& mesh : m_Meshes) mesh.Draw(drawShader, lod, skinRows);
}

void Model::UseShaders(
    Camera* camera,
    const std::vector<DL*>& dirLights,
    const std::vector<SL*>& spotLights,
    const std::vector<PL*>& pointLights,
    const std::vector<SkL*>& skyLights,
    const std::vector<AL*>& areaLights)
{
    // 使用着色器
    ModelShader->Use();
    // 摄像机参数传递
    ModelShader->ApplyCamera(camera, WINDOW::GetAspectRatio());
    // 设置视点
    ModelShader->SetViewPos(camera->Position);

    // 传递光源数量与数据（上限16，与shader的LGP_MAX_LIGHTS一致）
    ModelShader->SetInt("dir_count",   std::min((int)dirLights.size(),  16));
    ModelShader->SetInt("spot_count",  std::min((int)spotLights.size(), 16));
    ModelShader->SetInt("point_count", std::min((int)pointLights.size(),16));
    ModelShader->SetInt("sky_count",   std::min((int)skyLights.size(),  16));
    ModelShader->SetInt("area_count",  std::min((int)areaLights.size(), 16));
    for (int i = 0; i < (int)dirLights.size()   && i < 16; ++i) if (dirLights[i])   dirLights[i]->SetShader(*ModelShader, i);
    for (int i = 0; i < (int)spotLights.size()  && i < 16; ++i) if (spotLights[i])  spotLights[i]->SetShader(*ModelShader, i);
    for (int i = 0; i < (int)pointLights.size() && i < 16; ++i) if (pointLights[i]) pointLights[i]->SetShader(*ModelShader, i);
    for (int i = 0; i < (int)skyLights.size()   && i < 16; ++i) if (skyLights[i])   skyLights[i]->SetShader(*ModelShader, i);
    for (int i = 0; i < (int)areaLights.size()  && i < 16; ++i) if (areaLights[i])  areaLights[i]->SetShader(*ModelShader, i);

    // 设置模型变换
    ModelShader->SetMat4("model", GetModelMatrix());
}
// 更新模型矩阵
const void Model::UpdateModelMatrix() {
    m_ModelMatrix = mat4(1.0f);
    m_ModelMatrix = translate(m_ModelMatrix, m_Position);
    
    m_ModelMatrix = rotate(m_ModelMatrix, m_Rotation.x, vec3(1.0f, 0.0f, 0.0f));
    m_ModelMatrix = rotate(m_ModelMatrix, m_Rotation.y, vec3(0.0f, 1.0f, 0.0f));
    m_ModelMatrix = rotate(m_ModelMatrix, m_Rotation.z, vec3(0.0f, 0.0f, 1.0f));
    
    m_ModelMatrix = scale(m_ModelMatrix, m_Scale);
}

// 延迟销毁队列（仅主线程访问）：避免UI同帧渲染预览/拾取仍引用模型GPU资源时立即析构
static std::vector<Model*> g_PendingModelUnloads;

void Model::Unload() {
    if(m_isLoading.load()) return;

    // 注意：不在此处阻塞等待在途光追重建IO任务（否则卸载会卡顿）。
    // 模型立即从场景逻辑列表移除；真正的delete延迟到ProcessDeferredModelUnloads，
    // 且会等IO任务读完几何后再释放（见该函数）。

    // 从当前场景模型列表中移除（找不到说明已被移除/销毁，直接返回）
    if (!ModelRegistry::Remove(this)) return;

    if(DEBUG_INFO_LV > 0) std::cout << "[UNLOADER] 卸载模型: " << this << " (" << this->GetID() << ")" << std::endl;

    // 不在当前帧立即delete：
    // 本帧编辑面板的模型预览已把对该模型VBO/EBO的绘制命令录制进当前命令缓冲（尚未提交），
    // 立即销毁缓冲/管线会让GPU读取已释放显存导致VkQueueSubmit返回-4（设备丢失）。
    // 登记到延迟队列，下一帧帧首（上一帧围栏已等待）或场景清理WaitIdle后由
    // ProcessDeferredModelUnloads()统一delete。
    g_PendingModelUnloads.push_back(this);
}

bool HasPendingModelUnloads() {
    return !g_PendingModelUnloads.empty();
}

void ProcessDeferredModelUnloads() {
    if (g_PendingModelUnloads.empty()) return;
    // IO线程若仍在读取该模型几何，延后到任务结束帧再释放；避免在点击卸载时阻塞主线程
    if (auto* project = Projects::Library().Current()) {
        if (project->GetGeometryUpdater().HasInFlight()) return;
    }
    std::vector<Model*> pending;
    pending.swap(g_PendingModelUnloads);
    for (Model* m : pending) {
        if (m) delete m;
    }
}

/* -----------属性初始化与访问----------- */

void Model::InitModelAttri(const Utils::ModelConfig& config) {
    // ID、名字、类型名、路径
    m_ID = config.id;
    m_Name = config.name;
    m_Type = config.type;
    // 自定义模型预制体传入的是完整路径（已含VSH_PATH/FSH_PATH），避免重复拼接
    m_vshPath = config.vsh_path.rfind(VSH_PATH, 0) == 0 ? config.vsh_path : VSH_PATH + config.vsh_path;
    m_fshPath = config.fsh_path.rfind(FSH_PATH, 0) == 0 ? config.fsh_path : FSH_PATH + config.fsh_path;
    m_IconPath = config.icon_path.empty() ? string()
               : (config.icon_path.rfind(config.baseDir, 0) == 0 ? config.icon_path : config.baseDir + config.icon_path);
    m_Description = config.description;

    // LOD配置
    m_LODConfig.enabled = config.lod_enabled;
    m_LODConfig.ratios = config.lod_ratios;
    m_LODConfig.thresholds = config.lod_thresholds;

    // transform三要素（位置、旋转、缩放）
    m_PosCopy = m_Position = config.position;
    m_RotCopy.x = m_Rotation.x = config.rotation.x;
    m_RotCopy.y = m_Rotation.y = config.rotation.y;
    m_RotCopy.z = m_Rotation.z = config.rotation.z;
    m_ScaleCopy = m_Scale = config.scale;

    UpdateModelMatrix();
}

std::atomic<bool>& Model::SetMeshMarker() { return m_MeshesReady; }
std::atomic<bool>& Model::SetLoadingMarker() { return m_isLoading; }

void Model::SetID(const string& id) { m_ID = id; }
void Model::SetName(const string& name) { m_Name = name; }
void Model::SetType(const string& type) { m_Type = type; }
void Model::SetPrefabInstance(bool isPrefab) { m_IsPrefabInstance = isPrefab; }
bool Model::IsPrefabInstance() const { return m_IsPrefabInstance; }

void Model::SetPosition(vec3 pos) {
    m_Position = pos;
    UpdateModelMatrix();
}

void Model::SetRotation(vec3 rotation) {
    m_Rotation = rotation;
    UpdateModelMatrix();
}

void Model::SetScale(vec3 scale) {
    m_Scale = scale;
    UpdateModelMatrix();
}

void Model::SetTransform(const vec3& pos, vec3 rotation, const vec3& scale) {
    m_Position = pos;
    m_Rotation = rotation;
    m_Scale = scale;
    UpdateModelMatrix();
}

void Model::SetShaderPaths(const string& vsh_path, const string& fsh_path) {
    m_vshPath = VSH_PATH + vsh_path;
    m_fshPath = FSH_PATH + fsh_path;
}

void Model::SetShaderPathsRaw(const string& vsh_full, const string& fsh_full) {
    m_vshPath = vsh_full;
    m_fshPath = fsh_full;
}

void Model::SetModelMatrix(const mat4& matrix) { m_ModelMatrix = matrix; }

MeshArray& Model::GetMeshes() { return m_Meshes; }
const mat4& Model::GetModelMatrix() const { return m_ModelMatrix; }
bool Model::IsReady() const { return m_MeshesReady.load(std::memory_order_acquire); }
const std::atomic<bool>& Model::isLoading() const { return m_isLoading; }
vec3 Model::GetPosition() const { return m_Position; }
vec3 Model::GetRotation() const { return m_Rotation; }
vec3 Model::GetScale() const { return m_Scale; }
string Model::GetID() const { return m_ID; }
string Model::GetName() const { return m_Name; }
string Model::GetType() const { return m_Type; }
string Model::GetPath() const { return m_Path; }
string Model::GetDescription() const { return m_Description; }
string Model::GetIconPath() const { return m_IconPath; }

string Model::GetVshPath() const { return m_vshPath; }
string Model::GetFshPath() const { return m_fshPath; }

void Model::CreateShader() {
    ModelShader = new Shader(m_vshPath, m_fshPath);
}

// ================= 可见性与材质覆盖 =================
void Model::SetVisible(bool visible) {
    if (m_visible == visible) return;
    m_visible = visible;
    ++m_visualRevision;
}

void Model::EnsureMaterialBackups() {
    for (Mesh& mesh : m_Meshes) {
        const MaterialPtr& mat = mesh.GetMaterial();
        if (!mat) continue;
        const bool exists = std::any_of(m_materialBackups.begin(), m_materialBackups.end(),
            [&](const MaterialBackup& b) { return b.mat == mat.get(); });
        if (exists) continue;
        MaterialBackup backup;
        backup.mat = mat.get();
        backup.baseColor = mat->baseColor;
        backup.emission = mat->emission;
        backup.opacity = mat->opacity;
        backup.baseColorOverride = mat->baseColorOverride;
        m_materialBackups.push_back(backup);
    }
}

void Model::ApplyMaterialOverrides() {
    EnsureMaterialBackups();
    for (const MaterialBackup& b : m_materialBackups) {
        if (!b.mat) continue;
        if (m_hasColorOverride) {
            b.mat->baseColor = glm::clamp(m_colorOverride, vec3(0.0f), vec3(1.0f));
            b.mat->baseColorOverride = true;
        } else {
            b.mat->baseColor = b.baseColor;
            b.mat->baseColorOverride = b.baseColorOverride;
        }
        if (m_hasEmissionOverride) {
            b.mat->emission = glm::max(m_emissionOverride, vec3(0.0f));
        } else {
            b.mat->emission = b.emission;
        }
        if (m_hasOpacityOverride) {
            b.mat->opacity = std::clamp(m_opacityOverride, 0.0f, 1.0f);
        } else {
            b.mat->opacity = b.opacity;
        }
    }
    ++m_visualRevision;
}

void Model::SetColor(const vec3& color) {
    const vec3 c = glm::clamp(color, vec3(0.0f), vec3(1.0f));
    if (m_hasColorOverride && m_colorOverride == c) return;
    m_colorOverride = c;
    m_hasColorOverride = true;
    ApplyMaterialOverrides();
}

vec3 Model::GetColor() const {
    if (m_hasColorOverride) return m_colorOverride;
    for (const Mesh& mesh : m_Meshes) {
        if (const MaterialPtr& mat = mesh.GetMaterial()) return mat->baseColor;
    }
    return vec3(1.0f);
}

void Model::SetEmission(const vec3& emission) {
    const vec3 e = glm::max(emission, vec3(0.0f));
    if (m_hasEmissionOverride && m_emissionOverride == e) return;
    m_emissionOverride = e;
    m_hasEmissionOverride = true;
    ApplyMaterialOverrides();
}

vec3 Model::GetEmission() const {
    if (m_hasEmissionOverride) return m_emissionOverride;
    for (const Mesh& mesh : m_Meshes) {
        if (const MaterialPtr& mat = mesh.GetMaterial()) return mat->emission;
    }
    return vec3(0.0f);
}

void Model::SetOpacity(float opacity) {
    const float o = std::clamp(opacity, 0.0f, 1.0f);
    if (m_hasOpacityOverride && m_opacityOverride == o) return;
    m_opacityOverride = o;
    m_hasOpacityOverride = true;
    ApplyMaterialOverrides();
}

float Model::GetOpacity() const {
    if (m_hasOpacityOverride) return m_opacityOverride;
    for (const Mesh& mesh : m_Meshes) {
        if (const MaterialPtr& mat = mesh.GetMaterial()) return mat->opacity;
    }
    return 1.0f;
}

void Model::ResetMaterialOverrides() {
    if (!m_hasColorOverride && !m_hasEmissionOverride && !m_hasOpacityOverride &&
        m_materialBackups.empty()) return;
    for (const MaterialBackup& b : m_materialBackups) {
        if (!b.mat) continue;
        b.mat->baseColor = b.baseColor;
        b.mat->baseColorOverride = b.baseColorOverride;
        b.mat->emission = b.emission;
        b.mat->opacity = b.opacity;
    }
    m_materialBackups.clear();
    m_hasColorOverride = false;
    m_hasEmissionOverride = false;
    m_hasOpacityOverride = false;
    m_colorOverride = vec3(1.0f);
    m_emissionOverride = vec3(0.0f);
    m_opacityOverride = 1.0f;
    ++m_visualRevision;
}

// ================= 骨骼动画 / GPU蒙皮 / morph target =================
std::vector<string> Model::GetAnimationNames() const {
    std::vector<string> names;
    names.reserve(m_animations.size());
    for (const auto& c : m_animations) names.push_back(c.name);
    return names;
}

int Model::FindAnimation(const string& name) const {
    for (size_t i = 0; i < m_animations.size(); ++i) {
        if (m_animations[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

float Model::GetAnimationDuration(const string& name) const {
    if (name.empty()) return GetCurrentAnimationDuration();
    const int idx = FindAnimation(name);
    if (idx < 0 || idx >= static_cast<int>(m_animations.size())) return 0.0f;
    return std::max(m_animations[static_cast<size_t>(idx)].duration, 0.0f);
}

float Model::GetCurrentAnimationDuration() const {
    if (m_currentClip < 0 || m_currentClip >= static_cast<int>(m_animations.size())) return 0.0f;
    return std::max(m_animations[static_cast<size_t>(m_currentClip)].duration, 0.0f);
}

float Model::GetAnimationTime() const {
    if (m_currentClip < 0 || m_currentClip >= static_cast<int>(m_animations.size())) return 0.0f;
    return m_clipTime;
}

float Model::GetAnimationRemaining() const {
    return std::max(0.0f, GetCurrentAnimationDuration() - GetAnimationTime());
}

bool Model::SetAnimationTime(float time) {
    if (!m_animInit) InitializeAnimationData();
    if (m_currentClip < 0 || m_currentClip >= static_cast<int>(m_animations.size())) return false;
    const float dur = GetCurrentAnimationDuration();
    m_clipTime = std::clamp(time, 0.0f, dur);
    m_prevClip = -1;
    m_blendRemaining = 0.0f;
    m_blendDuration = 0.0f;
    m_poseDirty = true;
    m_frameDirty = true;
    // 立即采样当前时间，Lua调用后同帧渲染即可看到对应姿势
    UpdateAnimation(0.0f);
    return true;
}

bool Model::IsAnimationFinished() const {
    if (m_currentClip < 0 || m_currentClip >= static_cast<int>(m_animations.size())) return false;
    if (m_clipLoop) return false;
    const float dur = GetCurrentAnimationDuration();
    return dur > 0.0f && m_clipTime >= dur - 1e-4f;
}

bool Model::PlayAnimationIndex(int index, bool loop, float blendTime) {
    if (index < 0 || index >= static_cast<int>(m_animations.size())) return false;
    const int oldClip = m_currentClip;
    const float oldTime = m_clipTime;
    if (oldClip >= 0 && oldClip != index && blendTime > 0.0f) {
        m_prevClip = oldClip;
        m_prevClipTime = oldTime;
        m_blendDuration = blendTime;
        m_blendRemaining = blendTime;
    } else if (oldClip != index || blendTime <= 0.0f) {
        m_prevClip = -1;
        m_blendRemaining = 0.0f;
        m_blendDuration = 0.0f;
    }
    m_currentClip = index;
    m_clipTime = 0.0f;
    m_clipLoop = loop;
    m_animPlaying = true;
    m_poseDirty = true;
    m_frameDirty = true;
    return true;
}

bool Model::PlayAnimation(const string& name, bool loop, float blendTime) {
    const int idx = FindAnimation(name);
    if (idx < 0) return false;
    return PlayAnimationIndex(idx, loop, blendTime);
}

void Model::EnsureBindSkin() {
    if (m_skeleton.valid) {
        if (m_skeleton.skinRows.size() != m_skeleton.nodes.size() * 8 ||
            m_skeleton.skinMatrices.size() != m_skeleton.nodes.size()) {
            m_skeleton.FinalizeBind();
        }
    }
}

void Model::InitializeAnimationData() {
    m_morphTargetNames.clear();
    for (const Mesh& mesh : m_Meshes) {
        for (const MorphTargetData& t : mesh.GetMorphTargets()) {
            if (std::find(m_morphTargetNames.begin(), m_morphTargetNames.end(), t.name) == m_morphTargetNames.end())
                m_morphTargetNames.push_back(t.name);
        }
    }
    m_blinkTargets.clear();
    auto hasName = [&](const char* n) {
        return std::find(m_morphTargetNames.begin(), m_morphTargetNames.end(), n) != m_morphTargetNames.end();
    };
    if (hasName("blink")) {
        m_blinkTargets.push_back("blink");
    } else {
        if (hasName("blink_L")) m_blinkTargets.push_back("blink_L");
        if (hasName("blink_R")) m_blinkTargets.push_back("blink_R");
    }
    if (!m_blinkTargets.empty()) m_autoBlink = true;
    EnsureBindSkin();
    if (m_skeleton.valid && !m_animations.empty() && m_currentClip < 0) {
        m_currentClip = 0;
        m_clipLoop = m_animations[0].loop;
        m_clipTime = 0.0f;
    }
    m_animInit = true;
    m_poseDirty = true;
    m_frameDirty = true;
    m_framesInitialized = false;
}

void Model::SetMorphWeight(const string& target, float weight) {
    if (target.empty()) return;
    const float w = std::max(0.0f, weight);
    auto it = m_morphWeights.find(target);
    if (it != m_morphWeights.end() && std::fabs(it->second - w) < 1e-6f) return;
    m_morphWeights[target] = w;
    if (std::find(m_blinkTargets.begin(), m_blinkTargets.end(), target) != m_blinkTargets.end()) {
        m_autoBlinkManual = true; // 手动控制眨眼权重时停用自动眨眼
        m_autoBlink = false;
    }
    m_morphDirty = true;
}

void Model::SetAutoBlink(bool enabled) {
    m_autoBlink = enabled;
    if (enabled) {
        m_autoBlinkManual = false;
        m_blinkNext = 0.45f;
        m_blinkProgress = -1.0f;
    } else if (!m_autoBlinkManual) {
        for (const string& target : m_blinkTargets) {
            auto it = m_morphWeights.find(target);
            if (it != m_morphWeights.end() && it->second != 0.0f) {
                it->second = 0.0f;
                m_morphDirty = true;
            }
        }
    }
}

float Model::GetMorphWeight(const string& target) const {
    auto it = m_morphWeights.find(target);
    return it != m_morphWeights.end() ? it->second : 0.0f;
}

bool Model::HasActiveAnimation() const {
    if (m_skeleton.valid && !m_animations.empty() && m_animPlaying) return true;
    if (m_autoBlink && !m_autoBlinkManual && !m_blinkTargets.empty()) return true;
    return false;
}

void Model::UpdateAnimation(float dt) {
    if (!m_animInit) InitializeAnimationData();
    dt = std::clamp(dt, 0.0f, 0.1f);
    bool changed = false;
    bool morphChanged = false;

    // ---- 1. 自动眨眼（morph target驱动） ----
    if (m_autoBlink && !m_autoBlinkManual && !m_blinkTargets.empty() && dt > 0.0f) {
        float blinkW = 0.0f;
        if (m_blinkProgress < 0.0f) {
            m_blinkNext -= dt;
            if (m_blinkNext <= 0.0f) {
                m_blinkProgress = 0.0f;
            }
        }
        if (m_blinkProgress >= 0.0f) {
            constexpr float kBlinkDuration = 0.16f;
            m_blinkProgress += dt / kBlinkDuration;
            if (m_blinkProgress >= 1.0f) {
                m_blinkProgress = -1.0f;
                ++m_blinkCounter;
                // 2.4~4.2秒随机化下次眨眼间隔
                const float jitter = std::fmod(std::sin(static_cast<float>(m_blinkCounter) * 12.9898f) * 43758.5453f, 1.0f);
                m_blinkNext = 2.4f + std::fabs(jitter) * 1.8f;
                blinkW = 0.0f;
            } else {
                blinkW = std::sin(m_blinkProgress * 3.14159265358979f);
            }
        }
        for (const string& target : m_blinkTargets) {
            auto it = m_morphWeights.find(target);
            const float old = (it != m_morphWeights.end()) ? it->second : 0.0f;
            if (std::fabs(old - blinkW) > 1e-4f) {
                m_morphWeights[target] = blinkW;
                m_morphDirty = true;
                morphChanged = true;
            }
        }
    } else if (!m_autoBlink && !m_autoBlinkManual && !m_blinkTargets.empty()) {
        // 自动眨眼被用户关闭：确保blink归零（保留手动设置值）
        for (const string& target : m_blinkTargets) {
            auto it = m_morphWeights.find(target);
            if (it != m_morphWeights.end() && it->second != 0.0f) {
                // 若并非手动设置（m_autoBlinkManual为false），清零
                it->second = 0.0f;
                m_morphDirty = true;
                morphChanged = true;
            }
        }
    }

    // ---- 2. 动画剪辑采样与交叉淡入淡出混合 ----
    bool poseChanged = false;
    if (m_skeleton.valid) {
        if (!m_animations.empty() && m_currentClip < 0) {
            m_currentClip = 0;
            m_clipTime = 0.0f;
            m_clipLoop = m_animations[0].loop;
            m_poseDirty = true;
        }
        if (!m_animations.empty() && m_currentClip >= 0 && m_currentClip < static_cast<int>(m_animations.size())) {
            const AnimationClip& curClip = m_animations[m_currentClip];
            if (m_animPlaying && dt > 0.0f) {
                const float adv = dt * m_animSpeed;
                m_clipTime += adv;
                if (m_blendRemaining > 0.0f) {
                    m_prevClipTime += adv;
                    m_blendRemaining = std::max(0.0f, m_blendRemaining - dt);
                }
            }
            auto wrapTime = [](float t, const AnimationClip& c, bool loop) {
                const float dur = std::max(c.duration, 1e-4f);
                if (loop) {
                    t = std::fmod(t, dur);
                    if (t < 0.0f) t += dur;
                } else {
                    t = std::clamp(t, 0.0f, dur);
                }
                return t;
            };
            m_clipTime = wrapTime(m_clipTime, curClip, m_clipLoop);

            SkeletonPose curPose;
            SampleClipPose(curClip, m_clipTime, m_skeleton, curPose);
            const bool blending = m_prevClip >= 0 && m_prevClip < static_cast<int>(m_animations.size()) &&
                                  m_blendRemaining > 1e-5f && m_blendDuration > 1e-5f;
            const int prevClipIndex = m_prevClip;
            float blendAlpha = 1.0f;
            if (blending && prevClipIndex >= 0) {
                const AnimationClip& prevClip = m_animations[prevClipIndex];
                const float prevT = wrapTime(m_prevClipTime, prevClip, prevClip.loop);
                SkeletonPose prevPose;
                SampleClipPose(prevClip, prevT, m_skeleton, prevPose);
                blendAlpha = std::clamp(1.0f - m_blendRemaining / m_blendDuration, 0.0f, 1.0f);
                SkeletonPose blended;
                Skeleton::BlendPose(prevPose, curPose, blendAlpha, blended);
                m_skeleton.Evaluate(blended);
            } else {
                m_skeleton.Evaluate(curPose);
                m_prevClip = -1;
            }
            poseChanged = true;
            // 剪辑内的morph权重动画（如果存在）覆盖到morph权重表
            if (!curClip.morphChannels.empty()) {
                std::unordered_map<string, float> curM, prevM;
                SampleClipMorphs(curClip, m_clipTime, curM);
                float alpha = 1.0f;
                if (blending && prevClipIndex >= 0) {
                    const AnimationClip& prevClip = m_animations[prevClipIndex];
                    SampleClipMorphs(prevClip, wrapTime(m_prevClipTime, prevClip, prevClip.loop), prevM);
                    alpha = blendAlpha;
                }
                for (const auto& [name, cv] : curM) {
                    float v = cv * alpha;
                    if (blending) {
                        auto pit = prevM.find(name);
                        v += (pit != prevM.end() ? pit->second : 0.0f) * (1.0f - alpha);
                    }
                    auto it = m_morphWeights.find(name);
                    if (it == m_morphWeights.end() || std::fabs(it->second - v) > 1e-4f) {
                        m_morphWeights[name] = v;
                        m_morphDirty = true;
                        morphChanged = true;
                    }
                }
            }
            if (blending && m_blendRemaining <= 0.0f) m_prevClip = -1;
        } else if (m_poseDirty || m_skeleton.skinRows.size() != m_skeleton.nodes.size() * 8) {
            m_skeleton.FinalizeBind();
        }
    }

    // ---- 3. morph顶点更新（VBO: morph后的未蒙皮顶点；CPU帧: 供路径追踪）----
    if (m_morphDirty) {
        for (Mesh& mesh : m_Meshes) {
            if (mesh.HasMorphTargets()) {
                if (mesh.ApplyMorphWeights(m_morphWeights)) {
                    m_frameDirty = true;
                    changed = true;
                }
            }
        }
        m_morphDirty = false;
    }
    if (morphChanged) changed = true;

    // ---- 4. CPU蒙皮帧顶点（路径追踪几何快照/运动向量使用）----
    const bool needFrame = m_frameDirty || (m_skeleton.valid && (poseChanged || !m_framesInitialized));
    if (needFrame) {
        if (m_skeleton.valid) {
            for (Mesh& mesh : m_Meshes) {
                if (mesh.HasSkinning()) mesh.BuildSkinnedFrame(m_skeleton.skinMatrices);
                else if (mesh.HasMorphTargets()) mesh.BuildMorphedFrame();
            }
        } else {
            for (Mesh& mesh : m_Meshes) {
                if (mesh.HasMorphTargets()) mesh.BuildMorphedFrame();
            }
        }
        m_frameDirty = false;
        m_framesInitialized = true;
        changed = true;
    }
    if (poseChanged) { m_poseDirty = false; changed = true; }
    if (changed) ++m_animationVersion;

}

Model::~Model() {
    // 删除着色器
    if(DEBUG_INFO_LV > 1) std::cout << "  删除" << m_ID << "的着色器: " << ModelShader << std::endl;
    delete ModelShader;
    ModelShader = nullptr;
}
}   // namespace Cubewright
