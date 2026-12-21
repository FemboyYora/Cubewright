// src/core/screenshot.cpp
#include "pch.h"
#include "core/screenshot.h"
#include "graphics/vk.h"
#include "ui/toast.h"
#include "resources/lang.h"
#include <filesystem>
#include <cstdio>
#include <ctime>

// PNG 写入实现（仅本文件包含实现宏，避免与其他翻译单元重复符号）
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

namespace Cubewright {

namespace {
bool s_Pending = false;

// 生成不冲突的文件名：screenshot_YYYYMMDD_HHMMSS.png（同秒重复时追加 _1、_2...）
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

bool Screenshot::IsPending() { return s_Pending; }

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
    // 工作目录为 bin/，截图保存到项目根目录下的 screenshots/
    const fs::path dir = fs::path("..") / "screenshots";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::cerr << "[Screenshot] 创建目录失败: " << dir.string() << " (" << ec.message() << ")" << std::endl;
        UI::Toast::Show(L("ui.screenshot_failed"), true);
        return;
    }

    const fs::path out = MakeUniquePath(dir);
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
}

} // namespace Cubewright
