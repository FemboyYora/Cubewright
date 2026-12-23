// src/ui/about_window.cpp
// “关于Cubewright”独立窗口：维护打开/关闭状态与窗口外观，内容复用AboutSection（与 设置-关于 一致）。
#include "pch.h"
#include "ui/about_window.h"
#include "ui/settings/about_section.h"
#include "ui/settings/window.h"
#include "ui/widgets.h"
#include "ui/theme.h"
#include "loaders/font.h"
#include "utils/font_defines.h"

namespace Cubewright::UI {

void AboutWindow::Open() {
    s_OpenRequested = true;
    INPUTS::s_UiModalOpen = true;
}

void AboutWindow::Close() {
    s_IsShowing = false;
    s_OpenRequested = false;
    // 若设置窗口仍在显示则保持全局快捷键屏蔽状态
    INPUTS::s_UiModalOpen = SettingsWindow::IsOpen();
}

bool AboutWindow::IsOpen() { return s_IsShowing || s_OpenRequested; }

void AboutWindow::Render() {
    if (s_OpenRequested) {
        ImGui::OpenPopup("AboutWindow");
        s_OpenRequested = false;
    }

    const ImVec2 center = GetWindowCenter(WINDOW::GetWindow());
    m_WindowSize = US::S(980.0f, 950.0f);
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(m_WindowSize, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.0f, 0.0f, 0.0f, 0.72f));
    const bool opened = ImGui::BeginPopupModal("AboutWindow", nullptr,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    if (opened) {
        s_IsShowing = true;
        const ImVec2 p_min = ImGui::GetWindowPos();
        const ImVec2 p_max = ImVec2(p_min.x + m_WindowSize.x, p_min.y + m_WindowSize.y);
        DrawBackground(p_min, p_max, US::S(16.0f));
        DrawHeader();

        // 内容区：复用 设置-关于 页（可滚动，保证内容完整可见）
        const float contentH = m_WindowSize.y - US::S(118.0f) - US::S(104.0f);
        ImGui::SetCursorPos(US::S(36.0f, 118.0f));
        ImGui::BeginChild("AboutContent",
                          ImVec2(m_WindowSize.x - US::S(72.0f), contentH), false);
        {
            ImGui::PushTextWrapPos(0.0f);
            AboutSection::Render();
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();

        // 底部关闭按钮（居中）
        const float btnW = US::S(180.0f), btnH = US::S(52.0f);
        ImGui::SetCursorPos(ImVec2((m_WindowSize.x - btnW) * 0.5f, m_WindowSize.y - US::S(80.0f)));
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());
        if (WrappedButton(L("settings.close").c_str(), ImVec2(btnW, btnH))) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);

        // Esc关闭（未被按键绑定监听消费时）
        if (!INPUTS::s_IsListeningBind && !INPUTS::s_EscConsumedByBind
            && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        INPUTS::s_EscConsumedByBind = false;

        ImGui::EndPopup();
    } else if (s_IsShowing) {
        // 模态被外部关闭：同步状态，避免残留全局快捷键屏蔽
        s_IsShowing = false;
        INPUTS::s_UiModalOpen = SettingsWindow::IsOpen();
        INPUTS::s_IsListeningBind = false;
    }
    ImGui::PopStyleColor();
}

void AboutWindow::DrawBackground(ImVec2 p_min, ImVec2 p_max, float rounding) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (IsLightTheme()) {
        dl->AddRectFilledMultiColor(p_min, p_max,
            ImColor(0.90f, 0.92f, 0.96f, 0.98f), ImColor(0.87f, 0.89f, 0.94f, 0.98f),
            ImColor(0.93f, 0.94f, 0.98f, 0.98f), ImColor(0.89f, 0.91f, 0.96f, 0.98f));
        dl->AddRectFilled(p_min, p_max, ImColor(0.88f, 0.90f, 0.94f, 0.97f), rounding);
    } else {
        dl->AddRectFilledMultiColor(p_min, p_max,
            ImColor(0.11f, 0.11f, 0.13f, 0.97f), ImColor(0.14f, 0.14f, 0.16f, 0.97f),
            ImColor(0.09f, 0.09f, 0.11f, 0.97f), ImColor(0.11f, 0.11f, 0.13f, 0.97f));
        dl->AddRectFilled(p_min, p_max, ImColor(0.13f, 0.13f, 0.15f, 0.97f), rounding);
    }
}

void AboutWindow::DrawHeader() {
    ImGui::SetCursorPos(US::S(38.0f, 34.0f));
    ImGui::BeginGroup();
    {
        if (ImFont* h = FL::GetHeaderFont()) ImGui::PushFont(h, 0.0f);
        ImGui::TextColored(Theme::AccentText(), ICON_FA_INFO_CIRCLE);
        ImGui::SameLine();
        ImGui::TextColored(Theme::Text(), L("menu.about").c_str());
        if (ImFont* h = FL::GetHeaderFont()) ImGui::PopFont();
    }
    ImGui::EndGroup();
    ImGui::SetCursorPosY(US::S(108.0f));
    ImGui::Separator();
}

} // namespace Cubewright::UI
