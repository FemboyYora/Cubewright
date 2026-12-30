// src/ui/widgets.cpp
// 通用ImGui控件：自动换行按钮等自定义小部件。
#include "pch.h"
#include "ui/widgets.h"
#include "ui/theme.h"
#include "ui/uiscale.h"
#include "utils/font_defines.h"
#include <cctype>

namespace Cubewright::UI {

namespace {

// UTF-8字符占用的字节数（非法字节按1字节处理，保证折行循环始终前进）
size_t Utf8CharBytes(const char* s, const char* end) {
    if (s >= end) return 0;
    const unsigned char c = static_cast<unsigned char>(*s);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    return std::min<size_t>(len, static_cast<size_t>(end - s));
}

struct WrapMaps {
    std::vector<int> oldToLogical; // 折行文本字节位置 -> 逻辑文本字节位置
    std::vector<int> logToWrapped; // 逻辑文本字节位置 -> 折行后字节位置
};

// 去掉显示用换行后按当前宽度重新折行；maps非空时同时生成光标位置映射
string BuildWrappedText(const char* text, size_t len, float wrapWidth, WrapMaps* maps) {
    string logical;
    logical.reserve(len);
    if (maps) maps->oldToLogical.assign(len + 1, 0);
    for (size_t i = 0; i < len; ) {
        if (maps) maps->oldToLogical[i] = static_cast<int>(logical.size());
        const char c = text[i];
        if (c == '\r') {
            ++i;
            continue;
        }
        if (c == '\n') {
            // 自动换行优先断在空格后或中日韩字符之间；英文单词间的真实换行还原为空格
            const unsigned char prev = logical.empty() ? 0 : static_cast<unsigned char>(logical.back());
            const unsigned char next = (i + 1 < len) ? static_cast<unsigned char>(text[i + 1]) : 0;
            if (prev && next && std::isalnum(prev) && std::isalnum(next)) logical.push_back(' ');
            ++i;
            continue;
        }
        logical.push_back(c);
        ++i;
    }
    if (maps) maps->oldToLogical[len] = static_cast<int>(logical.size());

    string wrapped;
    wrapped.reserve(logical.size() + logical.size() / 16 + 8);
    std::vector<int> logToWrap;
    if (maps) logToWrap.assign(logical.size() + 1, 0);
    if (logical.empty()) {
        if (maps) maps->logToWrapped = std::move(logToWrap);
        return wrapped;
    }

    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    const char* begin = logical.c_str();
    const char* end = begin + logical.size();
    const char* p = begin;
    while (p < end) {
        const char* brk = (font && fontSize > 0.0f && wrapWidth > 0.0f)
            ? font->CalcWordWrapPosition(fontSize, p, end, wrapWidth) : end;
        if (brk <= p) brk = p + Utf8CharBytes(p, end);
        // 续行开头的空格留在上一行末尾，避免行首缩进且还原时保持原始空格
        const char* q = brk;
        while (q < end && (*q == ' ' || *q == '\t')) ++q;
        const size_t logStart = static_cast<size_t>(p - begin);
        const size_t chunkLen = static_cast<size_t>(q - p);
        if (maps) {
            for (size_t k = 0; k < chunkLen; ++k) logToWrap[logStart + k] = static_cast<int>(wrapped.size() + k);
        }
        wrapped.append(p, chunkLen);
        if (maps) logToWrap[logStart + chunkLen] = static_cast<int>(wrapped.size());
        p = q;
        if (p < end) wrapped.push_back('\n');
    }
    if (maps) maps->logToWrapped = std::move(logToWrap);
    return wrapped;
}

// 原地重排缓冲区（bufSize含结尾NUL）；空间不足时保持原样，返回是否发生修改
bool ReflowWrappedBuffer(char* buf, int bufSize, float wrapWidth, int* cursor, int* selStart, int* selEnd, int* outLen) {
    if (!buf || bufSize <= 1) return false;
    const int len = static_cast<int>(std::strlen(buf));
    WrapMaps maps;
    string wrapped = BuildWrappedText(buf, static_cast<size_t>(len), wrapWidth, &maps);
    if (static_cast<int>(wrapped.size()) >= bufSize) return false;
    if (wrapped.size() == static_cast<size_t>(len) && std::memcmp(wrapped.data(), buf, static_cast<size_t>(len)) == 0) return false;

    auto mapPos = [&](int oldPos) -> int {
        const int cur = std::clamp(oldPos, 0, len);
        const int logPos = maps.oldToLogical[static_cast<size_t>(cur)];
        const int clamped = std::clamp(logPos, 0, static_cast<int>(maps.logToWrapped.size()) - 1);
        return maps.logToWrapped[static_cast<size_t>(clamped)];
    };
    if (cursor) *cursor = mapPos(*cursor);
    if (selStart) *selStart = mapPos(*selStart);
    if (selEnd) *selEnd = mapPos(*selEnd);
    std::memcpy(buf, wrapped.data(), wrapped.size());
    buf[wrapped.size()] = '\0';
    if (outLen) *outLen = static_cast<int>(wrapped.size());
    return true;
}

struct MultilineWrapCtx {
    float wrapWidth = 0.0f;
};

int MultilineWrapCallback(ImGuiInputTextCallbackData* data) {
    if (!data || !data->UserData) return 0;
    if (data->EventFlag != ImGuiInputTextFlags_CallbackEdit &&
        data->EventFlag != ImGuiInputTextFlags_CallbackAlways) return 0;
    const auto* ctx = static_cast<const MultilineWrapCtx*>(data->UserData);
    int cursor = data->CursorPos;
    int selStart = data->SelectionStart;
    int selEnd = data->SelectionEnd;
    int outLen = data->BufTextLen;
    if (ReflowWrappedBuffer(data->Buf, data->BufSize, ctx->wrapWidth, &cursor, &selStart, &selEnd, &outLen)) {
        data->CursorPos = cursor;
        data->SelectionStart = selStart;
        data->SelectionEnd = selEnd;
        data->BufTextLen = outLen;
        data->BufDirty = true;
    }
    return 0;
}

} // namespace

bool WrappedButton(const char* label, const ImVec2& size_arg) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    ImGuiContext& g = *GImGui;
    const ImGuiStyle& style = g.Style;
    const ImGuiID id = window->GetID(label);
    const ImVec2 pos = window->DC.CursorPos;
    const ImVec2 size = size_arg;
    ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));

    ImGui::ItemSize(bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(bb, id)) return false;

    // 交互状态（InvisibleButton语义：点击/hover/held）
    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_None);

    // 根据状态选择按钮颜色（自动使用当前PushStyleColor的颜色）
    ImU32 col = ImGui::GetColorU32(
        (held && hovered) ? ImGuiCol_ButtonActive :
        hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button
    );

    // 键盘导航高亮
    ImGui::RenderNavHighlight(bb, id);
    // 背景（圆角矩形）
    ImGui::RenderFrame(bb.Min, bb.Max, col, true, style.FrameRounding);

    // 文字区域：按钮内缩FramePadding
    const ImVec2 textMin = ImVec2(bb.Min.x + style.FramePadding.x, bb.Min.y + style.FramePadding.y);
    const ImVec2 textMax = ImVec2(bb.Max.x - style.FramePadding.x, bb.Max.y - style.FramePadding.y);
    const float wrapWidth = textMax.x - textMin.x;
    if (wrapWidth <= 0.0f) return pressed;

    // 计算换行后的文字总高度，用于垂直居中
    const float lineHeight = ImGui::GetTextLineHeight();
    // 用WrapText计算行数（临时计算，不绘制）
    const char* textBegin = label;
    const char* textEnd = nullptr; // 以'\0'结尾
    float totalHeight = ImGui::CalcTextSize(textBegin, textEnd, true, wrapWidth).y;
    float textY = textMin.y + (textMax.y - textMin.y - totalHeight) * 0.5f;
    if (textY < textMin.y) textY = textMin.y;

    // 水平居中：wrap模式下第一行不一定占满宽度，这里按整体左对齐绘制后由wrap控制；
    // 为让短文字居中，先测量首行宽度；长文字换行时按左对齐更易读。
    float firstLineWidth = ImGui::CalcTextSize(textBegin, textEnd, false, 0.0f).x;
    float textX = textMin.x;
    if (firstLineWidth > 0.0f && firstLineWidth <= wrapWidth) {
        // 单行：水平居中
        textX = textMin.x + (wrapWidth - firstLineWidth) * 0.5f;
    }

    // 绘制自动换行文字。限制裁剪区域为按钮本身，避免换行后的文字
    // 溢出到按钮外部（例如窄面板中的长标签会叠到下一行按钮上）。
    // 注意：bb.Min/bb.Max已经是屏幕绝对坐标（来自window->DC.CursorPos），
    // 不能再叠加window->Pos，否则裁剪区偏移到窗口之外，文字会被全部裁掉。
    ImGui::PushClipRect(bb.Min, bb.Max, true);
    ImGui::RenderTextWrapped(ImVec2(textX, textY), label, nullptr, wrapWidth);
    ImGui::PopClipRect();

    return pressed;
}

