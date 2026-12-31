// src/ui/edit/preset_table.cpp
// 编辑模式-预制体实例列表：显示已放置实例、支持选中/编辑参数与删除。
#include "pch.h"
#include "ui/edit/preset_table.h"
#include "ui/edit/model_table.h"
#include "ui/theme.h"
#include "ui/widgets.h"
#include "utils/font_defines.h"
#include "prefabs/preset_registry.h"
#include "ui/prefab_material_ui.h"
#include "ui/prefab_previews.h"
#include "utils/graphic_drawing.inl"
#include "utils/paths.h"
#include "utils/defines.h"
#include "resources/model.h"

namespace Cubewright {
    extern bool RT_INTERACTIVE_EDIT; // 拖动几何预制体变换时通知路径追踪跳过BVH重建防抖
}

namespace Cubewright::UI {

// 与model_table.cpp的卡片间距常量保持一致
constexpr float CARD_SPACING_X = 8.0f;
constexpr float CARD_SPACING_Y = 12.0f;

static int s_SelectedIndex = -1; // -1=列表页，>=0=二级详情页

// 等比例联动拖拽（与预设库面板一致）
static void LockedDrag3(const char* id, vec3& v, float speed, float min, float max,
                        const char* fmt, bool lock) {
    vec3 before = v;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::DragFloat3(id, &v.x, speed, min, max, fmt)) {
        if (lock) {
            for (int i = 0; i < 3; ++i) {
                if (std::fabs(v[i] - before[i]) > 1e-6f) {
                    float ref = std::fabs(before[i]) > 1e-6f ? before[i] : v[i];
                    if (std::fabs(ref) > 1e-6f) {
                        float ratio = v[i] / ref;
                        for (int j = 0; j < 3; ++j) if (j != i) v[j] = before[j] * ratio;
                    }
                    break;
                }
            }
        }
    }
}

