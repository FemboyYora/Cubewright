// src/gameplay/game_services.cpp
// 场景脚本游戏服务层实现：向Lua暴露Random / Pathfind / Physics / Mesh / UI / Audio / Camera / Game。
// 这些接口是通用的引擎能力；具体关卡、敌人、界面逻辑全部由场景目录下的Lua脚本编写。
#include "pch.h"
#include "gameplay/game_services.h"

#include <lua.hpp>
#include <random>
#include <queue>
#include <limits>
#include <unordered_map>
#include <vector>
#include <fstream>
#include <filesystem>
#include <cctype>

#include "audio/audio_system.h"
#include "ui/overlays/script_overlay.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "resources/mesh.h"
#include "resources/material.h"
#include "loaders/texture.h"
#include "graphics/vk.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/ray_tracing/lights.h"
#include "core/camera.h"
#include "ui/screens/loading.h"
#include "core/inputs.h"
#include "core/window.h"
#include "projects/project_library.h"
#include "ui/main_menu/panel.h"
#include "utils/defines.h"
#include "utils/paths.h"

namespace Cubewright {
extern bool RT_PATH_TRACING;
extern bool RT_HYBRID;
extern bool RT_DEBUG;
}

namespace Cubewright::GameServices {

namespace {

// ============================================================================
// 通用小工具
// ============================================================================

struct RGBA { float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f; };

float OptNumber(lua_State* L, int idx, float def) {
    return lua_isnumber(L, idx) ? static_cast<float>(lua_tonumber(L, idx)) : def;
}

bool ReadNumberField(lua_State* L, int tableIdx, const char* key, float& out) {
    lua_getfield(L, tableIdx, key);
    const bool ok = lua_isnumber(L, -1);
    if (ok) out = static_cast<float>(lua_tonumber(L, -1));
    lua_pop(L, 1);
    return ok;
}

RGBA ReadColor(lua_State* L, int idx, RGBA def) {
    if (lua_istable(L, idx)) {
        const int abs = lua_absindex(L, idx);
        // 支持数组写法 {r,g,b[,a]} 与具名写法 {r=,g=,b=,a=}
        lua_rawgeti(L, abs, 1);
        const bool arrayStyle = lua_isnumber(L, -1);
        lua_pop(L, 1);
        if (arrayStyle) {
            float* fields[4] = {&def.r, &def.g, &def.b, &def.a};
            for (int i = 0; i < 4; ++i) {
                lua_rawgeti(L, abs, i + 1);
                if (lua_isnumber(L, -1)) *fields[i] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        } else {
            ReadNumberField(L, abs, "r", def.r);
            ReadNumberField(L, abs, "g", def.g);
            ReadNumberField(L, abs, "b", def.b);
            ReadNumberField(L, abs, "a", def.a);
        }
    }
    return def;
}

std::string ProjectDir() {
    if (auto* project = Projects::Library().Current()) return project->GetProjectInfo().resourcePath;
    return {};
}

std::string ResolveProjectPath(const std::string& rel) {
    if (rel.empty()) return rel;
    std::filesystem::path p(rel);
    if (p.is_absolute()) return p.lexically_normal().generic_string();
    const std::string dir = ProjectDir();
    if (dir.empty()) return p.lexically_normal().generic_string();
    return (std::filesystem::path(dir) / p).lexically_normal().generic_string();
}

// 写入 {x,y,z} 并按Vec3元表包装（Lua侧可继续做向量运算）
void PushVec(lua_State* L, const vec3& v) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, v.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v.z); lua_setfield(L, -2, "z");
    lua_getglobal(L, "Vec3");
    if (lua_istable(L, -1)) lua_setmetatable(L, -2);
    else lua_pop(L, 1);
}

bool ReadVec(lua_State* L, int idx, vec3& out) {
    if (lua_istable(L, idx)) {
        const int abs = lua_absindex(L, idx);
        float x = 0, y = 0, z = 0;
        ReadNumberField(L, abs, "x", x);
        ReadNumberField(L, abs, "y", y);
        ReadNumberField(L, abs, "z", z);
        out = vec3(x, y, z);
        return true;
    }
    if (lua_isnumber(L, idx) && lua_isnumber(L, idx + 1) && lua_isnumber(L, idx + 2)) {
        out = vec3(static_cast<float>(lua_tonumber(L, idx)),
                   static_cast<float>(lua_tonumber(L, idx + 1)),
                   static_cast<float>(lua_tonumber(L, idx + 2)));
        return true;
    }
    return false;
}

// ============================================================================
// Random：可复现的伪随机数
// ============================================================================

constexpr const char* kRandomMeta = "Cubewright.Random";

struct LuaRandom {
    std::mt19937 rng;
};

int l_random_new(lua_State* L) {
    const lua_Integer seed = luaL_optinteger(L, 1, 1);
    auto* r = static_cast<LuaRandom*>(lua_newuserdatauv(L, sizeof(LuaRandom), 0));
    new (&r->rng) std::mt19937(static_cast<uint32_t>(seed));
    luaL_getmetatable(L, kRandomMeta);
    lua_setmetatable(L, -2);
    return 1;
}

LuaRandom* CheckRandom(lua_State* L, int idx) {
    return static_cast<LuaRandom*>(luaL_checkudata(L, idx, kRandomMeta));
}

int l_random_gc(lua_State* L) {
    using Rng = std::mt19937;
    CheckRandom(L, 1)->rng.~Rng();
    return 0;
}

int l_random_next(lua_State* L) {
    LuaRandom* r = CheckRandom(L, 1);
    std::uniform_real_distribution<double> dist(0.0, 1.0);
    lua_pushnumber(L, dist(r->rng));
    return 1;
}

int l_random_range(lua_State* L) {
    LuaRandom* r = CheckRandom(L, 1);
    const double a = luaL_checknumber(L, 2);
    const double b = luaL_checknumber(L, 3);
    std::uniform_real_distribution<double> dist(std::min(a, b), std::max(a, b));
    lua_pushnumber(L, dist(r->rng));
    return 1;
}

int l_random_int(lua_State* L) {
    LuaRandom* r = CheckRandom(L, 1);
    lua_Integer a = luaL_checkinteger(L, 2);
    lua_Integer b = luaL_checkinteger(L, 3);
    if (a > b) std::swap(a, b);
    std::uniform_int_distribution<lua_Integer> dist(a, b);
    lua_pushinteger(L, dist(r->rng));
    return 1;
}

int l_random_pick(lua_State* L) {
    LuaRandom* r = CheckRandom(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    const lua_Integer n = static_cast<lua_Integer>(luaL_len(L, 2));
    if (n <= 0) { lua_pushnil(L); return 1; }
    std::uniform_int_distribution<lua_Integer> dist(1, n);
    lua_rawgeti(L, 2, dist(r->rng));
    return 1;
}

void RegisterRandom(lua_State* L) {
    if (luaL_newmetatable(L, kRandomMeta)) {
        lua_pushvalue(L, -1); lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, l_random_gc); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, l_random_next); lua_setfield(L, -2, "next");
        lua_pushcfunction(L, l_random_range); lua_setfield(L, -2, "range");
        lua_pushcfunction(L, l_random_int); lua_setfield(L, -2, "int");
        lua_pushcfunction(L, l_random_pick); lua_setfield(L, -2, "pick");
    }
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushcfunction(L, l_random_new); lua_setfield(L, -2, "new");
    lua_setglobal(L, "Random");
}

// ============================================================================
// Pathfind：网格A* 寻路（C++侧计算，供Lua敌人AI调用）
// ============================================================================

int l_pathfind_astar(lua_State* L) {
    const int cols = static_cast<int>(luaL_checkinteger(L, 1));
    const int rows = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    int sx = static_cast<int>(luaL_checkinteger(L, 4));
    int sz = static_cast<int>(luaL_checkinteger(L, 5));
    int gx = static_cast<int>(luaL_checkinteger(L, 6));
    int gz = static_cast<int>(luaL_checkinteger(L, 7));
    if (cols <= 0 || rows <= 0) { lua_pushnil(L); return 1; }
    sx = std::clamp(sx, 0, cols - 1); sz = std::clamp(sz, 0, rows - 1);
    gx = std::clamp(gx, 0, cols - 1); gz = std::clamp(gz, 0, rows - 1);

    // 读取阻挡表：cells[(z*cols + x) + 1]，非0/false视为阻挡
    std::vector<uint8_t> blocked(static_cast<size_t>(cols) * rows, 0);
    for (int i = 0; i < cols * rows; ++i) {
        lua_rawgeti(L, 3, i + 1);
        const bool b = lua_isboolean(L, -1) ? lua_toboolean(L, -1) != 0
                                            : (lua_isnumber(L, -1) ? lua_tonumber(L, -1) != 0 : false);
        blocked[static_cast<size_t>(i)] = b ? 1 : 0;
        lua_pop(L, 1);
    }

    auto id = [cols](int x, int z) { return z * cols + x; };
    const int start = id(sx, sz), goal = id(gx, gz);
    // 起点/终点被阻挡时仍然允许寻路（例如敌人贴墙时），仅阻止中间节点

    const int total = cols * rows;
    std::vector<int> gScore(static_cast<size_t>(total), std::numeric_limits<int>::max());
    std::vector<int> parent(static_cast<size_t>(total), -1);
    std::vector<uint8_t> closed(static_cast<size_t>(total), 0);
    using Node = std::pair<int, int>; // (f, idx)
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;
    gScore[static_cast<size_t>(start)] = 0;
    const int h0 = std::abs(sx - gx) + std::abs(sz - gz);
    open.push({h0, start});
    static const int dx[4] = {1, -1, 0, 0};
    static const int dz[4] = {0, 0, 1, -1};
    bool found = false;
    while (!open.empty()) {
        const auto [f, cur] = open.top();
        open.pop();
        if (closed[static_cast<size_t>(cur)]) continue;
        closed[static_cast<size_t>(cur)] = 1;
        if (cur == goal) { found = true; break; }
        const int cx = cur % cols, cz = cur / cols;
        for (int d = 0; d < 4; ++d) {
            const int nx = cx + dx[d], nz = cz + dz[d];
            if (nx < 0 || nx >= cols || nz < 0 || nz >= rows) continue;
            const int ni = id(nx, nz);
            if (ni != goal && blocked[static_cast<size_t>(ni)]) continue;
            const int ng = gScore[static_cast<size_t>(cur)] + 1;
            if (ng < gScore[static_cast<size_t>(ni)]) {
                gScore[static_cast<size_t>(ni)] = ng;
                parent[static_cast<size_t>(ni)] = cur;
                const int h = std::abs(nx - gx) + std::abs(nz - gz);
                open.push({ng + h, ni});
            }
        }
    }
    if (!found) { lua_pushnil(L); return 1; }

    // 回溯并输出从起点到终点的格子序列
    std::vector<int> path;
    for (int cur = goal; cur != -1; cur = parent[static_cast<size_t>(cur)]) {
        path.push_back(cur);
        if (cur == start) break;
    }
    std::reverse(path.begin(), path.end());
    lua_createtable(L, static_cast<int>(path.size()), 0);
    int i = 1;
    for (int cell : path) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, cell % cols); lua_setfield(L, -2, "x");
        lua_pushinteger(L, cell / cols); lua_setfield(L, -2, "z");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

