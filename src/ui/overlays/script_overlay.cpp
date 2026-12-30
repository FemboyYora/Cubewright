// src/ui/overlays/script_overlay.cpp
// Lua 2D覆盖层实现：指令队列+ ImGui前景绘制+点击/输入控件即时交互。
#include "pch.h"
#include "ui/overlays/script_overlay.h"
#include "loaders/font.h"
#include "loaders/texture.h"
#include "resources/texture.h"
#include "graphics/vk.h"
#include "core/inputs.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace Cubewright::UI::ScriptOverlay {

namespace {

constexpr float kDesignW = 1920.0f;
constexpr float kDesignH = 1080.0f;

enum class CmdType {
    Rect, RectOutline, Image, ImageRect, ImageRot, Background, Text, Button, Bar,
    Circle, CircleOutline, Line, ClipPush, ClipPop
};

struct Cmd {
    CmdType type = CmdType::Rect;
    float x = 0, y = 0, w = 0, h = 0;
    float r = 1, g = 1, b = 1, a = 1;
    float r2 = 1, g2 = 1, b2 = 1, a2 = 0; // 次色：图片tint / 悬停色 / 进度条底色
    float radius = 0.0f;
    float thickness = 1.0f;
    float ratio = 1.0f;
    float fontSize = 30.0f;
    float angle = 0.0f;
    float x2 = 0.0f, y2 = 0.0f;
    float sx = 0.0f, sy = 0.0f, sw = 0.0f, sh = 0.0f;
    int align = 0;
    std::string text;
    std::string id;
};

struct CachedTexture {
    TexturePtr tex;
    int width = 0;
    int height = 0;
};

struct TextFieldState {
    std::string text;
    std::string lastOutput;
    size_t cursor = 0;
    bool focused = false;
    bool initialized = false;
    bool touched = false; // 本帧是否仍被脚本提交（未提交的输入框自动失焦）
    float scroll = 0.0f;
};

std::vector<Cmd> s_Cmds;
std::unordered_map<std::string, CachedTexture> s_TexCache;
std::unordered_set<std::string> s_Clicks;
std::unordered_set<std::string> s_Submitted;
std::unordered_set<std::string> s_Hovered;
std::unordered_map<std::string, TextFieldState> s_TextFields;
std::string s_ActiveSlider;
bool s_HoverValid = false;
bool s_ClickConsumed = false; // 本帧左键点击已被即时控件消费（按钮不再响应）

ImTextureID GetImageId(const std::string& path, int* outW = nullptr, int* outH = nullptr) {
    auto it = s_TexCache.find(path);
    if (it == s_TexCache.end()) {
        TexturePtr tex = TL::LoadSync(path, "texture_diffuse");
        CachedTexture ct;
        ct.tex = tex;
        if (tex && tex->m_Valid.load(std::memory_order_acquire) && tex->ID.load() != 0) {
            int w = 0, h = 0;
            std::vector<uint8_t> rgba;
            if (VK::GetTextureCPU(static_cast<VK::TexHandle>(tex->ID.load()), w, h, rgba)) {
                ct.width = w;
                ct.height = h;
            }
        }
        it = s_TexCache.emplace(path, std::move(ct)).first;
    }
    const CachedTexture& ct = it->second;
    if (!ct.tex || !ct.tex->m_Valid.load(std::memory_order_acquire)) return ImTextureID(0);
    const uint64_t imguiId = VK::GetImGuiTextureId(static_cast<VK::TexHandle>(ct.tex->ID.load()));
    if (outW) *outW = ct.width;
    if (outH) *outH = ct.height;
    return reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(imguiId));
}

ImU32 Col(float r, float g, float b, float a) {
    return IM_COL32(static_cast<int>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f),
                    static_cast<int>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f),
                    static_cast<int>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f),
                    static_cast<int>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f));
}

struct Viewport {
    ImVec2 origin{0, 0};
    float sx = 1.0f, sy = 1.0f;
    float pxX(float x) const { return origin.x + x * sx; }
    float pxY(float y) const { return origin.y + y * sy; }
};

Viewport GetViewport() {
    Viewport vp;
    if (ImGuiViewport* v = ImGui::GetMainViewport()) {
        vp.origin = v->Pos;
        vp.sx = v->Size.x / kDesignW;
        vp.sy = v->Size.y / kDesignH;
    }
    if (vp.sx <= 0.0f) vp.sx = 1.0f;
    if (vp.sy <= 0.0f) vp.sy = 1.0f;
    return vp;
}

ImFont* GetFont() {
    ImFont* f = FL::GetDefaultFont();
    return f ? f : ImGui::GetFont();
}

