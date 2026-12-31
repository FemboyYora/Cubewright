// include/core/inputs.h
#pragma once

namespace Cubewright {
class INPUTS {
public:
    // 光标模式：Normal=显示且可移出窗口；Hidden=隐藏但仍可移出窗口；Captured=隐藏并锁定在窗口内（FPS视角模式）
    enum class CursorMode { Normal = 0, Hidden = 1, Captured = 2 };

private:
    // 状态管理结构体
    struct MouseState {
        double lastX, lastY, savedX, savedY;
        bool firstMove, isVsble;

        MouseState(): 
        lastX(0.0), lastY(0.0),
        savedX(0.0), savedY(0.0),
        firstMove(true),
        isVsble(false) {}
    };

    // 静态私有成员
    inline static MouseState m_Mouse;
    inline static float m_LastToggleTime = 0.0f;
    inline static bool m_AltPressed{false}, m_needCameraReset{false};

    // 期望的光标模式（由脚本或引擎玩法逻辑设置）；面板/Alt只临时覆盖，关闭后恢复此模式
    inline static CursorMode s_CursorMode = CursorMode::Captured;
    // 原始鼠标位移累计（GLFW像素坐标，y向下），不受ImGui光标离开窗口失效影响
    inline static bool s_RawMouseHasLast = false;
    inline static double s_RawMouseLastX = 0.0, s_RawMouseLastY = 0.0;
    inline static double s_RawMouseAccumX = 0.0, s_RawMouseAccumY = 0.0;

    static std::unordered_map<int, std::function<void()>> s_PanelkeyMap;
    static std::unordered_map<int, std::function<void(Camera* camera, float velocity)>> s_CamerakeyMap;
    static std::unordered_map<int, bool> s_KeyState;

    static constexpr float TOGGLE_CD = 0.3f;
    static constexpr float ESC_CD = 0.1f;

    static void UpdateCursorMode(GLFWwindow* window);
    static bool isOpeningPanel();
    static void ApplyCursorMode(GLFWwindow* window);
    
public:
    // 公有状态
    inline static bool 
        s_isPresetVsble = false, 
        s_isProjectPaused = false,
        s_isDebugVsble = false,
        s_isEditMode = false;
    // 玩家操控模式激活：屏蔽面板快捷键与编辑器自由相机移动，鼠标视角由玩家控制器接管
    inline static bool s_GameplayActive = false;

    // 核心方法
    static void ProcPanelKeys(GLFWwindow* window);
    static void ProcCameraKeys(GLFWwindow* window, Camera* camera, float deltaTime);
    static void SetPaused(GLFWwindow* window, bool paused);

    // 统一光标模式控制（面板打开/Alt按下期间自动临时显示光标，关闭后恢复所设模式）
    static void SetCursorMode(CursorMode mode, GLFWwindow* window = nullptr);
    static CursorMode GetCursorMode();          // 期望模式（脚本/玩法最后一次设置）
    static CursorMode GetEffectiveCursorMode(); // 当前实际生效模式（面板/Alt打开时为Normal）
    static bool IsCursorCaptured();
    // 按当前面板/Alt状态重新应用光标模式（窗口/暂停面板恢复时调用）
    static void RefreshCursorMode(GLFWwindow* window = nullptr);
    // 取走自上次调用以来累计的原始鼠标位移（GLFW窗口像素，x右正、y下正），并清零累计
    static bool ConsumeMouseDelta(float& dx, float& dy);
    // 窗口焦点变化：丢弃跨窗口/失焦期间的位移并重置首帧采样，避免视角跳变
    static void OnWindowFocus(int focused);

    // 用当前Settings中的按键绑定重建映射表（换绑后调用）
    static void RebuildKeyMappings();

    // 按键换绑状态（供控制设置界面使用）
    inline static bool s_IsListeningBind = false;
    inline static BindAction s_ListenTarget = BindAction::MoveForward;
    // UI模态窗（设置界面）打开时屏蔽全局面板/ESC快捷键，避免冲突
    inline static bool s_UiModalOpen = false;
    // ESC已被“取消按键监听”消费，本帧不再用于关闭设置窗口
    inline static bool s_EscConsumedByBind = false;

    // 回调函数
    static void MouseCallback(double xpos, double ypos);
};
} // namespace Cubewright
