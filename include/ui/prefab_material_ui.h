// include/ui/prefab_material_ui.h
// 共享UI：几何体预制体材质预设与细节参数控件、光源衰减/聚光参数控件。
// 同时供预设库右侧参数区与编辑面板-预制体详情页复用，保证两处编辑项一致。
#pragma once
#include <algorithm>
#include <cmath>
#include "prefabs/preset_registry.h"
#include "resources/lang.h"

namespace Cubewright::UI::PrefabUI {

// 应用材质快速预设（0无/默认1金属2玻璃3毛绒4清漆5镜面6哑光）
inline void ApplyMaterialPreset(Prefabs::PresetParams& p, int which) {
    // 先恢复为默认基础材质，再按预设覆盖（"无"即回到默认值）
    p.metallic = 0.0f;
    p.roughness = 0.24f;
    p.specular = 0.5f;
    p.transmission = 0.0f;
    p.ior = 1.5f;
    p.clearcoat = 0.0f;
    p.sheen = 0.0f;
    p.fur = 0.0f;
    switch (which) {
        case 0: // 无（默认基础材质）
            break;
        case 1: // 金属
            p.metallic = 1.0f; p.roughness = 0.24f; p.specular = 0.85f;
            break;
        case 2: // 玻璃
            p.metallic = 0.0f; p.roughness = 0.035f; p.specular = 1.0f;
            p.transmission = 0.88f; p.ior = 1.5f;
            break;
        case 3: // 毛绒
            p.metallic = 0.0f; p.roughness = 0.95f; p.specular = 0.05f;
            p.sheen = 1.0f; p.fur = 0.85f;
            break;
        case 4: // 清漆
            p.metallic = 0.0f; p.roughness = 0.10f; p.specular = 0.7f;
            p.clearcoat = 1.0f;
            break;
        case 5: // 镜面
            p.metallic = 1.0f; p.roughness = 0.025f; p.specular = 1.0f;
            break;
        case 6: // 哑光
            p.metallic = 0.0f; p.roughness = 0.9f; p.specular = 0.12f;
            break;
        default: break;
    }
}

// 单行参数控件（须在已设置的2列表格内调用）：左侧滑条（列0固定宽度，适当缩短）、右侧文字标签（列1）。
inline bool LabeledSliderRow(const char* label, const char* id, float* value,
                             float minV, float maxV, const char* fmt) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::SetNextItemWidth(-1.0f);
    const bool changed = ImGui::SliderFloat(id, value, minV, maxV, fmt);
    ImGui::TableSetColumnIndex(1);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    return changed;
}

// 计算一组标签中最宽文本宽度（用于表格标签列宽）
inline float MaxLabelWidth(const char* const* keys, int count) {
    float w = 0.0f;
    for (int i = 0; i < count; ++i) {
        w = std::max(w, ImGui::CalcTextSize(L(keys[i]).c_str()).x);
    }
    return w;
}