struct MouseInfo {
    bool valid = false;
    float x = 0.0f, y = 0.0f;
    bool clicked = false;
    bool down = false;
};

MouseInfo QueryMouse() {
    MouseInfo m;
    const ImGuiIO& io = ImGui::GetIO();
    if (!(io.MousePos.x > -1e5f && io.MousePos.y > -1e5f)) return m;
    const Viewport vp = GetViewport();
    m.valid = true;
    m.x = (io.MousePos.x - vp.origin.x) / vp.sx;
    m.y = (io.MousePos.y - vp.origin.y) / vp.sy;
    m.clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    m.down = io.MouseDown[0];
    return m;
}

bool InRect(const MouseInfo& m, float x, float y, float w, float h) {
    return m.valid && m.x >= x && m.x <= x + w && m.y >= y && m.y <= y + h;
}

float TextWidthDesign(ImFont* font, const std::string& text, float sizeDesign, const Viewport& vp,
                      size_t byteEnd = std::string::npos) {
    if (!font || text.empty()) return 0.0f;
    const float pxSize = std::max(sizeDesign * vp.sy, 1.0f);
    const char* begin = text.data();
    const char* end = (byteEnd == std::string::npos) ? (text.data() + text.size())
                                                     : (text.data() + std::min(byteEnd, text.size()));
    const ImVec2 ts = font->CalcTextSizeA(pxSize, FLT_MAX, 0.0f, begin, end);
    return ts.x / vp.sx;
}

float TextHeightDesign(ImFont* font, float sizeDesign, const Viewport& vp) {
    if (!font) return sizeDesign;
    const float pxSize = std::max(sizeDesign * vp.sy, 1.0f);
    const ImVec2 ts = font->CalcTextSizeA(pxSize, FLT_MAX, 0.0f, "Ag");
    return ts.y / vp.sy;
}

void DrawTextAligned(ImDrawList* dl, ImFont* font, const std::string& text, const Viewport& vp,
                     float x, float y, float sizeDesign, int align, ImU32 col) {
    if (text.empty()) return;
    const float pxSize = std::max(sizeDesign * vp.sy, 1.0f);
    const ImVec2 ts = font->CalcTextSizeA(pxSize, FLT_MAX, 0.0f, text.c_str());
    float px = vp.pxX(x);
    if (align == 1) px -= ts.x * 0.5f;
    else if (align == 2) px -= ts.x;
    dl->AddText(font, pxSize, ImVec2(px, vp.pxY(y)), col, text.c_str());
}

// 按钮/文本垂直居中辅助：按字号计算文字高度并让文本在矩形内垂直居中
void DrawTextCenteredInRect(ImDrawList* dl, ImFont* font, const std::string& text, const Viewport& vp,
                            float x, float y, float w, float h, float sizeDesign, ImU32 col) {
    if (text.empty()) return;
    const float pxSize = std::max(sizeDesign * vp.sy, 1.0f);
    const ImVec2 ts = font->CalcTextSizeA(pxSize, FLT_MAX, 0.0f, text.c_str());
    const float px = vp.pxX(x) + (w * vp.sx - ts.x) * 0.5f;
    const float py = vp.pxY(y) + (h * vp.sy - ts.y) * 0.5f;
    dl->AddText(font, pxSize, ImVec2(px, py), col, text.c_str());
}

// ---------------- UTF-8辅助（文本输入框） ----------------
size_t PrevUtf8(const std::string& s, size_t pos) {
    if (pos == 0) return 0;
    if (pos > s.size()) pos = s.size();
    --pos;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) --pos;
    return pos;
}

size_t NextUtf8(const std::string& s, size_t pos) {
    if (pos >= s.size()) return s.size();
    ++pos;
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) ++pos;
    return pos;
}

int CountUtf8(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}

void AppendUtf8(std::string& out, unsigned int cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

size_t PickCursorAtX(ImFont* font, const std::string& text, float sizeDesign, const Viewport& vp, float localX) {
    if (text.empty()) return 0;
    size_t bestPos = 0;
    float bestDist = FLT_MAX;
    size_t pos = 0;
    while (true) {
        const float w = TextWidthDesign(font, text, sizeDesign, vp, pos);
        const float d = std::fabs(w - localX);
        if (d < bestDist) { bestDist = d; bestPos = pos; }
        if (pos >= text.size()) break;
        pos = NextUtf8(text, pos);
    }
    return bestPos;
}

} // namespace

