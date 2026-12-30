// include/ui/edit/model_table.h
#pragma once
#include "resources/fwd.h"

namespace Cubewright::UI {

// 模型列表面板类(CMTP=Cubewright::UI::ModelTablePanel)
class ModelTablePanel {
public:
    // 核心渲染函数-面板入口点
    static void Render(Camera* camera);
    static void Cleanup();
    // 重新加载当前场景中模型的预览图（模型目录下的preview.png）；已缓存且仍存在的预览不重复加载
    static void LoadPreviews();
    // 按场景存档models[]与运行时注册表重建可用模型列表（已卸载的模型仍保留卡片，可重新加载）
    static void RebuildAvailableModelList();
    // 确保名称存在于可用模型列表（卸载后保留、导入/加载后追加）
    static void EnsureModelInList(const string& name);
    // 从可用模型列表/预览缓存中移除模型（移至回收站后调用），并清理相关选中/加载状态
    static void RemoveAvailableModel(const string& name);
    // 切换场景时清除“加载中/加载失败”等临时提示状态
    static void ResetTransientState();
    // 把指定模型渲染到预览区（复用模型列表的FBO/预览着色器）。
    // 供预制体编辑页展示几何体预览；调用方需已BeginChild并提供合适的内容区大小。
    static void RenderPreviewFor(Model* model);
    // 通过模型指针选中并跳转到详情二级界面（鼠标点选用）
    static void SelectModelByName(const string& name);
    // 清空当前选中的模型（切到预制体选中时调用，避免同时高亮两个物体）
    static void ClearSelection();
    // 当前选中的模型名（空表示未选中；三维视口高亮线框用）
    static const string& GetSelectedModel();
    // 骨骼动画与表情控件（模型详情与角色预制体详情共用）
    static void AnimationCtrls(Model* model);

    // 标记FBO是否已初始化
    static bool s_FBO_Inited;
    // 可用模型列表
    static std::vector<string> s_AvailableModels;

private:
    // 状态变量
    static string m_SelectedModel;  // 当前选中的模型名称
    static ImVec2 m_PreviewSize;         // 预览区域尺寸
    
    
    static void RenderModelList(const std::vector<string>& models);
    static void RenderModelDetail(Camera* camera);
    static void ModelCard(const string& model_name, float width, float height);
    static void RenderModelPreview();
    static void TransformCtrls(Model* model);
    static void ModelActions(Model* model, Camera* camera);
    // 按名称加载单模型的预览图（已缓存或找不到则跳过）
    static void LoadPreviewFor(const string& name);
    // 详情页：把当前选中的未加载模型按场景存档条目异步载入运行时
    static void StartLoadSelectedModel();

    // 正在异步加载的模型名称 / 最近一次加载失败的模型名称（空表示无）
    inline static string s_LoadingModel;
    inline static string s_LoadFailedModel;

    // 模型预览图：按模型名称索引，纹理随场景切换而更新
    inline static std::unordered_map<string, TexturePtr> s_PreviewTextures = {};

    // 帧缓冲相关
    static unsigned int m_Framebuffer; // 帧缓冲对象
    static unsigned int m_Texture;     // 颜色附件纹理
    static unsigned int m_RBO;         // 渲染缓冲对象（用于深度和模板测试）
    static Shader* m_PreviewShader;    // 预览用的着色器
    
    // 初始化帧缓冲
    static void InitFramebuffer();
};

} // namespace Cubewright::UI
using CMTP = Cubewright::UI::ModelTablePanel;
