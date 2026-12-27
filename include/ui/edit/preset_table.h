// include/ui/edit/preset_table.h
#pragma once

namespace Cubewright::UI {
class PresetTable {
public:
    static void Render(Camera* camera);
    // 选中并跳转到指定预制体实例详情（鼠标点选用）
    static void SelectInstance(size_t index);
    // 清空预制体详情选中状态（实例列表被外部修改后调用）
    static void ResetSelection();
    // 当前选中的预制体实例下标（-1表示未选中；三维视口高亮线框用）
    static int SelectedIndex();
};
} // namespace Cubewright::UI

using PresetTable = Cubewright::UI::PresetTable;
