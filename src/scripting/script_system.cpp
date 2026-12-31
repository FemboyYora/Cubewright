// src/scripting/script_system.cpp
// 场景Lua 5.4脚本系统实现：
//   - 场景加载完成后加载 <project>/scripts/main.lua（入口可返回含生命周期的表，或直接定义全局函数）
//   - 暴露全局Vec3 / Transform（Lua引导代码）、Project / input / Time与Model用户数据
//   - 所有pcall包裹并带traceback，脚本错误只记录日志，不使引擎崩溃
#include "pch.h"
#include "scripting/script_system.h"

#include <lua.hpp>
#include <filesystem>

#include "resources/model.h"
#include "resources/model_registry.h"
#include "projects/project.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "core/window.h"
#include "core/inputs.h"
#include "core/time.h"
#include "ui/screens/loading.h"
#include "ui/overlays/script_overlay.h"
#include "gameplay/player_controller.h"
#include "gameplay/game_services.h"
#include "resources/retarget.h"
#include "utils/paths.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::Scripting {

namespace {

constexpr const char* kModelMeta = "Cubewright.Model";
constexpr char kBootstrap[] = R"LUA(
-- Cubewright Lua 引导：Vec3 数学类型与 Transform 包装
Vec3 = {}
Vec3.__index = Vec3

function Vec3.new(x, y, z)
    if type(x) == "table" then
        return setmetatable({ x = x.x or 0, y = x.y or 0, z = x.z or 0 }, Vec3)
    end
    return setmetatable({ x = x or 0, y = y or 0, z = z or 0 }, Vec3)
end

function Vec3.__add(a, b)
    return Vec3.new(a.x + b.x, a.y + b.y, a.z + b.z)
end
function Vec3.__sub(a, b)
    return Vec3.new(a.x - b.x, a.y - b.y, a.z - b.z)
end
function Vec3.__unm(a)
    return Vec3.new(-a.x, -a.y, -a.z)
end
function Vec3.__mul(a, b)
    if type(a) == "number" then return Vec3.new(a * b.x, a * b.y, a * b.z) end
    if type(b) == "number" then return Vec3.new(a.x * b, a.y * b, a.z * b) end
    return Vec3.new(a.x * b.x, a.y * b.y, a.z * b.z)
end
function Vec3.__div(a, b)
    if type(b) == "number" then return Vec3.new(a.x / b, a.y / b, a.z / b) end
    return Vec3.new(a.x / b.x, a.y / b.y, a.z / b.z)
end
function Vec3.__eq(a, b)
    return a.x == b.x and a.y == b.y and a.z == b.z
end
function Vec3.__tostring(a)
    return string.format("Vec3(%g, %g, %g)", a.x, a.y, a.z)
end
function Vec3:length()
    return math.sqrt(self.x * self.x + self.y * self.y + self.z * self.z)
end
function Vec3:normalized()
    local len = self:length()
    if len < 1e-8 then return Vec3.new(0, 0, 0) end
    return Vec3.new(self.x / len, self.y / len, self.z / len)
end
function Vec3:normalize()
    local v = self:normalized()
    self.x, self.y, self.z = v.x, v.y, v.z
    return self
end

-- Transform：Model:getTransform() 返回的轻量包装（属性为 Vec3，赋值通过 setXxx 写回模型）
Transform = {}
Transform.__index = Transform
function Transform:setPosition(v)
    self.__model:setPosition(v)
    self.position = self.__model:getPosition()
    return self
end
function Transform:setRotation(v)
    self.__model:setRotation(v)
    self.rotation = self.__model:getRotation()
    return self
end
function Transform:setScale(v)
    self.__model:setScale(v)
    self.scale = self.__model:getScale()
    return self
end

function log(...)
    print("[Lua]", ...)
end
)LUA";

lua_State* s_L = nullptr;
int s_mainRef = LUA_NOREF;
bool s_loaded = false;
float s_time = 0.0f;
uint64_t s_frame = 0;
std::string s_projectDir;
std::string s_playerActor;
std::unordered_map<int, bool> s_keyPrev;
std::unordered_map<int, bool> s_keyPrevRelease;
bool s_launchedFromMainMenu = false;
// input.mouseDelta 同帧缓存：一帧内多次调用返回同一增量
float s_mouseDeltaX = 0.0f, s_mouseDeltaY = 0.0f;
bool s_mouseDeltaCached = false;

struct LuaModelRef {
    Model* ptr = nullptr;
};

// 由场景对象定义（objects.lua/prefabs.lua/object.lua）创建的运行时对象实例
struct ScriptObject {
    std::string key;                 // 定义表键（模型id/名称）
    Model* model = nullptr;
    int objectRef = LUA_NOREF;       // 运行时对象表（含model/id/name/properties）
    int defRef = LUA_NOREF;          // 定义表（提供默认属性与钩子）
    std::vector<int> componentRefs;  // 组件表（内联表或组件脚本返回表）
};

// ---------------- 基础工具 ----------------
std::vector<ScriptObject> s_objects;

std::string JoinPath(const std::string& dir, const std::string& rel) {
    if (dir.empty()) return rel;
    const char last = dir.back();
    return (last == '/' || last == '\\') ? (dir + rel) : (dir + "/" + rel);
}

bool ReadTextFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size < 0) return false;
    out.resize(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    if (size > 0) f.read(out.data(), size);
    return static_cast<bool>(f) || f.eof();
}

bool IsAliveModelPtr(const Model* model) {
    if (!model) return false;
    for (const Model* m : ModelRegistry::All()) {
        if (m == model) return true;
    }
    return false;
}

int Traceback(lua_State* L) {
    const char* msg = lua_tostring(L, 1);
    if (!msg) {
        if (lua_isboolean(L, 1)) msg = lua_toboolean(L, 1) ? "true" : "false";
        else if (lua_isnoneornil(L, 1)) msg = "(无错误信息)";
        else msg = "(非字符串错误)";
    }
    luaL_traceback(L, L, msg, 1);
    return 1;
}

void ReportLuaError(const char* context, int idx = -1) {
    const char* msg = lua_tostring(s_L, idx);
    std::cerr << "[Lua] 脚本错误";
    if (context && *context) std::cerr << " (" << context << ")";
    std::cerr << ": " << (msg ? msg : "(未知错误)") << std::endl;
}

// 在场景scripts/ 目录（也兼容场景根目录）下解析脚本文件；找不到返回空串
std::string ResolveProjectScriptPath(const std::string& rel) {
    if (rel.empty() || s_projectDir.empty()) return {};
    std::filesystem::path p(rel);
    auto tryFile = [](const std::filesystem::path& cand) -> std::string {
        std::error_code ec;
        if (std::filesystem::is_regular_file(cand, ec) && !ec) return cand.lexically_normal().generic_string();
        return {};
    };
    if (p.is_absolute()) return tryFile(p);
    const std::filesystem::path projectDir(s_projectDir);
    const std::filesystem::path scriptsDir = projectDir / "scripts";
    const std::filesystem::path candidates[] = {
        scriptsDir / p,
        p.has_extension() ? scriptsDir / p : scriptsDir / (p.string() + ".lua"),
        projectDir / p,
        p.has_extension() ? projectDir / p : projectDir / (p.string() + ".lua"),
    };
    for (const auto& c : candidates) {
        const std::string hit = tryFile(c);
        if (!hit.empty()) return hit;
    }
    return {};
}

