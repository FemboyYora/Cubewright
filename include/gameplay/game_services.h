// include/gameplay/game_services.h
// 场景脚本游戏服务层：为Lua关卡逻辑提供引擎侧能力（随机数/寻路/物理角色/运行时网格/
// 脚本2D界面/音频/相机/游戏模式控制），所有关卡逻辑仍由场景目录下的Lua脚本实现。
#pragma once

#include <string>

struct lua_State;

namespace Cubewright {
class Model;
}

namespace Cubewright::GameServices {

// 注册全局表：Random / Pathfind / Physics / Mesh / UI / Audio / Camera / Game
void RegisterLua(lua_State* L);
// 每帧在Lua on_update之前调用（清理音频声部等）
void Update(float dt);
// 场景脚本关闭/场景卸载时调用：停止音频、清空指令队列、重置物理世界与输入模式
void OnLuaClose();
// 引擎主菜单阶段每帧调用：兜底回收游戏模式（停音频/清覆盖层/恢复光标），
// 覆盖“暂停菜单→返回主菜单”等未经过脚本的退出路径
void OnMainMenuFrame();

} // namespace Cubewright::GameServices

namespace Cubewright::Scripting {
// 把Model* 包装为Lua模型userdata（实现位于script_system.cpp，与原有Model元表一致）
void PushModelUserdata(lua_State* L, Model* model);
}
