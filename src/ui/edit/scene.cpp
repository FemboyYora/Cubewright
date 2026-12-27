// src/ui/edit/scene.cpp
// 编辑模式-场景页：显示场景列表与当前场景，支持保存、重置场景及相关确认弹窗与提示。
#include "pch.h"
#include "ui/widgets.h"
#include "ui/screens/loading.h"
#include "ui/edit/scene.h"
#include "utils/font_defines.h"
#include "loaders/model_initer.h"
#include "scenes/scene_library.h"
#include "prefabs/preset_registry.h"
#include "ui/panels/unsaved_dialog.h"

namespace Cubewright::UI {

namespace fs = std::filesystem;
// Toast状态（保存/重置成功提示）：用真实时间记录结束时刻，
// 避免编辑面板/场景页未渲染时无法扣减计时导致提示一直停留
static double s_ToastEndTime = 0.0;
static string s_ToastMsg;
static constexpr float kToastDuration = 2.5f;
static constexpr float kToastFade = 0.5f;

void ScenePanel::DrawToast() {
    const float remaining = static_cast<float>(s_ToastEndTime - ImGui::GetTime());
    if (remaining <= 0.0f) return;
    const float alpha = std::min(1.0f, remaining / kToastFade); // 末尾淡出
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetMainViewport()->GetCenter().x,
                                   ImGui::GetMainViewport()->GetCenter().y - US::S(180.0f)),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, US::S(20.0f, 12.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.10f, 0.30f, 0.16f, 0.92f * alpha));
    ImGui::Begin("##SceneToast", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextColored(ImVec4(0.55f, 1.0f, 0.65f, alpha), "%s", s_ToastMsg.c_str());
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

static void ShowToast(const string& msg) {
    s_ToastMsg = msg;
    s_ToastEndTime = ImGui::GetTime() + kToastDuration;
}

void ScenePanel::SaveCurrentScene() {
    auto* scene = Scenes::Library().Current();
    if (!scene) return;
    const string& dir = scene->GetSceneInfo().resourcePath;
    if (Prefabs::SaveSceneState(dir)) {
        std::cout << "保存场景完成: " << scene->GetID() << std::endl;
        ShowToast(L("edit.save_success"));
    }
}

// 每次求值语言键，避免运行时切换语言后标题仍是首次缓存值
static string ResetPopupTitle() { return L("edit.reset_confirm_title"); }

void ScenePanel::ClearCurrentScene() {
    // 只弹确认框，不在这里直接修改场景
    ImGui::OpenPopup(ResetPopupTitle().c_str());
}

// 执行真正重置：从已保存的.cwscene重新加载当前场景（丢弃未保存的运行时修改）
static void DoResetScene() {
    auto* scene = Scenes::Library().Current();
    if (!scene) return;
    // 场景管理器以“目录名”为key
    const string id = fs::path(scene->GetSceneInfo().resourcePath).filename().string();
    // 标记为已保存（避免退出弹窗拦截），然后按内存中已同步的存档重载场景
    Prefabs::MarkSceneDirty(false);
    LoadingScreen::RequestSwitch(id, false);
    ShowToast(L("edit.reset_success"));
}

void ScenePanel::Render() {
    ImGui::BeginChild(L("edit.tab.scene").c_str(), ImVec2(0, 0), true);
    
    // 场景预览区域
    ScenePreview();
    
    // 场景操作按钮
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    
    // 两个按钮平分一行
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2.0f;
    
    // 保存场景按钮
    if (WrappedButton((string(ICON_FA_SAVE " ") + L("edit.save_scene")).c_str(), ImVec2(buttonWidth, US::S(50.0f)))) {
        SaveCurrentScene();
    }
    
    // 重置场景按钮（红色警告色）
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.18f, 0.18f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.23f, 0.23f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.60f, 0.12f, 0.12f, 1.0f));
    if (WrappedButton((string(ICON_FA_TRASH " ") + L("edit.reset_scene")).c_str(), ImVec2(buttonWidth, US::S(50.0f)))) {
        ClearCurrentScene();
    }
    ImGui::PopStyleColor(3);

    // 重置确认弹窗
    ImGui::SetNextWindowSize(ImVec2(US::S(420.0f), 0.0f), ImGuiCond_Always); // 固定宽度、高度自适应
    if (ImGui::BeginPopupModal(ResetPopupTitle().c_str(), nullptr,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped("%s", L("edit.reset_confirm").c_str());
        ImGui::Spacing();
        const float w = ImGui::GetContentRegionAvail().x;
        if (WrappedButton(L("edit.cancel").c_str(), ImVec2(w, US::S(45.0f)))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.18f, 0.18f, 0.95f));
        if (WrappedButton((string(ICON_FA_TRASH " ") + L("edit.reset_scene")).c_str(), ImVec2(w, US::S(45.0f)))) {
            ImGui::CloseCurrentPopup();
            DoResetScene();
        }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }

    // 场景切换
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    
    ImGui::Text(L("edit.switch_scene").c_str());
    
    // 获取所有可用场景
    const auto& allScenes = Scenes::Library().All();
    auto* currentScene = Scenes::Library().Current();

    // 按当前面板可用宽度自动换行排布，保证所有场景按钮都能显示。
    const float availWidth = std::max(ImGui::GetContentRegionAvail().x, US::S(60.0f));
    const float itemSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float buttonHeight = US::S(50.0f);
    const float horizontalPadding = ImGui::GetStyle().FramePadding.x * 2.0f;
    bool rowHasButton = false;
    float rowWidth = 0.0f;

    for (const auto& [sceneID, scene] : allScenes) {
        if (!scene) continue;
        const bool isCurrent = (scene == currentScene);

        // 按钮宽度按标题文字计算，但不超过面板可用宽度；文字过长时至少占满一行
        const string& label = scene->GetName();
        const float desired = ImGui::CalcTextSize(label.c_str()).x + horizontalPadding + US::S(18.0f);
        const float buttonWidth = std::clamp(desired, US::S(64.0f), availWidth);

        // 剩余宽度放不下时换行（第一行不需要SameLine）
        if (rowHasButton && rowWidth + itemSpacing + buttonWidth > availWidth + 0.5f) {
            rowHasButton = false;
            rowWidth = 0.0f;
        }
        if (rowHasButton) {
            ImGui::SameLine();
            rowWidth += itemSpacing + buttonWidth;
        } else {
            rowWidth = buttonWidth;
            rowHasButton = true;
        }

        ImGui::PushID(sceneID.c_str());
        if (isCurrent) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.26f, 0.59f, 0.98f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(label.c_str(), ImVec2(buttonWidth, buttonHeight))) {
            if (!isCurrent) {
                // 非主菜单发起：主循环会显示全屏深色加载画面
                UnsavedDialog::RequestSwitch(sceneID);
            }
        }
        if (isCurrent) ImGui::PopStyleColor(2);

        // 添加工具提示显示场景ID（当前场景按钮额外标明）
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::Text("ID: %s%s", sceneID.c_str(), isCurrent ? " (当前场景)" : "");
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }

    ImGui::EndChild();
}

