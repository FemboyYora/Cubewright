// src/ui/overlays/player_hud.cpp
// 玩家模式叠加层：左上角模式/操作提示，第一人称屏幕中心准星。
#include "pch.h"
#include "ui/overlays/player_hud.h"
#include "gameplay/player_controller.h"
#include "ui/uiscale.h"
#include "resources/lang.h"

namespace Cubewright::UI {

void PlayerHud::Render() {
    if (!Gameplay::PlayerController::IsActive()) return;

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!dl) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 vpPos = vp ? vp->Pos : ImVec2(0.0f, 0.0f);
    const ImVec2 vpSize = vp ? vp->Size : ImGui::GetIO().DisplaySize;

    const bool first = Gameplay::PlayerController::IsFirstPerson();
    const string title = string(L("player.hud_mode")) + "  ·  " +
                         string(first ? L("player.hud_view_first") : L("player.hud_view_second"));
    const string hint = L("player.hud_hint");

    const float padX = US::S(16.0f);
    const float padY = US::S(11.0f);
    const float lineGap = US::S(4.0f);
    const ImVec2 titleSize = ImGui::CalcTextSize(title.c_str());
    const ImVec2 hintSize = ImGui::CalcTextSize(hint.c_str());
    const float boxW = std::max(titleSize.x, hintSize.x) + padX * 2.0f;
    const float boxH = titleSize.y + hintSize.y + lineGap + padY * 2.0f;
    const ImVec2 boxMin(vpPos.x + US::S(24.0f), vpPos.y + US::S(24.0f));
    const ImVec2 boxMax(boxMin.x + boxW, boxMin.y + boxH);

    dl->AddRectFilled(boxMin, boxMax, ImColor(0.06f, 0.07f, 0.09f, 0.72f), US::S(10.0f));
    dl->AddRect(boxMin, boxMax, ImColor(0.16f, 0.50f, 0.92f, 0.75f), US::S(10.0f), 0, US::S(1.5f));
    dl->AddText(ImVec2(boxMin.x + padX, boxMin.y + padY), ImColor(1.0f, 1.0f, 1.0f, 0.96f), title.c_str());
    dl->AddText(ImVec2(boxMin.x + padX, boxMin.y + padY + titleSize.y + lineGap),
                ImColor(0.78f, 0.82f, 0.88f, 0.95f), hint.c_str());

    if (first) {
        // 第一人称准星：细圆环+四向短线（先画深色描边再画白色主体）
        const ImVec2 c(vpPos.x + vpSize.x * 0.5f, vpPos.y + vpSize.y * 0.5f);
        const float r = US::S(5.0f);
        const float len = US::S(9.0f);
        const float gap = US::S(3.0f);
        auto drawCross = [&](ImU32 col, float thick) {
            dl->AddCircle(c, r, col, 24, thick);
            dl->AddLine(ImVec2(c.x - gap - len, c.y), ImVec2(c.x - gap, c.y), col, thick);
            dl->AddLine(ImVec2(c.x + gap, c.y), ImVec2(c.x + gap + len, c.y), col, thick);
            dl->AddLine(ImVec2(c.x, c.y - gap - len), ImVec2(c.x, c.y - gap), col, thick);
            dl->AddLine(ImVec2(c.x, c.y + gap), ImVec2(c.x, c.y + gap + len), col, thick);
            dl->AddCircleFilled(c, US::S(1.3f), col);
        };
        drawCross(ImColor(0.0f, 0.0f, 0.0f, 0.55f), US::S(3.0f));
        drawCross(ImColor(1.0f, 1.0f, 1.0f, 0.88f), US::S(1.4f));
    }
}

} // namespace Cubewright::UI
