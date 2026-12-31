// include/graphics/ray_tracing/lights.h
// 场景灯光->光追渲染输入：GPU灯光列表（RTLight）与环境辐射（PathTracerEnv）。
// 路径追踪与混合渲染共用同一套转换，保证两条分支的灯光语义一致。
#pragma once
#include "prefabs/lights_fwd.h"

namespace Cubewright::RT {

// 环境辐射（逃逸射线的渐近天空/地面颜色，线性HDR）
struct PathTracerEnv {
    vec3 sky{0.6f, 0.65f, 0.75f};
    vec3 ground{0.15f, 0.13f, 0.11f};
};

// GPU灯光描述（std430布局，112字节=7个vec4，与rt_path_trace.slang/rt_hybrid.slang的GpuLight一致）
struct alignas(16) RTLight {
    vec4 positionType{0.0f};    // xyz世界位置；w类型（0方向光/1点光/2聚光/3面光）
    vec4 direction{0.0f};       // xyz归一化照射行进方向；w未用
    vec4 colorIntensity{0.0f};  // rgb预乘强度后的光源辐射颜色=color*intensity；w未用
    vec4 attenuation{0.0f};     // (constant,linear,quadratic,未用)点光/聚光距离衰减系数
    vec4 spot{0.0f};            // (cos内锥,cos外锥,未用,未用)聚光锥角余弦
    vec4 areaRight{0.0f};       // xyz归一化右切向；w半宽（已乘原始切向长度）
    vec4 areaUp{0.0f};          // xyz归一化上切向；w半高（已乘原始切向长度）
};

// 参与介质体积（GPU布局，48字节=3个vec4，与rt_path_trace.slang的GpuVolume一致）：
// 均匀轴对齐盒，用于丁达尔效应/光柱的体积散射（单次散射近似）。
struct alignas(16) RTVolume {
    vec4 boundsMin{0.0f};   // xyz世界空间AABB最小角；w消光系数sigma_t（1/m）
    vec4 boundsMax{0.0f};   // xyz世界空间AABB最大角；w保留
    vec4 albedo{0.0f};      // rgb散射反照率（0..1），w各向异性g（保留，当前等向散射）
};
static_assert(sizeof(RTVolume) == 48, "RTVolume 大小必须与着色器 GpuVolume (48 字节) 一致");

// 把场景里的四类直接光（方向/点/聚光/面光）转换为显式采样的GPU灯光列表。
// 零强度、颜色无效的灯会被跳过；聚光锥角统一换算为余弦（两个光追着色器都按余弦比较）。
std::vector<RTLight> BuildLightList(
    const std::vector<Prefabs::DirLight*>& dirLights,
    const std::vector<Prefabs::PointLight*>& pointLights,
    const std::vector<Prefabs::SpotLight*>& spotLights,
    const std::vector<Prefabs::AreaLight*>& areaLights);

// 由方向光环境项与天空光合成路径追踪的环境辐射；projectResourcePath用于读取场景存档中的
// 模型着色器配置（night场景按0.08缩放环境项，与光栅着色器保持一致）。
PathTracerEnv BuildEnvironment(
    const std::vector<Prefabs::DirLight*>& dirLights,
    const std::vector<Prefabs::SkyLight*>& skyLights,
    const string& projectResourcePath);

// 脚本天空环境覆盖（Lua Game.setSkyColor）：开启后路径追踪的逃逸射线天空/地面辐射直接使用指定颜色，
// 不再由场景方向光/天空光推导；ground 按 groundScale 比例由 sky 推导。enabled=false 恢复场景灯光推导。
void SetEnvironmentOverride(bool enabled, const vec3& sky = vec3(1.0f), float groundScale = 0.3f);
// 把当前环境覆盖应用到给定环境参数（未开启覆盖时原样返回）
PathTracerEnv ApplyEnvironmentOverride(const PathTracerEnv& env);

} // namespace Cubewright::RT
