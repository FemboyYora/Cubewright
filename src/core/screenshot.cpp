// src/core/screenshot.cpp
// 运行时截图：帧末读取交换链画面并通过stb_image_write保存为PNG文件。
#include "pch.h"
#include "core/screenshot.h"
#include "graphics/vk.h"
#include "ui/toast.h"
#include "utils/paths.h"
#include <cstdio>
#include <ctime>

// PNG写入实现（仅本文件包含实现宏，避免与其他翻译单元重复符号）
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

namespace Cubewright {

namespace {
bool s_Pending = false;
std::string s_OverridePath;   // 非空：保存到指定路径（自动化截图）
bool s_PathSaved = false;     // 指定路径截图已完成

// 生成不冲突的文件名：screenshot_YYYYMMDD_HHMMSS.png（同秒重复时追加_1、_2...）
std::filesystem::path MakeUniquePath(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::time_t now = std::time(nullptr);
    std::tm* tmv = std::localtime(&now);
    if (!tmv) return dir / "screenshot.png";
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "screenshot_%04d%02d%02d_%02d%02d%02d",
                  tmv->tm_year + 1900, tmv->tm_mon + 1, tmv->tm_mday,
                  tmv->tm_hour, tmv->tm_min, tmv->tm_sec);
    std::error_code ec;
    fs::path out = dir / (std::string(stamp) + ".png");
    for (int n = 1; fs::exists(out, ec) && n < 1000; ++n) {
        out = dir / (std::string(stamp) + "_" + std::to_string(n) + ".png");
    }
    return out;
}
} // anonymous namespace

void Screenshot::Request() { s_Pending = true; }

void Screenshot::RequestPath(const std::string& path) {
    s_OverridePath = path;
    s_PathSaved = false;
    s_Pending = true;
}

bool Screenshot::IsPending() { return s_Pending; }

bool Screenshot::ConsumePathSaved() {
    const bool ok = s_PathSaved;
    s_PathSaved = false;
    return ok;
}

void Screenshot::BeginFrame() {
    if (!s_Pending) return;
    s_Pending = false;
    VK::RequestScreenshot();
}

void Screenshot::EndFrame() {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!VK::TakeScreenshot(rgba, w, h)) return;

    namespace fs = std::filesystem;
    // 截图保存到resources同级的screenshots/（源码树布局下即项目根目录的screenshots/），与工作目录无关
    const fs::path resourcesDir(Paths::ResourcesDir());
    const fs::path dir = (resourcesDir.has_parent_path() ? resourcesDir.parent_path() : fs::current_path()) / "screenshots";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::cerr << "[Screenshot] 创建目录失败: " << dir.string() << " (" << ec.message() << ")" << std::endl;
        UI::Toast::Show(L("ui.screenshot_failed"), true);
        return;
    }

    // 指定路径模式（自动化截图）：使用调用方给出的完整路径
    fs::path out;
    const bool usedOverride = !s_OverridePath.empty();
    if (usedOverride) {
        out = fs::path(s_OverridePath);
        if (out.is_relative()) out = dir / out;
        std::error_code pec;
        fs::create_directories(out.parent_path(), pec);
        s_OverridePath.clear();
    } else {
        out = MakeUniquePath(dir);
    }
    const int iw = static_cast<int>(w), ih = static_cast<int>(h);
    const bool ok = (w > 0 && h > 0 && rgba.size() >= static_cast<size_t>(w) * h * 4) &&
                    stbi_write_png(out.string().c_str(), iw, ih, 4, rgba.data(), iw * 4) != 0;
    if (!ok) {
        std::cerr << "[Screenshot] 保存失败: " << out.string() << std::endl;
        UI::Toast::Show(L("ui.screenshot_failed"), true);
        return;
    }
    std::error_code absEc;
    const fs::path absPath = fs::absolute(out, absEc);
    std::cout << "[Screenshot] 截图已保存: " << (absEc ? out.string() : absPath.string())
              << " (" << iw << "x" << ih << ")" << std::endl;
    UI::Toast::Show(L("ui.screenshot_saved"));
    if (usedOverride) s_PathSaved = true;
}

} // namespace Cubewright