void ClearCommands() {
    s_Cmds.clear();
    s_HoverValid = false;
    s_Hovered.clear();
    s_ClickConsumed = false;
    for (auto& kv : s_TextFields) kv.second.touched = false;
}

void Rect(float x, float y, float w, float h, float r, float g, float b, float a, float radius) {
    Cmd c;
    c.type = CmdType::Rect;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.r = r; c.g = g; c.b = b; c.a = a;
    c.radius = radius;
    s_Cmds.push_back(std::move(c));
}

void RectOutline(float x, float y, float w, float h, float r, float g, float b, float a,
                 float thickness, float radius) {
    Cmd c;
    c.type = CmdType::RectOutline;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.r = r; c.g = g; c.b = b; c.a = a;
    c.thickness = thickness;
    c.radius = radius;
    s_Cmds.push_back(std::move(c));
}

void Image(const std::string& path, float x, float y, float w, float h, float alpha,
           float tr, float tg, float tb) {
    Cmd c;
    c.type = CmdType::Image;
    c.text = path;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.a = alpha;
    c.r2 = tr; c.g2 = tg; c.b2 = tb;
    s_Cmds.push_back(std::move(c));
}

void ImageRect(const std::string& path, float x, float y, float w, float h,
               float sx, float sy, float sw, float sh, float alpha,
               float tr, float tg, float tb) {
    Cmd c;
    c.type = CmdType::ImageRect;
    c.text = path;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.sx = sx; c.sy = sy; c.sw = sw; c.sh = sh;
    c.a = alpha;
    c.r2 = tr; c.g2 = tg; c.b2 = tb;
    s_Cmds.push_back(std::move(c));
}

void ImageRot(const std::string& path, float cx, float cy, float w, float h, float angleRad, float alpha,
              float tr, float tg, float tb) {
    Cmd c;
    c.type = CmdType::ImageRot;
    c.text = path;
    c.x = cx; c.y = cy; c.w = w; c.h = h;
    c.angle = angleRad;
    c.a = alpha;
    c.r2 = tr; c.g2 = tg; c.b2 = tb;
    s_Cmds.push_back(std::move(c));
}

void Circle(float cx, float cy, float radius, float r, float g, float b, float a) {
    Cmd c;
    c.type = CmdType::Circle;
    c.x = cx; c.y = cy; c.ratio = radius;
    c.r = r; c.g = g; c.b = b; c.a = a;
    s_Cmds.push_back(std::move(c));
}

void CircleOutline(float cx, float cy, float radius, float r, float g, float b, float a, float thickness) {
    Cmd c;
    c.type = CmdType::CircleOutline;
    c.x = cx; c.y = cy; c.ratio = radius;
    c.r = r; c.g = g; c.b = b; c.a = a;
    c.thickness = thickness;
    s_Cmds.push_back(std::move(c));
}

void Line(float x1, float y1, float x2, float y2, float r, float g, float b, float a, float thickness) {
    Cmd c;
    c.type = CmdType::Line;
    c.x = x1; c.y = y1; c.x2 = x2; c.y2 = y2;
    c.r = r; c.g = g; c.b = b; c.a = a;
    c.thickness = thickness;
    s_Cmds.push_back(std::move(c));
}

void Background(const std::string& path, float alpha) {
    Cmd c;
    c.type = CmdType::Background;
    c.text = path;
    c.a = alpha;
    s_Cmds.push_back(std::move(c));
}

void PushClip(float x, float y, float w, float h) {
    Cmd c;
    c.type = CmdType::ClipPush;
    c.x = x; c.y = y; c.w = w; c.h = h;
    s_Cmds.push_back(std::move(c));
}

void PopClip() {
    Cmd c;
    c.type = CmdType::ClipPop;
    s_Cmds.push_back(std::move(c));
}

void Text(const std::string& text, float x, float y, float size, float r, float g, float b, float a, int align) {
    Cmd c;
    c.type = CmdType::Text;
    c.text = text;
    c.x = x; c.y = y; c.fontSize = size; c.align = align;
    c.r = r; c.g = g; c.b = b; c.a = a;
    s_Cmds.push_back(std::move(c));
}

void MeasureText(const std::string& text, float size, float& outWidth, float& outHeight) {
    const Viewport vp = GetViewport();
    ImFont* font = GetFont();
    if (!font) {
        outWidth = size * 0.5f * static_cast<float>(text.size());
        outHeight = size;
        return;
    }
    const float pxSize = std::max(size * vp.sy, 1.0f);
    const ImVec2 ts = font->CalcTextSizeA(pxSize, FLT_MAX, 0.0f, text.empty() ? "Ag" : text.c_str());
    outWidth = text.empty() ? 0.0f : ts.x / vp.sx;
    outHeight = ts.y / vp.sy;
}

