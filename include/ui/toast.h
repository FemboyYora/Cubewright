// include/ui/toast.h
// 全局Toast提示：屏幕下方居中短暂显示一条消息（成功/错误两种配色）。
#pragma once

namespace Cubewright::UI {

class Toast {
public:
    // 显示一条提示（error=false绿色成功样式；true红色错误样式），持续约2.8秒后淡出
    static void Show(const std::string& msg, bool error = false);
    // 每帧调用一次（需在ImGui::Render之前，例如主循环rendering_judgment之后）
    static void Render();
};

} // namespace Cubewright::UI
