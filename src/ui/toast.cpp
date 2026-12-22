// src/ui/toast.cpp
// 全局 Toast 提示：在屏幕下方居中短暂显示成功/错误消息并自动淡出。
#include "pch.h"
#include "ui/toast.h"

namespace Cubewright::UI {

namespace {
float s_Timer = 0.0f;
string s_Msg;
bool s_Error = false;
constexpr float kDuration = 2.8f;
constexpr float kFade = 0.45f;
} // anonymous namespace

void Toast::Show(const string& msg, bool error) {
    s_Msg = msg;
    s_Error = error;
    s_Timer = kDuration;
}

void Toast::Render() {
    if (s_Timer <= 0.0f) return;
    s_Timer -= ImGui::GetIO().DeltaTime;
    if (s_Timer <= 0.0f) return;

    const float alpha = std::min(1.0f, s_Timer / kFade); // 末尾淡出
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 pos(vp->WorkPos.x + vp->WorkSize.x * 0.5f,
                     vp->WorkPos.y + vp->WorkSize.y * 0.86f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, US::S(22.0f, 12.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, US::S(12.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (s_Error) {
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.34f, 0.10f, 0.10f, 0.94f * alpha));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.78f, alpha));
    } else {
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.28f, 0.16f, 0.94f * alpha));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 1.0f, 0.72f, alpha));
    }
    ImGui::Begin("##GlobalToast", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextUnformatted(s_Msg.c_str());
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

} // namespace Cubewright::UI
