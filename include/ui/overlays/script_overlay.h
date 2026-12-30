// include/ui/overlays/script_overlay.h
// Lua驱动的2D覆盖层（主菜单/结算界面/HUD/2D小游戏）：脚本每帧提交绘制指令，
// 本模块在场景渲染后统一用ImGui前景DrawList绘制，并负责按钮/输入框/滑块/复选框的
// 点击与输入检测。
//
// 坐标使用1920x1080设计分辨率，按当前显示尺寸映射到屏幕。
#pragma once
#include <string>

namespace Cubewright::UI::ScriptOverlay {

// 通用RGBA颜色（0..1）
struct Color {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
};

// 文本输入框样式（opts中未提供的字段使用默认值）
struct TextFieldStyle {
    std::string placeholder;
    int maxLength = 64;
    float fontSize = 26.0f;
    Color background{0.05f, 0.065f, 0.12f, 0.92f};
    Color border{0.35f, 0.40f, 0.52f, 0.85f};
    Color focusBorder{0.35f, 0.85f, 1.0f, 1.0f};
    Color textColor{0.96f, 0.98f, 1.0f, 1.0f};
    Color placeholderColor{0.55f, 0.60f, 0.72f, 0.85f};
};

// 滑块样式
struct SliderStyle {
    float step = 0.0f; // >0时按步长吸附
    Color fill{0.30f, 0.80f, 1.0f, 1.0f};
    Color track{0.10f, 0.12f, 0.18f, 0.92f};
    Color knob{0.96f, 0.98f, 1.0f, 1.0f};
};

// 复选框样式
struct CheckboxStyle {
    float size = 28.0f;
    float fontSize = 26.0f;
    float gap = 10.0f;
    Color box{0.10f, 0.12f, 0.18f, 0.92f};
    Color fill{0.25f, 0.75f, 1.0f, 1.0f};
    Color check{1.0f, 1.0f, 1.0f, 1.0f};
    Color text{0.92f, 0.95f, 1.0f, 1.0f};
};

// ---- 脚本每帧调用的指令提交接口 ----
void ClearCommands();
void Rect(float x, float y, float w, float h, float r, float g, float b, float a, float radius);
void RectOutline(float x, float y, float w, float h, float r, float g, float b, float a,
                 float thickness, float radius);
// 图片拉伸到指定矩形；alpha为整体不透明度，tint为RGB乘色（默认白色）
void Image(const std::string& path, float x, float y, float w, float h, float alpha,
           float tr = 1.0f, float tg = 1.0f, float tb = 1.0f);
// 从贴图像素区域 (sx, sy, sw, sh)（原点左上）裁切绘制到矩形
void ImageRect(const std::string& path, float x, float y, float w, float h,
               float sx, float sy, float sw, float sh, float alpha,
               float tr = 1.0f, float tg = 1.0f, float tb = 1.0f);
// 旋转图片：以 (cx, cy) 为中心，w/h为绘制宽高，angleRad为屏幕坐标系弧度（顺时针为正）
void ImageRot(const std::string& path, float cx, float cy, float w, float h, float angleRad, float alpha,
              float tr = 1.0f, float tg = 1.0f, float tb = 1.0f);
// 实心圆 / 圆环 / 线段（用于粒子、光晕、冲击波等轻量2D绘制）
void Circle(float cx, float cy, float radius, float r, float g, float b, float a);
void CircleOutline(float cx, float cy, float radius, float r, float g, float b, float a, float thickness);
void Line(float x1, float y1, float x2, float y2, float r, float g, float b, float a, float thickness);
// 全屏背景（保持比例裁切铺满）
void Background(const std::string& path, float alpha);
// 裁剪区域压栈/出栈（用于滚动列表、输入框文字溢出裁剪等）
void PushClip(float x, float y, float w, float h);
void PopClip();
// align: 0=左对齐1=居中2=右对齐；y为文本顶部
void Text(const std::string& text, float x, float y, float size, float r, float g, float b, float a, int align);
void MeasureText(const std::string& text, float size, float& outWidth, float& outHeight);
// 按钮：绘制并记录悬停/点击状态（点击结果供脚本下一帧用WasClicked查询）
void Button(const std::string& id, const std::string& label, float x, float y, float w, float h,
            float cr, float cg, float cb, float ca, float hr, float hg, float hb, float ha,
            float tr, float tg, float tb, float ta, float fontSize);
// 进度条（ratio 0..1）
void Bar(float x, float y, float w, float h, float ratio,
         float fr, float fg, float fb, float fa, float br, float bg, float bb, float ba, float radius);

// ---- 即时交互控件：在提交时立即处理鼠标/键盘并返回更新后的值 ----
// 文本输入框：点击聚焦、支持UTF-8输入/退格/删除/左右/Home/End/Enter提交/Esc失焦；返回当前文本
std::string TextField(const std::string& id, float x, float y, float w, float h,
                      const std::string& value, const TextFieldStyle& style);
bool WasSubmitted(const std::string& id);
// 滑块：点击或拖动轨道修改数值，返回吸附后的新值（范围 [minValue, maxValue]）
float Slider(const std::string& id, float x, float y, float w, float h,
             float value, float minValue, float maxValue, const SliderStyle& style);
// 复选框：点击切换，返回新值
bool Checkbox(const std::string& id, float x, float y, const std::string& label, bool value,
              const CheckboxStyle& style);

// 查询：指定id的按钮本帧是否被点击（读取后清除）
bool WasClicked(const std::string& id);
// 鼠标（设计坐标系）是否位于给定矩形内
bool IsHovered(float x, float y, float w, float h);
// 获取鼠标在设计坐标系（1920x1080）中的位置；鼠标无效时返回false
bool GetMouseDesignPos(float& x, float& y);
// 获取本帧鼠标移动增量（设计坐标系，像素）；鼠标无效时输出0
void GetMouseDesignDelta(float& dx, float& dy);

// ---- 渲染管线接口 ----
void Render();
void Reset();

} // namespace Cubewright::UI::ScriptOverlay
