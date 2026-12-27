// src/ui/main_menu/panel.cpp
// 主菜单主面板：初始化并逐帧组装标题区、场景选择、预览区和底栏，管理场景卡片列表与问候语。
#include "pch.h"
#include "ui/main_menu/panel.h"
#include "ui/main_menu/menubar.h"
#include "ui/main_menu/preview_panel.h"
#include "ui/main_menu/scene_selection.h"
#include "ui/main_menu/title_section.h"
#include "ui/main_menu/bottombar.h"
#include "loaders/font.h"
#include "loaders/image.h"
#include "utils/font_defines.h"
#include "scenes/scene_library.h"
#include "ui/ui_system.h"
#include "utils/paths.h"
#include <ctime>
#include <cctype>

using TLS = Cubewright::Texture::LoadState;

namespace Cubewright::UI {

namespace {

// 根据当前时间返回问候语（文案来自语言文件）
string TimeGreeting() {
    const std::time_t now = std::time(nullptr);
    std::tm ltm{};
#ifdef _WIN32
    localtime_s(&ltm, &now);
#else
    localtime_r(&now, &ltm);
#endif
    const int hour = ltm.tm_hour;
    if (hour >= 5 && hour < 12) return L("greeting.morning");
    if (hour >= 12 && hour < 14) return L("greeting.noon");
    if (hour >= 14 && hour < 18) return L("greeting.afternoon");
    if (hour >= 18 && hour < 22) return L("greeting.evening");
    return L("greeting.late");
}

bool IsBlankText(const string& s) {
    for (unsigned char ch : s) {
        if (!std::isspace(ch)) return false;
    }
    return true;
}

} // namespace

namespace MainMenu {
string MainMenuBase::DisplayText(const string& value) {
    return IsBlankText(value) ? L("menu.unknown") : value;
}
string MainMenuBase::DisplayDescription(const string& value) {
    return IsBlankText(value) ? L("menu.no_description") : value;
}
} // namespace MainMenu

void MainMenuPanel::Init() {
    glfwSetInputMode(WINDOW::GetWindow(), GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    RefreshSceneList();
    m_greeting = TimeGreeting();
}

void MainMenuPanel::RefreshSceneList(const string& selectSceneID) {
    // 从场景管理器加载场景列表
    LoadScenelistFrom();
    // 加载场景预览图
    LoadScenePreviews();
    MainMenuBase::m_selectedScene = -1;
    if (!selectSceneID.empty()) {
        for (int i = 0; i < static_cast<int>(MainMenuBase::m_sceneList.size()); ++i) {
            if (std::filesystem::path(MainMenuBase::m_sceneList[i].path).filename().string() == selectSceneID) {
                MainMenuBase::m_selectedScene = i;
                break;
            }
        }
    }
}

void MainMenuPanel::LoadScenelistFrom() {

    // 清空现有场景列表
    MainMenuBase::m_sceneList.clear();
    
    // 从场景管理器获取所有场景
    const auto& scenes = Scenes::Library().All();
    
    // 构建场景列表
    for (const auto& [sceneID, scene] : scenes) {
        const auto& info = scene->GetSceneInfo();
    
        MainMenuBase::SceneItem item;
        item.name = info.name;
        item.description = info.description;
        item.author = info.author;
        item.icon = info.icon;
        item.previewImage = info.previewImage;
        item.path = info.resourcePath; // 使用资源路径作为标识

        MainMenuBase::m_sceneList.push_back(item);
    }
}

void MainMenuPanel::LoadScenePreviews() {
    // 每个场景卡片：仅加载自己的预览图；缺失或加载失败时保持为空，由界面绘制纯色背景与图片占位图标
    for (auto& sceneItem : MainMenuBase::m_sceneList) {
        sceneItem.preview.reset();
        TexturePtr preview;
        if (!sceneItem.previewImage.empty()) {
            const string fullPath = sceneItem.path + "/" + sceneItem.previewImage;
            std::error_code ec;
            if (fs::is_regular_file(fs::path(fullPath), ec) && !ec) {
                try {
                    preview = TL::LoadSync(fullPath, "diffuse");
                    if (preview && preview->State.load() != TLS::Ready) preview.reset();
                } catch (...) {
                    preview.reset();
                }
            }
        }
        sceneItem.preview = preview;
    }
}

void MainMenuPanel::Render() {
    if (!s_isMainMenuPhase) return;
    
    // 全屏主菜单背景
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    
    // 增加窗口内边距（响应式）
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, US::S(40.0f, 40.0f));
    
    if (ImGui::Begin("MainMenu", &s_isMainMenuPhase, 
        ImGuiWindowFlags_NoTitleBar | 
        ImGuiWindowFlags_NoResize | 
        ImGuiWindowFlags_NoMove | 
        ImGuiWindowFlags_NoScrollbar | 
        ImGuiWindowFlags_NoCollapse | 
        ImGuiWindowFlags_NoBringToFrontOnFocus | 
        ImGuiWindowFlags_NoBackground | 
        ImGuiWindowFlags_NoScrollWithMouse
    )) {
        // 绘制渐变背景
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const ImVec2 p_min = viewport->Pos;
        const ImVec2 p_max = ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y);
        
        // 背景随主题切换：深色沿用原星空渐变，浅色用柔和的浅色渐变
        const bool light = IsLightTheme();
        if (light) {
            draw_list->AddRectFilledMultiColor(
                p_min, p_max,
                ImColor(0.90f, 0.92f, 0.96f, 0.98f),
                ImColor(0.86f, 0.89f, 0.95f, 0.98f),
                ImColor(0.93f, 0.94f, 0.98f, 0.98f),
                ImColor(0.88f, 0.91f, 0.96f, 0.98f)
            );
        } else {
            draw_list->AddRectFilledMultiColor(
                p_min, p_max,
                ImColor(0.10f, 0.10f, 0.10f, 0.95f),
                ImColor(0.12f, 0.12f, 0.12f, 0.95f),
                ImColor(0.08f, 0.08f, 0.08f, 0.95f),
                ImColor(0.10f, 0.10f, 0.10f, 0.95f)
            );

            // 星空效果仅深色主题显示
            static bool starsInited = false;
            static std::vector<ImVec2> starPositions;
            static std::vector<float> starSizes;

            if (!starsInited) {
                for (int i = 0; i < 100; i++) {
                    starPositions.push_back(ImVec2(
                        rand() % (int)viewport->Size.x,
                        rand() % (int)viewport->Size.y
                    ));
                    starSizes.push_back(0.5f + (rand() % 100) / 200.0f);
                }
                starsInited = true;
            }

            for (int i = 0; i < 100; i++) {
                draw_list->AddCircleFilled(
                    ImVec2(starPositions[i].x, starPositions[i].y),
                    starSizes[i], ImColor(1.0f, 1.0f, 1.0f, 0.5f)
                );
            }
        }
        
        // 渲染菜单各部分
        MainMenu::Menubar::Render();
        MainMenu::TitleSection::Render();
        
        // 计算两个窗口的总宽度和起始位置
        float totalWidth = ImGui::GetWindowWidth() * (SELECTION_WIDTH_RATIO + PREVIEW_WIDTH_RATIO) + WINDOW_SPACING;
        float startX = (ImGui::GetWindowWidth() - totalWidth) * 0.5f;
        float startY = ImGui::GetWindowHeight() * 0.4f;
        
        // 设置选择场景窗口位置
        ImGui::SetCursorPos(ImVec2(startX, startY));
        MainMenu::SceneSelection::Render();
        
        // 设置预览窗口位置
        ImGui::SetCursorPos(ImVec2(startX + ImGui::GetWindowWidth() * SELECTION_WIDTH_RATIO + WINDOW_SPACING, startY));
        
        MainMenu::PreviewPanel::Render();
        
        MainMenu::Bottombar::Render();
    }
    ImGui::End();

    ImGui::PopStyleVar(); // 弹出窗口内边距设置
}
} // namespace Cubewright::UI