void RegisterPathfind(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_pathfind_astar); lua_setfield(L, -2, "astar");
    lua_setglobal(L, "Pathfind");
}

// ============================================================================
// Physics：静态AABB世界+运动学角色控制器+射线检测
// ============================================================================

struct AABB {
    float minx, miny, minz, maxx, maxy, maxz;
};

struct Character {
    bool active = false;
    vec3 pos{0.0f};      // 脚底中心
    float radius = 0.32f;
    float height = 1.55f;
    float vy = 0.0f;
    bool onGround = false;
    float gravity = 15.0f;
    float jumpSpeed = 5.4f;
};

std::vector<AABB> s_Boxes;
Character s_Char;

constexpr float kEps = 1e-4f;

void MoveAxisX(float dx) {
    if (dx == 0.0f) return;
    float nx = s_Char.pos.x + dx;
    const float y0 = s_Char.pos.y, y1 = s_Char.pos.y + s_Char.height;
    const float z0 = s_Char.pos.z - s_Char.radius, z1 = s_Char.pos.z + s_Char.radius;
    for (const AABB& b : s_Boxes) {
        if (z1 <= b.minz + kEps || z0 >= b.maxz - kEps) continue;
        if (y1 <= b.miny + kEps || y0 >= b.maxy - kEps) continue;
        if (dx > 0.0f && s_Char.pos.x + s_Char.radius <= b.minx + kEps) {
            nx = std::min(nx, b.minx - s_Char.radius);
        } else if (dx < 0.0f && s_Char.pos.x - s_Char.radius >= b.maxx - kEps) {
            nx = std::max(nx, b.maxx + s_Char.radius);
        }
    }
    s_Char.pos.x = nx;
}

void MoveAxisZ(float dz) {
    if (dz == 0.0f) return;
    float nz = s_Char.pos.z + dz;
    const float y0 = s_Char.pos.y, y1 = s_Char.pos.y + s_Char.height;
    const float x0 = s_Char.pos.x - s_Char.radius, x1 = s_Char.pos.x + s_Char.radius;
    for (const AABB& b : s_Boxes) {
        if (x1 <= b.minx + kEps || x0 >= b.maxx - kEps) continue;
        if (y1 <= b.miny + kEps || y0 >= b.maxy - kEps) continue;
        if (dz > 0.0f && s_Char.pos.z + s_Char.radius <= b.minz + kEps) {
            nz = std::min(nz, b.minz - s_Char.radius);
        } else if (dz < 0.0f && s_Char.pos.z - s_Char.radius >= b.maxz - kEps) {
            nz = std::max(nz, b.maxz + s_Char.radius);
        }
    }
    s_Char.pos.z = nz;
}

bool MoveAxisY(float dy) {
    if (dy == 0.0f) return false;
    const float oldY = s_Char.pos.y;
    float ny = oldY + dy;
    bool landed = false;
    const float x0 = s_Char.pos.x - s_Char.radius, x1 = s_Char.pos.x + s_Char.radius;
    const float z0 = s_Char.pos.z - s_Char.radius, z1 = s_Char.pos.z + s_Char.radius;
    for (const AABB& b : s_Boxes) {
        if (x1 <= b.minx + kEps || x0 >= b.maxx - kEps) continue;
        if (z1 <= b.minz + kEps || z0 >= b.maxz - kEps) continue;
        if (dy > 0.0f && oldY + s_Char.height <= b.miny + kEps) {
            ny = std::min(ny, b.miny - s_Char.height);
        } else if (dy < 0.0f && oldY >= b.maxy - kEps) {
            if (b.maxy > ny) {
                ny = b.maxy;
                landed = true;
            }
        }
    }
    s_Char.pos.y = ny;
    // 向上移动被天花板挡住时清零垂直速度（需与移动前高度比较）
    if (dy > 0.0f && ny < oldY + dy - 1e-6f) s_Char.vy = 0.0f;
    if (landed) s_Char.vy = 0.0f;
    return landed;
}

int l_physics_reset(lua_State*) {
    s_Boxes.clear();
    s_Char = Character{};
    return 0;
}

int l_physics_addBox(lua_State* L) {
    AABB b;
    b.minx = static_cast<float>(luaL_checknumber(L, 1));
    b.miny = static_cast<float>(luaL_checknumber(L, 2));
    b.minz = static_cast<float>(luaL_checknumber(L, 3));
    b.maxx = static_cast<float>(luaL_checknumber(L, 4));
    b.maxy = static_cast<float>(luaL_checknumber(L, 5));
    b.maxz = static_cast<float>(luaL_checknumber(L, 6));
    if (b.minx > b.maxx) std::swap(b.minx, b.maxx);
    if (b.miny > b.maxy) std::swap(b.miny, b.maxy);
    if (b.minz > b.maxz) std::swap(b.minz, b.maxz);
    s_Boxes.push_back(b);
    return 0;
}

int l_physics_character(lua_State* L) {
    s_Char = Character{};
    s_Char.active = true;
    s_Char.pos = vec3(static_cast<float>(luaL_checknumber(L, 1)),
                      static_cast<float>(luaL_checknumber(L, 2)),
                      static_cast<float>(luaL_checknumber(L, 3)));
    s_Char.radius = static_cast<float>(luaL_optnumber(L, 4, 0.32));
    s_Char.height = static_cast<float>(luaL_optnumber(L, 5, 1.55));
    s_Char.onGround = false;
    return 0;
}

int l_physics_setMovement(lua_State* L) {
    s_Char.gravity = static_cast<float>(luaL_optnumber(L, 1, s_Char.gravity));
    s_Char.jumpSpeed = static_cast<float>(luaL_optnumber(L, 2, s_Char.jumpSpeed));
    return 0;
}

int l_physics_teleport(lua_State* L) {
    s_Char.pos = vec3(static_cast<float>(luaL_checknumber(L, 1)),
                      static_cast<float>(luaL_checknumber(L, 2)),
                      static_cast<float>(luaL_checknumber(L, 3)));
    s_Char.vy = 0.0f;
    return 0;
}

int l_physics_step(lua_State* L) {
    const float dt = std::clamp(static_cast<float>(luaL_checknumber(L, 1)), 0.0f, 0.1f);
    float wx = static_cast<float>(luaL_checknumber(L, 2));
    float wz = static_cast<float>(luaL_checknumber(L, 3));
    const float speed = static_cast<float>(luaL_optnumber(L, 4, 3.0));
    const bool jump = lua_isboolean(L, 5) ? lua_toboolean(L, 5) != 0
                                          : (lua_isnumber(L, 5) ? lua_tonumber(L, 5) != 0 : false);
    if (!s_Char.active) { lua_pushnil(L); return 1; }

    const float wishLen = std::sqrt(wx * wx + wz * wz);
    if (wishLen > 1.0f) { wx /= wishLen; wz /= wishLen; }

    if (jump && s_Char.onGround) {
        s_Char.vy = s_Char.jumpSpeed;
        s_Char.onGround = false;
    }
    s_Char.vy -= s_Char.gravity * dt;
    if (s_Char.vy < -40.0f) s_Char.vy = -40.0f;

    const float dx = wx * speed * dt;
    const float dz = wz * speed * dt;
    const float dy = s_Char.vy * dt;
    const float maxMove = std::max({std::fabs(dx), std::fabs(dz), std::fabs(dy)});
    const int steps = std::max(1, static_cast<int>(std::ceil(maxMove / 0.18f)));
    bool landed = false;
    for (int i = 0; i < steps; ++i) {
        MoveAxisX(dx / steps);
        MoveAxisZ(dz / steps);
        if (MoveAxisY(dy / steps)) landed = true;
    }
    s_Char.onGround = landed;

    lua_createtable(L, 0, 5);
    lua_pushnumber(L, s_Char.pos.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, s_Char.pos.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, s_Char.pos.z); lua_setfield(L, -2, "z");
    lua_pushnumber(L, s_Char.vy); lua_setfield(L, -2, "vy");
    lua_pushboolean(L, s_Char.onGround); lua_setfield(L, -2, "onGround");
    return 1;
}

int l_physics_raycast(lua_State* L) {
    vec3 o(static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
           static_cast<float>(luaL_checknumber(L, 3)));
    vec3 d(static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5)),
           static_cast<float>(luaL_checknumber(L, 6)));
    const float maxDist = static_cast<float>(luaL_checknumber(L, 7));
    const float len = glm::length(d);
    if (len < 1e-8f) { lua_pushnumber(L, -1.0); return 1; }
    d /= len;
    float best = maxDist;
    bool hit = false;
    for (const AABB& b : s_Boxes) {
        float tmin = 0.0f, tmax = best;
        const float mins[3] = {b.minx, b.miny, b.minz};
        const float maxs[3] = {b.maxx, b.maxy, b.maxz};
        const float os[3] = {o.x, o.y, o.z};
        const float ds[3] = {d.x, d.y, d.z};
        bool miss = false;
        for (int a = 0; a < 3; ++a) {
            if (std::fabs(ds[a]) < 1e-8f) {
                if (os[a] < mins[a] || os[a] > maxs[a]) { miss = true; break; }
            } else {
                float t1 = (mins[a] - os[a]) / ds[a];
                float t2 = (maxs[a] - os[a]) / ds[a];
                if (t1 > t2) std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
                if (tmin > tmax) { miss = true; break; }
            }
        }
        if (!miss && tmin < best && tmin >= 0.0f) {
            best = tmin;
            hit = true;
        }
    }
    lua_pushnumber(L, hit ? best : -1.0);
    return 1;
}

void RegisterPhysics(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_physics_reset); lua_setfield(L, -2, "reset");
    lua_pushcfunction(L, l_physics_addBox); lua_setfield(L, -2, "addBox");
    lua_pushcfunction(L, l_physics_character); lua_setfield(L, -2, "character");
    lua_pushcfunction(L, l_physics_setMovement); lua_setfield(L, -2, "setMovement");
    lua_pushcfunction(L, l_physics_teleport); lua_setfield(L, -2, "teleport");
    lua_pushcfunction(L, l_physics_step); lua_setfield(L, -2, "step");
    lua_pushcfunction(L, l_physics_raycast); lua_setfield(L, -2, "raycast");
    lua_setglobal(L, "Physics");
}

// ============================================================================
// Mesh：运行时程序化网格构建器（生成真实Model加入场景渲染）
// ============================================================================

constexpr const char* kBuilderMeta = "Cubewright.MeshBuilder";

struct MeshBuilder {
    VertexArray verts;
    UnsignedArray indices;
};

