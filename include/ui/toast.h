// include/ui/toast.h
// 全局 Toast 提示：屏幕下方居中短暂显示一条消息（成功/错误两种配色）。
#pragma once

namespace Cubewright::UI {

class Toast {
public:
    // 显示一条提示（error=false 绿色成功样式；true 红色错误样式），持续约 2.8 秒后淡出
    static void Show(const std::string& msg, bool error = false);
    // 每帧调用一次（需在 ImGui::Render 之前，例如主循环 rendering_judgment 之后）
    static void Render();
};

} // namespace Cubewright::UI
