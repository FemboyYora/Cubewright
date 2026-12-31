// src/ui/dialogs/model_delete_dialog.cpp
// 模型移至回收站确认弹窗：确认后先从场景文件models[]移除该模型条目，
// 再把模型文件夹移入系统回收站；移动失败时回滚场景条目。
#include "pch.h"
#include "ui/dialogs/model_delete_dialog.h"
#include "ui/theme.h"
#include "ui/widgets.h"
#include "ui/toast.h"
#include "ui/edit/model_table.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "projects/model_importer.h"
#include "utils/paths.h"
#include "utils/font_defines.h"
#include "loaders/font.h"
#include "core/inputs.h"

namespace fs = std::filesystem;

namespace Cubewright::UI {

namespace {

constexpr const char* kPopupId = "ModelDeleteDialog";

bool ActionButton(const char* label, const ImVec2& size, const ImVec4& bg, const ImVec4& hovered, const ImVec4& active) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    const bool clicked = UI::WrappedButton(label, size);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    return clicked;
}

} // namespace

void ModelDeleteDialog::Open(const string& projectDir, const string& modelId, const string& modelName) {
    if (projectDir.empty() || modelId.empty()) return;
    s_ProjectDir = projectDir;
    s_ModelId = modelId;
    s_ModelName = modelName;
    s_OpenRequested = true;
    INPUTS::s_UiModalOpen = true;
}

void ModelDeleteDialog::Close() {
    s_OpenRequested = false;
    s_IsShowing = false;
    s_ProjectDir.clear();
    s_ModelId.clear();
    s_ModelName.clear();
    INPUTS::s_UiModalOpen = false;
}

