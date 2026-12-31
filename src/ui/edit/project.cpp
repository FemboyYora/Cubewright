// src/ui/edit/project.cpp
// 编辑模式-场景页：显示场景列表与当前场景，支持保存、重置场景及相关确认弹窗与提示。
#include "pch.h"
#include "ui/widgets.h"
#include "ui/theme.h"
#include "graphics/vk.h"
#include "loaders/image.h"
#include "loaders/texture.h"
#include "ui/screens/loading.h"
#include "ui/edit/project.h"
#include "utils/font_defines.h"
#include "loaders/model_initer.h"
#include "projects/project_library.h"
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

// 场景预览图缓存：按当前场景的meta.preview（通常为preview.png）加载
TexturePtr s_ProjectPreviewTex;
string s_ProjectPreviewKey;
int s_ProjectPreviewW = 0, s_ProjectPreviewH = 0;

void EnsureProjectPreviewTexture(const string& projectDir, const string& previewRel) {
    string rel = previewRel.empty() ? string("preview.png") : previewRel;
    fs::path path = fs::path(projectDir) / rel;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) {
        const fs::path fallback = fs::path(projectDir) / "preview.png";
        if (fs::is_regular_file(fallback, ec) && !ec) path = fallback;
    }
    const string key = path.generic_string();
    if (key == s_ProjectPreviewKey) return;
    s_ProjectPreviewKey = key;
    s_ProjectPreviewTex.reset();
    s_ProjectPreviewW = s_ProjectPreviewH = 0;
    if (!fs::is_regular_file(path, ec) || ec) return;
    try {
        ImagePtr data = IL::Load(path.string());
        if (!data || !data->data || data->width <= 0 || data->height <= 0) return;
        s_ProjectPreviewTex = TL::CreateFromData(data, path.string(), "ui_edit_project_preview");
        s_ProjectPreviewW = data->width;
        s_ProjectPreviewH = data->height;
    } catch (const std::exception& e) {
        std::cerr << "[ProjectPanel] 读取场景预览失败: " << e.what() << std::endl;
        s_ProjectPreviewTex.reset();
        s_ProjectPreviewW = s_ProjectPreviewH = 0;
    }
}

void ProjectPanel::DrawToast() {
    const float remaining = static_cast<float>(s_ToastEndTime - ImGui::GetTime());
    if (remaining <= 0.0f) return;
    const float alpha = std::min(1.0f, remaining / kToastFade); // 末尾淡出
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetMainViewport()->GetCenter().x,
                                   ImGui::GetMainViewport()->GetCenter().y - US::S(180.0f)),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, US::S(20.0f, 12.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.10f, 0.30f, 0.16f, 0.92f * alpha));
    ImGui::Begin("##ProjectToast", nullptr,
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

void ProjectPanel::SaveCurrentProject() {
    auto* project = Projects::Library().Current();
    if (!project) return;
    const string& dir = project->GetProjectInfo().resourcePath;
    if (Prefabs::SaveProjectState(dir)) {
        std::cout << "保存项目完成: " << project->GetID() << std::endl;
        ShowToast(L("edit.save_success"));
    }
}

// 每次求值语言键，避免运行时切换语言后标题仍是首次缓存值
static string ResetPopupTitle() { return L("edit.reset_confirm_title"); }

void ProjectPanel::ClearCurrentProject() {
    // 只弹确认框，不在这里直接修改场景
    ImGui::OpenPopup(ResetPopupTitle().c_str());
}

// 执行真正重置：从已保存的.cwproj重新加载当前项目（丢弃未保存的运行时修改）
static void DoResetProject() {
    auto* project = Projects::Library().Current();
    if (!project) return;
    // 场景管理器以“目录名”为key
    const string id = fs::path(project->GetProjectInfo().resourcePath).filename().string();
    // 标记为已保存（避免退出弹窗拦截），然后按内存中已同步的存档重载场景
    Prefabs::MarkProjectDirty(false);
    LoadingScreen::RequestSwitch(id, false);
    ShowToast(L("edit.reset_success"));
}

void ProjectPanel::Render() {
    ImGui::BeginChild(L("edit.tab.project").c_str(), ImVec2(0, 0), true);
    
    // 场景预览区域
    ProjectPreview();
    
    // 场景操作按钮
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    
    // 两个按钮平分一行
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2.0f;
    
    // 保存场景按钮
    if (WrappedButton((string(ICON_FA_SAVE " ") + L("edit.save_project")).c_str(), ImVec2(buttonWidth, US::S(50.0f)))) {
        SaveCurrentProject();
    }
    
    // 重置场景按钮（红色警告色）
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.18f, 0.18f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.23f, 0.23f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.60f, 0.12f, 0.12f, 1.0f));
    if (WrappedButton((string(ICON_FA_TRASH " ") + L("edit.reset_project")).c_str(), ImVec2(buttonWidth, US::S(50.0f)))) {
        ClearCurrentProject();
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
        if (WrappedButton((string(ICON_FA_TRASH " ") + L("edit.reset_project")).c_str(), ImVec2(w, US::S(45.0f)))) {
            ImGui::CloseCurrentPopup();
            DoResetProject();
        }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }

    // 场景切换
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    
    ImGui::Text(L("edit.switch_project").c_str());
    
    // 获取所有可用场景
    const auto& allProjects = Projects::Library().All();
    auto* currentProject = Projects::Library().Current();

    // 按当前面板可用宽度自动换行排布，保证所有场景按钮都能显示。
    const float availWidth = std::max(ImGui::GetContentRegionAvail().x, US::S(60.0f));
    const float itemSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float buttonHeight = US::S(50.0f);
    const float horizontalPadding = ImGui::GetStyle().FramePadding.x * 2.0f;
    bool rowHasButton = false;
    float rowWidth = 0.0f;

    for (const auto& [projectID, project] : allProjects) {
        if (!project) continue;
        const bool isCurrent = (project == currentProject);

        // 按钮宽度按标题文字计算，但不超过面板可用宽度；文字过长时至少占满一行
        const string& label = project->GetName();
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

        ImGui::PushID(projectID.c_str());
        if (isCurrent) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.26f, 0.59f, 0.98f, 0.8f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(label.c_str(), ImVec2(buttonWidth, buttonHeight))) {
            if (!isCurrent) {
                // 非主菜单发起：主循环会显示全屏深色加载画面
                UnsavedDialog::RequestSwitch(projectID);
            }
        }
        if (isCurrent) ImGui::PopStyleColor(2);

        // 添加工具提示显示场景ID（当前场景按钮额外标明）
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::Text("ID: %s%s", projectID.c_str(), isCurrent ? " (当前场景)" : "");
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }

    ImGui::EndChild();
}

