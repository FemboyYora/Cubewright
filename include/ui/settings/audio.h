// include/ui/settings/audio.h
#pragma once

namespace Cubewright::UI {
class SettingPanel;
class AudioSettings {
    friend class SettingPanel;
    static void Render();
};
} // namespace Cubewright::UI