void ScenePanel::ScenePreview() {
    // 场景预览标题
    ImGui::Text(L("edit.scene_preview").c_str());
    ImGui::Spacing();
    
    // 预览区域
    const float previewHeight = ImGui::GetContentRegionAvail().y * 0.4f;
    ImVec2 previewSize(ImGui::GetContentRegionAvail().x, previewHeight);
    
    // 创建预览区域
    ImGui::BeginChild("ScenePreview", previewSize, true, ImGuiWindowFlags_NoScrollbar);
    
    // 这里应该是实际的场景预览渲染，暂时用占位符代替
    ImVec2 p_min = ImGui::GetWindowPos();
    ImVec2 p_max = ImVec2(p_min.x + previewSize.x, p_min.y + previewSize.y);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(p_min, p_max, IM_COL32(30, 30, 35, 255));
    
    // 网格线
    const float gridSize = US::S(20.0f);
    for (float x = p_min.x; x <= p_max.x; x += gridSize) {
        draw_list->AddLine(ImVec2(x, p_min.y), ImVec2(x, p_max.y), IM_COL32(50, 50, 55, 255));
    }
    for (float y = p_min.y; y <= p_max.y; y += gridSize) {
        draw_list->AddLine(ImVec2(p_min.x, y), ImVec2(p_max.x, y), IM_COL32(50, 50, 55, 255));
    }
    
    // 场景名称居中显示
    const char* sceneName = Scenes::Library().Current()->GetName().c_str();
    ImVec2 textSize = ImGui::CalcTextSize(sceneName);
    ImVec2 textPos = ImVec2((p_min.x + p_max.x - textSize.x) * 0.5f, (p_min.y + p_max.y - textSize.y) * 0.5f);
    draw_list->AddText(textPos, IM_COL32(200, 200, 200, 255), sceneName);
    
    ImGui::EndChild();
}
}   // namespace UI
