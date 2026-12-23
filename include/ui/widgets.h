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

} // namespace Cubewright::UI
