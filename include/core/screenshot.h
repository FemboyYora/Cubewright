// include/core/screenshot.h
// 运行时截图：F2（默认，可在按键绑定中修改）触发；
// 交换链最终画面（当前渲染管线结果+ ImGui界面）保存为PNG到Cubewright/screenshots/。
#pragma once

namespace Cubewright {

class Screenshot {
public:
    // 请求截图（可在按键回调/任意主线程位置调用；下一帧呈现时捕获最终画面）
    static void Request();
    // 请求截图并保存到指定路径（自动化/命令行截图用，覆盖默认时间戳文件名）
    static void RequestPath(const std::string& path);
    static bool IsPending();
    // 最近一次RequestPath指定的截图是否已成功写出（读取后清回）
    static bool ConsumePathSaved();

    // 帧首：把待处理请求提交给Vulkan后端（begin_frame成功后调用）
    static void BeginFrame();
    // 帧末：若后端已完成回读，则写入PNG并弹出提示（end_frame之后调用）
    static void EndFrame();
};

} // namespace Cubewright