void AddVertex(MeshBuilder& mb, const vec3& p, const vec3& n, const vec3& t, float u, float v) {
    Vertex vtx;
    vtx.Position = p;
    vtx.Normal = n;
    const float tl = glm::length(t);
    vtx.Tangent = tl > 1e-8f ? (t / tl) : vec3(1.0f, 0.0f, 0.0f);
    vtx.TexCoords = vec2(u, v);
    vtx.emitColor = vec3(0.0f);
    vtx.joints = vec4(0.0f);
    vtx.weights = vec4(0.0f);
    mb.verts.push_back(vtx);
}

void AddQuadFace(MeshBuilder& mb, const vec3& a, const vec3& b, const vec3& c, const vec3& d,
                 const vec3& n, const vec3& t, const vec3& bt, float uvScale) {
    const unsigned base = static_cast<unsigned>(mb.verts.size());
    const vec3 pts[4] = {a, b, c, d};
    for (int i = 0; i < 4; ++i) {
        const vec3 rel = pts[i] - a;
        AddVertex(mb, pts[i], n, t, glm::dot(rel, t) * uvScale, glm::dot(rel, bt) * uvScale);
    }
    mb.indices.push_back(base + 0); mb.indices.push_back(base + 1); mb.indices.push_back(base + 2);
    mb.indices.push_back(base + 0); mb.indices.push_back(base + 2); mb.indices.push_back(base + 3);
}

// 通用四边形：a,b,c,d从正面看为逆时针；uv以a为原点沿ab / 法线×ab投影
void BuildQuad(MeshBuilder& mb, const vec3& a, const vec3& b, const vec3& c, const vec3& d, float uvScale) {
    vec3 n = glm::cross(b - a, c - a);
    if (glm::length(n) < 1e-8f) n = glm::cross(c - a, d - a);
    if (glm::length(n) < 1e-8f) return;
    n = glm::normalize(n);
    vec3 t = b - a;
    if (glm::length(t) < 1e-8f) t = c - a;
    t = glm::normalize(t);
    vec3 bt = glm::cross(n, t);
    AddQuadFace(mb, a, b, c, d, n, t, bt, uvScale);
}

// 轴对齐盒：6个面，UV以世界坐标乘uvScale平铺
void BuildBox(MeshBuilder& mb, float x0, float y0, float z0, float x1, float y1, float z1, float uvScale) {
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    if (z0 > z1) std::swap(z0, z1);
    const float s = uvScale;
    // +Z
    AddQuadFace(mb, vec3(x0, y0, z1), vec3(x1, y0, z1), vec3(x1, y1, z1), vec3(x0, y1, z1),
                vec3(0, 0, 1), vec3(1, 0, 0), vec3(0, 1, 0), s);
    // -Z
    AddQuadFace(mb, vec3(x1, y0, z0), vec3(x0, y0, z0), vec3(x0, y1, z0), vec3(x1, y1, z0),
                vec3(0, 0, -1), vec3(-1, 0, 0), vec3(0, 1, 0), s);
    // +X
    AddQuadFace(mb, vec3(x1, y0, z1), vec3(x1, y0, z0), vec3(x1, y1, z0), vec3(x1, y1, z1),
                vec3(1, 0, 0), vec3(0, 0, -1), vec3(0, 1, 0), s);
    // -X
    AddQuadFace(mb, vec3(x0, y0, z0), vec3(x0, y0, z1), vec3(x0, y1, z1), vec3(x0, y1, z0),
                vec3(-1, 0, 0), vec3(0, 0, 1), vec3(0, 1, 0), s);
    // +Y
    AddQuadFace(mb, vec3(x0, y1, z1), vec3(x1, y1, z1), vec3(x1, y1, z0), vec3(x0, y1, z0),
                vec3(0, 1, 0), vec3(1, 0, 0), vec3(0, 0, -1), s);
    // -Y
    AddQuadFace(mb, vec3(x0, y0, z0), vec3(x1, y0, z0), vec3(x1, y0, z1), vec3(x0, y0, z1),
                vec3(0, -1, 0), vec3(1, 0, 0), vec3(0, 0, 1), s);
}

// 平放的矩形（朝上），y为高度
void BuildTop(MeshBuilder& mb, float x0, float z0, float x1, float z1, float y, float uvScale) {
    if (x0 > x1) std::swap(x0, x1);
    if (z0 > z1) std::swap(z0, z1);
    AddQuadFace(mb, vec3(x0, y, z1), vec3(x1, y, z1), vec3(x1, y, z0), vec3(x0, y, z0),
                vec3(0, 1, 0), vec3(1, 0, 0) * uvScale, vec3(0, 0, -1) * uvScale, 1.0f);
}

// 八面体（菱形晶石）：用于敌人核心/水晶/传送门核心
void BuildOcta(MeshBuilder& mb, float cx, float cy, float cz, float rx, float ry, float rz, float uvScale) {
    const vec3 top(cx, cy + ry, cz), bot(cx, cy - ry, cz);
    const vec3 E[4] = {vec3(cx + rx, cy, cz), vec3(cx, cy, cz + rz), vec3(cx - rx, cy, cz), vec3(cx, cy, cz - rz)};
    auto tri = [&](const vec3& a, const vec3& b, const vec3& c) {
        vec3 n = glm::cross(b - a, c - a);
        if (glm::length(n) < 1e-8f) return;
        n = glm::normalize(n);
        // 选择面积投影最大的两个轴做平面UV
        const vec3 an = glm::abs(n);
        vec3 t, bt;
        if (an.y >= an.x && an.y >= an.z) { t = vec3(1, 0, 0); bt = vec3(0, 0, 1); }
        else if (an.x >= an.z) { t = vec3(0, 0, 1); bt = vec3(0, 1, 0); }
        else { t = vec3(1, 0, 0); bt = vec3(0, 1, 0); }
        const unsigned base = static_cast<unsigned>(mb.verts.size());
        const vec3 pts[3] = {a, b, c};
        vec3 tan = glm::cross(an.y >= an.x && an.y >= an.z ? vec3(0, 0, 1) : vec3(0, 1, 0), n);
        if (glm::length(tan) < 1e-6f) tan = vec3(1, 0, 0);
        for (int i = 0; i < 3; ++i) {
            AddVertex(mb, pts[i], n, tan, glm::dot(pts[i], t) * uvScale,
                      glm::dot(pts[i], bt) * uvScale);
        }
        mb.indices.push_back(base + 0); mb.indices.push_back(base + 1); mb.indices.push_back(base + 2);
    };
    for (int i = 0; i < 4; ++i) {
        const vec3& e0 = E[i];
        const vec3& e1 = E[(i + 1) % 4];
        tri(top, e1, e0);
        tri(bot, e0, e1);
    }
}

MeshBuilder* CheckBuilder(lua_State* L, int idx) {
    return static_cast<MeshBuilder*>(luaL_checkudata(L, idx, kBuilderMeta));
}

int l_mesh_newBuilder(lua_State* L) {
    auto* mb = static_cast<MeshBuilder*>(lua_newuserdatauv(L, sizeof(MeshBuilder), 0));
    new (mb) MeshBuilder();
    luaL_getmetatable(L, kBuilderMeta);
    lua_setmetatable(L, -2);
    return 1;
}

int l_mesh_gc(lua_State* L) {
    CheckBuilder(L, 1)->~MeshBuilder();
    return 0;
}

int l_builder_box(lua_State* L) {
    MeshBuilder* mb = CheckBuilder(L, 1);
    BuildBox(*mb,
             static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
             static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5)),
             static_cast<float>(luaL_checknumber(L, 6)), static_cast<float>(luaL_checknumber(L, 7)),
             static_cast<float>(luaL_optnumber(L, 8, 1.0)));
    return 0;
}

int l_builder_quad(lua_State* L) {
    MeshBuilder* mb = CheckBuilder(L, 1);
    vec3 p[4];
    for (int i = 0; i < 4; ++i) {
        const int base = 2 + i * 3;
        p[i] = vec3(static_cast<float>(luaL_checknumber(L, base)),
                    static_cast<float>(luaL_checknumber(L, base + 1)),
                    static_cast<float>(luaL_checknumber(L, base + 2)));
    }
    const float uvScale = static_cast<float>(luaL_optnumber(L, 14, 1.0));
    BuildQuad(*mb, p[0], p[1], p[2], p[3], uvScale);
    return 0;
}

int l_builder_top(lua_State* L) {
    MeshBuilder* mb = CheckBuilder(L, 1);
    BuildTop(*mb,
             static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
             static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5)),
             static_cast<float>(luaL_checknumber(L, 6)), static_cast<float>(luaL_optnumber(L, 7, 1.0)));
    return 0;
}

int l_builder_octa(lua_State* L) {
    MeshBuilder* mb = CheckBuilder(L, 1);
    BuildOcta(*mb,
              static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
              static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5)),
              static_cast<float>(luaL_checknumber(L, 6)), static_cast<float>(luaL_checknumber(L, 7)),
              static_cast<float>(luaL_optnumber(L, 8, 1.0)));
    return 0;
}

int l_builder_vertexCount(lua_State* L) {
    MeshBuilder* mb = CheckBuilder(L, 1);
    lua_pushinteger(L, static_cast<lua_Integer>(mb->verts.size()));
    return 1;
}