// scriptImport路径解析：相对场景目录（优先）或场景scripts/目录；禁止绝对路径与".."越界
bool ResolveScriptImportPath(const std::string& raw, std::string& out) {
    out.clear();
    if (raw.empty() || s_projectDir.empty()) return false;
    std::filesystem::path p(raw);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
    for (const auto& part : p) {
        if (part == "..") return false;
    }
    const std::filesystem::path projectDir(s_projectDir);
    std::error_code rootEc;
    const auto rootAbs = std::filesystem::weakly_canonical(projectDir, rootEc);
    if (rootEc || rootAbs.empty()) return false;
    std::vector<std::filesystem::path> candidates;
    auto addCandidate = [&](const std::filesystem::path& base) {
        candidates.push_back(base / p);
        if (!p.has_extension()) candidates.push_back(base / (p.string() + ".lua"));
    };
    addCandidate(projectDir);
    addCandidate(projectDir / "scripts");
    for (const auto& cand : candidates) {
        std::error_code ec;
        const auto abs = std::filesystem::weakly_canonical(cand, ec);
        if (ec || abs.empty()) continue;
        if (!std::filesystem::is_regular_file(abs, ec) || ec) continue;
        std::error_code relEc;
        const auto rel = std::filesystem::relative(abs, rootAbs, relEc);
        if (relEc || rel.empty()) continue;
        const auto first = rel.begin();
        if (first != rel.end() && first->string() == "..") continue;
        out = abs.lexically_normal().generic_string();
        return true;
    }
    return false;
}

// 动画清单解析：场景专用animations/ 优先于全局resources/animations/
std::string ResolveAnimationManifestPath(const std::string& rel) {
    if (rel.empty()) return {};
    std::error_code ec;
    std::filesystem::path p(rel);
    if (p.is_absolute()) {
        if (std::filesystem::is_regular_file(p, ec) && !ec) return p.lexically_normal().generic_string();
        return {};
    }
    if (!s_projectDir.empty()) {
        const std::filesystem::path local = std::filesystem::path(s_projectDir) / "animations" / p;
        if (std::filesystem::is_regular_file(local, ec) && !ec) return local.lexically_normal().generic_string();
    }
    const std::filesystem::path pub = std::filesystem::path(Paths::ResourcePath("animations/")) / p;
    if (std::filesystem::is_regular_file(pub, ec) && !ec) return pub.lexically_normal().generic_string();
    return {};
}

// 将动画清单烘焙到模型：仅type=model.character且带骨骼的模型允许
bool LoadAnimationManifestIntoModel(Model* model, const std::string& manifestPath, bool append,
                                   std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (!model) return fail("模型为空");
    if (model->GetType() != "model.character") return fail("只有 type=model.character 的角色模型可以加载角色动画");
    if (!model->HasSkeleton()) return fail("模型没有骨骼，无法加载角色动画");
    std::vector<AnimationClip> clips;
    if (!Retarget::BuildClipsFromManifest(model->GetSkeleton(), manifestPath, clips) || clips.empty()) {
        return fail("动画重定向/烘焙失败: " + manifestPath);
    }
    if (append && !model->GetAnimations().empty()) {
        std::vector<AnimationClip> combined = model->GetAnimations();
        for (auto& c : clips) combined.push_back(std::move(c));
        model->SetAnimations(std::move(combined));
    } else {
        model->SetAnimations(std::move(clips));
    }
    model->InitializeAnimationData();
    return true;
}

// 执行Lua文件并保留1个返回值在栈顶（失败恢复栈并返回false）
bool PushLuaFileResult(const std::string& path) {
    std::string source;
    if (!ReadTextFile(path, source)) {
        std::cerr << "[Lua] 无法读取脚本文件: " << path << std::endl;
        return false;
    }
    const int base = lua_gettop(s_L);
    lua_pushcfunction(s_L, Traceback);
    const int msgh = lua_gettop(s_L);
    const std::string chunkName = "@" + path;
    if (luaL_loadbufferx(s_L, source.data(), source.size(), chunkName.c_str(), nullptr) != LUA_OK) {
        ReportLuaError(path.c_str());
        lua_settop(s_L, base);
        return false;
    }
    if (lua_pcall(s_L, 0, 1, msgh) != LUA_OK) {
        ReportLuaError(path.c_str());
        lua_settop(s_L, base);
        return false;
    }
    lua_remove(s_L, base + 1); // 移除traceback函数，保留结果
    return true;
}

// ---------------- Vec3 / Model用户数据 ----------------
void PushVec3(lua_State* L, const vec3& v) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, v.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v.z); lua_setfield(L, -2, "z");
    lua_getglobal(L, "Vec3");
    lua_setmetatable(L, -2);
}

bool ReadVec3(lua_State* L, int idx, vec3& out) {
    if (lua_istable(L, idx)) {
        lua_getfield(L, idx, "x"); const bool okx = lua_isnumber(L, -1);
        out.x = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, idx, "y"); const bool oky = lua_isnumber(L, -1);
        out.y = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, idx, "z"); const bool okz = lua_isnumber(L, -1);
        out.z = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        return okx && oky && okz;
    }
    if (lua_isnumber(L, idx) && lua_isnumber(L, idx + 1) && lua_isnumber(L, idx + 2)) {
        out.x = static_cast<float>(lua_tonumber(L, idx));
        out.y = static_cast<float>(lua_tonumber(L, idx + 1));
        out.z = static_cast<float>(lua_tonumber(L, idx + 2));
        return true;
    }
    return false;
}

void PushModel(lua_State* L, Model* model) {
    auto* ud = static_cast<LuaModelRef*>(lua_newuserdatauv(L, sizeof(LuaModelRef), 0));
    ud->ptr = model;
    luaL_getmetatable(L, kModelMeta);
    lua_setmetatable(L, -2);
}

Model* CheckModel(lua_State* L, int idx) {
    auto* ud = static_cast<LuaModelRef*>(luaL_checkudata(L, idx, kModelMeta));
    if (!ud->ptr || !IsAliveModelPtr(ud->ptr)) {
        luaL_error(L, "模型对象已卸载或不可用");
        return nullptr;
    }
    return ud->ptr;
}

int l_model_getName(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushstring(L, m->GetName().c_str()); return 1; }
int l_model_getId(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushstring(L, m->GetID().c_str()); return 1; }
int l_model_getType(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushstring(L, m->GetType().c_str()); return 1; }
int l_model_getPath(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushstring(L, m->GetPath().c_str()); return 1; }

int l_model_getPosition(lua_State* L) { Model* m = CheckModel(L, 1); PushVec3(L, m->GetPosition()); return 1; }
int l_model_setPosition(lua_State* L) {
    Model* m = CheckModel(L, 1);
    vec3 v;
    if (!ReadVec3(L, 2, v)) luaL_error(L, "setPosition 需要 Vec3 或 (x, y, z)");
    m->SetPosition(v);
    return 0;
}
int l_model_getRotation(lua_State* L) { Model* m = CheckModel(L, 1); PushVec3(L, m->GetRotation()); return 1; }
int l_model_setRotation(lua_State* L) {
    Model* m = CheckModel(L, 1);
    vec3 v;
    if (!ReadVec3(L, 2, v)) luaL_error(L, "setRotation 需要 Vec3 或 (x, y, z)（弧度）");
    m->SetRotation(v);
    return 0;
}
int l_model_getScale(lua_State* L) { Model* m = CheckModel(L, 1); PushVec3(L, m->GetScale()); return 1; }
int l_model_setScale(lua_State* L) {
    Model* m = CheckModel(L, 1);
    vec3 v;
    if (!ReadVec3(L, 2, v)) luaL_error(L, "setScale 需要 Vec3 或 (x, y, z)");
    m->SetScale(v);
    return 0;
}