void ModelDeleteDialog::Render() {
    if (s_OpenRequested) {
        ImGui::OpenPopup(kPopupId);
        s_OpenRequested = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 maxSize(vp->WorkSize.x - US::S(40.0f), vp->WorkSize.y - US::S(40.0f));
    // 文案随语言变化（英文长句会换行多行）：先按最终宽度测量正文换行高度，
    // 再据此计算弹窗高度，避免正文/提示与底栏按钮重叠。
    const float pad = US::S(30.0f);
    const string displayName = s_ModelName.empty() ? L("menu.unknown") : s_ModelName;
    const string confirmText = LF("delete_model.confirm", displayName);
    const string hintText = L("delete_model.hint");
    const float popupW = std::min(US::S(640.0f), maxSize.x);
    const float wrapW = std::max(1.0f, popupW - pad * 2.0f);
    const float textTop = US::S(92.0f);
    const float lineGap = US::S(4.0f);
    const float textH = ImGui::CalcTextSize(confirmText.c_str(), nullptr, false, wrapW).y
                      + lineGap
                      + ImGui::CalcTextSize(hintText.c_str(), nullptr, false, wrapW).y;
    const float btnH = US::S(44.0f);
    const float bottomPad = US::S(24.0f);
    const float textBtnGap = US::S(24.0f);
    const float neededH = textTop + textH + textBtnGap + btnH + bottomPad;
    const ImVec2 windowSize(popupW, std::min(std::max(US::S(300.0f), neededH), maxSize.y));
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(windowSize, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, Theme::ModalDimBg());
    ImVec4 popupBg = Theme::PopupBg();
    popupBg.w = 0.0f;
    ImGui::PushStyleColor(ImGuiCol_PopupBg, popupBg);

    const bool opened = ImGui::BeginPopupModal(kPopupId, nullptr,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);

    if (opened) {
        s_IsShowing = true;
        const ImVec2 pmin = ImGui::GetWindowPos();
        const ImVec2 psize = ImGui::GetWindowSize();
        const float W = psize.x, H = psize.y;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        const float rounding = US::S(16.0f);
        dl->AddRectFilled(pmin, ImVec2(pmin.x + W, pmin.y + H), Theme::DialogBg(), rounding);
        dl->AddRect(pmin, ImVec2(pmin.x + W, pmin.y + H), ImGui::GetColorU32(Theme::Separator()), rounding, 0, US::S(1.0f));

        // 标题
        ImGui::SetCursorPos(ImVec2(pad, US::S(22.0f)));
        {
            ImFont* headerFont = FL::GetHeaderFont();
            if (headerFont) ImGui::PushFont(headerFont, 0.0f);
            ImGui::TextColored(Theme::ButtonDangerHovered(), "%s", ICON_FA_TRASH);
            ImGui::SameLine(0, US::S(10.0f));
            ImGui::TextColored(Theme::Text(), "%s", L("delete_model.title").c_str());
            if (headerFont) ImGui::PopFont();
        }
        ImGui::SetCursorPos(ImVec2(pad, US::S(70.0f)));
        ImGui::Separator();

        // 确认文案
        ImGui::SetCursorPos(ImVec2(pad, textTop));
        ImGui::PushTextWrapPos(W - pad);
        ImGui::TextColored(Theme::Text(), "%s", confirmText.c_str());
        ImGui::Dummy(ImVec2(0.0f, lineGap));
        ImGui::TextColored(Theme::TextFaint(), "%s", hintText.c_str());
        ImGui::PopTextWrapPos();

        // 底栏按钮：取消 / 移至回收站
        const float btnY = H - bottomPad - btnH;
        const string trashLabel = string(ICON_FA_TRASH " ") + L("delete_model.confirm_btn");
        const float gap = US::S(12.0f);
        const float trashW = std::max(US::S(180.0f), ImGui::CalcTextSize(trashLabel.c_str()).x + US::S(44.0f));
        const float cancelW = std::max(US::S(120.0f), ImGui::CalcTextSize(L("delete_model.cancel").c_str()).x + US::S(44.0f));
        const float trashX = W - pad - trashW;
        const float cancelX = trashX - gap - cancelW;

        ImGui::SetCursorPos(ImVec2(cancelX, btnY));
        if (ActionButton(L("delete_model.cancel").c_str(), ImVec2(cancelW, btnH),
                         Theme::Button(), Theme::ButtonHovered(), Theme::ButtonActive())) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetCursorPos(ImVec2(trashX, btnY));
        if (ActionButton(trashLabel.c_str(), ImVec2(trashW, btnH),
                         Theme::ButtonDanger(), Theme::ButtonDangerHovered(), Theme::ButtonDangerActive())) {
            const string projectDir = s_ProjectDir;
            const string modelId = s_ModelId;
            const string modelName = s_ModelName;
            const Projects::ProjectArchive* archive = Projects::Library().ArchiveByDir(projectDir);
            const Projects::ArchiveModel* entry = nullptr;
            if (archive) {
                for (const auto& m : archive->models) {
                    if (m.id == modelId) { entry = &m; break; }
                }
            }
            if (!entry) {
                UI::Toast::Show(L("delete_model.failed_entry"), true);
            } else {
                const Projects::ArchiveModel entryCopy = *entry;
                // 模型文件夹 = 场景目录 / models[].path的父目录（仅允许场景目录内的相对路径）
                fs::path modelFolder;
                fs::path relPath;
                bool folderValid = false;
                bool folderShared = false;   // 同一目录下还登记了其它模型（共享贴图/目录）
                {
                    const fs::path rel = fs::path(entry->path).lexically_normal();
                    relPath = rel;
                    bool hasParentRef = false;
                    for (const auto& part : rel) {
                        if (part.generic_string() == "..") hasParentRef = true;
                    }
                    if (!rel.is_absolute() && !rel.has_root_name() && rel.has_parent_path() && !hasParentRef) {
                        modelFolder = fs::path(projectDir) / rel.parent_path();
                        folderValid = true;
                        if (archive) {
                            for (const auto& m : archive->models) {
                                if (m.id == modelId) continue;
                                if (fs::path(m.path).lexically_normal().parent_path() == rel.parent_path()) {
                                    folderShared = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                // 是否还有其它模型引用同一图标文件（如共用preview.png回退预览）
                bool iconShared = false;
                if (archive && !entryCopy.iconPath.empty()) {
                    const fs::path iconRel = fs::path(entryCopy.iconPath).lexically_normal();
                    for (const auto& m : archive->models) {
                        if (m.id == modelId) continue;
                        if (!m.iconPath.empty() && fs::path(m.iconPath).lexically_normal() == iconRel) { iconShared = true; break; }
                    }
                }

                string rmErr;
                if (!Projects::RemoveModelEntryFromProject(projectDir, modelId, rmErr)) {
                    std::cerr << "[ModelDelete] 移除模型条目失败: " << rmErr << std::endl;
                    UI::Toast::Show(L("delete_model.failed_entry"), true);
                } else {
                    bool moved = true;
                    std::error_code ec;
                    if (folderValid && fs::is_directory(modelFolder, ec) && !ec) {
                        if (folderShared) {
                            // 多模型共享目录（如场景内拆分出的各物品模型）：
                            // 只回收该模型自身文件与专属缩略图，保留共享目录、贴图及其它模型。
                            const fs::path modelFile = fs::path(projectDir) / relPath;
                            if (fs::exists(modelFile, ec) && !ec) {
                                moved = Paths::MoveToRecycleBin(modelFile.generic_string());
                            }
                            if (moved && !entryCopy.iconPath.empty() && !iconShared) {
                                const fs::path iconRel = fs::path(entryCopy.iconPath).lexically_normal();
                                const fs::path iconFile = fs::path(projectDir) / iconRel;
                                if (iconRel != (relPath.parent_path() / "preview.png") &&
                                    fs::exists(iconFile, ec) && !ec) {
                                    Paths::MoveToRecycleBin(iconFile.generic_string());
                                }
                            }
                        } else {
                            moved = Paths::MoveToRecycleBin(modelFolder.generic_string());
                        }
                    }
                    if (moved) {
                        // 文件夹已移走：刷新场景文件的assets，避免残留已被回收的模型文件路径
                        if (auto* arch = Projects::Library().ArchiveByDirMutable(projectDir)) {
                            string refreshErr;
                            if (!Projects::SaveProjectFile(projectDir, arch->raw, refreshErr)) {
                                std::cerr << "[ModelDelete] 刷新场景文件 assets 失败: " << refreshErr << std::endl;
                            }
                        }
                        CMTP::RemoveAvailableModel(modelName);
                        UI::Toast::Show(L("delete_model.success"));
                        std::cout << "[ModelDelete] 模型已移至回收站: " << modelName
                                  << " (" << modelFolder.generic_string() << ")" << std::endl;
                    } else {
                        // 文件夹未能移入回收站：回滚已移除的场景条目，保持场景与磁盘一致
                        string addErr;
                        if (!Projects::AddModelEntryToProject(projectDir, entryCopy, addErr)) {
                            std::cerr << "[ModelDelete] 回滚模型条目失败: " << addErr << std::endl;
                        }
                        std::cerr << "[ModelDelete] 模型文件夹移至回收站失败: "
                                  << modelFolder.generic_string() << std::endl;
                        UI::Toast::Show(L("delete_model.failed"), true);
                    }
                }
            }
            Close();
            ImGui::CloseCurrentPopup();
        }

        if (!ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (s_IsShowing) {
        // 被外部关闭：同步状态
        s_IsShowing = false;
        s_ProjectDir.clear();
        s_ModelId.clear();
        s_ModelName.clear();
        INPUTS::s_UiModalOpen = false;
    }
    ImGui::PopStyleColor(2);
}

} // namespace Cubewright::UI
