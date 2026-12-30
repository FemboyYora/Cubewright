// include/ui/widgets.h
#pragma once

namespace Cubewright::UI {

// 支持文字自动换行的按钮：当文字超出按钮宽度时折行到下一行。
// 保留ImGui按钮的交互（hover/active/点击）与当前PushStyleColor的配色。
// 返回是否被点击。
bool WrappedButton(const char* label, const ImVec2& size);

// 超链接文本：悬停时在文字背后绘制半透明圆角底纹（“字符底纹”），鼠标变为手型；
// 点击且url非空时调用系统默认浏览器打开该链接。
// 说明：为保持与同行“标签: ”文字基线对齐，文本本身从光标处绘制，底纹向外扩展少量内边距。
// 返回本帧是否被点击（url为空时由调用方自行决定动作，例如复制文本）。
bool LinkText(const char* label, const char* url = nullptr);

// 在drawlist上绘制水平居中、按maxWidth自动换行（按词/按字符）的多行文字；
// 返回本次实际绘制的总高度（用于先测量再垂直居中）。适用于空状态提示等自绘文本。
float DrawCenteredWrappedText(ImDrawList* dl, const char* text, float centerX, float topY,
                              float maxWidth, ImU32 color);

// 自动换行的多行输入框：ImGui::InputTextMultiline不支持自动折行（长文本只在第一行显示），
// 这里通过编辑回调按控件可用宽度在缓冲区中插入显示用换行符；保存文本前应调用UnwrapWrappedText还原。
// 返回值与ImGui::InputTextMultiline一致（本次有编辑时返回true）。
bool InputTextMultilineWrapped(const char* label, char* buf, size_t buf_size, const ImVec2& size,
                               ImGuiInputTextFlags flags = 0);

// 将InputTextMultilineWrapped自动折行产生的显示换行还原为连续文本（编辑框外保存/比较时使用）
string UnwrapWrappedText(const string& text);

// 卡片网格列数：按可用宽度与目标卡片宽度自适应，保证卡片不过大也不至于挤成一列
int CardGridColumns(float availWidth, float targetCardWidth, int minColumns = 2, int maxColumns = 8);

// 在矩形区域内绘制纯色预览背景与居中的图片占位图标（ICON_FA_IMAGE），用于无预览图场景
void DrawImagePlaceholder(ImDrawList* dl, const ImVec2& min, const ImVec2& max,
                          float rounding = 0.0f, float iconRatio = 0.38f);

} // namespace Cubewright::UI