// 完成构建：创建真实的Model（含材质/贴图/着色器/GPU缓冲）并登记到当前场景
int l_builder_build(lua_State* L) {
    MeshBuilder* mb = CheckBuilder(L, 1);
    const int optsIdx = lua_istable(L, 2) ? lua_absindex(L, 2) : 0;
    std::string name = "RuntimeMesh", id = "runtime_mesh";
    std::string texRel;
    std::string heightRel;
    std::string normalRel;
    std::string specularRel;
    std::string roughnessRel;
    std::string aoRel;
    std::string reflectionRel;
    RGBA color{1, 1, 1, 1};
    RGBA emission{0, 0, 0, 1};
    float roughness = 0.85f, metallic = 0.0f, opacity = 1.0f;
    bool emissiveMap = false;
    if (optsIdx) {
        lua_getfield(L, optsIdx, "name"); if (lua_isstring(L, -1)) name = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "id"); if (lua_isstring(L, -1)) id = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "texture"); if (lua_isstring(L, -1)) texRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "heightTexture"); if (lua_isstring(L, -1)) heightRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "normalTexture"); if (lua_isstring(L, -1)) normalRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "specularTexture"); if (lua_isstring(L, -1)) specularRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "roughnessTexture"); if (lua_isstring(L, -1)) roughnessRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "aoTexture"); if (lua_isstring(L, -1)) aoRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "reflectionTexture"); if (lua_isstring(L, -1)) reflectionRel = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "color"); if (lua_istable(L, -1)) color = ReadColor(L, -1, color); lua_pop(L, 1);
        lua_getfield(L, optsIdx, "emission"); if (lua_istable(L, -1)) emission = ReadColor(L, -1, emission); lua_pop(L, 1);
        ReadNumberField(L, optsIdx, "roughness", roughness);
        ReadNumberField(L, optsIdx, "metallic", metallic);
        ReadNumberField(L, optsIdx, "opacity", opacity);
        lua_getfield(L, optsIdx, "emissiveMap"); emissiveMap = lua_toboolean(L, -1) != 0; lua_pop(L, 1);
    }
    if (mb->verts.empty() || mb->indices.empty()) {
        std::cerr << "[Mesh] 构建器为空，无法创建模型: " << name << std::endl;
        lua_pushnil(L);
        return 1;
    }

    auto material = std::make_shared<Material>();
    material->baseColor = vec3(color.r, color.g, color.b);
    material->specular = vec3(0.35f, 0.35f, 0.35f);
    material->roughness = std::clamp(roughness, 0.04f, 1.0f);
    material->metallic = std::clamp(metallic, 0.0f, 1.0f);
    material->opacity = std::clamp(opacity, 0.0f, 1.0f);
    material->emission = vec3(emission.r, emission.g, emission.b);

    TexPtrArray textures;
    if (!texRel.empty()) {
        const std::string full = ResolveProjectPath(texRel);
        TexturePtr tex = TL::LoadSync(full, "texture_diffuse");
        if (tex && tex->State.load() == Texture::LoadState::Ready) {
            material->baseColorMap = tex;
            if (emissiveMap) material->emissiveMap = tex;
            textures.push_back(tex);
        } else {
            std::cerr << "[Mesh] 贴图加载失败: " << full << std::endl;
        }
    }
    auto loadMap = [&](const std::string& rel, const char* type, const char* label) -> TexturePtr {
        if (rel.empty()) return nullptr;
        const std::string full = ResolveProjectPath(rel);
        TexturePtr tex = TL::LoadSync(full, type);
        if (tex && tex->State.load() == Texture::LoadState::Ready) return tex;
        std::cerr << "[Mesh] " << label << "加载失败: " << full << std::endl;
        return nullptr;
    };
    // 法线贴图（切线空间）+高度：normalTexture与heightTexture同时提供时，法线图alpha通道携带
    // POM高度（引擎以法线贴图RGB做真实法线映射、alpha做视差遮挡步进）；只给heightTexture时沿用
    // 旧语义（灰度高程图由着色器求法线）。对应贴图文件：*_n.png（RGBA）与 *_h.png。
    if (TexturePtr ntex = loadMap(normalRel, "texture_normal", "法线图")) {
        material->normalMap = ntex;
        material->normalMapIsHeight = false;
        if (!heightRel.empty()) material->normalMapHasHeightAlpha = true;
    } else if (TexturePtr htex = loadMap(heightRel, "texture_normal", "高度图")) {
        material->normalMap = htex;
        material->normalMapIsHeight = true;
    }
    if (TexturePtr stex = loadMap(specularRel, "texture_specular", "高光贴图")) {
        material->specularMap = stex;
        material->specular = vec3(1.0f); // 高光贴图给出绝对镜面强度，材质因子作为倍率
    }
    if (TexturePtr rtex = loadMap(roughnessRel, "texture_roughness", "粗糙度贴图")) {
        material->roughnessMap = rtex;   // 与material->roughness相乘（调用方通常传1.0）
    }
    if (TexturePtr atex = loadMap(aoRel, "texture_ambient", "AO贴图")) {
        material->ambientMap = atex;
    }
    if (TexturePtr ftex = loadMap(reflectionRel, "texture_reflection", "反射贴图")) {
        material->reflectionMap = ftex;
    }

    // 把构建器内容移出后重新初始化为空，允许后续继续复用同一构建器
    VertexArray verts = std::move(mb->verts);
    UnsignedArray indices = std::move(mb->indices);
    mb->verts.clear();
    mb->indices.clear();

    Cubewright::Model* model = new Cubewright::Model("runtime/" + id);
    model->SetID(id);
    model->SetName(name);
    model->SetType("model.runtime");
    model->SetShaderPaths("model/generic.slang", "model/generic.slang");
    model->SetPosition(vec3(0.0f));
    model->CreateShader();
    model->GetMeshes().emplace_back(verts, indices, textures, material);
    for (Mesh& mesh : model->GetMeshes()) {
        mesh.UploadGL();
        mesh.UpdateTextures(mesh.m_textures);
    }
    model->bounds.Calc(model->GetMeshes());
    model->SetMeshMarker().store(true, std::memory_order_release);
    ModelRegistry::Add(model);

    Scripting::PushModelUserdata(L, model);
    return 1;
}

void RegisterMesh(lua_State* L) {
    if (luaL_newmetatable(L, kBuilderMeta)) {
        lua_pushvalue(L, -1); lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, l_mesh_gc); lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, l_builder_box); lua_setfield(L, -2, "box");
        lua_pushcfunction(L, l_builder_quad); lua_setfield(L, -2, "quad");
        lua_pushcfunction(L, l_builder_top); lua_setfield(L, -2, "top");
        lua_pushcfunction(L, l_builder_octa); lua_setfield(L, -2, "octa");
        lua_pushcfunction(L, l_builder_vertexCount); lua_setfield(L, -2, "vertexCount");
        lua_pushcfunction(L, l_builder_build); lua_setfield(L, -2, "build");
    }
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushcfunction(L, l_mesh_newBuilder); lua_setfield(L, -2, "newBuilder");
    lua_setglobal(L, "Mesh");
}

// ============================================================================
// UI：脚本2D覆盖层指令
// ============================================================================

int l_ui_clear(lua_State*) {
    UI::ScriptOverlay::ClearCommands();
    return 0;
}

int l_ui_rect(lua_State* L) {
    const RGBA c = ReadColor(L, 5, RGBA{});
    UI::ScriptOverlay::Rect(static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                            static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)),
                            c.r, c.g, c.b, c.a, static_cast<float>(luaL_optnumber(L, 6, 0.0)));
    return 0;
}

int l_ui_rectOutline(lua_State* L) {
    const RGBA c = ReadColor(L, 5, RGBA{});
    UI::ScriptOverlay::RectOutline(static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                                   static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)),
                                   c.r, c.g, c.b, c.a,
                                   static_cast<float>(luaL_optnumber(L, 6, 3.0)),
                                   static_cast<float>(luaL_optnumber(L, 7, 0.0)));
    return 0;
}

int l_ui_image(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    const RGBA tint = lua_istable(L, 7) ? ReadColor(L, 7, RGBA{1, 1, 1, 1}) : RGBA{1, 1, 1, 1};
    UI::ScriptOverlay::Image(ResolveProjectPath(path), static_cast<float>(luaL_checknumber(L, 2)),
                             static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)),
                             static_cast<float>(luaL_checknumber(L, 5)),
                             static_cast<float>(luaL_optnumber(L, 6, 1.0)) * tint.a,
                             tint.r, tint.g, tint.b);
    return 0;
}

int l_ui_imageTint(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    const RGBA tint = ReadColor(L, 6, RGBA{1, 1, 1, 1});
    const float alpha = static_cast<float>(luaL_optnumber(L, 7, 1.0)) * tint.a;
    UI::ScriptOverlay::Image(ResolveProjectPath(path), static_cast<float>(luaL_checknumber(L, 2)),
                             static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)),
                             static_cast<float>(luaL_checknumber(L, 5)), alpha, tint.r, tint.g, tint.b);
    return 0;
}

int l_ui_imageRect(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    const RGBA tint = lua_istable(L, 11) ? ReadColor(L, 11, RGBA{1, 1, 1, 1}) : RGBA{1, 1, 1, 1};
    UI::ScriptOverlay::ImageRect(ResolveProjectPath(path),
                                 static_cast<float>(luaL_checknumber(L, 2)),
                                 static_cast<float>(luaL_checknumber(L, 3)),
                                 static_cast<float>(luaL_checknumber(L, 4)),
                                 static_cast<float>(luaL_checknumber(L, 5)),
                                 static_cast<float>(luaL_checknumber(L, 6)),
                                 static_cast<float>(luaL_checknumber(L, 7)),
                                 static_cast<float>(luaL_checknumber(L, 8)),
                                 static_cast<float>(luaL_checknumber(L, 9)),
                                 static_cast<float>(luaL_optnumber(L, 10, 1.0)) * tint.a,
                                 tint.r, tint.g, tint.b);
    return 0;
}

int l_ui_imageRot(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    const RGBA tint = lua_istable(L, 8) ? ReadColor(L, 8, RGBA{1, 1, 1, 1}) : RGBA{1, 1, 1, 1};
    UI::ScriptOverlay::ImageRot(ResolveProjectPath(path),
                                static_cast<float>(luaL_checknumber(L, 2)),
                                static_cast<float>(luaL_checknumber(L, 3)),
                                static_cast<float>(luaL_checknumber(L, 4)),
                                static_cast<float>(luaL_checknumber(L, 5)),
                                static_cast<float>(luaL_optnumber(L, 6, 0.0)),
                                static_cast<float>(luaL_optnumber(L, 7, 1.0)) * tint.a,
                                tint.r, tint.g, tint.b);
    return 0;
}

int l_ui_pushClip(lua_State* L) {
    UI::ScriptOverlay::PushClip(static_cast<float>(luaL_checknumber(L, 1)),
                                static_cast<float>(luaL_checknumber(L, 2)),
                                static_cast<float>(luaL_checknumber(L, 3)),
                                static_cast<float>(luaL_checknumber(L, 4)));
    return 0;
}

int l_ui_popClip(lua_State*) {
    UI::ScriptOverlay::PopClip();
    return 0;
}

int l_ui_measureText(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    const float size = static_cast<float>(luaL_optnumber(L, 2, 30.0));
    float w = 0.0f, h = 0.0f;
    UI::ScriptOverlay::MeasureText(text, size, w, h);
    lua_pushnumber(L, w);
    lua_pushnumber(L, h);
    return 2;
}

int l_ui_textField(lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    const std::string value = luaL_optstring(L, 6, "");
    UI::ScriptOverlay::TextFieldStyle style;
    if (lua_istable(L, 7)) {
        const int o = lua_absindex(L, 7);
        lua_getfield(L, o, "placeholder");
        if (lua_isstring(L, -1)) style.placeholder = lua_tostring(L, -1);
        lua_pop(L, 1);
        float maxLen = static_cast<float>(style.maxLength);
        if (ReadNumberField(L, o, "maxLength", maxLen)) style.maxLength = std::max(0, static_cast<int>(maxLen));
        ReadNumberField(L, o, "fontSize", style.fontSize);
        float bg[4] = {style.background.r, style.background.g, style.background.b, style.background.a};
        float bd[4] = {style.border.r, style.border.g, style.border.b, style.border.a};
        float fb[4] = {style.focusBorder.r, style.focusBorder.g, style.focusBorder.b, style.focusBorder.a};
        float tc[4] = {style.textColor.r, style.textColor.g, style.textColor.b, style.textColor.a};
        float pc[4] = {style.placeholderColor.r, style.placeholderColor.g, style.placeholderColor.b, style.placeholderColor.a};
        auto readColor = [&](const char* key, float* dst) {
            lua_getfield(L, o, key);
            if (lua_istable(L, -1)) {
                const RGBA c = ReadColor(L, -1, RGBA{dst[0], dst[1], dst[2], dst[3]});
                dst[0] = c.r; dst[1] = c.g; dst[2] = c.b; dst[3] = c.a;
            }
            lua_pop(L, 1);
        };
        readColor("background", bg);
        readColor("border", bd);
        readColor("focusBorder", fb);
        readColor("textColor", tc);
        readColor("placeholderColor", pc);
        style.background = {bg[0], bg[1], bg[2], bg[3]};
        style.border = {bd[0], bd[1], bd[2], bd[3]};
        style.focusBorder = {fb[0], fb[1], fb[2], fb[3]};
        style.textColor = {tc[0], tc[1], tc[2], tc[3]};
        style.placeholderColor = {pc[0], pc[1], pc[2], pc[3]};
    }
    const std::string out = UI::ScriptOverlay::TextField(
        id, static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
        static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5)),
        value, style);
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

