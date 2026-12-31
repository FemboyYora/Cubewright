// src/ui/edit/script_table.cpp
// 编辑模式-脚本页：递归扫描场景scripts/目录下的Lua文件，卡片列表与文件详情（文档图标/名称/大小/三个操作按钮）。
#include "pch.h"
#include "ui/edit/script_table.h"
#include "ui/widgets.h"
#include "ui/theme.h"
#include "ui/toast.h"
#include "utils/graphic_drawing.inl"
#include "utils/font_defines.h"
#include "utils/defines.h"
#include "utils/paths.h"
#include "projects/project_library.h"
#include "projects/project.h"
#include "projects/project_archive.h"
#include "prefabs/preset_registry.h"
#include "core/inputs.h"
#include <cfloat>
#include <cstdio>

namespace Cubewright::UI {

namespace {

struct ScriptFile {
    string relPath;   // 相对场景目录（scripts/xxx.lua）
    string name;      // 文件名
    uintmax_t size = 0;
};

std::vector<ScriptFile> s_Files;
string s_ProjectDir;
string s_SelectedRel;
bool s_NeedRefresh = true;

constexpr const char* kDeletePopup = "##ScriptDeletePopup";
bool s_DeletePopupRequested = false;
bool s_DeletePopupOpen = false;
string s_DeletePath, s_DeleteRel, s_DeleteName;

// 一级界面：搜索过滤与新建脚本弹窗
char s_SearchFilter[128] = "";
constexpr const char* kNewPopup = "##ScriptNewPopup";
bool s_NewPopupRequested = false;
bool s_NewPopupOpen = false;
char s_NewNameBuf[128] = "";
string s_NewError;
bool s_FocusNewInput = false;

// 文件大小格式化：B / KB / MB / GB
string FormatFileSize(uintmax_t bytes) {
    char buf[64];
    if (bytes < 1024) std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    else if (bytes < 1024ull * 1024ull) std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    else if (bytes < 1024ull * 1024ull * 1024ull) std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    else std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

// 按最大宽度截断文件名并追加省略号（按UTF-8码点回退）
string EllipsizeToWidth(const string& text, float maxWidth) {
    const string ellipsis = "...";
    if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth) return text;
    if (maxWidth <= ImGui::CalcTextSize(ellipsis.c_str()).x) return ellipsis;
    string out = text;
    while (!out.empty()) {
        size_t pos = out.size();
        while (pos > 0 && (static_cast<unsigned char>(out[pos - 1]) & 0xC0) == 0x80) --pos;
        if (pos > 0) --pos;
        out.resize(pos);
        if (ImGui::CalcTextSize((out + ellipsis).c_str()).x <= maxWidth) break;
    }
    return out + ellipsis;
}

void RefreshFiles() {
    s_Files.clear();
    s_NeedRefresh = false;
    s_ProjectDir.clear();
    auto* project = Projects::Library().Current();
    if (!project) { s_SelectedRel.clear(); return; }
    const string projectDir = project->GetProjectInfo().resourcePath;
    s_ProjectDir = projectDir;
    const fs::path scriptsDir = fs::path(projectDir) / "scripts";
    std::error_code ec;
    if (fs::is_directory(scriptsDir, ec) && !ec) {
        for (fs::recursive_directory_iterator it(scriptsDir, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) continue;
            string ext = it->path().extension().string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".lua") continue;
            std::error_code rec;
            const fs::path rel = fs::relative(it->path(), fs::path(projectDir), rec);
            if (rec || rel.empty()) continue;
            ScriptFile f;
            f.relPath = rel.generic_string();
            f.name = it->path().filename().string();
            std::error_code sec;
            const auto sz = fs::file_size(it->path(), sec);
            f.size = sec ? 0 : static_cast<uintmax_t>(sz);
            s_Files.push_back(std::move(f));
        }
    }
    std::sort(s_Files.begin(), s_Files.end(), [](const ScriptFile& a, const ScriptFile& b) {
        return a.relPath < b.relPath;
    });
    if (!s_SelectedRel.empty()) {
        const auto hit = std::find_if(s_Files.begin(), s_Files.end(), [](const ScriptFile& f) {
            return f.relPath == s_SelectedRel;
        });
        if (hit == s_Files.end()) s_SelectedRel.clear();
    }
}

void EnsureLoaded() {
    const string currentDir = Projects::Library().Current() ? Projects::Library().Current()->GetProjectInfo().resourcePath : string();
    if (s_NeedRefresh || currentDir != s_ProjectDir) RefreshFiles();
}

const ScriptFile* FindSelected() {
    if (s_SelectedRel.empty()) return nullptr;
    for (const auto& f : s_Files) if (f.relPath == s_SelectedRel) return &f;
    return nullptr;
}

void ScriptCard(const ScriptFile& file, float width, float height) {
    ImGui::PushID(file.relPath.c_str());
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(US::S(0.0f, 4.0f));
    p = ImGui::GetCursorScreenPos();
    const ImVec2 cardSize(width, height);

    if (ImGui::InvisibleButton("##card", cardSize)) {
        s_SelectedRel = file.relPath;
    }
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetTooltip("%s", file.relPath.c_str());

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = US::S(12.0f);
    Utils::AddRectFilledRounded(dl, p, ImVec2(p.x + cardSize.x, p.y + cardSize.y), Theme::CardBg(), rounding);
    if (hovered) {
        Utils::AddRectFilledRounded(dl, p, ImVec2(p.x + cardSize.x, p.y + cardSize.y), Theme::CardHover(), rounding);
    }

    // 文档图标区域
    const float imageSize = std::min(width * 0.72f, height * 0.48f);
    const float imageX = p.x + (width - imageSize) * 0.5f;
    const float imageY = p.y + US::S(14.0f);
    const float imgPad = US::S(5.0f);
    Utils::AddRectFilledRounded(dl,
        ImVec2(imageX - imgPad, imageY - imgPad),
        ImVec2(imageX + imageSize + imgPad, imageY + imageSize + imgPad),
        Theme::PreviewBg(), US::S(8.0f));
    const float iconSize = imageSize * 0.62f;
    const char* icon = ICON_FA_FILE_LINES;
    ImFont* font = ImGui::GetFont();
    const ImVec2 iconDim = font->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, icon);
    dl->AddText(font, iconSize,
        ImVec2(imageX + (imageSize - iconDim.x) * 0.5f, imageY + (imageSize - iconDim.y) * 0.5f),
        ImGui::GetColorU32(Theme::AccentText()), icon);