void Button(const std::string& id, const std::string& label, float x, float y, float w, float h,
            float cr, float cg, float cb, float ca, float hr, float hg, float hb, float ha,
            float tr, float tg, float tb, float ta, float fontSize) {
    Cmd c;
    c.type = CmdType::Button;
    c.id = id;
    c.text = label;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.r = cr; c.g = cg; c.b = cb; c.a = ca;
    c.r2 = hr; c.g2 = hg; c.b2 = hb; c.a2 = ha;
    c.thickness = ta; // 借用：文本透明度
    c.fontSize = fontSize;
    // 文本颜色存入radius字段不可行（需要3通道），改为固定白色并在绘制时使用
    s_Cmds.push_back(std::move(c));
}

void Bar(float x, float y, float w, float h, float ratio,
         float fr, float fg, float fb, float fa, float br, float bg, float bb, float ba, float radius) {
    Cmd c;
    c.type = CmdType::Bar;
    c.x = x; c.y = y; c.w = w; c.h = h;
    c.ratio = ratio;
    c.r = fr; c.g = fg; c.b = fb; c.a = fa;
    c.r2 = br; c.g2 = bg; c.b2 = bb; c.a2 = ba;
    c.radius = radius;
    s_Cmds.push_back(std::move(c));
}

// ============================================================================
// 即时交互控件
// ============================================================================

std::string TextField(const std::string& id, float x, float y, float w, float h,
                      const std::string& value, const TextFieldStyle& style) {
    const Viewport vp = GetViewport();
    ImFont* font = GetFont();
    ImGuiIO& io = ImGui::GetIO();
    const MouseInfo mouse = QueryMouse();

    TextFieldState& st = s_TextFields[id];
    st.touched = true;
    if (!st.initialized) {
        st.text = value;
        st.lastOutput = value;
        st.cursor = st.text.size();
        st.initialized = true;
    }
    if (!st.focused) {
        // 未聚焦时完全由调用方传入的value驱动
        if (st.text != value) {
            st.text = value;
            st.cursor = std::min(st.cursor, st.text.size());
        }
        st.scroll = 0.0f;
    }

    const float padX = 12.0f;
    const float innerW = std::max(w - padX * 2.0f, 1.0f);

    if (mouse.clicked && InRect(mouse, x, y, w, h)) {
        for (auto& kv : s_TextFields) {
            if (kv.first != id) kv.second.focused = false;
        }
        st.focused = true;
        s_ClickConsumed = true;
        const float localX = mouse.x - (x + padX) + st.scroll;
        st.cursor = PickCursorAtX(font, st.text, style.fontSize, vp, localX);
    } else if (mouse.clicked && st.focused && !InRect(mouse, x, y, w, h)) {
        st.focused = false;
    }

    if (st.focused) {
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, true) && st.cursor > 0) {
            const size_t prev = PrevUtf8(st.text, st.cursor);
            st.text.erase(prev, st.cursor - prev);
            st.cursor = prev;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, true) && st.cursor < st.text.size()) {
            const size_t next = NextUtf8(st.text, st.cursor);
            st.text.erase(st.cursor, next - st.cursor);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true) && st.cursor > 0) {
            st.cursor = PrevUtf8(st.text, st.cursor);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true) && st.cursor < st.text.size()) {
            st.cursor = NextUtf8(st.text, st.cursor);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Home)) st.cursor = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_End)) st.cursor = st.text.size();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) st.focused = false;
        if (ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            s_Submitted.insert(id);
            st.focused = false;
        }
        // 本帧输入的字符（ImGui GLFW后端在NewFrame时已填充InputQueueCharacters）
        if (st.focused && io.InputQueueCharacters.Size > 0) {
            int count = CountUtf8(st.text);
            for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
                const unsigned int cp = static_cast<unsigned int>(io.InputQueueCharacters[i]);
                if (cp < 32 || cp == 127 || cp == 0xFFFD) continue;
                if (style.maxLength > 0 && count >= style.maxLength) break;
                std::string enc;
                AppendUtf8(enc, cp);
                st.text.insert(st.cursor, enc);
                st.cursor += enc.size();
                ++count;
            }
            io.InputQueueCharacters.resize(0); // 消费输入，避免其他控件重复收到
        }
    }

    st.lastOutput = st.text;

    // ---- 布局：按光标位置维护水平滚动 ----
    float prefixW = TextWidthDesign(font, st.text, style.fontSize, vp, st.cursor);
    if (st.focused) {
        if (prefixW - st.scroll > innerW) st.scroll = prefixW - innerW;
        if (prefixW - st.scroll < 0.0f) st.scroll = prefixW;
        const float totalW = TextWidthDesign(font, st.text, style.fontSize, vp);
        const float maxScroll = std::max(0.0f, totalW - innerW);
        st.scroll = std::clamp(st.scroll, 0.0f, maxScroll);
    } else {
        st.scroll = 0.0f;
    }

    // ---- 绘制 ----
    const float fieldH = TextHeightDesign(font, style.fontSize, vp);
    const float textY = y + (h - fieldH) * 0.5f;
    const float radius = std::min(10.0f, h * 0.35f);
    Rect(x, y, w, h, style.background.r, style.background.g, style.background.b, style.background.a, radius);
    const Color& border = st.focused ? style.focusBorder : style.border;
    RectOutline(x, y, w, h, border.r, border.g, border.b, border.a, st.focused ? 2.5f : 1.8f, radius);

    PushClip(x + padX, y + 3.0f, innerW, std::max(h - 6.0f, 1.0f));
    if (!st.text.empty()) {
        Text(st.text, x + padX - st.scroll, textY, style.fontSize,
             style.textColor.r, style.textColor.g, style.textColor.b, style.textColor.a, 0);
    } else if (!style.placeholder.empty()) {
        Text(style.placeholder, x + padX - st.scroll, textY, style.fontSize,
             style.placeholderColor.r, style.placeholderColor.g, style.placeholderColor.b,
             style.placeholderColor.a, 0);
    }
    if (st.focused && std::fmod(ImGui::GetTime(), 1.0) < 0.62) {
        const float caretX = x + padX + prefixW - st.scroll;
        const float caretH = std::min(fieldH, h - 10.0f);
        const float caretY = y + (h - caretH) * 0.5f;
        Line(caretX, caretY, caretX, caretY + caretH,
             style.focusBorder.r, style.focusBorder.g, style.focusBorder.b, 1.0f, 2.0f);
    }
    PopClip();

    return st.text;
}