int l_ui_submitted(lua_State* L) {
    lua_pushboolean(L, UI::ScriptOverlay::WasSubmitted(luaL_checkstring(L, 1)) ? 1 : 0);
    return 1;
}

int l_ui_slider(lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    float value = static_cast<float>(luaL_checknumber(L, 6));
    const float mn = static_cast<float>(luaL_checknumber(L, 7));
    const float mx = static_cast<float>(luaL_checknumber(L, 8));
    UI::ScriptOverlay::SliderStyle style;
    if (lua_istable(L, 9)) {
        const int o = lua_absindex(L, 9);
        ReadNumberField(L, o, "step", style.step);
        auto readColor = [&](const char* key, UI::ScriptOverlay::Color& dst) {
            lua_getfield(L, o, key);
            if (lua_istable(L, -1)) {
                const RGBA c = ReadColor(L, -1, RGBA{dst.r, dst.g, dst.b, dst.a});
                dst = {c.r, c.g, c.b, c.a};
            }
            lua_pop(L, 1);
        };
        readColor("fill", style.fill);
        readColor("track", style.track);
        readColor("knob", style.knob);
    }
    value = UI::ScriptOverlay::Slider(
        id, static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
        static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5)),
        value, mn, mx, style);
    lua_pushnumber(L, value);
    return 1;
}

int l_ui_checkbox(lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    const float x = static_cast<float>(luaL_checknumber(L, 2));
    const float y = static_cast<float>(luaL_checknumber(L, 3));
    const char* label = luaL_checkstring(L, 4);
    bool value = lua_toboolean(L, 5) != 0;
    UI::ScriptOverlay::CheckboxStyle style;
    if (lua_istable(L, 6)) {
        const int o = lua_absindex(L, 6);
        ReadNumberField(L, o, "size", style.size);
        ReadNumberField(L, o, "fontSize", style.fontSize);
        ReadNumberField(L, o, "gap", style.gap);
        auto readColor = [&](const char* key, UI::ScriptOverlay::Color& dst) {
            lua_getfield(L, o, key);
            if (lua_istable(L, -1)) {
                const RGBA c = ReadColor(L, -1, RGBA{dst.r, dst.g, dst.b, dst.a});
                dst = {c.r, c.g, c.b, c.a};
            }
            lua_pop(L, 1);
        };
        readColor("box", style.box);
        readColor("fill", style.fill);
        readColor("check", style.check);
        readColor("text", style.text);
    }
    value = UI::ScriptOverlay::Checkbox(id, x, y, label, value, style);
    lua_pushboolean(L, value ? 1 : 0);
    return 1;
}

int l_ui_circle(lua_State* L) {
    const RGBA c = ReadColor(L, 4, RGBA{});
    UI::ScriptOverlay::Circle(static_cast<float>(luaL_checknumber(L, 1)),
                              static_cast<float>(luaL_checknumber(L, 2)),
                              static_cast<float>(luaL_checknumber(L, 3)),
                              c.r, c.g, c.b, c.a);
    return 0;
}

int l_ui_circleOutline(lua_State* L) {
    const RGBA c = ReadColor(L, 4, RGBA{});
    UI::ScriptOverlay::CircleOutline(static_cast<float>(luaL_checknumber(L, 1)),
                                     static_cast<float>(luaL_checknumber(L, 2)),
                                     static_cast<float>(luaL_checknumber(L, 3)),
                                     c.r, c.g, c.b, c.a,
                                     static_cast<float>(luaL_optnumber(L, 5, 2.0)));
    return 0;
}

int l_ui_line(lua_State* L) {
    const RGBA c = ReadColor(L, 5, RGBA{});
    UI::ScriptOverlay::Line(static_cast<float>(luaL_checknumber(L, 1)),
                            static_cast<float>(luaL_checknumber(L, 2)),
                            static_cast<float>(luaL_checknumber(L, 3)),
                            static_cast<float>(luaL_checknumber(L, 4)),
                            c.r, c.g, c.b, c.a,
                            static_cast<float>(luaL_optnumber(L, 6, 2.0)));
    return 0;
}

int l_ui_mouseX(lua_State* L) {
    float x = 0.0f, y = 0.0f;
    UI::ScriptOverlay::GetMouseDesignPos(x, y);
    lua_pushnumber(L, x);
    return 1;
}

int l_ui_mouseY(lua_State* L) {
    float x = 0.0f, y = 0.0f;
    UI::ScriptOverlay::GetMouseDesignPos(x, y);
    lua_pushnumber(L, y);
    return 1;
}

int l_ui_background(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    UI::ScriptOverlay::Background(ResolveProjectPath(path), static_cast<float>(luaL_optnumber(L, 2, 1.0)));
    return 0;
}

int l_ui_text(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    const float x = static_cast<float>(luaL_checknumber(L, 2));
    const float y = static_cast<float>(luaL_checknumber(L, 3));
    const float size = static_cast<float>(luaL_optnumber(L, 4, 30.0));
    const RGBA c = ReadColor(L, 5, RGBA{});
    int align = 0;
    if (lua_isstring(L, 6)) {
        const std::string a = lua_tostring(L, 6);
        if (a == "center") align = 1;
        else if (a == "right") align = 2;
    } else if (lua_isnumber(L, 6)) {
        align = static_cast<int>(lua_tointeger(L, 6));
    }
    UI::ScriptOverlay::Text(text, x, y, size, c.r, c.g, c.b, c.a, align);
    return 0;
}

int l_ui_button(lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    const char* label = luaL_checkstring(L, 2);
    const float x = static_cast<float>(luaL_checknumber(L, 3));
    const float y = static_cast<float>(luaL_checknumber(L, 4));
    const float w = static_cast<float>(luaL_checknumber(L, 5));
    const float h = static_cast<float>(luaL_checknumber(L, 6));
    RGBA col{0.07f, 0.10f, 0.18f, 0.92f};
    RGBA hover{0.12f, 0.30f, 0.52f, 0.98f};
    RGBA textCol{1, 1, 1, 1};
    float fontSize = 36.0f;
    if (lua_istable(L, 7)) {
        const int o = lua_absindex(L, 7);
        lua_getfield(L, o, "color"); if (lua_istable(L, -1)) col = ReadColor(L, -1, col); lua_pop(L, 1);
        lua_getfield(L, o, "hover"); if (lua_istable(L, -1)) hover = ReadColor(L, -1, hover); lua_pop(L, 1);
        lua_getfield(L, o, "textColor"); if (lua_istable(L, -1)) textCol = ReadColor(L, -1, textCol); lua_pop(L, 1);
        ReadNumberField(L, o, "fontSize", fontSize);
    }
    UI::ScriptOverlay::Button(id, label, x, y, w, h, col.r, col.g, col.b, col.a,
                              hover.r, hover.g, hover.b, hover.a, textCol.r, textCol.g, textCol.b, textCol.a,
                              fontSize);
    return 0;
}

int l_ui_bar(lua_State* L) {
    const float x = static_cast<float>(luaL_checknumber(L, 1));
    const float y = static_cast<float>(luaL_checknumber(L, 2));
    const float w = static_cast<float>(luaL_checknumber(L, 3));
    const float h = static_cast<float>(luaL_checknumber(L, 4));
    const float ratio = static_cast<float>(luaL_checknumber(L, 5));
    const RGBA fg = ReadColor(L, 6, RGBA{0.9f, 0.2f, 0.2f, 1.0f});
    const RGBA bg = ReadColor(L, 7, RGBA{0.08f, 0.08f, 0.1f, 0.8f});
    const float radius = static_cast<float>(luaL_optnumber(L, 8, h * 0.5f));
    UI::ScriptOverlay::Bar(x, y, w, h, ratio, fg.r, fg.g, fg.b, fg.a, bg.r, bg.g, bg.b, bg.a, radius);
    return 0;
}

int l_ui_clicked(lua_State* L) {
    lua_pushboolean(L, UI::ScriptOverlay::WasClicked(luaL_checkstring(L, 1)) ? 1 : 0);
    return 1;
}

int l_ui_hovered(lua_State* L) {
    lua_pushboolean(L, UI::ScriptOverlay::IsHovered(static_cast<float>(luaL_checknumber(L, 1)),
                                                    static_cast<float>(luaL_checknumber(L, 2)),
                                                    static_cast<float>(luaL_checknumber(L, 3)),
                                                    static_cast<float>(luaL_checknumber(L, 4))) ? 1 : 0);
    return 1;
}

void RegisterUI(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_ui_clear); lua_setfield(L, -2, "clear");
    lua_pushcfunction(L, l_ui_rect); lua_setfield(L, -2, "rect");
    lua_pushcfunction(L, l_ui_rectOutline); lua_setfield(L, -2, "rectOutline");
    lua_pushcfunction(L, l_ui_image); lua_setfield(L, -2, "image");
    lua_pushcfunction(L, l_ui_imageTint); lua_setfield(L, -2, "imageTint");
    lua_pushcfunction(L, l_ui_imageRect); lua_setfield(L, -2, "imageRect");
    lua_pushcfunction(L, l_ui_imageRot); lua_setfield(L, -2, "imageRot");
    lua_pushcfunction(L, l_ui_pushClip); lua_setfield(L, -2, "pushClip");
    lua_pushcfunction(L, l_ui_popClip); lua_setfield(L, -2, "popClip");
    lua_pushcfunction(L, l_ui_measureText); lua_setfield(L, -2, "measureText");
    lua_pushcfunction(L, l_ui_textField); lua_setfield(L, -2, "textField");
    lua_pushcfunction(L, l_ui_submitted); lua_setfield(L, -2, "submitted");
    lua_pushcfunction(L, l_ui_slider); lua_setfield(L, -2, "slider");
    lua_pushcfunction(L, l_ui_checkbox); lua_setfield(L, -2, "checkbox");
    lua_pushcfunction(L, l_ui_circle); lua_setfield(L, -2, "circle");
    lua_pushcfunction(L, l_ui_circleOutline); lua_setfield(L, -2, "circleOutline");
    lua_pushcfunction(L, l_ui_line); lua_setfield(L, -2, "line");
    lua_pushcfunction(L, l_ui_mouseX); lua_setfield(L, -2, "mouseX");
    lua_pushcfunction(L, l_ui_mouseY); lua_setfield(L, -2, "mouseY");
    lua_pushcfunction(L, l_ui_background); lua_setfield(L, -2, "background");
    lua_pushcfunction(L, l_ui_text); lua_setfield(L, -2, "text");
    lua_pushcfunction(L, l_ui_button); lua_setfield(L, -2, "button");
    lua_pushcfunction(L, l_ui_bar); lua_setfield(L, -2, "bar");
    lua_pushcfunction(L, l_ui_clicked); lua_setfield(L, -2, "clicked");
    lua_pushcfunction(L, l_ui_hovered); lua_setfield(L, -2, "hovered");
    lua_setglobal(L, "UI");
}

