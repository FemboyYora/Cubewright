// include/core/screenshot.h
// 运行时截图：F2（默认，可在按键绑定中修改）触发；
// 交换链最终画面（当前渲染管线结果 + ImGui 界面）保存为 PNG 到 Cubewright/screenshots/。
#pragma once

namespace Cubewright {

class Screenshot {
public:
    // 请求截图（可在按键回调/任意主线程位置调用；下一帧呈现时捕获最终画面）
    static void Request();
    static bool IsPending();

    // 帧首：把待处理请求提交给 Vulkan 后端（begin_frame 成功后调用）
    static void BeginFrame();
    // 帧末：若后端已完成回读，则写入 PNG 并弹出提示（end_frame 之后调用）
    static void EndFrame();
};

} // namespace Cubewright
