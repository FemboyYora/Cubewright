// src/core/inputs.cpp
// 键鼠输入处理：按键绑定映射、面板切换快捷键、相机移动/视角控制与光标模式切换。
#include "pch.h"

namespace Cubewright {

// 面板切换按键映射表（初始占位，启动时由RebuildKeyMappings按绑定填充）
std::unordered_map<int, std::function<void()>> INPUTS::s_PanelkeyMap;

// 相机操控按键映射表（初始占位，启动时由RebuildKeyMappings按绑定填充）
std::unordered_map<int, std::function<void(Camera* camera, float velocity)>> INPUTS::s_CamerakeyMap;

// 按键状态跟踪
std::unordered_map<int, bool> INPUTS::s_KeyState;

// 根据当前Settings中的按键绑定重建映射表
void INPUTS::RebuildKeyMappings() {
    auto& keys = Settings::Data().keys;

    s_CamerakeyMap.clear();
    s_CamerakeyMap[keys[static_cast<int>(BindAction::MoveForward)]]  = [](Camera* c, float v) { c->Position += c->direction.front  * v; };
    s_CamerakeyMap[keys[static_cast<int>(BindAction::MoveBackward)]] = [](Camera* c, float v) { c->Position -= c->direction.front  * v; };
    s_CamerakeyMap[keys[static_cast<int>(BindAction::MoveLeft)]]     = [](Camera* c, float v) { c->Position -= c->direction.right  * v; };
    s_CamerakeyMap[keys[static_cast<int>(BindAction::MoveRight)]]    = [](Camera* c, float v) { c->Position += c->direction.right  * v; };
    s_CamerakeyMap[keys[static_cast<int>(BindAction::Jump)]]         = [](Camera* c, float v) { c->Position.y += v; };
    s_CamerakeyMap[keys[static_cast<int>(BindAction::Descend)]]      = [](Camera* c, float v) { c->Position.y -= v; };

    s_PanelkeyMap.clear();
    s_PanelkeyMap[keys[static_cast<int>(BindAction::EditPanel)]]   = []() { s_isEditMode = !s_isEditMode; };
    // 编辑面板打开时“预设体”标签页已包含预制体库，不再用快捷键另开浮动预设库
    s_PanelkeyMap[keys[static_cast<int>(BindAction::PresetPanel)]] = []() {
        if (!s_isEditMode) s_isPresetVsble = !s_isPresetVsble;
    };
    s_PanelkeyMap[keys[static_cast<int>(BindAction::DebugPanel)]]  = []() { s_isDebugVsble = !s_isDebugVsble; };
    s_KeyState.clear();
}

bool INPUTS::isOpeningPanel() {
    return s_isEditMode || s_isProjectPaused || s_isPresetVsble;
}

void INPUTS::ApplyCursorMode(GLFWwindow* window) {
    if (!window) window = WINDOW::GetWindow();
    if (!window) return;
    const CursorMode eff = GetEffectiveCursorMode();
    const int target = (eff == CursorMode::Normal) ? GLFW_CURSOR_NORMAL :
                       (eff == CursorMode::Hidden) ? GLFW_CURSOR_HIDDEN : GLFW_CURSOR_DISABLED;
    const int prev = glfwGetInputMode(window, GLFW_CURSOR);
    if (prev == target) return;
    glfwSetInputMode(window, GLFW_CURSOR, target);
    // 模式切换后丢弃首帧采样与旧的位移累计，避免视角跳变
    m_Mouse.firstMove = true;
    s_RawMouseHasLast = false;
    s_RawMouseAccumX = 0.0;
    s_RawMouseAccumY = 0.0;
}

void INPUTS::UpdateCursorMode(GLFWwindow* window) {
    ApplyCursorMode(window);
}

void INPUTS::SetCursorMode(CursorMode mode, GLFWwindow* window) {
    s_CursorMode = mode;
    ApplyCursorMode(window);
}

INPUTS::CursorMode INPUTS::GetCursorMode() {
    return s_CursorMode;
}

INPUTS::CursorMode INPUTS::GetEffectiveCursorMode() {
    // 编辑面板/暂停/预设面板打开或按住Alt时，临时强制显示光标用于界面操作
    if (isOpeningPanel() || m_AltPressed) return CursorMode::Normal;
    return s_CursorMode;
}

bool INPUTS::IsCursorCaptured() {
    return GetEffectiveCursorMode() == CursorMode::Captured;
}

void INPUTS::RefreshCursorMode(GLFWwindow* window) {
    ApplyCursorMode(window);
}

bool INPUTS::ConsumeMouseDelta(float& dx, float& dy) {
    const bool any = (s_RawMouseAccumX != 0.0 || s_RawMouseAccumY != 0.0);
    dx = static_cast<float>(s_RawMouseAccumX);
    dy = static_cast<float>(s_RawMouseAccumY);
    s_RawMouseAccumX = 0.0;
    s_RawMouseAccumY = 0.0;
    return any;
}

void INPUTS::OnWindowFocus(int focused) {
    m_Mouse.firstMove = true;
    // 失焦/重新聚焦时丢弃期间累计的位移，防止恢复窗口后视角猛然跳动
    s_RawMouseHasLast = false;
    s_RawMouseAccumX = 0.0;
    s_RawMouseAccumY = 0.0;
    (void)focused;
}

void INPUTS::SetPaused(GLFWwindow* window, bool paused) {
    s_isProjectPaused = paused;
    // 暂停切换期间丢弃累计位移，恢复后不会把暂停期间的鼠标移动当作视角输入
    s_RawMouseHasLast = false;
    s_RawMouseAccumX = 0.0;
    s_RawMouseAccumY = 0.0;
    ApplyCursorMode(window);
}

void INPUTS::ProcPanelKeys(GLFWwindow* window) {
    // 设置界面等UI模态打开时，屏蔽全局快捷键（含ESC暂停切换），交由模态自身处理
    if (s_UiModalOpen) return;

    // 处理面板切换按键（暂停界面下不响应E/C/F3，只保留ESC恢复；玩家操控模式下不响应面板快捷键）
    if (!s_isProjectPaused && !s_GameplayActive) {
        // 文本输入或按住Ctrl/Alt/Super组合键时（如 Ctrl+C 复制）不触发面板开关快捷键
        const bool textInput = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
        const bool modifierDown = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
                                  glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS ||
                                  glfwGetKey(window, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                  glfwGetKey(window, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS ||
                                  glfwGetKey(window, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS ||
                                  glfwGetKey(window, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS;
        for (auto& pair : s_PanelkeyMap) {
            int key = pair.first;
            int state = glfwGetKey(window, key);
            
            // 边缘检测：按键刚按下时触发
            if (state != GLFW_PRESS) {
                s_KeyState[key] = false;
                continue;
            }

            // 若之前已按下则
            if (s_KeyState[key]) continue;

            if (textInput || modifierDown) {
                s_KeyState[key] = true;
                continue;
            }
            pair.second(); // 执行按键操作
            if (key != GLFW_KEY_F3) UpdateCursorMode(window);
            s_KeyState[key] = true;
        }
    }

    // 单独处理ESC键
    static bool escPressed = false;
    if (glfwGetKey(window, GLFW_KEY_ESCAPE) != GLFW_PRESS) {
        escPressed = false;
        return;
    }

    if (!escPressed) {
        SetPaused(window, !s_isProjectPaused);
        escPressed = true;
    }
}

void INPUTS::ProcCameraKeys(GLFWwindow* window, Camera* camera, float deltaTime) {
    if (s_GameplayActive) return;  // 玩家操控模式下由玩家控制器驱动移动与相机
    if (isOpeningPanel()) return; // 面板打开时不处理相机控制
    
    float velocity = 2 * camera->attribute.movementSpeed * deltaTime;
    
    // 处理所有按下的相机控制键
    for (auto& pair : s_CamerakeyMap) {
        if (glfwGetKey(window, pair.first) == GLFW_PRESS) {
            pair.second(camera, velocity);
        }
    }

    // Alt键切换鼠标显示
    bool altNow = (glfwGetKey(window, GLFW_KEY_LEFT_ALT) == GLFW_PRESS);
    
    if (altNow != m_AltPressed) {
        m_AltPressed = altNow;
        UpdateCursorMode(window);
    }
}

// 回调函数
void INPUTS::MouseCallback(double xpos, double ypos) {
    // 原始位移累计：在窗口聚焦时持续记录（即使光标移出窗口，GLFW仍会上报坐标），
    // 供捕获模式的下方视角使用，不依赖ImGui MousePos/MouseDelta在窗口外失效的问题。
    if (s_RawMouseHasLast) {
        s_RawMouseAccumX += xpos - s_RawMouseLastX;
        s_RawMouseAccumY += ypos - s_RawMouseLastY;
    }
    s_RawMouseLastX = xpos;
    s_RawMouseLastY = ypos;
    s_RawMouseHasLast = true;

    // 获取当前相机
    Camera* camera = Camera::GetCamera();
    // 如果正在打开面板或者Alt键被按下，则返回
    if (isOpeningPanel() || m_AltPressed) return;
    
    // 如果是第一次移动鼠标，则记录当前位置
    if (m_Mouse.firstMove) {
        m_Mouse.lastX = xpos;
        m_Mouse.lastY = ypos;
        m_Mouse.firstMove = false;
    }

    // 计算鼠标移动的偏移量
    float xoffset = static_cast<float>(xpos - m_Mouse.lastX);
    float yoffset = static_cast<float>(m_Mouse.lastY - ypos); // 默认Y轴反向
    // 反转鼠标Y轴（设置项）
    if (Settings::Data().invertMouseY) yoffset = -yoffset;
    // 更新鼠标当前位置
    m_Mouse.lastX = xpos;
    m_Mouse.lastY = ypos;

    // 如果相机存在，则处理鼠标移动
    if (camera != nullptr) {
        camera->ProcMouseMovement(xoffset, yoffset, true);
    }
}
} // namespace Cubewright