void ProjectPanel::ProjectPreview() {
    // 场景预览标题
    ImGui::Text(L("edit.project_preview").c_str());
    ImGui::Spacing();

    auto* project = Projects::Library().Current();
    if (!project) return;
    const auto& info = project->GetProjectInfo();
    EnsureProjectPreviewTexture(info.resourcePath, info.previewImage);

    // 预览区域（随加宽后的编辑面板自动放大）
    const float previewHeight = std::max(US::S(150.0f), ImGui::GetContentRegionAvail().y * 0.4f);
    ImVec2 previewSize(ImGui::GetContentRegionAvail().x, previewHeight);
    ImGui::BeginChild("ProjectPreview", previewSize, true, ImGuiWindowFlags_NoScrollbar);

    const bool hasPreview = s_ProjectPreviewTex && s_ProjectPreviewTex->State.load() == Texture::LoadState::Ready;
    if (hasPreview) {
        const uint64_t texID = VK::GetImGuiTextureId(s_ProjectPreviewTex->ID.load());
        if (texID != 0) {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float inner = US::S(4.0f);
            const float availW = std::max(avail.x - inner * 2.0f, 1.0f);
            const float availH = std::max(avail.y - inner * 2.0f, 1.0f);
            const float sc = std::min(availW / static_cast<float>(std::max(s_ProjectPreviewW, 1)),
                                      availH / static_cast<float>(std::max(s_ProjectPreviewH, 1)));
            const float dw = s_ProjectPreviewW * sc;
            const float dh = s_ProjectPreviewH * sc;
            const ImVec2 imgMin(p.x + (avail.x - dw) * 0.5f, p.y + (avail.y - dh) * 0.5f);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(ImVec2(imgMin.x - inner, imgMin.y - inner),
                              ImVec2(imgMin.x + dw + inner, imgMin.y + dh + inner),
                              Theme::PreviewBg(), US::S(8.0f));
            dl->AddImageRounded((ImTextureID)(intptr_t)texID, imgMin, ImVec2(imgMin.x + dw, imgMin.y + dh),
                                ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, US::S(6.0f));
        }
    } else {
        // 无预览图时保留占位背景与场景名
        ImVec2 p_min = ImGui::GetCursorScreenPos();
        ImVec2 p_max = ImVec2(p_min.x + previewSize.x, p_min.y + previewSize.y);
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        draw_list->AddRectFilled(p_min, p_max, IM_COL32(30, 30, 35, 255));
        const float gridSize = US::S(20.0f);
        for (float x = p_min.x; x <= p_max.x; x += gridSize)
            draw_list->AddLine(ImVec2(x, p_min.y), ImVec2(x, p_max.y), IM_COL32(50, 50, 55, 255));
        for (float y = p_min.y; y <= p_max.y; y += gridSize)
            draw_list->AddLine(ImVec2(p_min.x, y), ImVec2(p_max.x, y), IM_COL32(50, 50, 55, 255));
        const string projectName = project->GetName();
        ImVec2 textSize = ImGui::CalcTextSize(projectName.c_str());
        ImVec2 textPos = ImVec2((p_min.x + p_max.x - textSize.x) * 0.5f, (p_min.y + p_max.y - textSize.y) * 0.5f);
        draw_list->AddText(textPos, IM_COL32(200, 200, 200, 255), projectName.c_str());
    }
    ImGui::EndChild();
}
}   // namespace UI
