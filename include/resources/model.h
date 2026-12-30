// include/resources/model.h
#pragma once
#include "graphics/bound_sphere.h"
#include "graphics/lod.h"
#include "resources/animation.h"
#include "ui/fwd.h"

namespace Cubewright::Utils { struct ModelConfig; }

namespace Cubewright {

class Material;

class Model {

    friend class UI::ModelTablePanel;

public:
    // 创建包维球实例
    BoundingSphere bounds;
    Shader* ModelShader = nullptr;   // 模型着色器(可公共修改)

    Model(const string& path);
    ~Model();
    void Init();
    void NormalDraw(bool is_mainloop_draw, int lod = 0);
    void DrawCall(Camera* camera, bool is_mainloop_draw = true);
    // 可见性：主循环渲染跳过隐藏模型（预览调用is_mainloop_draw=false不受影响）
    // 卸载模型：从场景立即移除并登记延迟销毁（模型存档仍保留，可再通过“加载该模型”重新载入）。
    // 当前帧已录制的预览绘制仍引用其顶点/索引缓冲，真正delete延迟到下一帧帧首
    // （VK::BeginFrame等待上一帧围栏后）或场景清理WaitIdle后。
    void Unload();

    // LOD配置与选级（在加载时由ModelLoader设置ratios）
    LODConfig m_LODConfig;
    int m_CurrentLOD = 0; // 当前层级（滞回状态）
    // 根据相机与包围球屏幕占比选择LOD层级，带滞回防止边界闪烁
    int SelectLOD(Camera* camera);
    // 传入全部光源（支持多个同类光源）；每类上限与着色器LGP_MAX_LIGHTS一致
    void UseShaders(
        Camera* camera,
        const std::vector<DL*>& dirLights,
        const std::vector<SL*>& spotLights,
        const std::vector<PL*>& pointLights,
        const std::vector<SkL*>& skyLights,
        const std::vector<AL*>& areaLights
    );

    // ----------------属性初始化与访问----------------
    void InitModelAttri(const Utils::ModelConfig& config);

    std::atomic<bool>& SetMeshMarker();
    std::atomic<bool>& SetLoadingMarker();
    void SetID(const string& id);
    void SetName(const string& name);
    void SetType(const string& type);
    // 标记该模型是否由预制体系统创建（几何预制体/自定义模型预制体）。
    // 预制体实例由“预制体列表”管理，不应出现在编辑面板的“模型列表”中，也不写入场景存档的models段。
    void SetPrefabInstance(bool isPrefab);
    bool IsPrefabInstance() const;
    void SetPosition(vec3 pos);
    void SetRotation(vec3 rotation);
    void SetScale(vec3 scale);
    void SetTransform(const vec3& pos, vec3 rotation, const vec3& scale);
    void SetShaderPaths(const string& vsh_path, const string& fsh_path);
    // 直接赋值完整路径（不再加VSH_PATH/FSH_PATH前缀），用于继承场景已有模型的着色器
    void SetShaderPathsRaw(const string& vsh_full, const string& fsh_full);
    void SetModelMatrix(const mat4& matrix);
    void CreateShader();

    MeshArray& GetMeshes();
    const mat4& GetModelMatrix() const;
    bool IsReady() const;
    const std::atomic<bool>& isLoading() const;
    vec3 GetPosition() const;
    vec3 GetRotation() const;
    vec3 GetScale() const;
    string GetID() const;
    string GetName() const;
    string GetType() const;
    string GetVshPath() const;
    string GetFshPath() const;
    string GetPath() const;          // 模型文件完整路径（打开文件夹/预览定位用）
    string GetDescription() const;   // 模型描述（详情页展示用）
    string GetIconPath() const;      // 模型图标/预览图路径（可能为空）