int l_model_getTransform(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_createtable(L, 0, 5);
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "__model");
    PushVec3(L, m->GetPosition()); lua_setfield(L, -2, "position");
    PushVec3(L, m->GetRotation()); lua_setfield(L, -2, "rotation");
    PushVec3(L, m->GetScale()); lua_setfield(L, -2, "scale");
    lua_getglobal(L, "Transform");
    lua_setmetatable(L, -2);
    return 1;
}

int l_model_getSkinnedMeshRenderer(lua_State* L) {
    // 模型自身即持有动画接口，直接返回同一个userdata以支持renderer:setAnimation/play等调用
    lua_pushvalue(L, 1);
    return 1;
}

int l_model_hasSkeleton(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushboolean(L, m->HasSkeleton()); return 1; }
int l_model_hasMorphTargets(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushboolean(L, m->HasMorphTargets()); return 1; }

int l_model_playAnimation(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const char* name = luaL_checkstring(L, 2);
    const bool loop = lua_isnoneornil(L, 3) ? true : (lua_toboolean(L, 3) != 0);
    const float blend = lua_isnoneornil(L, 4) ? 0.25f : static_cast<float>(luaL_optnumber(L, 4, 0.25));
    lua_pushboolean(L, m->PlayAnimation(name, loop, blend));
    return 1;
}

int l_model_setAnimation(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const char* name = luaL_checkstring(L, 2);
    const bool loop = lua_isnoneornil(L, 3) ? m->GetAnimationLoop() : (lua_toboolean(L, 3) != 0);
    lua_pushboolean(L, m->PlayAnimation(name, loop, 0.2f));
    return 1;
}