bool WasSubmitted(const std::string& id) {
    auto it = s_Submitted.find(id);
    if (it == s_Submitted.end()) return false;
    s_Submitted.erase(it);
    return true;
}

float Slider(const std::string& id, float x, float y, float w, float h,
             float value, float minValue, float maxValue, const SliderStyle& style) {
    if (maxValue < minValue) std::swap(minValue, maxValue);
    const float span = maxValue - minValue;
    value = (span > 1e-8f) ? std::clamp(value, minValue, maxValue) : minValue;

    const MouseInfo mouse = QueryMouse();
    const float knobPad = std::min(h * 0.5f, w * 0.5f);
    const float trackW = std::max(w - knobPad * 2.0f, 1.0f);

    if (mouse.clicked && InRect(mouse, x, y, w, h)) {
        s_ActiveSlider = id;
        s_ClickConsumed = true;
    } else if (mouse.clicked && s_ActiveSlider == id && !InRect(mouse, x, y, w, h)) {
        s_ActiveSlider.clear();
    }
    if (s_ActiveSlider == id) {
        if (mouse.valid && (mouse.down || mouse.clicked)) {
            const float t = std::clamp((mouse.x - (x + knobPad)) / trackW, 0.0f, 1.0f);
            value = minValue + t * span;
            if (style.step > 1e-6f) {
                value = minValue + std::round((value - minValue) / style.step) * style.step;
                value = std::clamp(value, minValue, maxValue);
            }
        } else if (!mouse.down) {
            s_ActiveSlider.clear();
        }
    }
    value = (span > 1e-8f) ? std::clamp(value, minValue, maxValue) : minValue;

    // ---- 绘制 ----
    const float ratio = (span > 1e-8f) ? std::clamp((value - minValue) / span, 0.0f, 1.0f) : 0.0f;
    const float trackH = std::max(4.0f, std::min(h * 0.36f, h));
    const float trackY = y + (h - trackH) * 0.5f;
    const float trackRadius = trackH * 0.5f;
    const float knobX = x + knobPad + ratio * trackW;
    const float knobR = std::max(4.0f, std::min(h * 0.5f, 16.0f));

    Rect(x, trackY, w, trackH, style.track.r, style.track.g, style.track.b, style.track.a, trackRadius);
    if (ratio > 0.001f) {
        Rect(x, trackY, std::max(knobX - x, trackH), trackH,
             style.fill.r, style.fill.g, style.fill.b, style.fill.a, trackRadius);
    }
    Circle(knobX, y + h * 0.5f, knobR, style.knob.r, style.knob.g, style.knob.b, style.knob.a);
    return value;
}

