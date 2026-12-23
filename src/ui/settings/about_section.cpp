// src/ui/settings/about_section.cpp
// 设置-关于页：显示应用图标、版本信息与项目/作者说明。
#include "pch.h"
#include "ui/settings/about_section.h"
#include "loaders/image.h"
#include "graphics/vk.h"
#include "utils/paths.h"
#include "ui/widgets.h"

namespace Cubewright { extern const char* APPLICATION_VERSION; }

namespace Cubewright::UI {

// 关于页Logo：把应用图标PNG上传为Vulkan纹理，静态缓存，只加载一次
static ImTextureID GetLogoTex() {
    static ImTextureID tex = []() -> ImTextureID {
        auto img = IL::LoadWindowIcon(Paths::ResourcePath("images/icon/Cubewright.png"));
        if (!img || img->width <= 0 || img->height <= 0) return ImTextureID(0);
        const int w = img->width, h = img->height;
        if (img->channels != 4) {
            // 非RGBA输入：展开为RGBA8
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
            const int ch = img->channels;
            const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
            for (size_t i = 0; i < n; ++i) {
                if (ch >= 1) rgba[i*4+0] = img->data[i*ch+0];
                if (ch >= 2) rgba[i*4+1] = img->data[i*ch+1];
                if (ch >= 3) rgba[i*4+2] = img->data[i*ch+2];
                if (ch >= 4) rgba[i*4+3] = img->data[i*ch+3];
            }
            const uint64_t id = VK::GetImGuiTextureId(VK::CreateTextureRGBA(rgba.data(), w, h, true));
            return reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(id));
        }
        const uint64_t id = VK::GetImGuiTextureId(
            VK::CreateTextureRGBA(img->data.get(), w, h, true));
        return reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(id));
    }();
    return tex;
}

void AboutSection::Render() {

    // 紧凑行距：设置-关于 页与独立关于窗口共用，减少空白以便一屏展示全部内容
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, US::S(15.0f, 8.0f));

    // Logo区域（应用图标，正方形居中）
    const float logoSize = US::S(104.0f);
    const ImTextureID logoTex = GetLogoTex();
    if (logoTex) {
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - logoSize) * 0.5f);
        ImGui::Image(logoTex, ImVec2(logoSize, logoSize));
    }
    
    // 版本号来自APPLICATION_VERSION，文本模板来自语言文件
    const string versionText = LF("settings.about.version", Cubewright::APPLICATION_VERSION);
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(versionText.c_str()).x) * 0.5f);
    ImGui::Text("%s", versionText.c_str());
    
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(L("settings.about.subtitle").c_str()).x) * 0.5f);
    ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), L("settings.about.subtitle").c_str());
    
    ImGui::Dummy(US::S(0.0f, 12.0f));
    
    // 开发团队
    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.about.team").c_str());
    ImGui::Separator();
    

    ImGui::BulletText(L("settings.about.no_team").c_str());
    ImGui::BulletText(L("settings.about.author").c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::Text("QwQ");
        ImGui::EndTooltip();
    }

    ImGui::Dummy(US::S(0.0f, 12.0f));
    
    // 技术特性
    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.about.features").c_str());
    ImGui::Separator();

    ImGui::BulletText(L("settings.about.f1").c_str());
    ImGui::BulletText(L("settings.about.f2").c_str());
    ImGui::BulletText(L("settings.about.f3").c_str());
    
    ImGui::Dummy(US::S(0.0f, 12.0f));
    

    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.about.about_author").c_str());
    ImGui::Separator();
    ImGui::TextWrapped(L("settings.about.desc").c_str());
    
    ImGui::Dummy(US::S(0.0f, 6.0f));
    // 作者链接：悬停显示半透明字符底纹，点击B站/GitHub用默认浏览器打开，点击QQ复制号码
    ImGui::Text(L("settings.about.bilibili").c_str());
    ImGui::SameLine();
    {
        const char* url = "https://space.bilibili.com/23009587";
        LinkText(url, url);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", url);
    }

    ImGui::Text(L("settings.about.github").c_str());
    ImGui::SameLine();
    {
        const char* url = "https://github.com/FemboyYora";
        LinkText(url, url);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", url);
    }

    ImGui::Text(L("settings.about.qq").c_str());
    ImGui::SameLine();
    {
        const char* qq = "1424040082";
        if (LinkText(qq, nullptr)) ImGui::SetClipboardText(qq);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L("settings.about.copy_qq").c_str());
    }

    ImGui::PopStyleVar();
}
}