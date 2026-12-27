// include/ui/dialogs/new_scene_dialog.h
// “新建场景 / 编辑场景”模态对话框：填写场景名称（必填）、作者/描述（选填），选择并预览场景预览图。
//  - 新建：在resources/scenes/下创建最小场景存档（<id>.cwscene + 可选预览图）
//  - 编辑：预填指定场景的meta，保存后写回该场景的.cwscene（可选替换/移除预览图）
#pragma once
#include "resources/fwd.h"

namespace Cubewright::UI {

class NewSceneDialog {
public:
    // 请求打开（下一帧弹出）
    static void Open();
    // 请求以“编辑场景”模式打开：预填sceneDir对应场景的名称/作者/描述/预览图
    static void OpenEdit(const string& sceneDir);
    // 关闭并释放对话框内临时状态
    static void Close();
    // 是否正在显示
    static bool IsOpen();
    // 每帧调用（主菜单阶段及通用UI阶段）：自管理Modal的打开/关闭
    static void Render();

private:
    static void ResetState();
    static bool TryCreate();
    static bool TrySaveEdit();
    static void LoadPreviewTexture(const string& path);

    inline static bool s_OpenRequested = false;
    inline static bool s_IsShowing = false;
    inline static bool s_EditMode = false;         // true=编辑现有场景；false=新建场景
    inline static string s_EditSceneDir;           // 编辑模式的目标场景目录
    inline static bool s_PreviewChanged = false;   // 编辑模式下用户是否更换/移除了预览图
    inline static char s_NameBuf[128] = {};
    inline static char s_AuthorBuf[96] = {};
    inline static char s_DescBuf[4096] = {};
    inline static TexturePtr s_PreviewTex;
    inline static string s_PreviewPath;
    inline static int s_PreviewW = 0, s_PreviewH = 0;
    inline static string s_ErrorKey; // 当前错误提示语言键（空 = 无）
    inline static bool s_FocusNameNext = false;
};

} // namespace Cubewright::UI