int l_model_getAnimation(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const int idx = m->GetCurrentAnimationIndex();
    if (idx >= 0 && idx < static_cast<int>(m->GetAnimations().size())) {
        lua_pushstring(L, m->GetAnimations()[idx].name.c_str());
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int l_model_setLooping(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetAnimationLoop(lua_toboolean(L, 2) != 0);
    return 0;
}
int l_model_play(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetAnimationPaused(false);
    if (m->GetCurrentAnimationIndex() < 0 && !m->GetAnimations().empty()) {
        const int idle = m->FindAnimation("Idle");
        m->PlayAnimationIndex(idle >= 0 ? idle : 0, m->GetAnimationLoop(), 0.2f);
    }
    lua_pushboolean(L, true);
    return 1;
}
int l_model_pause(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetAnimationPaused(true);
    lua_pushboolean(L, true);
    return 1;
}
int l_model_isPlaying(lua_State* L) { Model* m = CheckModel(L, 1); lua_pushboolean(L, m->IsAnimationPlaying()); return 1; }
int l_model_setAnimationSpeed(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetAnimationSpeed(static_cast<float>(luaL_checknumber(L, 2)));
    return 0;
}
int l_model_getAnimationNames(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_createtable(L, static_cast<int>(m->GetAnimations().size()), 0);
    int i = 1;
    for (const auto& clip : m->GetAnimations()) {
        lua_pushstring(L, clip.name.c_str());
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_model_loadAnimations(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const char* rel = luaL_checkstring(L, 2);
    const bool append = lua_isnoneornil(L, 3) ? false : (lua_toboolean(L, 3) != 0);
    if (m->GetType() != "model.character") {
        lua_pushboolean(L, false);
        lua_pushstring(L, "只有 type=model.character 的角色模型可以加载角色动画");
        return 2;
    }
    const std::string manifestPath = ResolveAnimationManifestPath(rel);
    if (manifestPath.empty()) {
        lua_pushboolean(L, false);
        const std::string msg = std::string("未找到动画清单（局部 <项目>/animations/ 或公共 resources/animations/）: ") + rel;
        lua_pushstring(L, msg.c_str());
        return 2;
    }
    std::string err;
    if (!LoadAnimationManifestIntoModel(m, manifestPath, append, &err)) {
        lua_pushboolean(L, false);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

int l_model_clearAnimations(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetAnimations({});
    m->InitializeAnimationData();
    lua_pushboolean(L, true);
    return 1;
}

int l_model_setMorph(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const char* name = luaL_checkstring(L, 2);
    const float w = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    m->SetMorphWeight(name, w);
    return 0;
}
int l_model_getMorph(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const char* name = luaL_checkstring(L, 2);
    lua_pushnumber(L, m->GetMorphWeight(name));
    return 1;
}
int l_model_setAutoBlink(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetAutoBlink(lua_toboolean(L, 2) != 0);
    return 0;
}

int l_model_unload(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->Unload();
    lua_pushboolean(L, true);
    return 1;
}

int l_model_getBoundsRadius(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_pushnumber(L, m->bounds.Rad);
    return 1;
}

// 颜色/向量参数：接受Vec3/{x,y,z}、{r,g,b} 或三个数字 (x, y, z)
bool ReadVecOrRgb(lua_State* L, int idx, vec3& out) {
    if (lua_istable(L, idx)) {
        if (ReadVec3(L, idx, out)) return true;
        const int abs = lua_absindex(L, idx);
        float r = 0.0f, g = 0.0f, b = 0.0f;
        bool ok = true;
        const char* keys[3] = {"r", "g", "b"};
        float* dst[3] = {&r, &g, &b};
        for (int i = 0; i < 3; ++i) {
            lua_getfield(L, abs, keys[i]);
            if (lua_isnumber(L, -1)) *dst[i] = static_cast<float>(lua_tonumber(L, -1));
            else ok = false;
            lua_pop(L, 1);
        }
        if (ok) { out = vec3(r, g, b); return true; }
        return false;
    }
    if (lua_isnumber(L, idx) && lua_isnumber(L, idx + 1) && lua_isnumber(L, idx + 2)) {
        out = vec3(static_cast<float>(lua_tonumber(L, idx)),
                   static_cast<float>(lua_tonumber(L, idx + 1)),
                   static_cast<float>(lua_tonumber(L, idx + 2)));
        return true;
    }
    return false;
}

int l_model_setVisible(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetVisible(lua_toboolean(L, 2) != 0);
    return 0;
}

int l_model_isVisible(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_pushboolean(L, m->IsVisible());
    return 1;
}

int l_model_setColor(lua_State* L) {
    Model* m = CheckModel(L, 1);
    vec3 c;
    if (!ReadVecOrRgb(L, 2, c)) luaL_error(L, "setColor 需要 (r, g, b) 或 {r,g,b}/{x,y,z}");
    m->SetColor(c);
    return 0;
}

int l_model_getColor(lua_State* L) {
    Model* m = CheckModel(L, 1);
    PushVec3(L, m->GetColor());
    return 1;
}

int l_model_setEmission(lua_State* L) {
    Model* m = CheckModel(L, 1);
    vec3 c;
    if (!ReadVecOrRgb(L, 2, c)) luaL_error(L, "setEmission 需要 (r, g, b) 或 {r,g,b}/{x,y,z}");
    m->SetEmission(c);
    return 0;
}

int l_model_getEmission(lua_State* L) {
    Model* m = CheckModel(L, 1);
    PushVec3(L, m->GetEmission());
    return 1;
}

int l_model_setOpacity(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->SetOpacity(static_cast<float>(luaL_checknumber(L, 2)));
    return 0;
}

int l_model_getOpacity(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_pushnumber(L, m->GetOpacity());
    return 1;
}

int l_model_resetMaterial(lua_State* L) {
    Model* m = CheckModel(L, 1);
    m->ResetMaterialOverrides();
    return 0;
}

int l_model_getAnimationDuration(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const char* name = (lua_isnoneornil(L, 2) || !lua_isstring(L, 2)) ? "" : lua_tostring(L, 2);
    lua_pushnumber(L, m->GetAnimationDuration(name ? name : ""));
    return 1;
}

int l_model_getAnimationTime(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_pushnumber(L, m->GetAnimationTime());
    return 1;
}

int l_model_getAnimationRemaining(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_pushnumber(L, m->GetAnimationRemaining());
    return 1;
}

int l_model_setAnimationTime(lua_State* L) {
    Model* m = CheckModel(L, 1);
    const bool ok = m->SetAnimationTime(static_cast<float>(luaL_checknumber(L, 2)));
    lua_pushboolean(L, ok);
    return 1;
}

int l_model_isAnimationFinished(lua_State* L) {
    Model* m = CheckModel(L, 1);
    lua_pushboolean(L, m->IsAnimationFinished());
    return 1;
}

int l_model_tostring(lua_State* L) {
    auto* ud = static_cast<LuaModelRef*>(luaL_checkudata(L, 1, kModelMeta));
    const std::string name = (ud->ptr && IsAliveModelPtr(ud->ptr)) ? ud->ptr->GetName() : "(已卸载)";
    lua_pushfstring(L, "Model(%s)", name.c_str());
    return 1;
}

void RegisterModelMeta(lua_State* L) {
    luaL_newmetatable(L, kModelMeta);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_model_tostring);
    lua_setfield(L, -2, "__tostring");
    const luaL_Reg methods[] = {
        {"getName", l_model_getName},
        {"getId", l_model_getId},
        {"getType", l_model_getType},
        {"getPath", l_model_getPath},
        {"getPosition", l_model_getPosition},
        {"setPosition", l_model_setPosition},
        {"getRotation", l_model_getRotation},
        {"setRotation", l_model_setRotation},
        {"getScale", l_model_getScale},
        {"setScale", l_model_setScale},
        {"getTransform", l_model_getTransform},
        {"getSkinnedMeshRenderer", l_model_getSkinnedMeshRenderer},
        {"hasSkeleton", l_model_hasSkeleton},
        {"hasMorphTargets", l_model_hasMorphTargets},
        {"playAnimation", l_model_playAnimation},
        {"setAnimation", l_model_setAnimation},
        {"getAnimation", l_model_getAnimation},
        {"setLooping", l_model_setLooping},
        {"play", l_model_play},
        {"pause", l_model_pause},
        {"isPlaying", l_model_isPlaying},
        {"setAnimationSpeed", l_model_setAnimationSpeed},
        {"getAnimationNames", l_model_getAnimationNames},
        {"loadAnimations", l_model_loadAnimations},
        {"loadAnimationSet", l_model_loadAnimations},
        {"clearAnimations", l_model_clearAnimations},
        {"setMorph", l_model_setMorph},
        {"getMorph", l_model_getMorph},
        {"setAutoBlink", l_model_setAutoBlink},
        {"unload", l_model_unload},
        {"getBoundsRadius", l_model_getBoundsRadius},
        {"setVisible", l_model_setVisible},
        {"isVisible", l_model_isVisible},
        {"setColor", l_model_setColor},
        {"getColor", l_model_getColor},
        {"setEmission", l_model_setEmission},
        {"getEmission", l_model_getEmission},
        {"setOpacity", l_model_setOpacity},
        {"getOpacity", l_model_getOpacity},
        {"resetMaterial", l_model_resetMaterial},
        {"getAnimationDuration", l_model_getAnimationDuration},
        {"getAnimationTime", l_model_getAnimationTime},
        {"getAnimationRemaining", l_model_getAnimationRemaining},
        {"setAnimationTime", l_model_setAnimationTime},
        {"isAnimationFinished", l_model_isAnimationFinished},
        {nullptr, nullptr},
    };
    luaL_setfuncs(L, methods, 0);
    lua_pop(L, 1);
}

// ---------------- Project / input ----------------
int ArgStart(lua_State* L) {
    // 同时支持Project.findModel("x") 与Project:findModel("x")
    return lua_istable(L, 1) ? 2 : 1;
}

Model* FindModelByNameOrId(const std::string& key) {
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string want = lower(key);
    Model* fuzzy = nullptr;
    for (Model* m : ModelRegistry::All()) {
        if (!m) continue;
        if (lower(m->GetName()) == want || lower(m->GetID()) == want) return m;
        if (!fuzzy && lower(m->GetName()).find(want) != std::string::npos) fuzzy = m;
    }
    return fuzzy;
}

int l_project_findModel(lua_State* L) {
    const int i = ArgStart(L);
    const char* key = luaL_checkstring(L, i);
    Model* m = FindModelByNameOrId(key);
    if (!m) { lua_pushnil(L); return 1; }
    PushModel(L, m);
    return 1;
}

int l_project_getModels(lua_State* L) {
    const auto& models = ModelRegistry::All();
    lua_createtable(L, static_cast<int>(models.size()), 0);
    int i = 1;
    for (Model* m : models) {
        if (!m) continue;
        PushModel(L, m);
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_project_getPlayerModel(lua_State* L) {
    Model* m = Gameplay::PlayerController::GetPlayerModel();
    if (!m || !IsAliveModelPtr(m)) { lua_pushnil(L); return 1; }
    PushModel(L, m);
    return 1;
}

int l_project_getName(lua_State* L) {
    if (auto* project = Projects::Library().Current()) lua_pushstring(L, project->GetName().c_str());
    else lua_pushnil(L);
    return 1;
}

int l_project_launchedFromMainMenu(lua_State* L) {
    lua_pushboolean(L, s_launchedFromMainMenu ? 1 : 0);
    return 1;
}

// scriptImport(path)：按路径直接执行场景Lua文件，无需写入assets/modules
int l_scriptImport(lua_State* L) {
    const char* raw = luaL_checkstring(L, 1);
    std::string path;
    if (!ResolveScriptImportPath(raw ? raw : "", path)) {
        return luaL_error(L, "scriptImport: 找不到脚本文件: %s（应位于项目目录或scripts/内）", raw ? raw : "");
    }
    std::string source;
    if (!ReadTextFile(path, source)) {
        return luaL_error(L, "scriptImport: 无法读取脚本文件: %s", path.c_str());
    }
    const int base = lua_gettop(L);
    lua_pushcfunction(L, Traceback);
    const int msgh = lua_gettop(L);
    const std::string chunkName = "@" + path;
    if (luaL_loadbufferx(L, source.data(), source.size(), chunkName.c_str(), nullptr) != LUA_OK) {
        return lua_error(L);
    }
    if (lua_pcall(L, 0, LUA_MULTRET, msgh) != LUA_OK) {
        return lua_error(L);
    }
    lua_remove(L, msgh);
    return lua_gettop(L) - base;
}

ScriptObject* FindScriptObject(const char* key) {
    if (!key || !*key) return nullptr;
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string want = lower(key);
    for (ScriptObject& obj : s_objects) {
        if (!obj.model || !IsAliveModelPtr(obj.model)) continue;
        if (lower(obj.key) == want || lower(obj.model->GetName()) == want ||
            lower(obj.model->GetID()) == want) return &obj;
    }
    return nullptr;
}

int l_project_getObject(lua_State* L) {
    const int i = ArgStart(L);
    const char* key = luaL_checkstring(L, i);
    ScriptObject* obj = FindScriptObject(key);
    if (!obj || obj->objectRef == LUA_NOREF) { lua_pushnil(L); return 1; }
    lua_rawgeti(L, LUA_REGISTRYINDEX, obj->objectRef);
    return 1;
}

int l_project_getObjects(lua_State* L) {
    lua_createtable(L, static_cast<int>(s_objects.size()), 0);
    int i = 1;
    for (const ScriptObject& obj : s_objects) {
        if (obj.objectRef == LUA_NOREF) continue;
        lua_rawgeti(L, LUA_REGISTRYINDEX, obj.objectRef);
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_player_setActor(lua_State* L) {
    const int i = ArgStart(L);
    const char* name = luaL_checkstring(L, i);
    s_playerActor = name;
    lua_pushboolean(L, FindModelByNameOrId(name) != nullptr);
    return 1;
}

int l_player_getActor(lua_State* L) {
    if (s_playerActor.empty()) lua_pushnil(L);
    else lua_pushstring(L, s_playerActor.c_str());
    return 1;
}

int ParseKeyCode(lua_State* L, int idx) {
    if (lua_isinteger(L, idx) || lua_isnumber(L, idx)) return static_cast<int>(lua_tointeger(L, idx));
    const char* raw = luaL_checkstring(L, idx);
    std::string k(raw);
    for (char& c : k) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (k.size() == 1) {
        if (k[0] >= 'A' && k[0] <= 'Z') return GLFW_KEY_A + (k[0] - 'A');
        if (k[0] >= '0' && k[0] <= '9') return GLFW_KEY_0 + (k[0] - '0');
    }
    if (k == "SPACE") return GLFW_KEY_SPACE;
    if (k == "SHIFT" || k == "LEFTSHIFT") return GLFW_KEY_LEFT_SHIFT;
    if (k == "RIGHTSHIFT") return GLFW_KEY_RIGHT_SHIFT;
    if (k == "CTRL" || k == "CONTROL" || k == "LEFTCTRL") return GLFW_KEY_LEFT_CONTROL;
    if (k == "RIGHTCTRL") return GLFW_KEY_RIGHT_CONTROL;
    if (k == "ALT" || k == "LEFTALT") return GLFW_KEY_LEFT_ALT;
    if (k == "RIGHTALT") return GLFW_KEY_RIGHT_ALT;
    if (k == "ESC" || k == "ESCAPE") return GLFW_KEY_ESCAPE;
    if (k == "ENTER" || k == "RETURN") return GLFW_KEY_ENTER;
    if (k == "TAB") return GLFW_KEY_TAB;
    if (k == "BACKSPACE") return GLFW_KEY_BACKSPACE;
    if (k == "UP" || k == "ARROWUP") return GLFW_KEY_UP;
    if (k == "DOWN" || k == "ARROWDOWN") return GLFW_KEY_DOWN;
    if (k == "LEFT" || k == "ARROWLEFT") return GLFW_KEY_LEFT;
    if (k == "RIGHT" || k == "ARROWRIGHT") return GLFW_KEY_RIGHT;
    if (k.size() >= 2 && k[0] == 'F') {
        const int n = std::atoi(k.c_str() + 1);
        if (n >= 1 && n <= 12) return GLFW_KEY_F1 + (n - 1);
    }
    return GLFW_KEY_UNKNOWN;
}

int l_input_isKeyDown(lua_State* L) {
    const int i = ArgStart(L);
    const int code = ParseKeyCode(L, i);
    GLFWwindow* win = WINDOW::GetWindow();
    lua_pushboolean(L, win && code != GLFW_KEY_UNKNOWN && glfwGetKey(win, code) == GLFW_PRESS);
    return 1;
}

int l_input_isKeyPressed(lua_State* L) {
    const int i = ArgStart(L);
    const int code = ParseKeyCode(L, i);
    GLFWwindow* win = WINDOW::GetWindow();
    bool down = false;
    if (win && code != GLFW_KEY_UNKNOWN) down = (glfwGetKey(win, code) == GLFW_PRESS);
    const bool was = s_keyPrev.count(code) ? s_keyPrev[code] : false;
    s_keyPrev[code] = down;
    lua_pushboolean(L, down && !was);
    return 1;
}

int l_input_isMouseDown(lua_State* L) {
    const int i = ArgStart(L);
    int button = GLFW_MOUSE_BUTTON_LEFT;
    if (lua_isnumber(L, i)) {
        button = static_cast<int>(lua_tointeger(L, i));
    } else if (lua_isstring(L, i)) {
        std::string s = lua_tostring(L, i);
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (s == "right") button = GLFW_MOUSE_BUTTON_RIGHT;
        else if (s == "middle") button = GLFW_MOUSE_BUTTON_MIDDLE;
    }
    GLFWwindow* win = WINDOW::GetWindow();
    lua_pushboolean(L, win && glfwGetMouseButton(win, button) == GLFW_PRESS);
    return 1;
}

// 按键抬起边沿：每帧每个键只调用一次（与isKeyPressed各自维护独立的上一帧状态）
int l_input_isKeyReleased(lua_State* L) {
    const int i = ArgStart(L);
    const int code = ParseKeyCode(L, i);
    GLFWwindow* win = WINDOW::GetWindow();
    bool down = false;
    if (win && code != GLFW_KEY_UNKNOWN) down = (glfwGetKey(win, code) == GLFW_PRESS);
    const bool was = s_keyPrevRelease.count(code) ? s_keyPrevRelease[code] : false;
    s_keyPrevRelease[code] = down;
    lua_pushboolean(L, !down && was);
    return 1;
}

// 本帧滚轮增量（正值为向上滚）；来自ImGui IO，在帧内多次调用返回同一值
int l_input_mouseWheel(lua_State* L) {
    lua_pushnumber(L, static_cast<lua_Number>(ImGui::GetIO().MouseWheel));
    return 1;
}

// 本帧鼠标移动增量（设计坐标系1920x1080像素，返回dx, dy）；同帧多次调用返回同一值
int l_input_mouseDelta(lua_State* L) {
    if (!s_mouseDeltaCached) {
        s_mouseDeltaX = 0.0f;
        s_mouseDeltaY = 0.0f;
        UI::ScriptOverlay::GetMouseDesignDelta(s_mouseDeltaX, s_mouseDeltaY);
        s_mouseDeltaCached = true;
    }
    lua_pushnumber(L, s_mouseDeltaX);
    lua_pushnumber(L, s_mouseDeltaY);
    return 2;
}

void RegisterGlobals(lua_State* L) {
    // Time
    lua_newtable(L);
    lua_pushnumber(L, 0.0); lua_setfield(L, -2, "deltaTime");
    lua_pushnumber(L, 0.0); lua_setfield(L, -2, "time");
    lua_pushinteger(L, 0); lua_setfield(L, -2, "frame");
    lua_pushinteger(L, 0); lua_setfield(L, -2, "fps");
    lua_setglobal(L, "Time");

    // input
    lua_newtable(L);
    lua_pushcfunction(L, l_input_isKeyDown); lua_setfield(L, -2, "isKeyDown");
    lua_pushcfunction(L, l_input_isKeyPressed); lua_setfield(L, -2, "isKeyPressed");
    lua_pushcfunction(L, l_input_isKeyReleased); lua_setfield(L, -2, "isKeyReleased");
    lua_pushcfunction(L, l_input_isMouseDown); lua_setfield(L, -2, "isMouseDown");
    lua_pushcfunction(L, l_input_mouseWheel); lua_setfield(L, -2, "mouseWheel");
    lua_pushcfunction(L, l_input_mouseDelta); lua_setfield(L, -2, "mouseDelta");
    lua_setglobal(L, "input");

    // Project
    lua_newtable(L);
    lua_pushcfunction(L, l_project_findModel); lua_setfield(L, -2, "findModel");
    lua_pushcfunction(L, l_project_findModel); lua_setfield(L, -2, "getModel");
    lua_pushcfunction(L, l_project_getModels); lua_setfield(L, -2, "getModels");
    lua_pushcfunction(L, l_project_getPlayerModel); lua_setfield(L, -2, "getPlayerModel");
    lua_pushcfunction(L, l_project_getName); lua_setfield(L, -2, "getName");
    lua_pushcfunction(L, l_project_getObject); lua_setfield(L, -2, "getObject");
    lua_pushcfunction(L, l_project_getObjects); lua_setfield(L, -2, "getObjects");
    lua_pushcfunction(L, l_project_launchedFromMainMenu); lua_setfield(L, -2, "launchedFromMainMenu");
    lua_setglobal(L, "Project");

    // scriptImport：按路径直接执行场景内Lua文件
    lua_pushcfunction(L, l_scriptImport);
    lua_setglobal(L, "scriptImport");

    // Player：玩家控制器目标模型（player_controller.lua或运行时脚本可设置）
    lua_newtable(L);
    lua_pushcfunction(L, l_player_setActor); lua_setfield(L, -2, "setActor");
    lua_pushcfunction(L, l_player_getActor); lua_setfield(L, -2, "getActor");
    lua_setglobal(L, "Player");

    // 游戏服务层：Random / Pathfind / Physics / Mesh / UI / Audio / Camera / Game
    GameServices::RegisterLua(L);
}

void UpdateTimeTable(float dt) {
    lua_getglobal(s_L, "Time");
    if (lua_istable(s_L, -1)) {
        lua_pushnumber(s_L, dt); lua_setfield(s_L, -2, "deltaTime");
        lua_pushnumber(s_L, s_time); lua_setfield(s_L, -2, "time");
        lua_pushinteger(s_L, static_cast<lua_Integer>(s_frame)); lua_setfield(s_L, -2, "frame");
        lua_pushinteger(s_L, static_cast<lua_Integer>(TIME::FPS())); lua_setfield(s_L, -2, "fps");
    }
    lua_pop(s_L, 1);
}

// ---------------- 文件执行与生命周期 ----------------
bool RunLuaChunk(const std::string& path, int nresults, bool captureMainTable) {
    std::string source;
    if (!ReadTextFile(path, source)) {
        std::cerr << "[Lua] 无法读取脚本文件: " << path << std::endl;
        return false;
    }
    const int base = lua_gettop(s_L);
    lua_pushcfunction(s_L, Traceback);
    const int msgh = lua_gettop(s_L);
    const std::string chunkName = "@" + path;
    if (luaL_loadbufferx(s_L, source.data(), source.size(), chunkName.c_str(), nullptr) != LUA_OK) {
        ReportLuaError(path.c_str());
        lua_settop(s_L, base);
        return false;
    }
    if (lua_pcall(s_L, 0, nresults, msgh) != LUA_OK) {
        ReportLuaError(path.c_str());
        lua_settop(s_L, base);
        return false;
    }
    if (captureMainTable && nresults > 0) {
        if (lua_istable(s_L, -1)) {
            s_mainRef = luaL_ref(s_L, LUA_REGISTRYINDEX); // pops table
        } else {
            lua_pop(s_L, 1);
        }
    }
    lua_settop(s_L, base);
    return true;
}

bool PushHookFunction(const char* name) {
    if (s_mainRef != LUA_NOREF) {
        lua_rawgeti(s_L, LUA_REGISTRYINDEX, s_mainRef);
        if (lua_istable(s_L, -1)) {
            lua_getfield(s_L, -1, name);
            if (lua_isfunction(s_L, -1)) {
                lua_remove(s_L, -2); // remove main table, keep function
                return true;
            }
            lua_pop(s_L, 1); // pop non-function field
        }
        lua_pop(s_L, 1); // pop table
        return false;
    }
    lua_getglobal(s_L, name);
    if (lua_isfunction(s_L, -1)) return true;
    lua_pop(s_L, 1);
    return false;
}

void CallHook(const char* name, float dt, bool passDt) {
    if (!s_L) return;
    const int base = lua_gettop(s_L);
    lua_pushcfunction(s_L, Traceback);
    const int msgh = lua_gettop(s_L);
    if (!PushHookFunction(name)) {
        lua_settop(s_L, base);
        return;
    }
    int nargs = 0;
    if (passDt) {
        lua_pushnumber(s_L, dt);
        nargs = 1;
    }
    if (lua_pcall(s_L, nargs, 0, msgh) != LUA_OK) {
        ReportLuaError(name);
    }
    lua_settop(s_L, base); // 丢弃返回值/错误信息/回溯函数
}

bool OpenState() {
    s_L = luaL_newstate();
    if (!s_L) return false;
    luaL_openlibs(s_L);
    RegisterModelMeta(s_L);
    RegisterGlobals(s_L);
    const int base = lua_gettop(s_L);
    lua_pushcfunction(s_L, Traceback);
    const int msgh = lua_gettop(s_L);
    if (luaL_loadbufferx(s_L, kBootstrap, sizeof(kBootstrap) - 1, "=cubewright_bootstrap", nullptr) != LUA_OK ||
        lua_pcall(s_L, 0, 0, msgh) != LUA_OK) {
        ReportLuaError("bootstrap");
        lua_settop(s_L, base);
        return false;
    }
    lua_settop(s_L, base);
    return true;
}

void CloseState() {
    // 先通知游戏服务层清理（音频/覆盖层指令/物理世界/输入模式），此时Lua状态仍存在但不再调用
    GameServices::OnLuaClose();
    if (s_L) {
        lua_close(s_L);
        s_L = nullptr;
    }
    s_mainRef = LUA_NOREF;
    s_loaded = false;
    s_time = 0.0f;
    s_frame = 0;
    s_keyPrev.clear();
    s_keyPrevRelease.clear();
    s_launchedFromMainMenu = false;
    s_projectDir.clear();
    s_objects.clear();
    s_playerActor.clear();
}

void AppendPackagePath(const std::string& projectDir) {
    const std::string scriptDir = JoinPath(projectDir, "scripts");
    const std::string extra = scriptDir + "/?.lua;" + scriptDir + "/?/init.lua;" + projectDir + "/?.lua";
    lua_getglobal(s_L, "package");
    if (!lua_istable(s_L, -1)) { lua_pop(s_L, 1); return; }
    lua_getfield(s_L, -1, "path");
    const char* oldPath = lua_isstring(s_L, -1) ? lua_tostring(s_L, -1) : "";
    const std::string combined = extra + ";" + std::string(oldPath);
    lua_pop(s_L, 1);
    lua_pushlstring(s_L, combined.data(), combined.size());
    lua_setfield(s_L, -2, "path");
    lua_pop(s_L, 1);
}

// ---------------- 场景对象/组件生命周期 ----------------
void CallTableHookRef(int tableRef, const char* field, int objectRef, Model* model, bool passDt, float dt) {
    if (!s_L || tableRef == LUA_NOREF || !model || !IsAliveModelPtr(model)) return;
    const int base = lua_gettop(s_L);
    lua_pushcfunction(s_L, Traceback);
    const int msgh = lua_gettop(s_L);
    lua_rawgeti(s_L, LUA_REGISTRYINDEX, tableRef);
    if (!lua_istable(s_L, -1)) { lua_settop(s_L, base); return; }
    lua_getfield(s_L, -1, field);
    if (!lua_isfunction(s_L, -1)) { lua_settop(s_L, base); return; }
    lua_rawgeti(s_L, LUA_REGISTRYINDEX, objectRef); // arg1: object
    PushModel(s_L, model);                          // arg2: model
    int nargs = 2;
    if (passDt) { lua_pushnumber(s_L, dt); nargs = 3; }
    if (lua_pcall(s_L, nargs, 0, msgh) != LUA_OK) ReportLuaError(field);
    lua_settop(s_L, base);
}

void CreateScriptObject(const std::string& key, Model* model, int defIndex) {
    if (!s_L || !model) return;
    const int savedTop = lua_gettop(s_L);
    ScriptObject so;
    so.key = key;
    so.model = model;
    lua_pushvalue(s_L, defIndex);
    so.defRef = luaL_ref(s_L, LUA_REGISTRYINDEX);

    // 运行时对象表：id/name/model/properties，元表__index指向定义表
    lua_newtable(s_L);
    const int objIdx = lua_gettop(s_L);
    lua_pushstring(s_L, key.c_str()); lua_setfield(s_L, objIdx, "id");
    lua_pushstring(s_L, model->GetName().c_str()); lua_setfield(s_L, objIdx, "name");
    PushModel(s_L, model); lua_setfield(s_L, objIdx, "model");
    lua_getfield(s_L, defIndex, "properties");
    if (!lua_istable(s_L, -1)) { lua_pop(s_L, 1); lua_newtable(s_L); }
    lua_setfield(s_L, objIdx, "properties");
    lua_newtable(s_L);
    lua_pushvalue(s_L, defIndex);
    lua_setfield(s_L, -2, "__index");
    lua_setmetatable(s_L, objIdx);

    // 组件：支持内联表或脚本路径（相对场景scripts/，可用 .lua省略后缀）
    lua_getfield(s_L, defIndex, "components");
    if (lua_istable(s_L, -1)) {
        const int compArr = lua_gettop(s_L);
        const lua_Integer n = luaL_len(s_L, compArr);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(s_L, compArr, i);
            if (lua_isstring(s_L, -1)) {
                const std::string name = lua_tostring(s_L, -1);
                lua_pop(s_L, 1);
                const std::string compPath = ResolveProjectScriptPath(name);
                if (compPath.empty()) {
                    std::cerr << "[Lua] objects: 组件脚本不存在: " << name << std::endl;
                    continue;
                }
                if (!PushLuaFileResult(compPath)) continue;
                if (lua_istable(s_L, -1)) so.componentRefs.push_back(luaL_ref(s_L, LUA_REGISTRYINDEX));
                else {
                    lua_pop(s_L, 1);
                    std::cerr << "[Lua] objects: 组件脚本应 return 一个表: " << compPath << std::endl;
                }
            } else if (lua_istable(s_L, -1)) {
                so.componentRefs.push_back(luaL_ref(s_L, LUA_REGISTRYINDEX));
            } else {
                lua_pop(s_L, 1);
            }
        }
        lua_pop(s_L, 1); // compArr
    } else {
        lua_pop(s_L, 1);
    }

    lua_pushvalue(s_L, objIdx);
    so.objectRef = luaL_ref(s_L, LUA_REGISTRYINDEX);

    // 动画绑定（仅type=model.character可加载；字符串或字符串数组；局部动画优先）
    std::vector<std::string> animSpecs;
    lua_getfield(s_L, defIndex, "animations");
    if (lua_isstring(s_L, -1)) {
        animSpecs.push_back(lua_tostring(s_L, -1));
    } else if (lua_istable(s_L, -1)) {
        const lua_Integer n = luaL_len(s_L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(s_L, -1, i);
            if (lua_isstring(s_L, -1)) animSpecs.push_back(lua_tostring(s_L, -1));
            lua_pop(s_L, 1);
        }
    }
    lua_pop(s_L, 1);

    bool anyAnimLoaded = false;
    for (const std::string& spec : animSpecs) {
        const std::string manifest = ResolveAnimationManifestPath(spec);
        if (manifest.empty()) {
            std::cerr << "[Lua] objects[" << key << "]: 未找到动画清单: " << spec << std::endl;
            continue;
        }
        std::string err;
        if (LoadAnimationManifestIntoModel(model, manifest, anyAnimLoaded, &err)) {
            anyAnimLoaded = true;
            if (DEBUG_INFO_LV > 0) {
                std::cout << "[Lua] 模型 " << model->GetName() << " 加载动画: " << spec
                          << " (" << manifest << ")" << std::endl;
            }
        } else {
            std::cerr << "[Lua] objects[" << key << "]: " << err << std::endl;
        }
    }

    std::string defaultAnim;
    bool hasDefault = false;
    lua_getfield(s_L, defIndex, "defaultAnimation");
    if (lua_isstring(s_L, -1)) { defaultAnim = lua_tostring(s_L, -1); hasDefault = true; }
    lua_pop(s_L, 1);
    if (hasDefault && !defaultAnim.empty()) {
        if (model->FindAnimation(defaultAnim) >= 0) {
            model->PlayAnimation(defaultAnim, true, 0.0f);
        } else {
            std::cerr << "[Lua] objects[" << key << "]: defaultAnimation 不存在: " << defaultAnim << std::endl;
        }
    }

    s_objects.push_back(std::move(so));
    ScriptObject& stored = s_objects.back();
    CallTableHookRef(stored.defRef, "on_start", stored.objectRef, stored.model, false, 0.0f);
    for (int cref : stored.componentRefs) {
        CallTableHookRef(cref, "on_start", stored.objectRef, stored.model, false, 0.0f);
    }
    lua_settop(s_L, savedTop);
}

void LoadObjectDefinitions() {
    std::string defPath;
    const char* candidates[] = {"scripts/objects.lua", "scripts/prefabs.lua", "scripts/object.lua"};
    for (const char* rel : candidates) {
        const std::filesystem::path p = std::filesystem::path(s_projectDir) / rel;
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec) && !ec) {
            defPath = p.generic_string();
            break;
        }
    }
    if (defPath.empty()) return;

    const int base = lua_gettop(s_L);
    if (!PushLuaFileResult(defPath)) return;
    if (!lua_istable(s_L, -1)) {
        std::cerr << "[Lua] 对象定义文件应 return 一个表: " << defPath << std::endl;
        lua_settop(s_L, base);
        return;
    }
    const int defsIdx = lua_gettop(s_L);
    int count = 0;
    lua_pushnil(s_L);
    while (lua_next(s_L, defsIdx)) {
        if (lua_isstring(s_L, -2) && lua_istable(s_L, -1)) {
            const std::string key = lua_tostring(s_L, -2);
            Model* model = FindModelByNameOrId(key);
            if (!model) {
                std::cerr << "[Lua] objects: 未找到模型: " << key << std::endl;
            } else {
                CreateScriptObject(key, model, lua_gettop(s_L));
                ++count;
            }
        }
        lua_pop(s_L, 1);
    }
    lua_settop(s_L, base);
    if (DEBUG_INFO_LV > 0) {
        std::cout << "[Lua] 场景对象定义: " << count << " 个 (" << defPath << ")" << std::endl;
    }
}

void LoadPlayerControllerScript() {
    const std::string path = ResolveProjectScriptPath("player_controller.lua");
    if (path.empty()) return;
    const int base = lua_gettop(s_L);
    if (!PushLuaFileResult(path)) {
        lua_settop(s_L, base);
        return;
    }
    if (lua_isstring(s_L, -1)) {
        s_playerActor = lua_tostring(s_L, -1);
    } else if (lua_istable(s_L, -1)) {
        lua_getfield(s_L, -1, "actor");
        if (lua_isstring(s_L, -1)) s_playerActor = lua_tostring(s_L, -1);
        lua_pop(s_L, 1);
        if (s_playerActor.empty()) {
            lua_getfield(s_L, -1, "model");
            if (lua_isstring(s_L, -1)) s_playerActor = lua_tostring(s_L, -1);
            lua_pop(s_L, 1);
        }
    }
    lua_settop(s_L, base);
    if (DEBUG_INFO_LV > 0 && !s_playerActor.empty()) {
        std::cout << "[Lua] 玩家控制模型: " << s_playerActor << std::endl;
    }
}

void UpdateScriptObjects(float dt) {
    for (ScriptObject& obj : s_objects) {
        if (!obj.model || !IsAliveModelPtr(obj.model)) continue;
        CallTableHookRef(obj.defRef, "on_update", obj.objectRef, obj.model, true, dt);
        for (int cref : obj.componentRefs) {
            CallTableHookRef(cref, "on_update", obj.objectRef, obj.model, true, dt);
        }
    }
}

void ShutdownScriptObjects() {
    for (auto it = s_objects.rbegin(); it != s_objects.rend(); ++it) {
        if (!it->model || !IsAliveModelPtr(it->model)) continue;
        for (auto cit = it->componentRefs.rbegin(); cit != it->componentRefs.rend(); ++cit) {
            CallTableHookRef(*cit, "on_shutdown", it->objectRef, it->model, false, 0.0f);
        }
        CallTableHookRef(it->defRef, "on_shutdown", it->objectRef, it->model, false, 0.0f);
    }
    s_objects.clear();
}

} // namespace

void ScriptSystem::StartProject(Projects::Project* project, bool fromMainMenu) {
    Shutdown();
    if (!project) return;
    const auto& info = project->GetProjectInfo();
    if (!info.archive) return;
    const std::string projectDir = info.resourcePath;

    std::string entryRel = "scripts/main.lua";
    bool explicitScripts = false;
    const json& sc = info.archive->scripts;
    if (sc.is_object() && !sc.empty()) {
        explicitScripts = true;
        if (sc.contains("entry") && sc["entry"].is_string()) {
            const std::string e = sc["entry"].get<std::string>();
            if (!e.empty()) entryRel = e;
        }
    }

    const std::string entryPath = JoinPath(projectDir, entryRel);
    std::error_code ec;
    if (!fs::exists(fs::path(entryPath), ec)) {
        if (explicitScripts && DEBUG_INFO_LV > 0) {
            std::cerr << "[Lua] 项目脚本入口不存在: " << entryPath << std::endl;
        }
        return; // 无脚本场景：静默跳过
    }

    if (!OpenState()) {
        CloseState();
        return;
    }
    s_projectDir = projectDir;
    s_launchedFromMainMenu = fromMainMenu;
    AppendPackagePath(projectDir);

    // 先执行modules（按配置顺序加载模块文件，模块应自行返回表或注册全局）
    if (sc.is_object() && sc.contains("modules") && sc["modules"].is_array()) {
        for (const auto& item : sc["modules"]) {
            if (!item.is_string()) continue;
            const std::string modPath = JoinPath(projectDir, item.get<std::string>());
            if (!RunLuaChunk(modPath, 0, false)) {
                CloseState();
                return;
            }
        }
    }

    // 玩家控制目标：可选scripts/player_controller.lua（仅指定模型，控制器逻辑在C++核心层）
    LoadPlayerControllerScript();

    // 入口执行：允许return一个包含on_start/on_update/on_shutdown的表，也允许直接写全局函数
    s_loaded = true;
    if (!RunLuaChunk(entryPath, 1, true)) {
        CloseState();
        return;
    }

    // 场景对象定义（可选scripts/objects.lua / prefabs.lua / object.lua）：
    // 按模型id/名称匹配模型，绑定动画（局部优先）并执行对象/组件on_start
    LoadObjectDefinitions();

    s_time = 0.0f;
    s_frame = 0;
    UpdateTimeTable(0.0f);
    CallHook("on_start", 0.0f, false);
    if (DEBUG_INFO_LV > 0) {
        std::cout << "[Lua] 项目脚本已加载: " << entryRel << std::endl;
    }
}

void ScriptSystem::Update(float deltaTime) {
    if (!s_L || !s_loaded) return;
    if (INPUTS::s_isProjectPaused || INPUTS::s_UiModalOpen || UI::LoadingScreen::s_isLoading) {
        // 暂停/模态期间不消费鼠标，周期内位移直接丢弃，避免恢复后视角跳变
        float discardDx = 0.0f, discardDy = 0.0f;
        INPUTS::ConsumeMouseDelta(discardDx, discardDy);
        s_mouseDeltaCached = false;
        return;
    }
    if (!std::isfinite(deltaTime) || deltaTime < 0.0f) deltaTime = 0.0f;
    s_time += deltaTime;
    ++s_frame;
    UpdateTimeTable(deltaTime);
    GameServices::Update(deltaTime);
    s_mouseDeltaCached = false;
    CallHook("on_update", deltaTime, true);
    UpdateScriptObjects(deltaTime);
    // 丢弃本帧脚本未读取的鼠标位移，保证 input.mouseDelta 只反映当前帧
    float discardDx = 0.0f, discardDy = 0.0f;
    INPUTS::ConsumeMouseDelta(discardDx, discardDy);
}

void ScriptSystem::Shutdown() {
    if (!s_L) {
        s_loaded = false;
        s_mainRef = LUA_NOREF;
        return;
    }
    if (s_loaded) {
        CallHook("on_shutdown", 0.0f, false);
        ShutdownScriptObjects();
    }
    CloseState();
}

bool ScriptSystem::IsActive() { return s_L != nullptr && s_loaded; }

std::string ScriptSystem::GetPlayerActorName() { return s_playerActor; }

bool ScriptSystem::IsModelAlive(const Model* model) { return IsAliveModelPtr(model); }

bool ScriptSystem::DispatchF5() {
    if (!s_L || !s_loaded) return false;
    const int base = lua_gettop(s_L);
    lua_pushcfunction(s_L, Traceback);
    const int msgh = lua_gettop(s_L);
    if (!PushHookFunction("on_f5")) {
        lua_settop(s_L, base);
        return false;
    }
    if (lua_pcall(s_L, 0, 0, msgh) != LUA_OK) {
        ReportLuaError("on_f5");
    }
    lua_settop(s_L, base);
    return true;
}

} // namespace Cubewright::Scripting

namespace Cubewright::Scripting {
void PushModelUserdata(lua_State* L, Model* model) { PushModel(L, model); }
} // namespace Cubewright::Scripting