// 预制体卡片：样式与CMTP::ModelCard完全一致（圆角背景/预览框/名字底衬/截断/间距）
static void PresetInstanceCard(const Prefabs::PlacedInstance& inst, int index, float width, float height) {
    const bool isSelected = (s_SelectedIndex == index);
    ImGui::PushID(index);

    ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 card_size(width, height);

    // 添加垂直间距（与ModelCard一致）
    ImGui::Dummy(US::S(0.0f, CARD_SPACING_Y / 4));
    p = ImGui::GetCursorScreenPos();

    // 不可见按钮（覆盖整个卡片区域）
    if (ImGui::InvisibleButton("##card", card_size)) {
        s_SelectedIndex = index;
        CMTP::ClearSelection(); // 同一时刻只高亮一个选中对象
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = US::S(12.0f);
    const ImU32 bgColor = isSelected ? Theme::CardSelectedFill() : Theme::CardBg();
    Utils::AddRectFilledRounded(dl, p, ImVec2(p.x + card_size.x, p.y + card_size.y), bgColor, rounding);
    if (isSelected) {
        Utils::AddRectRounded(dl, p, ImVec2(p.x + card_size.x, p.y + card_size.y), Theme::CardSelectedBorder(), rounding, US::S(2.0f));
    }
    if (ImGui::IsItemHovered()) {
        Utils::AddRectFilledRounded(dl, p, ImVec2(p.x + card_size.x, p.y + card_size.y), Theme::CardHover(), rounding);
    }

    // 预览图区域（与ModelCard相同的方框位置/尺寸）
    const float imageSize = std::min(width * 0.8f, height * 0.6f);
    const float imageX = p.x + (width - imageSize) * 0.5f;
    const float imageY = p.y + US::S(15.0f);
    const float imgPad = US::S(5.0f);
    Utils::AddRectFilledRounded(dl,
        ImVec2(imageX - imgPad, imageY - imgPad),
        ImVec2(imageX + imageSize + imgPad, imageY + imageSize + imgPad),
        Theme::PreviewBg(), US::S(6.0f));
    // 预览图：优先使用几何体/光源的绘制预览图，自定义模型回退到旧版方块图标
    const unsigned long long previewId = PrefabPreviews::ImGuiTextureIdForInstance(inst);
    const ImVec2 center(imageX + imageSize * 0.5f, imageY + imageSize * 0.5f);
    if (previewId != 0) {
        dl->AddImageRounded((ImTextureID)(intptr_t)previewId,
            ImVec2(imageX, imageY), ImVec2(imageX + imageSize, imageY + imageSize),
            ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, US::S(6.0f));
    } else {
        const bool isLight = inst.handle.type != Prefabs::PresetType::Primitive &&
                             inst.handle.type != Prefabs::PresetType::CustomModel;
        const float ic = imageSize * 0.24f;
        if (isLight) dl->AddCircleFilled(center, ic, ImColor(Theme::TextGold()));
        else Utils::AddRectFilledRounded(dl,
                 ImVec2(center.x - ic, center.y - ic), ImVec2(center.x + ic, center.y + ic),
                 Theme::CardIcon(), US::S(4.0f));
    }

    // 名字处理：与ModelCard相同的截断逻辑，确保不超出卡片
    std::string displayName = inst.name;
    ImVec2 text_size = ImGui::CalcTextSize(displayName.c_str());
    const float maxTextWidth = width - US::S(20.0f);
    if (text_size.x > maxTextWidth) {
        int numChars = (int)displayName.length();
        while (numChars > 3 && ImGui::CalcTextSize((displayName.substr(0, numChars) + "...").c_str()).x > maxTextWidth) {
            numChars--;
        }
        displayName = displayName.substr(0, numChars) + "...";
        text_size = ImGui::CalcTextSize(displayName.c_str());
    }
    const float text_pos_x = p.x + (width - text_size.x) * 0.5f;
    const float text_pos_y = p.y + height - text_size.y - US::S(25.0f);
    const float txPad = US::S(8.0f), tyPad = US::S(5.0f);
    Utils::AddRectFilledRounded(dl,
        ImVec2(text_pos_x - txPad, text_pos_y - tyPad),
        ImVec2(text_pos_x + text_size.x + txPad, text_pos_y + text_size.y + tyPad),
        ImColor(0.12f, 0.12f, 0.14f, 0.9f), US::S(8.0f));
    dl->AddText(ImVec2(text_pos_x, text_pos_y),
        isSelected ? ImColor(0.9f, 0.9f, 1.0f, 1.0f) : ImColor(1.0f, 1.0f, 1.0f, 1.0f),
        displayName.c_str());

    // 更新光标位置并添加底部间距（与ModelCard一致）
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + height));
    ImGui::Dummy(US::S(0.0f, CARD_SPACING_Y / 4));
    ImGui::PopID();
}

