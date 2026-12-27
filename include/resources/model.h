// include/resources/model.h
#pragma once
#include "graphics/bound_sphere.h"
#include "graphics/lod.h"
#include "ui/fwd.h"

namespace Cubewright::Utils { struct ModelConfig; }

namespace Cubewright {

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