bool Checkbox(const std::string& id, float x, float y, const std::string& label, bool value,
              const CheckboxStyle& style) {
    (void)id;
    const Viewport vp = GetViewport();
    ImFont* font = GetFont();
    const MouseInfo mouse = QueryMouse();

    const float boxSize = std::max(style.size, 4.0f);
    const float fontSize = std::max(style.fontSize, 1.0f);
    float labelW = 0.0f, labelH = 0.0f;
    if (!label.empty()) MeasureText(label, fontSize, labelW, labelH);
    else labelH = TextHeightDesign(font, fontSize, vp);
    const float gap = label.empty() ? 0.0f : style.gap;
    const float totalW = boxSize + gap + labelW;
    const float totalH = std::max(boxSize, labelH);

    if (mouse.clicked && InRect(mouse, x, y, totalW, totalH)) {
        value = !value;
        s_ClickConsumed = true;
    }

    const float boxY = y + (totalH - boxSize) * 0.5f;
    const float boxRadius = std::min(6.0f, boxSize * 0.25f);
    Rect(x, boxY, boxSize, boxSize,
         value ? style.fill.r : style.box.r, value ? style.fill.g : style.box.g,
         value ? style.fill.b : style.box.b, value ? style.fill.a : style.box.a, boxRadius);
    RectOutline(x, boxY, boxSize, boxSize, style.fill.r, style.fill.g, style.fill.b, 0.85f,
                2.0f, boxRadius);
    if (value) {
        const float lw = std::max(2.5f, boxSize * 0.11f);
        Line(x + boxSize * 0.22f, boxY + boxSize * 0.52f,
             x + boxSize * 0.43f, boxY + boxSize * 0.73f,
             style.check.r, style.check.g, style.check.b, style.check.a, lw);
        Line(x + boxSize * 0.43f, boxY + boxSize * 0.73f,
             x + boxSize * 0.80f, boxY + boxSize * 0.28f,
             style.check.r, style.check.g, style.check.b, style.check.a, lw);
    }
    if (!label.empty()) {
        const float labelY = y + (totalH - labelH) * 0.5f;
        Text(label, x + boxSize + gap, labelY, fontSize,
             style.text.r, style.text.g, style.text.b, style.text.a, 0);
    }
    return value;
}

bool WasClicked(const std::string& id) {
    auto it = s_Clicks.find(id);
    if (it == s_Clicks.end()) return false;
    s_Clicks.erase(it);
    return true;
}

bool IsHovered(float x, float y, float w, float h) {
    const Viewport vp = GetViewport();
    const ImVec2 mp = ImGui::GetIO().MousePos;
    const float mx = (mp.x - vp.origin.x) / vp.sx;
    const float my = (mp.y - vp.origin.y) / vp.sy;
    return mx >= x && mx <= x + w && my >= y && my <= y + h;
}

bool GetMouseDesignPos(float& x, float& y) {
    const ImGuiIO& io = ImGui::GetIO();
    if (!(io.MousePos.x > -1e5f && io.MousePos.y > -1e5f)) return false;
    const Viewport vp = GetViewport();
    x = (io.MousePos.x - vp.origin.x) / vp.sx;
    y = (io.MousePos.y - vp.origin.y) / vp.sy;
    return true;
}

void GetMouseDesignDelta(float& dx, float& dy) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool valid = io.MousePos.x > -1e5f && io.MousePos.y > -1e5f;
    if (!valid) { dx = 0.0f; dy = 0.0f; return; }
    const Viewport vp = GetViewport();
    dx = io.MouseDelta.x / vp.sx;
    dy = io.MouseDelta.y / vp.sy;
}

