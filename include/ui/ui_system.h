// include/ui/ui_system.h
// ImGui 生命周期、全局主题与逐帧 UI 渲染入口。
#pragma once

namespace Cubewright::UI {

// 初始化 ImGui / 字体 / 样式 / 主菜单面板
void Init();

// 场景加载完成后初始化编辑模式与预设库面板
void PanelUpdate();

// 每帧渲染 UI（含 Toast、弹窗与各面板）
void RenderLoop(GLFWwindow* window, Camera* camera);

ImVec2 GetWindowCenter(GLFWwindow* window);
void RenderResolutionError();

// 主题：0=深色(默认)，1=浅色，2=浅色(Skyhelp 风格配色)
void SetTheme(int theme);
int GetTheme();
bool IsLightTheme();

} // namespace Cubewright::UI
