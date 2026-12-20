// include/ui/settings/control.h
#pragma once

namespace Cubewright::UI {
class SettingPanel;

class CtrlSettings {
    friend class SettingPanel;
    static void Render();
};
} // namespace Cubewright::UI