// 几何体材质参数：快速预设按钮+细节滑条（金属度/粗糙度/反射/透光/折射率/清漆/绒面/毛绒）
inline bool DrawPrimitiveMaterialControls(Prefabs::PresetParams& p) {
    bool changed = false;
    const char* presetKeys[7] = {
        "preset.mat_none", "preset.mat_metal", "preset.mat_glass",
        "preset.mat_fur", "preset.mat_clearcoat", "preset.mat_mirror", "preset.mat_matte"
    };
    const float avail = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const int perRow = 4;
    const float btnW = std::max(1.0f, (avail - spacing * (perRow - 1)) / perRow);
    for (int i = 0; i < 7; ++i) {
        if (i % perRow == 0) {
            if (i > 0) ImGui::Spacing();
        } else {
            ImGui::SameLine();
        }
        ImGui::PushID(1000 + i);
        if (ImGui::Button(L(presetKeys[i]).c_str(), ImVec2(btnW, 0.0f))) {
            ApplyMaterialPreset(p, i);
            changed = true;
        }
        ImGui::PopID();
    }
    ImGui::Spacing();

    // 左侧标签列宽度取全部标签中最宽者，保证滑条起点对齐且标签完整可见
    const char* labelKeys[8] = {
        "preset.metallic", "preset.roughness", "preset.reflectivity", "preset.transmission",
        "preset.ior", "preset.clearcoat", "preset.sheen", "preset.fur"
    };
    const float labelW = std::min(MaxLabelWidth(labelKeys, 8) + spacing,
                                  std::max(spacing, avail * 0.48f));
    // 滑条占据左侧约一半宽度并适当缩短，文字标签放在右侧；两列之间留出明显间距
    const float cellPadX = spacing * 0.85f;
    const float sliderW = std::max(60.0f, std::min(avail * 0.52f, avail - labelW - spacing - cellPadX * 2.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(cellPadX, ImGui::GetStyle().ItemSpacing.y * 0.45f));
    if (ImGui::BeginTable("##MatSliderTable", 2, ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("ctl", ImGuiTableColumnFlags_WidthFixed, sliderW);
        ImGui::TableSetupColumn("lbl", ImGuiTableColumnFlags_WidthStretch);
        if (LabeledSliderRow(L("preset.metallic").c_str(), "##Metallic", &p.metallic, 0.0f, 1.0f, "%.2f")) changed = true;
        if (LabeledSliderRow(L("preset.roughness").c_str(), "##Roughness", &p.roughness, 0.02f, 1.0f, "%.3f")) changed = true;
        if (LabeledSliderRow(L("preset.reflectivity").c_str(), "##Reflectivity", &p.specular, 0.0f, 1.0f, "%.2f")) changed = true;
        if (LabeledSliderRow(L("preset.transmission").c_str(), "##Transmission", &p.transmission, 0.0f, 1.0f, "%.2f")) changed = true;
        if (LabeledSliderRow(L("preset.ior").c_str(), "##Ior", &p.ior, 1.0f, 2.5f, "%.2f")) changed = true;
        if (LabeledSliderRow(L("preset.clearcoat").c_str(), "##Clearcoat", &p.clearcoat, 0.0f, 1.0f, "%.2f")) changed = true;
        if (LabeledSliderRow(L("preset.sheen").c_str(), "##Sheen", &p.sheen, 0.0f, 1.0f, "%.2f")) changed = true;
        if (LabeledSliderRow(L("preset.fur").c_str(), "##Fur", &p.fur, 0.0f, 1.0f, "%.2f")) changed = true;
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    return changed;
}

// 光源衰减系数与聚光锥角（点光/聚光按类型显示对应项）
inline bool DrawLightExtraControls(Prefabs::PresetParams& p, Prefabs::PresetType type) {
    bool changed = false;
    if (type == Prefabs::PresetType::PointLight || type == Prefabs::PresetType::SpotLight) {
        float att[3] = {p.lightConstant, p.lightLinear, p.lightQuadratic};
        ImGui::TextUnformatted(L("preset.light_attenuation").c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragFloat3("##LightAttenuation", att, 0.005f, 0.0f, 100.0f, "%.3f")) {
            p.lightConstant = std::max(att[0], 0.0f);
            p.lightLinear = std::max(att[1], 0.0f);
            p.lightQuadratic = std::max(att[2], 0.0f);
            changed = true;
        }
    }
    if (type == Prefabs::PresetType::SpotLight) {
        const char* keys[2] = {"preset.light_spot_inner", "preset.light_spot_outer"};
        const float avail = ImGui::GetContentRegionAvail().x;
        const float labelW = std::min(MaxLabelWidth(keys, 2) + ImGui::GetStyle().ItemSpacing.x,
                                      std::max(ImGui::GetStyle().ItemSpacing.x, avail * 0.5f));
        const float cellPadX = ImGui::GetStyle().ItemSpacing.x * 0.85f;
        const float sliderW = std::max(60.0f, std::min(avail * 0.52f, avail - labelW - ImGui::GetStyle().ItemSpacing.x - cellPadX * 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(cellPadX, ImGui::GetStyle().ItemSpacing.y * 0.45f));
        if (ImGui::BeginTable("##SpotSliderTable", 2, ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("ctl", ImGuiTableColumnFlags_WidthFixed, sliderW);
            ImGui::TableSetupColumn("lbl", ImGuiTableColumnFlags_WidthStretch);
            if (LabeledSliderRow(L(keys[0]).c_str(), "##SpotInner", &p.spotCutOff, 1.0f, 89.0f, "%.1f")) changed = true;
            if (LabeledSliderRow(L(keys[1]).c_str(), "##SpotOuter", &p.spotOuterCutOff, 1.0f, 89.5f, "%.1f")) changed = true;
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
        if (p.spotOuterCutOff < p.spotCutOff) p.spotOuterCutOff = p.spotCutOff;
    }
    return changed;
}

} // namespace Cubewright::UI::PrefabUI