// 一级界面：预制体列表（结构逐行复制自CMTP::RenderModelList）
static void DrawInstancesList() {
    const auto& instances = Prefabs::GetInstances();
    if (instances.empty()) {
        ImGui::TextDisabled("%s", L("edit.no_prefabs").c_str());
        return;
    }

    // 搜索+过滤（仅匹配预制体名称）
    static char searchFilter[128] = "";
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.7f);
    ImGui::InputTextWithHint("##Search", (string(ICON_FA_SEARCH " ") + L("edit.search_preset")).c_str(), searchFilter, IM_ARRAYSIZE(searchFilter));

    const string keyword = Utils::ToLower(string(searchFilter));
    std::vector<int> filtered;
    filtered.reserve(instances.size());
    for (int i = 0; i < (int)instances.size(); ++i) {
        if (keyword.empty() || Utils::ToLower(instances[i].name).find(keyword) != string::npos) {
            filtered.push_back(i);
        }
    }
    if (filtered.empty()) {
        ImGui::TextDisabled("%s", L("edit.no_preset_found").c_str());
        return;
    }

    ImGui::Text("%s", L("edit.available_presets").c_str());
    ImGui::Spacing();

    // 网格布局-使用表格确保正确的从左到右排列（与RenderModelList完全一致）
    if (ImGui::BeginChild("PresetInstanceGrid", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, US::S(CARD_SPACING_X, CARD_SPACING_Y));
        const int cols = CardGridColumns(ImGui::GetContentRegionAvail().x, 132.0f, 2, 8);
        if (ImGui::BeginTable("PresetInstances", cols,
                ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) {
            for (size_t i = 0; i < filtered.size(); i++) {
                if (i % static_cast<size_t>(cols) == 0) ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(static_cast<int>(i % static_cast<size_t>(cols)));

                const float cardWidth = ImGui::GetContentRegionAvail().x;
                const float cardHeight = cardWidth * 1.15f;
                PresetInstanceCard(instances[filtered[i]], filtered[i], cardWidth, cardHeight);
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild(); // 注意：与RenderModelList一样在if外无条件调用
}

static void DrawInstanceDetail(size_t index, Camera* camera) {
    auto& inst = Prefabs::GetInstances()[index];
    // 必须拷贝一份参数再编辑：若直接引用inst.params，UpdateInstance内部拿inst.params与
    // 传入参数比较时会变成“自己和自己比”，导致颜色/自发光等外观变更被误判为未变化而不下发。
    Prefabs::PresetParams p = inst.params;
    static bool lockScale = true, lockRot = true;

    // 顶部返回按钮（与模型列表一致）
    if (WrappedButton((string(ICON_FA_ARROW_LEFT " ") + L("edit.back_to_list")).c_str(),
                      US::S(180.0f, 50.0f))) {
        s_SelectedIndex = -1;
        return;
    }

    // 描述+打开文件夹：自定义模型指向模型所在目录，内置几何体/光源指向预设资源目录
    const auto& presets = Prefabs::AllPresets();
    const Prefabs::PresetEntry* presetEntry =
        (inst.presetIndex >= 0 && inst.presetIndex < static_cast<int>(presets.size()))
            ? &presets[inst.presetIndex] : nullptr;
    string prefabDesc;
    fs::path prefabFolder;
    if (inst.type == Prefabs::PresetType::CustomModel) {
        if (presetEntry) {
            prefabDesc = presetEntry->description;
            if (!presetEntry->modelPath.empty()) prefabFolder = fs::path(presetEntry->modelPath).parent_path();
        }
        if (prefabFolder.empty() && inst.handle.object) {
            if (auto* model = static_cast<Model*>(inst.handle.object)) {
                if (!model->GetPath().empty()) prefabFolder = fs::path(model->GetPath()).parent_path();
                if (prefabDesc.empty()) prefabDesc = model->GetDescription();
            }
        }
    } else if (inst.type == Prefabs::PresetType::Primitive) {
        prefabDesc = L("edit.prefab_desc_primitive");
        prefabFolder = fs::path(PREFAB_PATH);
    } else {
        prefabDesc = L("edit.prefab_desc_light");
        prefabFolder = fs::path(PREFAB_PATH);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 双栏布局：左侧预览（上）+ 名称（下）；右侧 ID/类型/描述/打开文件夹
    const float gap = US::S(12.0f);
    const float width = ImGui::GetContentRegionAvail().x;
    const float leftW = std::max(US::S(110.0f), (width - gap) * 0.46f);
    const float rightW = std::max(US::S(110.0f), width - gap - leftW);
    const float previewH = std::max(US::S(130.0f), leftW * 0.92f);
    const float nameH = US::S(56.0f);
    const float vGap = US::S(8.0f);

    ImGui::BeginGroup();
    ImGui::BeginChild("PresetPreview", ImVec2(leftW, previewH), false);
    if (inst.type == Prefabs::PresetType::Primitive || inst.type == Prefabs::PresetType::CustomModel) {
        CMTP::RenderPreviewFor(static_cast<Model*>(inst.handle.object));
    } else {
        // 光源：绘制对应类型的预览图（无模型实时预览）
        const unsigned long long previewId = PrefabPreviews::ImGuiTextureIdForInstance(inst);
        if (previewId != 0) {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float side = std::max(1.0f, std::min(avail.x, avail.y) * 0.86f);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const ImVec2 imgMin(p.x + (avail.x - side) * 0.5f, p.y + (avail.y - side) * 0.5f);
            ImGui::GetWindowDrawList()->AddImageRounded((ImTextureID)(intptr_t)previewId,
                imgMin, ImVec2(imgMin.x + side, imgMin.y + side),
                ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, US::S(8.0f));
        } else {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const string hint = L("edit.light_no_preview");
            const ImVec2 hintSize = ImGui::CalcTextSize(hint.c_str());
            ImGui::SetCursorPosY(std::max(0.0f, (avail.y - hintSize.y) * 0.5f));
            ImGui::SetCursorPosX(std::max(0.0f, (avail.x - hintSize.x) * 0.5f));
            ImGui::TextColored(Theme::TextMuted(), "%s", hint.c_str());
        }
    }
    ImGui::EndChild();
    ImGui::BeginChild("PresetNameBox", ImVec2(leftW, nameH), false);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float maxW = std::max(ws.x - US::S(20.0f), US::S(20.0f));
        const ImVec2 textSize = ImGui::CalcTextSize(inst.name.c_str(), nullptr, false, maxW);
        const float topY = wp.y + std::max((ws.y - textSize.y) * 0.5f, US::S(4.0f));
        DrawCenteredWrappedText(dl, inst.name.c_str(), wp.x + ws.x * 0.5f, topY, maxW,
                                ImGui::GetColorU32(Theme::Text()));
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginGroup();
    ImGui::BeginChild("PresetInfoBox", ImVec2(rightW, previewH + vGap + nameH), false);
    ImGui::PushStyleColor(ImGuiCol_Text, Theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextWrapped(L("edit.id").c_str(), inst.id.c_str());
    ImGui::TextWrapped(L("edit.type_label").c_str(), inst.typeName.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::TextDisabled("%s", L("edit.description_label").c_str());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextWrapped("%s", prefabDesc.empty() ? L("menu.no_description").c_str() : prefabDesc.c_str());
    ImGui::PopTextWrapPos();
    {
        std::error_code folderEc;
        if (!prefabFolder.empty() && fs::is_directory(prefabFolder, folderEc) && !folderEc) {
            const string openLabel = string(ICON_FA_FOLDER_OPEN " ") + L("edit.open_folder");
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());
            if (WrappedButton(openLabel.c_str(), ImVec2(ImGui::GetContentRegionAvail().x, US::S(42.0f)))) {
                if (!Paths::OpenDirectory(prefabFolder.generic_string())) {
                    std::cerr << "[PresetTable] 无法打开模型文件夹: " << prefabFolder.generic_string() << std::endl;
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", prefabFolder.generic_string().c_str());
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar();
        }
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    ImGui::Spacing();

    const float columnWidth = ImGui::GetContentRegionAvail().x * 0.7f;
    const auto undoSize = US::S(120.0f, 50.0f);
    const string idTag = inst.id;

    bool changed = false;
    p.absolutePos = true; // 编辑面板里改的是真实坐标

    // 位置（实时更新：拖动时每帧应用到场景）
    ImGui::Text(L("edit.position").c_str());
    ImGui::PushID(("Pos" + idTag).c_str());
    ImGui::SetNextItemWidth(columnWidth);
    if (ImGui::DragFloat3(("##PPos_" + idTag).c_str(), &p.position.x, 0.05f, -50.0f, 50.0f, "%.2f")) changed = true;
    if (ImGui::IsItemActive() && (inst.type == Prefabs::PresetType::Primitive || inst.type == Prefabs::PresetType::CustomModel))
        RT_INTERACTIVE_EDIT = true; // 几何体拖动中：路径追踪跳过防抖，立即重建几何跟手
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_UNDO, undoSize)) { p.position = inst.initialParams.position; changed = true; }
    ImGui::PopID();

    // 旋转
    ImGui::Text(L("edit.rotation").c_str());
    ImGui::SameLine(); ImGui::Checkbox(L("edit.lock_axes").c_str(), &lockRot);
    ImGui::PushID(("Rot" + idTag).c_str());
    ImGui::SetNextItemWidth(columnWidth);
    if (lockRot) {
        vec3 before = p.rotation;
        if (ImGui::DragFloat3(("##PRot_" + idTag).c_str(), &p.rotation.x, 1.0f, -180.0f, 180.0f, "%.0f\xC2\xB0")) {
            for (int i = 0; i < 3; ++i) if (std::fabs(p.rotation[i] - before[i]) > 1e-6f) {
                float ref = std::fabs(before[i]) > 1e-6f ? before[i] : p.rotation[i];
                if (std::fabs(ref) > 1e-6f) { float r = p.rotation[i] / ref; for (int j = 0; j < 3; ++j) if (j != i) p.rotation[j] = before[j] * r; }
                break;
            }
            changed = true;
        }
    } else {
        if (ImGui::DragFloat3(("##PRot_" + idTag).c_str(), &p.rotation.x, 1.0f, -180.0f, 180.0f, "%.0f\xC2\xB0")) changed = true;
    }
    if (ImGui::IsItemActive() && (inst.type == Prefabs::PresetType::Primitive || inst.type == Prefabs::PresetType::CustomModel))
        RT_INTERACTIVE_EDIT = true;
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_UNDO, undoSize)) { p.rotation = inst.initialParams.rotation; changed = true; }
    ImGui::PopID();

    // 缩放
    ImGui::Text(L("edit.scale").c_str());
    ImGui::SameLine(); ImGui::Checkbox(L("edit.lock_ratio").c_str(), &lockScale);
    ImGui::PushID(("Scl" + idTag).c_str());
    ImGui::SetNextItemWidth(columnWidth);
    if (lockScale) {
        vec3 before = p.scale;
        if (ImGui::DragFloat3(("##PScl_" + idTag).c_str(), &p.scale.x, 0.01f, 0.01f, 10.0f, "%.2f")) {
            for (int i = 0; i < 3; ++i) if (std::fabs(p.scale[i] - before[i]) > 1e-6f) {
                float ref = std::fabs(before[i]) > 1e-6f ? before[i] : p.scale[i];
                if (std::fabs(ref) > 1e-6f) { float r = p.scale[i] / ref; for (int j = 0; j < 3; ++j) if (j != i) p.scale[j] = before[j] * r; }
                break;
            }
            changed = true;
        }
    } else {
        if (ImGui::DragFloat3(("##PScl_" + idTag).c_str(), &p.scale.x, 0.01f, 0.01f, 10.0f, "%.2f")) changed = true;
    }
    if (ImGui::IsItemActive() && (inst.type == Prefabs::PresetType::Primitive || inst.type == Prefabs::PresetType::CustomModel))
        RT_INTERACTIVE_EDIT = true;
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_UNDO, undoSize)) { p.scale = inst.initialParams.scale; changed = true; }
    ImGui::PopID();

    // 颜色与材质（实时更新）
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text(L("edit.base_color").c_str());
    ImGui::SetNextItemWidth(-1);
    ImGui::ColorEdit4("##p_color", &p.baseColor.x, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_DisplayRGB);
    if (ImGui::IsItemEdited()) changed = true;
    ImGui::Text(L("edit.emission").c_str());
    ImGui::SetNextItemWidth(-1);
    ImGui::ColorEdit3("##p_emit", &p.emission.x);
    if (ImGui::IsItemEdited()) changed = true;
    ImGui::SliderFloat(L("edit.emission_strength").c_str(), &p.emissionStrength, 0.0f, 5.0f, "%.1f");
    if (ImGui::IsItemEdited()) changed = true;
    if (inst.type == Prefabs::PresetType::Primitive) {
        // 几何体材质：快速预设（金属/玻璃/毛绒/清漆/镜面/哑光）+反射/折射/透光等细节滑条
        ImGui::Spacing();
        ImGui::Separator();
        if (ImGui::CollapsingHeader(L("preset.material_title").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            if (PrefabUI::DrawPrimitiveMaterialControls(p)) changed = true;
        }
    }
    if (inst.type != Prefabs::PresetType::Primitive && inst.type != Prefabs::PresetType::CustomModel) {
        ImGui::SliderFloat(L("edit.light_intensity").c_str(), &p.intensity, 10.0f, 500.0f, "%.1f");
        if (ImGui::IsItemEdited()) changed = true;
        if (inst.type == Prefabs::PresetType::AreaLight) {
            ImGui::DragFloat2("面光半宽/半高", &p.lightSize.x, 0.1f, 0.1f, 10.0f, "%.1f");
            if (ImGui::IsItemEdited()) changed = true;
        }
        if (PrefabUI::DrawLightExtraControls(p, inst.type)) changed = true;
    }
    if (changed) Prefabs::UpdateInstance(index, p); // 参数改动实时生效（拖动时每帧应用）

    // 角色预制体：复用模型详情的“骨骼动画与表情”控件（有动画或morph时才显示）
    if (inst.type == Prefabs::PresetType::CustomModel && inst.handle.object) {
        if (auto* model = static_cast<Model*>(inst.handle.object)) {
            CMTP::AnimationCtrls(model);
        }
    }

    // 操作按钮组：两列布局（一行两个按钮）
    ImGui::Spacing();
    ImGui::Separator();
    const float rowGap = US::S(10.0f);
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - rowGap) * 0.5f;
    const ImVec2 buttonSize(buttonWidth, US::S(50.0f));
    // 第一行：传送实例至相机位置 | 传送相机至实例位置
    if (WrappedButton((string(ICON_FA_ARROW_RIGHT " ") + L("edit.teleport_instance")).c_str(), buttonSize)) {
        Prefabs::TeleportInstanceToCamera(index, camera);
    }
    ImGui::SameLine(0.0f, rowGap);
    if (WrappedButton((string(ICON_FA_ARROW_LEFT " ") + L("edit.teleport_camera_instance")).c_str(), buttonSize)) {
        Prefabs::TeleportCameraToInstance(index, camera);
    }
    // 第二行：删除 | 克隆
    if (WrappedButton((string(ICON_FA_TRASH " ") + L("edit.delete_instance")).c_str(), buttonSize)) {
        Prefabs::DeleteInstance(index);
        s_SelectedIndex = -1;
        return;
    }
    ImGui::SameLine(0.0f, rowGap);
    if (WrappedButton((string(ICON_FA_CLONE " ") + L("edit.clone_instance")).c_str(), buttonSize)) {
        Prefabs::CloneInstance(index);
    }
}

void PresetTable::SelectInstance(size_t index) {
    if (index < Prefabs::GetInstances().size()) {
        s_SelectedIndex = (int)index;
        CMTP::ClearSelection(); // 同一时刻只高亮一个选中对象
    }
}

void PresetTable::ResetSelection() {
    s_SelectedIndex = -1;
}

int PresetTable::SelectedIndex() {
    return s_SelectedIndex;
}

void PresetTable::Render(Camera* camera) {
    // 与CMTP::Render一致的外层容器（带边框），保持两个列表外观统一
    ImGui::BeginChild("PresetTableContainer", ImVec2(0, 0), true);
    if (s_SelectedIndex >= (int)Prefabs::GetInstances().size()) s_SelectedIndex = -1;
    // 防御：若选中细节的实例记录被外部改动/清空，自动退回列表，避免访问无效对象
    if (s_SelectedIndex >= 0) {
        const auto& inst = Prefabs::GetInstances()[(size_t)s_SelectedIndex];
        const bool isModel = inst.type == Prefabs::PresetType::Primitive ||
                             inst.type == Prefabs::PresetType::CustomModel;
        if (isModel && !inst.handle.object) s_SelectedIndex = -1;
    }
    if (s_SelectedIndex < 0) DrawInstancesList();
    else DrawInstanceDetail((size_t)s_SelectedIndex, camera);
    ImGui::EndChild();
}

}  // namespace Cubewright::UI