// ============================================================================
// Audio：WAV音效/音乐
// ============================================================================

int l_audio_load(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const char* rel = luaL_checkstring(L, 2);
    lua_pushboolean(L, Audio::LoadSound(name, ResolveProjectPath(rel)) ? 1 : 0);
    return 1;
}

int l_audio_play(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const float vol = static_cast<float>(luaL_optnumber(L, 2, 1.0));
    const bool loop = lua_isboolean(L, 3) && lua_toboolean(L, 3) != 0;
    Audio::Play(name, vol, loop);
    return 0;
}

int l_audio_music(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const float vol = static_cast<float>(luaL_optnumber(L, 2, 1.0));
    Audio::PlayMusic(name, vol);
    return 0;
}

int l_audio_stopMusic(lua_State*) { Audio::StopMusic(); return 0; }
int l_audio_stopAll(lua_State*) { Audio::StopAll(); return 0; }

void RegisterAudio(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_audio_load); lua_setfield(L, -2, "load");
    lua_pushcfunction(L, l_audio_play); lua_setfield(L, -2, "play");
    lua_pushcfunction(L, l_audio_music); lua_setfield(L, -2, "music");
    lua_pushcfunction(L, l_audio_stopMusic); lua_setfield(L, -2, "stopMusic");
    lua_pushcfunction(L, l_audio_stopAll); lua_setfield(L, -2, "stopAll");
    lua_setglobal(L, "Audio");
}

// ============================================================================
// Camera：直接驱动引擎相机（位置/朝向/FOV）
// ============================================================================

int l_camera_getYaw(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    lua_pushnumber(L, cam ? cam->rotation.yaw : 0.0);
    return 1;
}
int l_camera_getPitch(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    lua_pushnumber(L, cam ? cam->rotation.pitch : 0.0);
    return 1;
}
int l_camera_getPos(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    PushVec(L, cam ? cam->Position : vec3(0.0f));
    return 1;
}
int l_camera_setPose(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    if (cam) {
        cam->SetPose(vec3(static_cast<float>(luaL_checknumber(L, 1)),
                          static_cast<float>(luaL_checknumber(L, 2)),
                          static_cast<float>(luaL_checknumber(L, 3))),
                     static_cast<float>(luaL_checknumber(L, 4)),
                     static_cast<float>(luaL_checknumber(L, 5)));
    }
    return 0;
}
int l_camera_setFov(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    if (cam) cam->attribute.zoom = std::clamp(static_cast<float>(luaL_checknumber(L, 1)), 20.0f, 120.0f);
    return 0;
}
int l_camera_getFov(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    lua_pushnumber(L, cam ? cam->attribute.zoom : 70.0);
    return 1;
}

// 相机朝向向量（世界空间单位向量）
int l_camera_getForward(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    PushVec(L, cam ? cam->direction.front : vec3(0.0f, 0.0f, -1.0f));
    return 1;
}
int l_camera_getRight(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    PushVec(L, cam ? cam->direction.right : vec3(1.0f, 0.0f, 0.0f));
    return 1;
}
int l_camera_getUp(lua_State* L) {
    Camera* cam = Camera::GetCamera();
    PushVec(L, cam ? cam->direction.up : vec3(0.0f, 1.0f, 0.0f));
    return 1;
}

// 世界坐标 -> 设计坐标(1920x1080)屏幕坐标：
// 返回 { x, y, depth, visible, onScreen }；depth为相机前向视深(世界单位)，visible表示在相机前方且未超出近远平面，
// onScreen表示进一步落在1920x1080画面矩形内
int l_camera_worldToScreen(lua_State* L) {
    const float wx = static_cast<float>(luaL_checknumber(L, 1));
    const float wy = static_cast<float>(luaL_checknumber(L, 2));
    const float wz = static_cast<float>(luaL_checknumber(L, 3));
    Camera* cam = Camera::GetCamera();
    const float w = static_cast<float>(std::max(WINDOW::GetWidth(), 1));
    const float h = static_cast<float>(std::max(WINDOW::GetHeight(), 1));
    const float aspect = w / h;
    lua_createtable(L, 0, 5);
    if (!cam) {
        lua_pushnumber(L, 0); lua_setfield(L, -2, "x");
        lua_pushnumber(L, 0); lua_setfield(L, -2, "y");
        lua_pushnumber(L, 0); lua_setfield(L, -2, "depth");
        lua_pushboolean(L, 0); lua_setfield(L, -2, "visible");
        lua_pushboolean(L, 0); lua_setfield(L, -2, "onScreen");
        return 1;
    }
    const mat4 viewProj = cam->GetProjectionMat(aspect) * cam->GetViewMat();
    const vec4 clip = viewProj * vec4(wx, wy, wz, 1.0f);
    bool visible = false, onScreen = false;
    float sx = 0.0f, sy = 0.0f;
    if (clip.w > 1e-6f) {
        const vec3 ndc = vec3(clip) / clip.w;
        sx = (ndc.x * 0.5f + 0.5f) * 1920.0f;
        sy = (1.0f - (ndc.y * 0.5f + 0.5f)) * 1080.0f;
        visible = (ndc.z >= -1.0f && ndc.z <= 1.0f);
        onScreen = visible && sx >= 0.0f && sx <= 1920.0f && sy >= 0.0f && sy <= 1080.0f;
    }
    lua_pushnumber(L, sx); lua_setfield(L, -2, "x");
    lua_pushnumber(L, sy); lua_setfield(L, -2, "y");
    lua_pushnumber(L, clip.w); lua_setfield(L, -2, "depth");
    lua_pushboolean(L, visible ? 1 : 0); lua_setfield(L, -2, "visible");
    lua_pushboolean(L, onScreen ? 1 : 0); lua_setfield(L, -2, "onScreen");
    return 1;
}

// 设计坐标(1920x1080)屏幕坐标 -> 世界空间射线：
// 返回 { origin=Vec3, dir=Vec3 }；若提供第三参数distance，则附带point=origin+dir*distance
int l_camera_screenToWorld(lua_State* L) {
    const float x = static_cast<float>(luaL_checknumber(L, 1));
    const float y = static_cast<float>(luaL_checknumber(L, 2));
    const bool hasDistance = lua_isnumber(L, 3);
    const float distance = hasDistance ? static_cast<float>(lua_tonumber(L, 3)) : 0.0f;
    Camera* cam = Camera::GetCamera();
    if (!cam) { lua_pushnil(L); return 1; }
    const float w = static_cast<float>(std::max(WINDOW::GetWidth(), 1));
    const float h = static_cast<float>(std::max(WINDOW::GetHeight(), 1));
    const float aspect = w / h;
    const mat4 invViewProj = glm::inverse(cam->GetProjectionMat(aspect) * cam->GetViewMat());
    const float ndcX = (x / 1920.0f) * 2.0f - 1.0f;
    const float ndcY = 1.0f - (y / 1080.0f) * 2.0f;
    auto unproject = [&](float ndcZ) -> vec3 {
        vec4 p = invViewProj * vec4(ndcX, ndcY, ndcZ, 1.0f);
        if (std::fabs(p.w) > 1e-8f) p /= p.w;
        return vec3(p);
    };
    const vec3 nearP = unproject(-1.0f);
    const vec3 farP = unproject(1.0f);
    const vec3 origin = cam->Position;
    vec3 dir = farP - nearP;
    if (glm::length2(dir) < 1e-12f) dir = farP - origin;
    dir = glm::normalize(dir);
    lua_createtable(L, 0, hasDistance ? 3 : 2);
    PushVec(L, origin); lua_setfield(L, -2, "origin");
    PushVec(L, dir); lua_setfield(L, -2, "dir");
    if (hasDistance) {
        PushVec(L, origin + dir * distance); lua_setfield(L, -2, "point");
    }
    return 1;
}

void RegisterCamera(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_camera_getYaw); lua_setfield(L, -2, "getYaw");
    lua_pushcfunction(L, l_camera_getPitch); lua_setfield(L, -2, "getPitch");
    lua_pushcfunction(L, l_camera_getPos); lua_setfield(L, -2, "getPos");
    lua_pushcfunction(L, l_camera_setPose); lua_setfield(L, -2, "setPose");
    lua_pushcfunction(L, l_camera_setFov); lua_setfield(L, -2, "setFov");
    lua_pushcfunction(L, l_camera_getFov); lua_setfield(L, -2, "getFov");
    lua_pushcfunction(L, l_camera_getForward); lua_setfield(L, -2, "getForward");
    lua_pushcfunction(L, l_camera_getRight); lua_setfield(L, -2, "getRight");
    lua_pushcfunction(L, l_camera_getUp); lua_setfield(L, -2, "getUp");
    lua_pushcfunction(L, l_camera_worldToScreen); lua_setfield(L, -2, "worldToScreen");
    lua_pushcfunction(L, l_camera_screenToWorld); lua_setfield(L, -2, "screenToWorld");
    lua_setglobal(L, "Camera");
}

// ============================================================================
// Game：游戏模式 / 光标 / 返回主菜单
// ============================================================================

int l_game_setGameplayMode(lua_State* L) {
    const bool active = lua_isnoneornil(L, 1) ? true : (lua_toboolean(L, 1) != 0);
    INPUTS::s_GameplayActive = active;
    if (active) {
        // 隐藏编辑器面板，避免遮挡游戏画面
        INPUTS::s_isEditMode = false;
        INPUTS::s_isPresetVsble = false;
        INPUTS::s_isDebugVsble = false;
    }
    return 0;
}

namespace {
const char* CursorModeName(INPUTS::CursorMode mode) {
    switch (mode) {
        case INPUTS::CursorMode::Normal: return "normal";
        case INPUTS::CursorMode::Hidden: return "hidden";
        case INPUTS::CursorMode::Captured: return "captured";
    }
    return "normal";
}

// 解析光标模式参数：支持 "normal"/"visible"、"hidden"、"captured"/"locked"/"disabled"
bool ParseCursorModeArg(lua_State* L, int idx, INPUTS::CursorMode& out) {
    if (lua_isboolean(L, idx)) {
        out = lua_toboolean(L, idx) ? INPUTS::CursorMode::Captured : INPUTS::CursorMode::Normal;
        return true;
    }
    if (!lua_isstring(L, idx)) return false;
    std::string mode = lua_tostring(L, idx);
    for (char& c : mode) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (mode == "normal" || mode == "visible" || mode == "show" || mode == "free") out = INPUTS::CursorMode::Normal;
    else if (mode == "hidden" || mode == "hide") out = INPUTS::CursorMode::Hidden;
    else if (mode == "captured" || mode == "capture" || mode == "locked" || mode == "lock" || mode == "disabled") out = INPUTS::CursorMode::Captured;
    else return false;
    return true;
}
} // namespace

