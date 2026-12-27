// src/ui/overlays/task_overlay.cpp
// 全屏任务进度遮罩实现：绘制样式沿用LoadingScreen::RenderFullscreen（深色纯底、居中标题+百分比+进度条）。
#include "pch.h"
#include "ui/overlays/task_overlay.h"
#include "ui/uiscale.h"
#include "utils/font_defines.h"

namespace Cubewright::UI {

namespace {
constexpr ImGuiWindowFlags kOverlayFlags =
    ImGuiWindowFlags_NoTitleBar |
    ImGuiWindowFlags_NoResize |
    ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoScrollbar |
    ImGuiWindowFlags_NoScrollWithMouse |
    ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoBackground |
    ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoNav;
} // namespace

void TaskOverlay::Begin(const string& titleKey) {
    if (!s_active) {
        s_prevModalOpen = INPUTS::s_UiModalOpen;
        s_active = true;
        s_progress = 0.0f;
    }
    s_titleKey = titleKey;
    INPUTS::s_UiModalOpen = true;
}

void TaskOverlay::SetTitle(const string& titleKey) {
    s_titleKey = titleKey;
}

void TaskOverlay::SetProgress(float progress) {
    s_progress = std::clamp(progress, 0.0f, 1.0f);
}

void TaskOverlay::End() {
    if (!s_active) return;
    s_active = false;
    s_progress = 0.0f;
    s_titleKey.clear();
    INPUTS::s_UiModalOpen = s_prevModalOpen;
}

bool TaskOverlay::IsActive() { return s_active; }

float TaskOverlay::GetProgress() { return s_progress; }

void TaskOverlay::Render() {
    if (!s_active) return;

    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    // 不加NoInputs：全屏窗口自身捕获鼠标，点击不会穿透到下层界面
    if (ImGui::Begin("##TaskProgressOverlay", nullptr, kOverlayFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // 全屏不透明纯色底（与LoadingScreen::RenderFullscreen相同的深色，不随主题变化）
        dl->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize, ImColor(0.08f, 0.08f, 0.09f, 1.0f));

        const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
        const string title = s_titleKey.empty() ? string() : L(s_titleKey.c_str());
        const int pct = static_cast<int>(std::clamp(s_progress, 0.0f, 1.0f) * 100.0f);
        const string label = string(ICON_FA_COGS " ") + title + " (" + std::to_string(pct) + "%)";
        const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
        const float barWidth = std::min(io.DisplaySize.x * 0.38f, US::S(520.0f));
        const float barHeight = US::S(16.0f);
        const float totalHeight = textSize.y + US::S(24.0f) + barHeight;

        // 遮罩背景恒为深色：文字固定白色（浅色主题下ImGuiCol_Text为近黑色会看不见）
        ImGui::SetCursorPos(ImVec2(
            center.x - textSize.x * 0.5f,
            center.y - totalHeight * 0.5f));
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "%s", label.c_str());

        ImGui::SetCursorPos(ImVec2(
            center.x - barWidth * 0.5f,
            center.y - totalHeight * 0.5f + textSize.y + US::S(24.0f)));
        ImGui::ProgressBar(std::clamp(s_progress, 0.0f, 1.0f), ImVec2(barWidth, barHeight), "");
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

} // namespace Cubewright::UI
