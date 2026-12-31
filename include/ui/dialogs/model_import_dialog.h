// include/ui/dialogs/model_import_dialog.h
// “导入模型”模态对话框：直接选择模型文件（自动收集MTL / glTF依赖与贴图），
// 确认显示名称与描述后导入当前场景：文件复制到models/<id>/并追加到场景文件models[]。
#pragma once
#include "resources/fwd.h"
#include "projects/model_importer.h"

namespace Cubewright::UI {

class ModelImportDialog {
public:
    // 请求打开（下一帧弹出）
    static void Open();
    // 关闭并释放临时状态
    static void Close();
    // 是否正在显示
    static bool IsOpen();
    // 每帧调用（挂在UI::RenderLoop中，与其它模态窗一致）
    static void Render();

private:
    // 后台依赖扫描任务（大OBJ流式扫描/贴图目录扫描在IO线程进行，避免选择文件后主线程卡顿）
    struct ScanJob {
        std::atomic<bool> done{false};
        bool ok = false;
        Projects::ModelPackage pkg;
        string error;
    };
    static void ResetState();
    static void SetSource(const string& path);
    static void PollScan();
    static void LoadPreviewTexture(const string& path);
    static void ClearPreview();
    static bool TryImport();

    inline static bool s_OpenRequested = false;
    inline static bool s_IsShowing = false;
    inline static char s_NameBuf[128] = {};
    inline static char s_DescBuf[4096] = {};
    inline static string s_SourcePath;
    inline static Projects::ModelPackage s_Pkg;
    inline static bool s_PkgValid = false;
    inline static TexturePtr s_PreviewTex;
    inline static int s_PreviewW = 0, s_PreviewH = 0;
    inline static string s_ErrorKey;    // 对话框级错误提示语言键
    inline static string s_ErrorDetail; // 具体原因（解析/拷贝失败细节）
    inline static bool s_FocusNameNext = false;
    inline static std::shared_ptr<ScanJob> s_ScanJob;
    inline static bool s_Scanning = false;
};

} // namespace Cubewright::UI