int l_game_setCursorMode(lua_State* L) {
    const int i = 1;
    INPUTS::CursorMode mode = INPUTS::CursorMode::Normal;
    if (!ParseCursorModeArg(L, i, mode)) {
        return luaL_error(L, "Game.setCursorMode: 无效模式 \"%s\"（支持 normal / hidden / captured）", lua_tostring(L, i));
    }
    INPUTS::SetCursorMode(mode);
    // 返回应用后的实际生效模式（面板/Alt临时占用光标时可能为normal）
    lua_pushstring(L, CursorModeName(INPUTS::GetEffectiveCursorMode()));
    return 1;
}

int l_game_getCursorMode(lua_State* L) {
    lua_pushstring(L, CursorModeName(INPUTS::GetEffectiveCursorMode()));
    return 1;
}

int l_game_isCursorCaptured(lua_State* L) {
    lua_pushboolean(L, INPUTS::IsCursorCaptured() ? 1 : 0);
    return 1;
}

int l_game_isCursorVisible(lua_State* L) {
    lua_pushboolean(L, INPUTS::GetEffectiveCursorMode() == INPUTS::CursorMode::Normal ? 1 : 0);
    return 1;
}

int l_game_isWindowFocused(lua_State* L) {
    GLFWwindow* win = WINDOW::GetWindow();
    lua_pushboolean(L, (win && glfwGetWindowAttrib(win, GLFW_FOCUSED) == GLFW_TRUE) ? 1 : 0);
    return 1;
}

int l_game_setCursorCaptured(lua_State* L) {
    const bool captured = lua_isnoneornil(L, 1) ? true : (lua_toboolean(L, 1) != 0);
    INPUTS::SetCursorMode(captured ? INPUTS::CursorMode::Captured : INPUTS::CursorMode::Normal);
    return 0;
}

int l_game_setCursorHidden(lua_State* L) {
    const bool hidden = lua_isnoneornil(L, 1) ? true : (lua_toboolean(L, 1) != 0);
    // 隐藏/显示仅影响常规模式；已捕获(锁定)时保持捕获，避免把FPS视角模式降级为可移出窗口的隐藏模式
    if (hidden) {
        if (INPUTS::GetCursorMode() == INPUTS::CursorMode::Normal) INPUTS::SetCursorMode(INPUTS::CursorMode::Hidden);
    } else {
        if (INPUTS::GetCursorMode() != INPUTS::CursorMode::Captured) INPUTS::SetCursorMode(INPUTS::CursorMode::Normal);
    }
    return 0;
}

int l_game_exitToMainMenu(lua_State*) {
    Audio::StopAll();
    UI::ScriptOverlay::Reset();
    INPUTS::s_GameplayActive = false;
    INPUTS::s_isProjectPaused = false;
    INPUTS::s_isEditMode = false;
    INPUTS::s_isPresetVsble = false;
    INPUTS::SetCursorMode(INPUTS::CursorMode::Normal);
    UI::MainMenuPanel::s_isMainMenuPhase = true;
    return 0;
}

std::vector<Prefabs::PointLight*> s_RuntimeLights;
bool s_DofSaved = false;
bool s_DofOriginal = true;

int l_game_addPointLight(lua_State* L) {
    auto* project = Projects::Library().Current();
    if (!project) return 0;
    const float x = static_cast<float>(luaL_checknumber(L, 1));
    const float y = static_cast<float>(luaL_checknumber(L, 2));
    const float z = static_cast<float>(luaL_checknumber(L, 3));
    const float r = static_cast<float>(luaL_optnumber(L, 4, 1.0));
    const float g = static_cast<float>(luaL_optnumber(L, 5, 0.7));
    const float b = static_cast<float>(luaL_optnumber(L, 6, 0.4));
    const float power = static_cast<float>(luaL_optnumber(L, 7, 4.0));
    const float linear = static_cast<float>(luaL_optnumber(L, 8, 0.18));
    const float quadratic = static_cast<float>(luaL_optnumber(L, 9, 0.12));
    auto* light = new Prefabs::PointLight();
    light->id = "maze_light_" + std::to_string(s_RuntimeLights.size() + 1);
    light->name = "地牢火盆";
    light->type = "point";
    light->position = vec3(x, y, z);
    light->color = vec3(r, g, b);
    // 光栅端不使用intensity，路径追踪端使用diffuse*intensity：直接把功率乘进diffuse保持两端一致
    light->diffuse = vec3(r, g, b) * power;
    light->ambient = vec3(r, g, b) * power * 0.025f;
    light->specular = vec3(r, g, b) * power * 0.10f;
    light->intensity = 1.0f;
    light->constant = 1.0f;
    light->linear = linear;
    light->quadratic = quadratic;
    project->AddPointLight(light);
    s_RuntimeLights.push_back(light);
    lua_pushinteger(L, static_cast<lua_Integer>(s_RuntimeLights.size()));
    return 1;
}

int l_game_clearLights(lua_State*) {
    if (auto* project = Projects::Library().Current()) {
        for (Prefabs::PointLight* l : s_RuntimeLights) {
            if (!l) continue;
            project->RemoveLight(l);
            delete l;
        }
    } else {
        for (Prefabs::PointLight* l : s_RuntimeLights) delete l;
    }
    s_RuntimeLights.clear();
    return 0;
}

bool s_ExposureSaved = false;
float s_ExposureOriginal = 0.45f;

// 手动曝光系数（路径追踪/统一后处理共用）；场景关闭时自动恢复
int l_game_setExposure(lua_State* L) {
    RT::PathTracerSettings& st = RT::PathTracer::Settings();
    if (!s_ExposureSaved) { s_ExposureSaved = true; s_ExposureOriginal = st.exposure; }
    st.exposure = std::clamp(static_cast<float>(luaL_optnumber(L, 1, 0.45)), 0.01f, 16.0f);
    return 0;
}

// 景深开关（路径追踪后处理参数）；场景关闭时自动恢复进入前的值
int l_game_setDepthOfField(lua_State* L) {
    RT::PathTracerSettings& st = RT::PathTracer::Settings();
    if (!s_DofSaved) { s_DofSaved = true; s_DofOriginal = st.dofEnabled; }
    st.dofEnabled = lua_isnoneornil(L, 1) ? false : (lua_toboolean(L, 1) != 0);
    return 0;
}

int l_game_setRenderPipeline(lua_State* L) {
    const int mode = std::clamp(static_cast<int>(luaL_optinteger(L, 1, 0)), 0, 2);
    RT_DEBUG = false;
    RT_PATH_TRACING = false;
    RT_HYBRID = false;
    if (mode == 1) {
        RT_HYBRID = true;
    } else if (mode == 2) {
        RT_PATH_TRACING = true;
    }
    return 0;
}

int l_game_setBackground(lua_State* L) {
    VK::SetRasterClearColor(static_cast<float>(luaL_optnumber(L, 1, 0.02)),
                           static_cast<float>(luaL_optnumber(L, 2, 0.025)),
                           static_cast<float>(luaL_optnumber(L, 3, 0.045)));
    return 0;
}

// 路径追踪天空环境颜色：设置后逃逸射线看到的环境天空/地面辐射使用该颜色（不再由场景灯光推导）；
// 不传参数或传nil恢复为场景灯光推导的环境辐射。
int l_game_setSkyColor(lua_State* L) {
    if (lua_isnoneornil(L, 1)) {
        RT::SetEnvironmentOverride(false);
        return 0;
    }
    const float r = std::max(0.0f, static_cast<float>(luaL_optnumber(L, 1, 0.0)));
    const float g = std::max(0.0f, static_cast<float>(luaL_optnumber(L, 2, 0.0)));
    const float b = std::max(0.0f, static_cast<float>(luaL_optnumber(L, 3, 0.0)));
    const float groundScale = std::max(0.0f, static_cast<float>(luaL_optnumber(L, 4, 0.3)));
    RT::SetEnvironmentOverride(true, vec3(r, g, b), groundScale);
    return 0;
}

// ============================================================================
// Storage：项目级键值持久化（<用户数据>/Saves/<项目目录名>.json）
// ============================================================================

bool s_StorageLoaded = false;
bool s_StorageDirty = false;
std::string s_StorageScope;
json s_StorageRoot = json::object();
float s_StorageSaveTimer = 0.0f;

std::string SanitizeScopeName(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ' || c == '.') {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "global";
    return out;
}

std::string CurrentStorageScope() {
    const std::string dir = ProjectDir();
    if (dir.empty()) return "global";
    std::error_code ec;
    std::filesystem::path p(dir);
    if (!p.has_filename()) p = p.parent_path();
    return SanitizeScopeName(p.filename().generic_string());
}

std::string StorageFilePath(const std::string& scope) {
    return Paths::SavesDir() + "/" + scope + ".json";
}

bool FlushStorage() {
    if (!s_StorageLoaded) return true;
    if (s_StorageScope.empty()) return false;
    std::error_code ec;
    const std::filesystem::path file(StorageFilePath(s_StorageScope));
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream ofs(file, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        std::cerr << "[Storage] 无法写入存档: " << file.generic_string() << std::endl;
        return false;
    }
    ofs << s_StorageRoot.dump(2) << '\n';
    s_StorageDirty = false;
    s_StorageSaveTimer = 0.0f;
    return static_cast<bool>(ofs);
}

void EnsureStorageLoaded() {
    const std::string scope = CurrentStorageScope();
    if (s_StorageLoaded && s_StorageScope == scope) return;
    if (s_StorageLoaded && s_StorageDirty) FlushStorage(); // 场景切换前先保存旧场景数据
    s_StorageLoaded = true;
    s_StorageScope = scope;
    s_StorageDirty = false;
    s_StorageSaveTimer = 0.0f;
    s_StorageRoot = json::object();
    const std::string path = StorageFilePath(scope);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) return;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return;
    try {
        json parsed;
        ifs >> parsed;
        if (parsed.is_object()) s_StorageRoot = std::move(parsed);
        else std::cerr << "[Storage] 存档根节点不是对象，已忽略: " << path << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "[Storage] 存档解析失败，将使用空存档: " << path << " (" << e.what() << ")" << std::endl;
    }
}

void ResetStorageState() {
    if (s_StorageLoaded && s_StorageDirty) FlushStorage();
    s_StorageLoaded = false;
    s_StorageDirty = false;
    s_StorageScope.clear();
    s_StorageRoot = json::object();
    s_StorageSaveTimer = 0.0f;
}