int CardGridColumns(float availWidth, float targetCardWidth, int minColumns, int maxColumns) {
    if (minColumns < 1) minColumns = 1;
    if (maxColumns < minColumns) maxColumns = minColumns;
    const float cellPad = US::S(16.0f); // 单元格左右内边距之和，与各列表的CellPadding保持一致
    const float target = US::S(targetCardWidth) + cellPad;
    if (target <= 0.0f) return minColumns;
    int cols = static_cast<int>((availWidth + cellPad) / target);
    if (cols < minColumns) cols = minColumns;
    if (cols > maxColumns) cols = maxColumns;
    return cols;
}

bool LinkText(const char* label, const char* url) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems || !label) return false;

    ImGuiContext& g = *GImGui;
    const ImGuiID id = window->GetID(label);

    // 文字绘制位置（与同一行的ImGui::Text基线一致）；底纹框在文字四周外扩少量内边距，避免贴字
    const ImVec2 textSize = ImGui::CalcTextSize(label, nullptr, false);
    const ImVec2 linePos = window->DC.CursorPos;
    const ImVec2 textPos(linePos.x, linePos.y + window->DC.CurrLineTextBaseOffset);
    const ImVec2 pad = US::S(7.0f, 3.0f);
    const ImRect bb(ImVec2(textPos.x - pad.x, textPos.y - pad.y),
                    ImVec2(textPos.x + textSize.x + pad.x, textPos.y + textSize.y + pad.y));

    // 占位尺寸取“文字+内边距”：底纹有呼吸空间，同时后续换行自然与链接拉开一点距离
    ImGui::ItemSize(ImVec2(textSize.x + pad.x * 2.0f, textSize.y + pad.y * 2.0f), 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        // 半透明字符底纹：跟随主题文字色（深色主题为浅色半透明、浅色主题为深色半透明）
        const ImVec4 t = Theme::Text();
        window->DrawList->AddRectFilled(bb.Min, bb.Max,
            ImGui::GetColorU32(ImVec4(t.x, t.y, t.z, held ? 0.26f : 0.16f)), US::S(4.0f));
    }

    const ImVec4 col = hovered ? Theme::AccentHover() : Theme::Accent();
    window->DrawList->AddText(textPos, ImGui::GetColorU32(col), label, nullptr);

    if (pressed && url && url[0]) {
        ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
        if (pio.Platform_OpenInShellFn)
            pio.Platform_OpenInShellFn(ImGui::GetCurrentContext(), url);
    }
    return pressed;
}

