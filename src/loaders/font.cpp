// src/loaders/font.cpp
// 界面字体加载：通过 ImGui 字体系统加载英文/中文字体（含合并与字形范围）以及 Font Awesome 图标字体。
#include "pch.h"
#include "loaders/font.h"
#include "loaders/progress_tracker.h"
#include "utils/defines.h"
#include "utils/font_defines.h"
#include "utils/paths.h"

#include <cstdlib>

// 外部函数声明
extern int utf8_conv_unicode(unsigned int* out_char, const char* in_text, const char* in_text_end);
namespace Cubewright {

namespace {

std::string FirstExistingFont(const std::vector<std::string>& candidates) {
    std::error_code ec;
    for (const auto& p : candidates) {
        if (p.empty()) continue;
        ec.clear();
        if (fs::is_regular_file(fs::path(p), ec) && !ec) return p;
    }
    return {};
}

// 基础（拉丁）字体：Windows 保持原来的 Consolas；其他平台按常见发行版路径查找。
std::string ResolveLatinFont() {
    std::vector<std::string> candidates;
    if (const char* env = std::getenv("CUBEWRIGHT_FONT_LATIN"); env && *env) {
        candidates.emplace_back(env);
    }
#ifdef _WIN32
    candidates.push_back("C:/Windows/Fonts/consola.ttf");
    candidates.push_back("C:/Windows/Fonts/segoeui.ttf");
#elif defined(__APPLE__)
    candidates.push_back("/System/Library/Fonts/Supplemental/Arial.ttf");
    candidates.push_back("/System/Library/Fonts/Supplemental/Verdana.ttf");
    candidates.push_back("/Library/Fonts/Arial.ttf");
#else
    candidates.push_back("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
    candidates.push_back("/usr/share/fonts/dejavu/DejaVuSans.ttf");
    candidates.push_back("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf");
    candidates.push_back("/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf");
    candidates.push_back("/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf");
    candidates.push_back("/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf");
    candidates.push_back("/usr/share/fonts/noto/NotoSans-Regular.ttf");
    candidates.push_back("/usr/share/fonts/truetype/freefont/FreeSans.ttf");
#endif
    return FirstExistingFont(candidates);
}

// 中文字体：Windows 保持原来的等线（Deng.ttf）；其他平台查找常见 CJK 字体。
std::string ResolveCjkFont() {
    std::vector<std::string> candidates;
    if (const char* env = std::getenv("CUBEWRIGHT_FONT_CJK"); env && *env) {
        candidates.emplace_back(env);
    }
#ifdef _WIN32
    candidates.push_back("C:/Windows/Fonts/Deng.ttf");
    candidates.push_back("C:/Windows/Fonts/msyh.ttc");
    candidates.push_back("C:/Windows/Fonts/simhei.ttf");
#elif defined(__APPLE__)
    candidates.push_back("/System/Library/Fonts/PingFang.ttc");
    candidates.push_back("/System/Library/Fonts/STHeiti Medium.ttc");
    candidates.push_back("/System/Library/Fonts/Hiragino Sans GB.ttc");
#else
    candidates.push_back("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc");
    candidates.push_back("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc");
    candidates.push_back("/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc");
    candidates.push_back("/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf");
    candidates.push_back("/usr/share/fonts/truetype/wqy/wqy-microhei.ttc");
    candidates.push_back("/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc");
    candidates.push_back("/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc");
    candidates.push_back("/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf");
#endif
    return FirstExistingFont(candidates);
}

} // namespace

// 辅助函数：加载带中文字体合并的字体
ImFont* FL::AddFontWithMergedCN(
    const char* en_font_path, 
    float size, 
    const char* cn_font_path,
    const ImVector<ImWchar>& cn_ranges,
    const char* fa_font_path,
    const ImWchar* fa_ranges,
    float cn_offset_y,
    float fa_offset_y
) {
    ImGuiIO& io = ImGui::GetIO();

    // 基础字体路径为空或文件不存在时直接返回，避免 ImGui 内部断言
    if (!en_font_path || !*en_font_path || !fs::exists(en_font_path)) {
        std::cerr << "无法加载英文字体: " << (en_font_path ? en_font_path : "") << std::endl;
        return nullptr;
    }

    // 加载基础字体（英文字体）
    ImFont* font = io.Fonts->AddFontFromFileTTF(
        en_font_path,
        size,
        nullptr,
        io.Fonts->GetGlyphRangesDefault()
    );
    
    if (!font) {
        std::cerr << "无法加载英文字体: " << en_font_path << std::endl;
        return nullptr;
    }
    
    // 合并中文字体（找不到 CJK 字体时仅使用基础字体，不阻塞启动）
    if (cn_font_path && *cn_font_path) {
        if (fs::exists(cn_font_path)) {
            ImFontConfig cn_config;
            cn_config.MergeMode = true;
            cn_config.GlyphOffset.y = cn_offset_y;

            io.Fonts->AddFontFromFileTTF(
                cn_font_path,
                size, // 中文字体大小与英文字体相同
                &cn_config,
                cn_ranges.Data
            );
        } else {
            std::cerr << "中文字体文件不存在: " << cn_font_path << std::endl;
        }
    } else {
        std::cerr << "[Font] 未找到可用的中文字体，中文可能显示为占位符" << std::endl;
    }
    
    // 合并图标字体
    if (fs::exists(fa_font_path)) {
        ImFontConfig fa_config;
        fa_config.MergeMode = true;
        fa_config.GlyphOffset.y = fa_offset_y;
        fa_config.GlyphMinAdvanceX = 20.0f;
        fa_config.PixelSnapH = true;
        
        io.Fonts->AddFontFromFileTTF(
            fa_font_path,
            size * 0.9f, // 图标字体稍小
            &fa_config,
            fa_ranges
        );
    } else std::cerr << "图标字体文件不存在: " << fa_font_path << std::endl;
    
    return font;
}

// 加载自定义字体
void FL::LoadFonts() {
    // 添加字体加载任务
    ProgressTracker::Get().AddResource(
        ProgressTracker::FONT, 
        "fonts"
    );

    ImGuiIO& io = ImGui::GetIO();
    ImFontGlyphRangesBuilder builder;

    // 构建中文字符范围（仅使用ImWideCharRanges）
    builder.Clear();
    auto font_config = Utils::JsonConfig::LoadFontConfig(FONT_PATH + string("custom_chars.json"));
    UnicodeRanges(builder, font_config.unicode_ranges);

    ImVector<ImWchar> cn_ranges;
    builder.BuildRanges(&cn_ranges);

    // 定义字体路径：Windows 沿用系统字体，Linux/macOS 按候选列表查找常见系统字体；
    // 也可用环境变量 CUBEWRIGHT_FONT_LATIN / CUBEWRIGHT_FONT_CJK 显式指定字体文件。
    const string en_font_path_str = ResolveLatinFont();
    const string cn_font_path_str = ResolveCjkFont();
    if (en_font_path_str.empty()) {
        std::cerr << "[Font] 未找到可用的基础字体，将使用 ImGui 默认字体" << std::endl;
        io.Fonts->AddFontDefault();
    }
    const char* en_font_path = en_font_path_str.c_str();
    const char* cn_font_path = cn_font_path_str.c_str();
    string fa_path_str = FONT_PATH + string("Font Awesome 6 Free-Solid-900.otf");
    const char* fa_font_path = fa_path_str.c_str();
    
    // 图标范围定义
    static const ImWchar fa_ranges[] = {
        ICON_MIN_FA, ICON_MAX_FA, // 完整图标范围
        0
    };

    // 加载不同尺寸的字体
    // 大标题字体(100px)
    largeTitleFont = AddFontWithMergedCN(
        en_font_path, 
        100.0f, 
        cn_font_path,
        cn_ranges,
        fa_font_path,
        fa_ranges,
        4.0f,  // 中文垂直偏移
        -4.0f  // 图标垂直偏移
    );
    
    // 副标题字体(50px)
    subtitleFont = AddFontWithMergedCN(
        en_font_path, 
        50.0f, 
        cn_font_path,
        cn_ranges,
        fa_font_path,
        fa_ranges,
        1.5f,  // 中文垂直偏移
        -1.5f  // 图标垂直偏移
    );
    
    // 标题字体(40px)
    headerFont = AddFontWithMergedCN(
        en_font_path, 
        40.0f, 
        cn_font_path,
        cn_ranges,
        fa_font_path,
        fa_ranges,
        1.0f,  // 中文垂直偏移
        -1.0f  // 图标垂直偏移
    );
    
    // 默认字体(30px)
    defaultFont = AddFontWithMergedCN(
        en_font_path, 
        30.0f, 
        cn_font_path,
        cn_ranges,
        fa_font_path,
        fa_ranges,
        0.5f,  // 中文垂直偏移
        -0.5f  // 图标垂直偏移
    );
    
    // 设置默认字体.优先级：默认字体>标题字体>副标题字体>大标题字体
    io.FontDefault = defaultFont ? defaultFont : headerFont ? headerFont : subtitleFont ? subtitleFont : largeTitleFont;
    

    // 构建字体集
    // io.Fonts->Build();

    // 更新进度：字体加载完成
    ProgressTracker::Get().FinishResource(
        ProgressTracker::FONT, 
        "fonts"
    );
}

// 字体获取接口实现
ImFont* FL::GetLargeTitleFont() { 
    return largeTitleFont ? largeTitleFont : GetDefaultFont(); 
}

ImFont* FL::GetSubtitleFont() { 
    return subtitleFont ? subtitleFont : GetDefaultFont(); 
}

ImFont* FL::GetHeaderFont() { 
    return headerFont ? headerFont : GetDefaultFont(); 
}

ImFont* FL::GetDefaultFont() { 
    return defaultFont ? defaultFont : ImGui::GetFont(); 
}

// 从Unicode范围构建字符集
void FL::UnicodeRanges(IFGRB& builder, const std::vector<ImWchar>& ranges) {
    // 直接添加预定义的Unicode范围
    for (size_t i = 0; i < ranges.size(); ) {
        if (ranges[i] == 0) break;
        builder.AddRanges(&ranges[i]);
        i += 2; // 跳过范围对
    }
}
}