void Render() {
    // 不再出现在本帧指令里的输入框自动失焦（切换界面后不会残留焦点）
    for (auto& kv : s_TextFields) {
        if (!kv.second.touched) kv.second.focused = false;
    }
    if (s_Cmds.empty()) {
        s_ClickConsumed = false;
        return;
    }
    // 引擎暂停菜单（ESC）打开时让出画面，避免脚本HUD覆盖暂停面板
    if (INPUTS::s_isScenePaused) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!dl) return;
    const Viewport vp = GetViewport();
    ImFont* font = GetFont();
    const ImGuiIO& io = ImGui::GetIO();
    const float mouseXd = (io.MousePos.x - vp.origin.x) / vp.sx;
    const float mouseYd = (io.MousePos.y - vp.origin.y) / vp.sy;
    const bool mouseValid = io.MousePos.x > -1e5f && io.MousePos.y > -1e5f;
    const bool clickedThisFrame = mouseValid && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    // 即时控件（输入框/滑块/复选框）在本帧更新阶段已消费点击时，按钮不再响应
    bool clickConsumed = s_ClickConsumed;
    int clipDepth = 0;

    for (const Cmd& c : s_Cmds) {
        const float x0 = vp.pxX(c.x), y0 = vp.pxY(c.y);
        const float w = c.w * vp.sx, h = c.h * vp.sy;
        const float rad = c.radius * std::min(vp.sx, vp.sy);
        switch (c.type) {
            case CmdType::Rect: {
                dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), Col(c.r, c.g, c.b, c.a), rad);
                break;
            }
            case CmdType::RectOutline: {
                dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), Col(c.r, c.g, c.b, c.a), rad, 0,
                            std::max(c.thickness * vp.sx, 1.0f));
                break;
            }
            case CmdType::Image: {
                const ImTextureID tid = GetImageId(c.text);
                if (tid != ImTextureID(0)) {
                    dl->AddImage(tid, ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), ImVec2(0, 0), ImVec2(1, 1),
                                 Col(c.r2, c.g2, c.b2, c.a));
                } else {
                    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h),
                                      Col(0.1f * c.r2, 0.1f * c.g2, 0.1f * c.b2, c.a));
                }
                break;
            }
            case CmdType::ImageRect: {
                int tw = 0, th = 0;
                const ImTextureID tid = GetImageId(c.text, &tw, &th);
                if (tid != ImTextureID(0)) {
                    const float iw = (tw > 0) ? static_cast<float>(tw) : 1.0f;
                    const float ih = (th > 0) ? static_cast<float>(th) : 1.0f;
                    const float sw = (c.sw > 0.0f) ? c.sw : iw;
                    const float sh = (c.sh > 0.0f) ? c.sh : ih;
                    const ImVec2 uv0(std::clamp(c.sx / iw, 0.0f, 1.0f), std::clamp(c.sy / ih, 0.0f, 1.0f));
                    const ImVec2 uv1(std::clamp((c.sx + sw) / iw, 0.0f, 1.0f),
                                     std::clamp((c.sy + sh) / ih, 0.0f, 1.0f));
                    dl->AddImage(tid, ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), uv0, uv1,
                                 Col(c.r2, c.g2, c.b2, c.a));
                } else {
                    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h),
                                      Col(0.1f * c.r2, 0.1f * c.g2, 0.1f * c.b2, c.a));
                }
                break;
            }
            case CmdType::ImageRot: {
                const ImTextureID tid = GetImageId(c.text);
                const float cx = vp.pxX(c.x);
                const float cy = vp.pxY(c.y);
                const float hw = w * 0.5f;
                const float hh = h * 0.5f;
                if (tid != ImTextureID(0)) {
                    const float ca = std::cos(c.angle), sa = std::sin(c.angle);
                    auto rot = [&](float lx, float ly) -> ImVec2 {
                        return ImVec2(cx + lx * ca - ly * sa, cy + lx * sa + ly * ca);
                    };
                    const ImVec2 p1 = rot(-hw, -hh);
                    const ImVec2 p2 = rot(hw, -hh);
                    const ImVec2 p3 = rot(hw, hh);
                    const ImVec2 p4 = rot(-hw, hh);
                    dl->AddImageQuad(tid, p1, p2, p3, p4,
                                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1),
                                     Col(c.r2, c.g2, c.b2, c.a));
                } else {
                    dl->AddRectFilled(ImVec2(cx - hw * 0.5f, cy - hh * 0.5f),
                                      ImVec2(cx + hw * 0.5f, cy + hh * 0.5f),
                                      Col(0.1f, 0.1f, 0.14f, c.a));
                }
                break;
            }
            case CmdType::Circle: {
                const float cx = vp.pxX(c.x);
                const float cy = vp.pxY(c.y);
                const float radius = std::max(c.ratio * std::min(vp.sx, vp.sy), 0.1f);
                dl->AddCircleFilled(ImVec2(cx, cy), radius, Col(c.r, c.g, c.b, c.a), 32);
                break;
            }
            case CmdType::CircleOutline: {
                const float cx = vp.pxX(c.x);
                const float cy = vp.pxY(c.y);
                const float radius = std::max(c.ratio * std::min(vp.sx, vp.sy), 0.1f);
                dl->AddCircle(ImVec2(cx, cy), radius, Col(c.r, c.g, c.b, c.a), 40,
                              std::max(c.thickness * vp.sx, 1.0f));
                break;
            }
            case CmdType::Line: {
                dl->AddLine(ImVec2(vp.pxX(c.x), vp.pxY(c.y)), ImVec2(vp.pxX(c.x2), vp.pxY(c.y2)),
                            Col(c.r, c.g, c.b, c.a), std::max(c.thickness * vp.sx, 1.0f));
                break;
            }
            case CmdType::Background: {
                int tw = 0, th = 0;
                const ImTextureID tid = GetImageId(c.text, &tw, &th);
                const ImVec2 a(vp.origin.x, vp.origin.y);
                const ImVec2 b(vp.origin.x + kDesignW * vp.sx, vp.origin.y + kDesignH * vp.sy);
                if (tid != ImTextureID(0) && tw > 0 && th > 0) {
                    // cover裁切：保持纹理宽高比铺满全屏
                    const float screenAspect = (b.x - a.x) / std::max(b.y - a.y, 1.0f);
                    const float texAspect = static_cast<float>(tw) / static_cast<float>(th);
                    ImVec2 uv0(0, 0), uv1(1, 1);
                    if (screenAspect > texAspect) {
                        const float keep = texAspect / screenAspect;
                        uv0.y = (1.0f - keep) * 0.5f;
                        uv1.y = 1.0f - uv0.y;
                    } else {
                        const float keep = screenAspect / texAspect;
                        uv0.x = (1.0f - keep) * 0.5f;
                        uv1.x = 1.0f - uv0.x;
                    }
                    dl->AddImage(tid, a, b, uv0, uv1, Col(1, 1, 1, c.a));
                } else {
                    dl->AddRectFilled(a, b, Col(0.03f, 0.04f, 0.08f, 1.0f));
                }
                break;
            }
            case CmdType::Text: {
                DrawTextAligned(dl, font, c.text, vp, c.x, c.y, c.fontSize, c.align, Col(c.r, c.g, c.b, c.a));
                break;
            }
            case CmdType::Bar: {
                const float ratio = std::clamp(c.ratio, 0.0f, 1.0f);
                dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), Col(c.r2, c.g2, c.b2, c.a2), rad);
                if (ratio > 0.0f) {
                    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w * ratio, y0 + h),
                                      Col(c.r, c.g, c.b, c.a), rad);
                }
                break;
            }
            case CmdType::Button: {
                const bool hover = mouseValid && mouseXd >= c.x && mouseXd <= c.x + c.w &&
                                  mouseYd >= c.y && mouseYd <= c.y + c.h;
                if (hover) s_Hovered.insert(c.id);
                if (clickedThisFrame && hover && !clickConsumed) {
                    s_Clicks.insert(c.id);
                    clickConsumed = true;
                }
                const ImU32 bg = hover ? Col(c.r2, c.g2, c.b2, c.a2) : Col(c.r, c.g, c.b, c.a);
                dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), bg, rad);
                // 细描边提升可读性
                dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h),
                            hover ? Col(1.0f, 0.96f, 0.86f, 0.90f) : Col(0.85f, 0.74f, 0.50f, 0.48f),
                            rad, 0, std::max(2.0f * vp.sy, 1.0f));
                DrawTextCenteredInRect(dl, font, c.text, vp, c.x, c.y, c.w, c.h, c.fontSize,
                                       Col(1.0f, 1.0f, 1.0f, c.thickness));
                break;
            }
            case CmdType::ClipPush: {
                const float px0 = vp.pxX(std::min(c.x, c.x + c.w));
                const float py0 = vp.pxY(std::min(c.y, c.y + c.h));
                const float px1 = vp.pxX(std::max(c.x, c.x + c.w));
                const float py1 = vp.pxY(std::max(c.y, c.y + c.h));
                dl->PushClipRect(ImVec2(px0, py0), ImVec2(px1, py1), true);
                ++clipDepth;
                break;
            }
            case CmdType::ClipPop: {
                if (clipDepth > 0) {
                    dl->PopClipRect();
                    --clipDepth;
                }
                break;
            }
        }
    }
    // 脚本未配对popClip时兜底平衡裁剪栈
    while (clipDepth > 0) {
        dl->PopClipRect();
        --clipDepth;
    }
    s_HoverValid = true;
    s_ClickConsumed = false;
}

void Reset() {
    s_Cmds.clear();
    s_Clicks.clear();
    s_Submitted.clear();
    s_Hovered.clear();
    s_TextFields.clear();
    s_ActiveSlider.clear();
    s_TexCache.clear();
    s_ClickConsumed = false;
}

} // namespace Cubewright::UI::ScriptOverlay
