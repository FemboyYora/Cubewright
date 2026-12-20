// include/ui/settings/about_section.h
#pragma once

namespace Cubewright::UI {
class SettingPanel;

class AboutSection {
    friend class SettingPanel;
    static void Render();
};
} // namespace Cubewright::UI
