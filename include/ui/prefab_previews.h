// include/ui/prefab_previews.h
// 预制体预览图纹理：几何体（立方体/球体/三棱锥）与光源（方向/聚光/点/面光）。
// 预设库卡片与编辑面板-预制体列表卡片/详情页共用；按资源文件懒加载并缓存。
#pragma once
#include "prefabs/preset_registry.h"

namespace Cubewright::UI::PrefabPreviews {

// 按 AllPresets() 下标返回 ImGui 纹理ID（含自定义模型缩略图）；未找到返回 0
unsigned long long ImGuiTextureIdForPreset(int presetIndex);
// 按已放置实例类型返回 ImGui 纹理ID（几何/光源/自定义模型）；缺失返回 0
unsigned long long ImGuiTextureIdForInstance(const Prefabs::PlacedInstance& inst);
// 清除已加载的预览纹理（场景清理/退出时可选调用）
void ResetCache();

} // namespace Cubewright::UI::PrefabPreviews