    // 文件名（底部居中，带半透明底衬）
    const float maxTextWidth = std::max(width - US::S(16.0f), US::S(20.0f));
    const string displayName = EllipsizeToWidth(file.name, maxTextWidth - US::S(16.0f));
    const ImVec2 textSize = ImGui::CalcTextSize(displayName.c_str());
    const float textPosX = p.x + (width - textSize.x) * 0.5f;
    const float textPosY = p.y + height - textSize.y - US::S(22.0f);
    const float txPad = US::S(8.0f), tyPad = US::S(5.0f);
    Utils::AddRectFilledRounded(dl,
        ImVec2(textPosX - txPad, textPosY - tyPad),
        ImVec2(textPosX + textSize.x + txPad, textPosY + textSize.y + tyPad),
        ImColor(0.12f, 0.12f, 0.14f, 0.9f), US::S(8.0f));
    dl->AddText(ImVec2(textPosX, textPosY), IM_COL32(255, 255, 255, 255), displayName.c_str());

    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + height));
    ImGui::Dummy(US::S(0.0f, 4.0f));
    ImGui::PopID();
}

void DrawList() {
    // 搜索框：按相对路径/文件名做大小写不敏感子串过滤
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.7f);
    ImGui::InputTextWithHint("##ScriptSearch", (string(ICON_FA_SEARCH " ") + L("edit.search_script")).c_str(),
                             s_SearchFilter, IM_ARRAYSIZE(s_SearchFilter));
    // 新建脚本入口：始终显示（含空列表）
    {
        const float btnW = ImGui::GetContentRegionAvail().x;
        const string newLabel = string(ICON_FA_FILE_CIRCLE_PLUS " ") + L("edit.new_script");
        if (WrappedButton(newLabel.c_str(), ImVec2(btnW, US::S(44.0f)))) {
            s_NewPopupRequested = true;
            s_NewPopupOpen = true;
            s_NewNameBuf[0] = '\0';
            s_NewError.clear();
            s_FocusNewInput = true;
        }
        ImGui::Spacing();
    }

    ImGui::Text("%s", L("edit.script_files").c_str());
    ImGui::Spacing();
    if (s_Files.empty()) {
        ImGui::TextDisabled("%s", L("edit.no_scripts").c_str());
        return;
    }
    const string keyword = Utils::ToLower(string(s_SearchFilter));
    std::vector<size_t> filtered;
    filtered.reserve(s_Files.size());
    for (size_t i = 0; i < s_Files.size(); ++i) {
        if (keyword.empty() || Utils::ToLower(s_Files[i].relPath).find(keyword) != string::npos) {
            filtered.push_back(i);
        }
    }
    if (filtered.empty()) {
        ImGui::TextDisabled("%s", L("edit.no_script_found").c_str());
        return;
    }
    const float avail = ImGui::GetContentRegionAvail().x;
    // 与模型/预制体列表一致：列数随面板宽度自适应
    const int cols = CardGridColumns(avail, 132.0f, 2, 8);
    if (ImGui::BeginChild("ScriptGrid", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, US::S(8.0f, 8.0f));
        if (ImGui::BeginTable("ScriptFiles", cols, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) {
            for (size_t i = 0; i < filtered.size(); ++i) {
                if (i % static_cast<size_t>(cols) == 0) ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(static_cast<int>(i % static_cast<size_t>(cols)));
                const float cardW = ImGui::GetContentRegionAvail().x;
                const float cardH = cardW * 1.15f;
                ScriptCard(s_Files[filtered[i]], cardW, cardH);
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
}

// 新建脚本：校验文件名、自动补全 .lua 并在 scripts/ 下创建空脚本（带一行注释）
bool TryCreateScript() {
    string raw = s_NewNameBuf;
    // 去除首尾空白
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    raw.erase(raw.begin(), std::find_if(raw.begin(), raw.end(), notSpace));
    raw.erase(std::find_if(raw.rbegin(), raw.rend(), notSpace).base(), raw.end());
    if (raw.empty()) {
        s_NewError = L("edit.new_script_name_empty");
        return false;
    }
    for (unsigned char ch : raw) {
        static constexpr const char* kInvalid = "/\\:*?\"<>|";
        if (ch < 0x20 || std::strchr(kInvalid, static_cast<int>(ch)) != nullptr) {
            s_NewError = L("edit.new_script_name_invalid");
            return false;
        }
    }
    if (raw == "." || raw == "..") {
        s_NewError = L("edit.new_script_name_invalid");
        return false;
    }
    // 未以 .lua 结尾时自动补全扩展名
    string lower = Utils::ToLower(raw);
    if (lower.size() < 4 || lower.rfind(".lua") != lower.size() - 4) raw += ".lua";
    if (s_ProjectDir.empty()) {
        s_NewError = L("edit.new_script_failed");
        return false;
    }
    const fs::path scriptsDir = fs::path(s_ProjectDir) / "scripts";
    const fs::path target = scriptsDir / raw;
    const string rel = "scripts/" + raw;
    std::error_code ec;
    if (fs::exists(target, ec) && !ec) {
        s_NewError = L("edit.new_script_exists");
        return false;
    }
    fs::create_directories(scriptsDir, ec);
    if (ec) {
        s_NewError = L("edit.new_script_failed");
        return false;
    }
    {
        std::ofstream ofs(target, std::ios::out | std::ios::binary);
        if (!ofs.is_open()) {
            s_NewError = L("edit.new_script_failed");
            return false;
        }
        ofs << "-- " << raw << "\n";
        if (!ofs.good()) {
            s_NewError = L("edit.new_script_failed");
            return false;
        }
    }
    // 同步内存存档的assets列表并标记场景有未保存改动
    if (auto* project = Projects::Library().Current()) {
        if (auto archive = project->GetProjectInfo().archive) {
            if (archive->raw.contains("assets") && archive->raw["assets"].is_array()) {
                archive->raw["assets"].push_back(rel);
            }
        }
    }
    Prefabs::MarkProjectDirty();
    s_SearchFilter[0] = '\0';
    // 立即重扫脚本目录，保证新脚本卡片在下一帧就出现
    RefreshFiles();
    UI::Toast::Show(LF("edit.new_script_created", raw));
    std::cout << "[ScriptTable] 已新建脚本: " << rel << std::endl;
    return true;
}

void RenderNewScriptPopup() {
    if (s_NewPopupRequested) {
        ImGui::OpenPopup(kNewPopup);
        s_NewPopupRequested = false;
    }
    if (s_NewPopupOpen) INPUTS::s_UiModalOpen = true;
    ImGui::SetNextWindowSize(US::S(480.0f, 0.0f), ImGuiCond_Always);
    bool open = ImGui::BeginPopupModal(kNewPopup, nullptr,
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    if (open) {
        ImGui::TextColored(Theme::Accent(), "%s", ICON_FA_FILE_LINES);
        ImGui::SameLine(0.0f, US::S(8.0f));
        ImGui::TextUnformatted(L("edit.new_script").c_str());
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextDisabled("%s", L("edit.new_script_hint").c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (s_FocusNewInput) {
            ImGui::SetKeyboardFocusHere();
            s_FocusNewInput = false;
        }
        const bool enter = ImGui::InputText("##NewScriptName", s_NewNameBuf, IM_ARRAYSIZE(s_NewNameBuf),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        if (!s_NewError.empty()) {
            ImGui::TextColored(Theme::ErrorText(), "%s", s_NewError.c_str());
        }
        ImGui::Spacing();
        const float w = ImGui::GetContentRegionAvail().x;
        const float gap = US::S(10.0f);
        const float btnW = (w - gap) * 0.5f;
        const float btnH = US::S(44.0f);
        bool submitted = enter;
        if (WrappedButton(L("edit.cancel").c_str(), ImVec2(btnW, btnH))) {
            s_NewPopupOpen = false;
            INPUTS::s_UiModalOpen = false;
            s_NewError.clear();
            s_NewNameBuf[0] = '\0';
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0.0f, gap);
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonPrimary());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonPrimaryHovered());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonPrimaryActive());
        if (WrappedButton(L("edit.new_script_create").c_str(), ImVec2(btnW, btnH))) submitted = true;
        ImGui::PopStyleColor(3);
        if (submitted) {
            if (TryCreateScript()) {
                s_NewPopupOpen = false;
                INPUTS::s_UiModalOpen = false;
                s_NewError.clear();
                s_NewNameBuf[0] = '\0';
                ImGui::CloseCurrentPopup();
            } else {
                s_FocusNewInput = true;
            }
        }
        ImGui::EndPopup();
    } else if (s_NewPopupOpen) {
        s_NewPopupOpen = false;
        INPUTS::s_UiModalOpen = false;
        s_NewError.clear();
        s_NewNameBuf[0] = '\0';
    }
}

void OpenDeletePopup(const ScriptFile& file) {
    s_DeletePath = (fs::path(s_ProjectDir) / file.relPath).generic_string();
    s_DeleteRel = file.relPath;
    s_DeleteName = file.name;
    s_DeletePopupRequested = true;
    s_DeletePopupOpen = true;
}

void DoDeleteScript() {
    if (s_DeletePath.empty()) return;
    if (Paths::MoveToRecycleBin(s_DeletePath)) {
        if (auto* project = Projects::Library().Current()) {
            if (auto archive = project->GetProjectInfo().archive) {
                if (archive->raw.contains("assets") && archive->raw["assets"].is_array()) {
                    auto& assets = archive->raw["assets"];
                    for (auto it = assets.begin(); it != assets.end(); ++it) {
                        if (it->is_string() && it->get<string>() == s_DeleteRel) { assets.erase(it); break; }
                    }
                }
            }
        }
        Prefabs::MarkProjectDirty();
        s_SelectedRel.clear();
        s_NeedRefresh = true;
        UI::Toast::Show(L("edit.script_deleted"));
        std::cout << "[ScriptTable] 脚本已移至回收站: " << s_DeleteRel << std::endl;
    } else {
        std::cerr << "[ScriptTable] 脚本移至回收站失败: " << s_DeletePath << std::endl;
        UI::Toast::Show(L("edit.script_delete_failed"), true);
    }
    s_DeletePath.clear();
    s_DeleteRel.clear();
    s_DeleteName.clear();
}

void RenderDeletePopup() {
    if (s_DeletePopupRequested) {
        ImGui::OpenPopup(kDeletePopup);
        s_DeletePopupRequested = false;
    }
    if (s_DeletePopupOpen) INPUTS::s_UiModalOpen = true;
    ImGui::SetNextWindowSize(US::S(480.0f, 0.0f), ImGuiCond_Always);
    bool open = ImGui::BeginPopupModal(kDeletePopup, nullptr,
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    if (open) {
        ImGui::TextColored(Theme::ButtonDangerHovered(), "%s", ICON_FA_TRASH);
        ImGui::SameLine(0.0f, US::S(8.0f));
        ImGui::TextUnformatted(L("menu.move_to_trash").c_str());
        ImGui::Separator();
        ImGui::Spacing();
        const string confirmText = LF("edit.script_delete_confirm", s_DeleteName);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextWrapped("%s", confirmText.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        const float w = ImGui::GetContentRegionAvail().x;
        const float gap = US::S(10.0f);
        const float btnW = (w - gap) * 0.5f;
        const float btnH = US::S(44.0f);
        if (WrappedButton(L("edit.cancel").c_str(), ImVec2(btnW, btnH))) {
            s_DeletePopupOpen = false;
            INPUTS::s_UiModalOpen = false;
            s_DeletePath.clear();
            s_DeleteRel.clear();
            s_DeleteName.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0.0f, gap);
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonDanger());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonDangerHovered());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonDangerActive());
        if (WrappedButton((string(ICON_FA_TRASH " ") + L("menu.move_to_trash")).c_str(), ImVec2(btnW, btnH))) {
            DoDeleteScript();
            s_DeletePopupOpen = false;
            INPUTS::s_UiModalOpen = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);
        ImGui::EndPopup();
    } else if (s_DeletePopupOpen) {
        s_DeletePopupOpen = false;
        INPUTS::s_UiModalOpen = false;
        s_DeletePath.clear();
        s_DeleteRel.clear();
        s_DeleteName.clear();
    }
}

void DrawDetail() {
    const ScriptFile* file = FindSelected();
    if (!file) { s_SelectedRel.clear(); return; }
    if (WrappedButton((string(ICON_FA_ARROW_LEFT " ") + L("edit.back_to_list")).c_str(), US::S(180.0f, 50.0f))) {
        s_SelectedRel.clear();
        return;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const ImVec2 containerSize = ImGui::GetContentRegionAvail();
    const float infoHeight = std::clamp(containerSize.y * 0.34f, US::S(200.0f), US::S(280.0f));
    ImGui::BeginChild("ScriptInfoCard", ImVec2(containerSize.x, infoHeight), true);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 pmin = ImGui::GetCursorScreenPos();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float cx = pmin.x + avail.x * 0.5f;
        const float maxW = std::max(avail.x - US::S(24.0f), US::S(40.0f));
        const char* icon = ICON_FA_FILE_LINES;
        const float iconSize = US::S(88.0f);
        ImFont* font = ImGui::GetFont();
        const ImVec2 iconDim = font->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, icon);
        const float topY = pmin.y + US::S(14.0f);
        dl->AddText(font, iconSize, ImVec2(cx - iconDim.x * 0.5f, topY),
                    ImGui::GetColorU32(Theme::AccentText()), icon);

        const float nameTop = topY + iconDim.y + US::S(8.0f);
        const float nameH = UI::DrawCenteredWrappedText(dl, file->name.c_str(), cx, nameTop, maxW,
                                                        ImGui::GetColorU32(Theme::Text()));
        const string sizeLine = LF("edit.script_size", FormatFileSize(file->size));
        const ImVec2 sizeDim = ImGui::CalcTextSize(sizeLine.c_str());
        dl->AddText(ImVec2(cx - sizeDim.x * 0.5f, nameTop + nameH + US::S(8.0f)),
                    ImGui::GetColorU32(Theme::TextMuted()), sizeLine.c_str());
    }
    ImGui::EndChild();

    ImGui::Spacing();
    const string fullPath = (fs::path(s_ProjectDir) / file->relPath).generic_string();
    // 两列按钮布局：第一行“在资源管理器中显示 / 打开文件”，第二行“移至回收站”，避免按钮过长
    const float rowGap = US::S(10.0f);
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - rowGap) * 0.5f;
    const float buttonHeight = US::S(50.0f);
    const ImVec2 buttonSize(buttonWidth, buttonHeight);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());

    // 1) 在文件资源管理器中显示
    if (WrappedButton((string(ICON_FA_FOLDER_OPEN " ") + L("edit.script_reveal")).c_str(), buttonSize)) {
        if (!Paths::ShowInExplorer(fullPath)) {
            std::cerr << "[ScriptTable] 无法在资源管理器中显示: " << fullPath << std::endl;
            UI::Toast::Show(L("edit.script_reveal_failed"), true);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", fullPath.c_str());

    // 2) 用默认程序打开文件
    ImGui::SameLine(0.0f, rowGap);
    if (WrappedButton((string(ICON_FA_FILE " ") + L("edit.script_open")).c_str(), buttonSize)) {
        if (!Paths::OpenFile(fullPath)) {
            std::cerr << "[ScriptTable] 无法打开脚本文件: " << fullPath << std::endl;
            UI::Toast::Show(L("edit.script_open_failed"), true);
        }
    }

    // 3) 移至回收站
    ImGui::PopStyleColor(3);
    ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonDanger());
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonDangerHovered());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonDangerActive());
    if (WrappedButton((string(ICON_FA_TRASH " ") + L("menu.move_to_trash")).c_str(), buttonSize)) {
        OpenDeletePopup(*file);
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
}

} // namespace

void ScriptTable::ResetState() {
    s_SelectedRel.clear();
    s_Files.clear();
    s_ProjectDir.clear();
    s_NeedRefresh = true;
    s_SearchFilter[0] = '\0';
    s_DeletePopupRequested = false;
    if (s_DeletePopupOpen) INPUTS::s_UiModalOpen = false;
    s_DeletePopupOpen = false;
    s_DeletePath.clear();
    s_DeleteRel.clear();
    s_DeleteName.clear();
    s_NewPopupRequested = false;
    if (s_NewPopupOpen) INPUTS::s_UiModalOpen = false;
    s_NewPopupOpen = false;
    s_NewNameBuf[0] = '\0';
    s_NewError.clear();
    s_FocusNewInput = false;
}

void ScriptTable::Render() {
    EnsureLoaded();
    ImGui::BeginChild("ScriptTableContainer", ImVec2(0, 0), true);
    if (s_SelectedRel.empty()) DrawList();
    else DrawDetail();
    ImGui::EndChild();
    RenderDeletePopup();
    RenderNewScriptPopup();
}

} // namespace Cubewright::UI
