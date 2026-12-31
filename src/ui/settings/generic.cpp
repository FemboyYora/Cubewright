// src/ui/settings/generic.cpp
// 设置-通用页：界面语言切换与主题（深色/浅色）选择。
#include "pch.h"
#include "ui/settings/generic.h"
#include "ui/ui_system.h"
#include "ui/theme.h"
#include "ui/widgets.h"
#include "ui/toast.h"
#include "utils/paths.h"
#include "utils/string_conv.h"

#ifdef _WIN32
#include <shlobj.h>
#endif

namespace Cubewright::UI {

// 当前选中的语言索引（由Lang::Current()推断）
static int s_SelectedLanguage = 0;
static bool s_LangIndexInited = false;
// 主题选项直接绑定到Settings::Data().theme：即时生效，且随"恢复默认"自动刷新

// 系统文件夹选择对话框：选择项目根目录
static bool PickProjectFolder(string& outPath) {
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = L"";
    BROWSEINFOW bi{};
    bi.hwndOwner = GetActiveWindow();
    const std::wstring title = StringConvertor::U8_to_Wstring(L("settings.generic.project_dir_pick_title"));
    bi.lpszTitle = title.c_str();
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    const bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return false;
    outPath = StringConvertor::Wstring_to_U8(buf);
    return !outPath.empty();
#else
    (void)outPath;
    return false;
#endif
}

void GenericSettings::Render() {
    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.generic.title").c_str());
    ImGui::Separator();

    // 语言设置
    ImGui::Text(L("settings.generic.language").c_str());
    ImGui::SetNextItemWidth(US::S(240.0f));

    // 首次渲染时根据当前语言代码初始化下拉索引
    if (!s_LangIndexInited) {
        const auto& langs = Lang::Available();
        for (int i = 0; i < static_cast<int>(langs.size()); ++i) {
            if (Lang::Current() == langs[i].code) { s_SelectedLanguage = i; break; }
        }
        s_LangIndexInited = true;
    }

    // 语言选项显示名（从Lang::Available()动态扫描得到，显示各语言文件中的language值）
    const auto& langs = Lang::Available();
    std::vector<const char*> langNames;
    for (const auto& info : langs) langNames.push_back(info.displayName.c_str());

    if (langs.empty()) {
        ImGui::TextDisabled("(no language files)");
    } else if (ImGui::Combo("##Language", &s_SelectedLanguage, langNames.data(), static_cast<int>(langNames.size()))) {
        // 切换语言：加载对应.lang文件，全部文本即时刷新，并持久化到设置
        const string& code = langs[s_SelectedLanguage].code;
        Lang::Load(code);
        Settings::Data().language = code;
        Settings::Save();
    }

    ImGui::Dummy(US::S(0.0f, 20.0f));

    // 主题模式
    ImGui::Text(L("settings.generic.theme").c_str());
    const char* themeOptions[] = {
        L("settings.generic.theme_0").c_str(),
        L("settings.generic.theme_1").c_str(),
        L("settings.generic.theme_2").c_str()
    };
    ImGui::SetNextItemWidth(US::S(240.0f));
    int& selectedTheme = Settings::Data().theme;
    if (ImGui::Combo("##Theme", &selectedTheme, themeOptions, IM_ARRAYSIZE(themeOptions))) {
        SetTheme(selectedTheme); // 即时生效；落盘由"应用设置"统一处理
    }

    ImGui::Dummy(US::S(0.0f, 24.0f));
    ImGui::Separator();
    ImGui::Dummy(US::S(0.0f, 8.0f));

    // 项目目录：用户创建的项目（.cwproj）默认保存在用户文档目录下，可在此修改
    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), "%s", L("settings.generic.project_dir").c_str());
    const string effectiveDir = Settings::Data().projectDir.empty() ? Paths::DefaultProjectsDir() : Settings::Data().projectDir;
    ImGui::TextWrapped("%s", effectiveDir.c_str());
    ImGui::TextDisabled("%s", L("settings.generic.project_dir_hint").c_str());
    ImGui::Dummy(US::S(0.0f, 6.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());

    // 按钮宽度按文字自适应（避免英文文案折行/被裁切）；一行放不下时自动换行
    const string labelChange = L("settings.generic.project_dir_change");
    const string labelReveal = L("settings.generic.project_dir_reveal");
    const string labelReset  = L("settings.generic.project_dir_reset");
    const float gap = US::S(12.0f);
    const float btnH = US::S(44.0f);
    const float padX = ImGui::GetStyle().FramePadding.x * 2.0f + US::S(16.0f);
    auto autoWidth = [&](const string& text) {
        return std::max(US::S(200.0f), ImGui::CalcTextSize(text.c_str()).x + padX);
    };
    const float wChange = autoWidth(labelChange);
    const float wReveal = autoWidth(labelReveal);
    const float wReset  = autoWidth(labelReset);
    const float rowAvail = ImGui::GetContentRegionAvail().x + gap; // 当前行已无光标推进时的可用宽
    float cursorX = 0.0f;
    auto placeButton = [&](float w) {
        if (cursorX > 0.0f && cursorX + w > rowAvail + 0.5f) {
            cursorX = 0.0f;
        } else if (cursorX > 0.0f) {
            ImGui::SameLine(0.0f, gap);
        }
        cursorX += w + gap;
    };

    placeButton(wChange);
    if (WrappedButton(labelChange.c_str(), ImVec2(wChange, btnH))) {
        string picked;
        if (PickProjectFolder(picked)) {
            Settings::Data().projectDir = picked;
        }
    }
    placeButton(wReveal);
    if (WrappedButton(labelReveal.c_str(), ImVec2(wReveal, btnH))) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(effectiveDir), ec);
        if (!Paths::OpenDirectory(effectiveDir)) Toast::Show(L("settings.generic.project_dir_open_failed"), true);
    }
    placeButton(wReset);
    if (Settings::Data().projectDir.empty()) ImGui::BeginDisabled();
    if (WrappedButton(labelReset.c_str(), ImVec2(wReset, btnH))) {
        Settings::Data().projectDir.clear();
    }
    if (Settings::Data().projectDir.empty()) ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
}
} // namespace Cubewright::UI
