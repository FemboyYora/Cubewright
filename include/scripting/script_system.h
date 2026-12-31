// include/scripting/script_system.h
// 场景Lua脚本系统：按场景scripts配置加载scripts/main.lua（及可选modules），
// 每帧驱动on_update(dt)，场景清理时调用on_shutdown() 并释放Lua虚拟机。
#pragma once
#include <string>

namespace Cubewright {
class Model;
}

namespace Cubewright::Projects {
class Project;
}

namespace Cubewright::Scripting {

class ScriptSystem {
public:
    // 场景资源与预制体就绪后调用：重建Lua状态并执行入口脚本（on_start）。
    // fromMainMenu标记本次是否由主菜单“加载场景”进入（供Project.launchedFromMainMenu() 查询）。
    // 若场景无脚本配置且不存在默认scripts/main.lua，则静默跳过。
    static void StartProject(Projects::Project* project, bool fromMainMenu = false);
    // 每帧调用（场景渲染前）：推进Time并调用入口脚本的on_update(dt)。
    static void Update(float deltaTime);
    // 场景清理/切换前调用：执行on_shutdown并销毁Lua状态（此时模型仍有效）。
    static void Shutdown();
    // 当前是否有已加载的脚本入口。
    static bool IsActive();
    // player_controller.lua / Player.setActor指定的玩家模型（id或名称）；未指定返回空串。
    static std::string GetPlayerActorName();
    // 指针是否仍指向当前场景中存活的模型（供外部脚本绑定调用前校验）。
    static bool IsModelAlive(const Model* model);
    // F5拦截：若当前场景脚本定义了on_f5钩子则调用并返回true（由脚本接管F5行为）。
    static bool DispatchF5();
};

} // namespace Cubewright::Scripting
