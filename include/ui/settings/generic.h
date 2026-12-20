// include/ui/settings/generic.h
#pragma once

namespace Cubewright::UI {
class SettingPanel;

class GenericSettings {
    friend class SettingPanel;
    static void Render();
};
} // namespace Cubewright::UI
