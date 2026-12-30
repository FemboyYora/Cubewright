// include/ui/edit/script_table.h
// 编辑模式-脚本页：列出当前场景scripts/目录下全部Lua脚本，支持查看文件信息、定位、打开与移至回收站。
#pragma once

namespace Cubewright::UI {

class ScriptTable {
public:
    // 渲染脚本页（一级列表 / 二级文件详情）
    static void Render();
    // 切换场景时重置选中与文件缓存
    static void ResetState();
};

} // namespace Cubewright::UI

using ScriptTable = Cubewright::UI::ScriptTable;
