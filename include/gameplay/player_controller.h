// include/gameplay/player_controller.h
// 玩家角色控制器（C++核心层）：
//   F5进入/退出玩家模式（优先接管编辑面板选中的带骨骼角色，否则取场景中首个带骨骼角色）
//   WASD相对镜头移动、Shift奔跑、鼠标视角、V切换第三人称/第一人称
//   角色移动、相机跟随与Idle/Walk/Run交叉淡入切换在每帧更新中完成；
//   后续Lua脚本层可通过绑定读写这里的角色/相机/动画状态，并挂载个性化行为。
#pragma once

struct GLFWwindow;

namespace Cubewright {
class Camera;
class Model;
}

namespace Cubewright::Gameplay {

class PlayerController {
public:
    // 主循环输入阶段调用：处理F5进出玩家模式；处于玩家模式时推进移动/动画/相机
    static void HandleInput(GLFWwindow* window, Camera* camera, float deltaTime);
    static bool IsActive();
    static bool IsFirstPerson();
    static Model* GetPlayerModel();
    // 场景清理（卸载模型）前调用：仅复位状态，不访问模型/相机
    static void OnProjectCleanup();
};

} // namespace Cubewright::Gameplay