    // ---------------- 可见性与材质覆盖（Lua表现接口） ----------------
    bool IsVisible() const { return m_visible; }
    void SetVisible(bool visible);                 // 隐藏模型不参与光栅/光追/静态碰撞与玩家选角
    void SetColor(const vec3& color);              // 覆盖材质基础色（有基础色贴图时作为乘色tint）
    vec3 GetColor() const;
    void SetEmission(const vec3& emission);        // 覆盖自发光颜色
    vec3 GetEmission() const;
    void SetOpacity(float opacity);                // 覆盖不透明度 [0,1]
    float GetOpacity() const;
    void ResetMaterialOverrides();                 // 还原全部材质覆盖与原始材质参数
    // 可见性/材质覆盖变更时递增：光追几何同步器用它跳过防抖立即重建
    uint64_t GetVisualRevision() const { return m_visualRevision; }

    // ---------------- 骨骼动画 / 蒙皮 / morph target ----------------
    bool HasSkeleton() const { return m_skeleton.valid; }
    Skeleton& MutableSkeleton() { return m_skeleton; }
    const Skeleton& GetSkeleton() const { return m_skeleton; }
    void SetAnimations(std::vector<AnimationClip>&& clips) {
        m_animations = std::move(clips);
        m_currentClip = -1;
        m_prevClip = -1;
        m_clipTime = 0.0f;
        m_prevClipTime = 0.0f;
        m_blendRemaining = 0.0f;
        m_blendDuration = 0.0f;
        m_poseDirty = true;
        m_frameDirty = true;
        m_framesInitialized = false;
        ++m_animationVersion;
    }
    const std::vector<AnimationClip>& GetAnimations() const { return m_animations; }
    std::vector<string> GetAnimationNames() const;
    int FindAnimation(const string& name) const;
    // 启动/切换动画剪辑；blendTime>0时对当前姿势做交叉淡入淡出混合
    bool PlayAnimation(const string& name, bool loop = true, float blendTime = 0.25f);
    bool PlayAnimationIndex(int index, bool loop = true, float blendTime = 0.25f);
    int GetCurrentAnimationIndex() const { return m_currentClip; }
    void SetAnimationSpeed(float speed) { m_animSpeed = speed; }
    void SetAnimationPaused(bool paused) { m_animPlaying = !paused; }
    void SetAnimationLoop(bool loop) { m_clipLoop = loop; }
    bool GetAnimationLoop() const { return m_clipLoop; }
    bool IsAnimationPlaying() const { return m_animPlaying; }
    // 动画时间查询/控制（Lua：getAnimationDuration / getAnimationTime / setAnimationTime ...）
    float GetAnimationDuration(const string& name) const; // 指定剪辑时长（秒）；name为空表示当前剪辑；找不到返回0
    float GetCurrentAnimationDuration() const;
    float GetAnimationTime() const;                       // 当前剪辑播放时间（秒）
    float GetAnimationRemaining() const;                  // 当前剪辑剩余时间（秒，不循环时到结尾为0）
    bool SetAnimationTime(float time);                    // 设置当前剪辑时间（秒，自动夹取并立即采样姿势）
    bool IsAnimationFinished() const;                     // 非循环剪辑是否已播放到结尾
    // 初始化morph目标名/眨眼目标并收集自动播放状态（加载完成后调用一次）
    void InitializeAnimationData();
    bool HasMorphTargets() const { return !m_morphTargetNames.empty(); }
    const std::vector<string>& GetMorphTargetNames() const { return m_morphTargetNames; }
    // 设置/读取morph target权重（如 "blink"、"smile"）；手动设置blink会关闭自动眨眼
    void SetMorphWeight(const string& target, float weight);
    float GetMorphWeight(const string& target) const;
    void SetAutoBlink(bool enabled);
    bool GetAutoBlink() const { return m_autoBlink; }
    bool HasBlinkTargets() const { return !m_blinkTargets.empty(); }
    // 每帧更新：自动眨眼/动画采样混合 → 骨骼蒙皮矩阵 → CPU蒙皮帧顶点（光栅GPU蒙皮仍使用VBO+morph顶点）
    void UpdateAnimation(float dt);
    // 几何/姿势版本号：路径追踪增量更新签名用
    uint64_t GetAnimationVersion() const { return m_animationVersion; }
    bool HasActiveAnimation() const;
    // 预览或外部直接绘制前确保蒙皮行数据/绑定姿势已就绪
    void EnsureBindSkin();

private:
    // 模型的基本属性(不可见)

// -------------模型的基本属性-------------

