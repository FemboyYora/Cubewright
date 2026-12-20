// include/ui/edit/preset_table.h
#pragma once

namespace Cubewright::UI {
class PresetTable {
public:
    static void Render(Camera* camera);
    // 选中并跳转到指定预制体实例详情（鼠标点选用）
    static void SelectInstance(size_t index);
};
} // namespace Cubewright::UI

using PresetTable = Cubewright::UI::PresetTable;