float DrawCenteredWrappedText(ImDrawList* dl, const char* text, float centerX, float topY,
                              float maxWidth, ImU32 color) {
    if (!dl || !text || !*text || maxWidth <= 0.0f) return 0.0f;
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    const float lineHeight = ImGui::GetTextLineHeight();
    if (!font || fontSize <= 0.0f) return 0.0f;

    auto widthOf = [&](const string& s) -> float {
        if (s.empty()) return 0.0f;
        return font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, s.c_str(), s.c_str() + s.size()).x;
    };

    // 逐词（ASCII连续非空白串）或逐字符（CJK等按UTF-8码点）贪心折行，保留原文中的空格
    std::vector<string> lines;
    string line;
    const size_t n = std::strlen(text);
    size_t i = 0;
    while (i < n) {
        if (text[i] == ' ') {
            ++i;
            if (!line.empty() && line.back() != ' ') line.push_back(' ');
            continue;
        }
        size_t j = i + 1;
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            while (j < n) {
                const unsigned char d = static_cast<unsigned char>(text[j]);
                if (d <= ' ' || d >= 0x80) break;
                ++j;
            }
        } else {
            while (j < n && (static_cast<unsigned char>(text[j]) & 0xC0) == 0x80) ++j;
        }
        const string word(text + i, j - i);
        if (!line.empty() && widthOf(line + word) > maxWidth) {
            while (!line.empty() && line.back() == ' ') line.pop_back();
            lines.push_back(line);
            line = word;
        } else {
            line += word;
        }
        i = j;
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    if (!line.empty()) lines.push_back(line);
    if (lines.empty()) return 0.0f;

    float y = topY;
    for (const string& l : lines) {
        const float w = widthOf(l);
        dl->AddText(font, fontSize, ImVec2(centerX - w * 0.5f, y), color, l.c_str(), l.c_str() + l.size());
        y += lineHeight;
    }
    return y - topY;
}