    // ID,模型名,类型,路径等
    string
        m_ID, m_Name, m_Type, m_Path, m_IconPath,
        m_vshPath, m_fshPath, m_Description;
    bool m_IsPrefabInstance = false;

// -------------模型资源-------------

    MeshArray m_Meshes;  // 网格数据

    // 模型矩阵(用于控制模型在世界空间的变换，如偏移,旋转,缩放)
    mat4 m_ModelMatrix{mat4(1.0f)};

    // 位置，旋转(弧度)，尺寸//数据备份,用于撤销/重置
    vec3 m_Position = vec3(0.0f),   m_PosCopy = vec3(0.0f);
    vec3 m_Rotation = vec3(0.0f),   m_RotCopy = vec3(0.0f);
    vec3 m_Scale = vec3(1.0f),      m_ScaleCopy = vec3(1.0f);

    // ------------- 骨骼动画 / morph状态 -------------
    Skeleton m_skeleton;
    std::vector<AnimationClip> m_animations;
    std::vector<string> m_morphTargetNames;
    std::unordered_map<string, float> m_morphWeights;
    std::vector<string> m_blinkTargets;
    bool m_autoBlink = true;
    bool m_autoBlinkManual = false;
    float m_blinkNext = 0.9f;       // 距下一次眨眼时间(秒)
    float m_blinkProgress = -1.0f;  // 当前眨眼进度[0,1]，<0表示未在眨眼
    bool m_morphDirty = true;
    bool m_animInit = false;
    int m_currentClip = -1, m_prevClip = -1;
    float m_clipTime = 0.0f, m_prevClipTime = 0.0f;
    float m_blendRemaining = 0.0f, m_blendDuration = 0.0f;
    bool m_clipLoop = true;
    bool m_animPlaying = true;
    float m_animSpeed = 1.0f;
    bool m_poseDirty = true;
    bool m_frameDirty = true;
    bool m_framesInitialized = false;
    uint32_t m_blinkCounter = 0;
    uint64_t m_animationVersion = 1;

    // ---------------- 可见性与材质覆盖状态 ----------------
    bool m_visible = true;
    bool m_hasColorOverride = false;
    vec3 m_colorOverride = vec3(1.0f);
    bool m_hasEmissionOverride = false;
    vec3 m_emissionOverride = vec3(0.0f);
    bool m_hasOpacityOverride = false;
    float m_opacityOverride = 1.0f;
    struct MaterialBackup {
        Material* mat = nullptr;
        vec3 baseColor{0.0f};
        vec3 emission{0.0f};
        float opacity = 1.0f;
        bool baseColorOverride = false;
    };
    std::vector<MaterialBackup> m_materialBackups;
    uint64_t m_visualRevision = 1;
    void EnsureMaterialBackups();
    void ApplyMaterialOverrides();

// -------------加载状态-------------
    std::atomic<bool> m_isLoading = false, m_MeshesReady = false;

// -------------私有方法-------------
    const void UpdateModelMatrix();

};
// 真正释放所有已登记延迟销毁的已卸载模型（必须在GPU已完成上一帧后调用：帧首BeginFrame之后/WaitIdle之后）
void ProcessDeferredModelUnloads();
// 是否仍有已登记、等待延迟销毁的已卸载模型（卸载进度界面用于判断卸载是否完成）
bool HasPendingModelUnloads();
}   // namespace Cubewright
