// include/ui/overlays/player_hud.h
// 玩家模式叠加层：左上角显示模式/视角提示，第一人称时在屏幕中心绘制准星。
#pragma once

namespace Cubewright::UI {

class PlayerHud {
public:
    // 每帧在场景渲染之后调用；未处于玩家模式时自动跳过
    static void Render();
};

} // namespace Cubewright::UI
