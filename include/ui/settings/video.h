// include/ui/settings/video.h
#pragma once

namespace Cubewright::UI {
class SettingPanel;

class VideoSettings {
    friend class SettingPanel;
    static void Render();
};
} // namespace Cubewright::UI