bool InputTextMultilineWrapped(const char* label, char* buf, size_t buf_size, const ImVec2& size,
                               ImGuiInputTextFlags flags) {
    if (!buf || buf_size < 2) return false;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float wrapWidth = std::max(1.0f, size.x - style.FramePadding.x * 2.0f - US::S(2.0f));
    const bool active = ImGui::GetActiveID() == ImGui::GetID(label);
    if (!active) {
        // 非编辑状态下按当前宽度折行（打开弹窗回填长描述或窗口尺寸变化时生效）
        ReflowWrappedBuffer(buf, static_cast<int>(buf_size), wrapWidth, nullptr, nullptr, nullptr, nullptr);
    }
    MultilineWrapCtx ctx{wrapWidth};
    return ImGui::InputTextMultiline(label, buf, buf_size, size,
                                     flags | ImGuiInputTextFlags_CallbackEdit | ImGuiInputTextFlags_CallbackAlways,
                                     &MultilineWrapCallback, &ctx);
}

string UnwrapWrappedText(const string& text) {
    string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') continue;
        if (c == '\n') {
            const unsigned char prev = out.empty() ? 0 : static_cast<unsigned char>(out.back());
            const unsigned char next = (i + 1 < text.size()) ? static_cast<unsigned char>(text[i + 1]) : 0;
            if (prev && next && std::isalnum(prev) && std::isalnum(next)) out.push_back(' ');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

void DrawImagePlaceholder(ImDrawList* dl, const ImVec2& min, const ImVec2& max,
                          float rounding, float iconRatio) {
    if (!dl) return;
    dl->AddRectFilled(min, max, Theme::PreviewBg(), rounding);
    ImFont* font = ImGui::GetFont();
    if (!font) return;
    const float side = std::max(1.0f, std::min(max.x - min.x, max.y - min.y));
    const float iconSize = std::max(1.0f, side * iconRatio);
    const ImVec2 iconDim = font->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, ICON_FA_IMAGE);
    const ImVec2 c((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
    dl->AddText(font, iconSize, ImVec2(c.x - iconDim.x * 0.5f, c.y - iconDim.y * 0.5f),
                Theme::CardIcon(), ICON_FA_IMAGE);
}

} // namespace Cubewright::UI