void PushJsonToLua(lua_State* L, const json& j) {
    switch (j.type()) {
        case json::value_t::boolean:
            lua_pushboolean(L, j.get<bool>() ? 1 : 0);
            break;
        case json::value_t::number_integer:
            lua_pushinteger(L, static_cast<lua_Integer>(j.get<int64_t>()));
            break;
        case json::value_t::number_unsigned:
            lua_pushinteger(L, static_cast<lua_Integer>(j.get<uint64_t>()));
            break;
        case json::value_t::number_float:
            lua_pushnumber(L, static_cast<lua_Number>(j.get<double>()));
            break;
        case json::value_t::string: {
            const std::string& s = j.get_ref<const std::string&>();
            lua_pushlstring(L, s.data(), s.size());
            break;
        }
        case json::value_t::array: {
            lua_createtable(L, static_cast<int>(j.size()), 0);
            int i = 1;
            for (const auto& item : j) {
                PushJsonToLua(L, item);
                lua_rawseti(L, -2, i++);
            }
            break;
        }
        case json::value_t::object: {
            lua_createtable(L, 0, static_cast<int>(j.size()));
            for (auto it = j.begin(); it != j.end(); ++it) {
                lua_pushlstring(L, it.key().data(), it.key().size());
                PushJsonToLua(L, it.value());
                lua_rawset(L, -3);
            }
            break;
        }
        default:
            lua_pushnil(L);
            break;
    }
}

bool LuaToJson(lua_State* L, int idx, json& out, int depth = 0) {
    if (depth > 32) {
        std::cerr << "[Storage] 值嵌套层数过深（最大 32 层）" << std::endl;
        return false;
    }
    const int abs = lua_absindex(L, idx);
    switch (lua_type(L, abs)) {
        case LUA_TNIL:
            out = nullptr;
            return true;
        case LUA_TBOOLEAN:
            out = (lua_toboolean(L, abs) != 0);
            return true;
        case LUA_TNUMBER:
            if (lua_isinteger(L, abs)) {
                out = static_cast<int64_t>(lua_tointeger(L, abs));
            } else {
                const double d = lua_tonumber(L, abs);
                if (!std::isfinite(d)) {
                    std::cerr << "[Storage] 不支持 NaN/Inf 数值" << std::endl;
                    return false;
                }
                out = d;
            }
            return true;
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, abs, &len);
            out = std::string(s ? s : "", len);
            return true;
        }
        case LUA_TTABLE: {
            const lua_Integer len = static_cast<lua_Integer>(lua_rawlen(L, abs));
            bool isArray = len > 0;
            if (isArray) {
                lua_pushnil(L);
                while (lua_next(L, abs)) {
                    if (!lua_isinteger(L, -2)) {
                        isArray = false;
                    } else {
                        const lua_Integer k = lua_tointeger(L, -2);
                        if (k < 1 || k > len) isArray = false;
                    }
                    lua_pop(L, 1);
                    if (!isArray) break;
                }
            }
            if (isArray) {
                json arr = json::array();
                for (lua_Integer i = 1; i <= len; ++i) {
                    lua_rawgeti(L, abs, i);
                    json v;
                    const bool ok = LuaToJson(L, -1, v, depth + 1);
                    lua_pop(L, 1);
                    if (!ok) return false;
                    arr.push_back(std::move(v));
                }
                out = std::move(arr);
                return true;
            }
            json obj = json::object();
            lua_pushnil(L);
            while (lua_next(L, abs)) {
                std::string key;
                if (lua_type(L, -2) == LUA_TSTRING) {
                    key = lua_tostring(L, -2);
                } else if (lua_isnumber(L, -2) && lua_isinteger(L, -2)) {
                    key = std::to_string(lua_tointeger(L, -2));
                } else if (lua_isnumber(L, -2)) {
                    key = std::to_string(lua_tonumber(L, -2));
                } else {
                    std::cerr << "[Storage] 表键必须是字符串或数字" << std::endl;
                    lua_pop(L, 2);
                    return false;
                }
                json v;
                const bool ok = LuaToJson(L, -1, v, depth + 1);
                lua_pop(L, 1);
                if (!ok) {
                    lua_pop(L, 1);
                    return false;
                }
                obj[key] = std::move(v);
            }
            out = std::move(obj);
            return true;
        }
        default:
            std::cerr << "[Storage] 不支持的值类型: " << lua_typename(L, lua_type(L, abs)) << std::endl;
            return false;
    }
}

int l_storage_get(lua_State* L) {
    const char* key = luaL_checkstring(L, 1);
    EnsureStorageLoaded();
    auto it = s_StorageRoot.find(key);
    if (it == s_StorageRoot.end()) {
        if (lua_gettop(L) >= 2) lua_pushvalue(L, 2);
        else lua_pushnil(L);
        return 1;
    }
    PushJsonToLua(L, it.value());
    return 1;
}

int l_storage_set(lua_State* L) {
    const char* key = luaL_checkstring(L, 1);
    EnsureStorageLoaded();
    if (lua_gettop(L) < 2 || lua_isnil(L, 2)) {
        const bool erased = s_StorageRoot.erase(key) > 0;
        if (erased) s_StorageDirty = true;
        lua_pushboolean(L, 1);
        return 1;
    }
    json v;
    if (!LuaToJson(L, 2, v)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "值无法序列化为 JSON（仅支持 nil/boolean/number/string/table）");
        return 2;
    }
    s_StorageRoot[key] = std::move(v);
    s_StorageDirty = true;
    lua_pushboolean(L, 1);
    return 1;
}

int l_storage_remove(lua_State* L) {
    const char* key = luaL_checkstring(L, 1);
    EnsureStorageLoaded();
    const bool erased = s_StorageRoot.erase(key) > 0;
    if (erased) s_StorageDirty = true;
    lua_pushboolean(L, erased ? 1 : 0);
    return 1;
}

int l_storage_clear(lua_State* L) {
    EnsureStorageLoaded();
    s_StorageRoot = json::object();
    s_StorageDirty = true;
    const bool ok = FlushStorage();
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_storage_save(lua_State* L) {
    EnsureStorageLoaded();
    lua_pushboolean(L, FlushStorage() ? 1 : 0);
    return 1;
}

void RegisterStorage(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_storage_get); lua_setfield(L, -2, "get");
    lua_pushcfunction(L, l_storage_set); lua_setfield(L, -2, "set");
    lua_pushcfunction(L, l_storage_remove); lua_setfield(L, -2, "remove");
    lua_pushcfunction(L, l_storage_clear); lua_setfield(L, -2, "clear");
    lua_pushcfunction(L, l_storage_save); lua_setfield(L, -2, "save");
    lua_setglobal(L, "Storage");
}

void RegisterGame(lua_State* L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_game_setGameplayMode); lua_setfield(L, -2, "setGameplayMode");
    lua_pushcfunction(L, l_game_setCursorMode); lua_setfield(L, -2, "setCursorMode");
    lua_pushcfunction(L, l_game_getCursorMode); lua_setfield(L, -2, "getCursorMode");
    lua_pushcfunction(L, l_game_isCursorCaptured); lua_setfield(L, -2, "isCursorCaptured");
    lua_pushcfunction(L, l_game_isCursorVisible); lua_setfield(L, -2, "isCursorVisible");
    lua_pushcfunction(L, l_game_isWindowFocused); lua_setfield(L, -2, "isWindowFocused");
    lua_pushcfunction(L, l_game_setCursorCaptured); lua_setfield(L, -2, "setCursorCaptured");
    lua_pushcfunction(L, l_game_setCursorHidden); lua_setfield(L, -2, "setCursorHidden");
    lua_pushcfunction(L, l_game_exitToMainMenu); lua_setfield(L, -2, "exitToMainMenu");
    lua_pushcfunction(L, l_game_setBackground); lua_setfield(L, -2, "setBackground");
    lua_pushcfunction(L, l_game_setSkyColor); lua_setfield(L, -2, "setSkyColor");
    lua_pushcfunction(L, l_game_setRenderPipeline); lua_setfield(L, -2, "setRenderPipeline");
    lua_pushcfunction(L, l_game_addPointLight); lua_setfield(L, -2, "addPointLight");
    lua_pushcfunction(L, l_game_clearLights); lua_setfield(L, -2, "clearLights");
    lua_pushcfunction(L, l_game_setDepthOfField); lua_setfield(L, -2, "setDepthOfField");
    lua_pushcfunction(L, l_game_setExposure); lua_setfield(L, -2, "setExposure");
    lua_setglobal(L, "Game");
}

} // namespace

// ============================================================================
// 对外接口
// ============================================================================

void OnMainMenuFrame() {
    if (INPUTS::s_GameplayActive) {
        INPUTS::s_GameplayActive = false;
    }
    // 主菜单显示并释放光标；加载过程中不要覆盖加载器/场景脚本设置的光标模式
    if (!UI::LoadingScreen::s_isLoading) INPUTS::SetCursorMode(INPUTS::CursorMode::Normal);
    Audio::StopAll();
    UI::ScriptOverlay::ClearCommands();
    if (s_StorageLoaded && s_StorageDirty) FlushStorage();
}

void RegisterLua(lua_State* L) {
    RegisterRandom(L);
    RegisterPathfind(L);
    RegisterPhysics(L);
    RegisterMesh(L);
    RegisterUI(L);
    RegisterAudio(L);
    RegisterCamera(L);
    RegisterGame(L);
    RegisterStorage(L);
}

void Update(float dt) {
    Audio::Update();
    if (s_StorageLoaded && s_StorageDirty) {
        s_StorageSaveTimer += std::max(dt, 0.0f);
        if (s_StorageSaveTimer >= 1.0f) FlushStorage();
    }
}

void OnLuaClose() {
    ResetStorageState();
    Audio::StopAll();
    UI::ScriptOverlay::Reset();
    // 移除本场景运行时创建的点光源并恢复景深设置
    if (auto* project = Projects::Library().Current()) {
        for (Prefabs::PointLight* l : s_RuntimeLights) {
            if (!l) continue;
            project->RemoveLight(l);
            delete l;
        }
    } else {
        for (Prefabs::PointLight* l : s_RuntimeLights) delete l;
    }
    s_RuntimeLights.clear();
    if (s_DofSaved) {
        RT::PathTracer::Settings().dofEnabled = s_DofOriginal;
        s_DofSaved = false;
    }
    if (s_ExposureSaved) {
        RT::PathTracer::Settings().exposure = s_ExposureOriginal;
        s_ExposureSaved = false;
    }
    s_Boxes.clear();
    s_Char = Character{};
    if (INPUTS::s_GameplayActive) {
        INPUTS::s_GameplayActive = false;
    }
    INPUTS::SetCursorMode(INPUTS::CursorMode::Normal);
    RT::SetEnvironmentOverride(false);
    VK::SetRasterClearColor(0.1f, 0.1f, 0.1f);
    Settings::ApplyRenderPipeline();
}

} // namespace Cubewright::GameServices
