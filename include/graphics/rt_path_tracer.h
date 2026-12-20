// include/graphics/rt_path_tracer.h
// 渐进式路径追踪器：TLAS/BLAS 两级遍历 + 迭代路径循环（次级射线）+ 蒙特卡洛积分 + HDR 累积 +
// 漫反射贴图采样（纹理数组 + alpha 裁剪）+ 显式直接光采样（方向光/点光/聚光/面光）+
// 俄罗斯轮盘赌（Russian Roulette）+ 引导图 À-Trous 边缘保留降噪。
#pragma once
#include <cstdint>
#include <vector>
#include "graphics/rt_scene.h"

namespace Cubewright {
class Camera;
}

namespace Cubewright::RT {

class TLASBuffer;

// 路径追踪参数：控制面板直接修改，下一帧生效
struct PathTracerSettings {
    int maxDepth = 4;            // 迭代路径循环最大交互次数（含主射线命中）
    float exposure = 0.5f;       // HDR 色调映射曝光（线性缩放，不触发重置累积）
    int samplesPerFrame = 1;     // 每帧每像素新增蒙特卡洛样本数（1..32）
    bool directLighting = true;  // 显式直接光采样（NEE）：方向光/点光/聚光/面光
    float neeProbability = 0.5f; // NEE 采样概率（仅 OptiX 后端）：降低阴影射线开销，贡献按 1/p 补偿；GLSL 后端忽略
    bool russianRoulette = true; // 俄罗斯轮盘赌（按吞吐量终止低贡献路径并补偿权重）
    int rrStartDepth = 2;        // 从第几次表面命中（0 基）开始启用轮盘赌
    bool denoise = true;         // 降噪开关（GLSL=À-Trous / OptiX=NVIDIA AI Denoiser；不重置累积）
    int denoisePasses = 3;       // 降噪迭代遍数（仅 GLSL À-Trous；OptiX AI 降噪无"遍数"概念）
    float denoiseStrength = 1.0f; // 降噪强度（仅 GLSL À-Trous；越大越平滑，越小越保边）
    float denoiseBlend = 0.0f;   // 降噪混合（仅 OptiX：0=100% 降噪图 1=100% 原始图；调高可减轻 AI 涂抹/色块）
    bool resetRequested = false; // 单向重置请求：渲染后自动清回
};

// 环境辐射（逃逸射线的渐近天空/地面颜色，线性 HDR）
struct PathTracerEnv {
    vec3 sky{0.6f, 0.65f, 0.75f};
    vec3 ground{0.15f, 0.13f, 0.11f};
};

// GPU 灯光描述（std430 布局，112 字节 = 7 个 vec4，与 rt_path_trace.glsl 的 GpuLight 一致）
// 由场景在每帧根据预制体灯光构造，PathTracer 上传到灯光 SSBO。
struct alignas(16) RTLight {
    vec4 positionType{0.0f};    // xyz 世界位置；w 类型（0 方向光 / 1 点光 / 2 聚光 / 3 面光）
    vec4 direction{0.0f};       // xyz 归一化照射行进方向；w 未用
    vec4 colorIntensity{0.0f};  // rgb 预乘强度后的光源辐射颜色 = color * intensity；w 未用
    vec4 attenuation{0.0f};     // (constant, linear, quadratic, 未用) 点光/聚光距离衰减系数
    vec4 spot{0.0f};            // (cos内锥, cos外锥, 未用, 未用) 聚光锥角余弦
    vec4 areaRight{0.0f};       // xyz 归一化右切向；w 半宽（已乘原始切向长度）
    vec4 areaUp{0.0f};          // xyz 归一化上切向；w 半高（已乘原始切向长度）
};

struct PathTracerStats {
    bool valid = false;
    int width = 0, height = 0;
    uint32_t sampleCount = 0;   // 当前累积的总样本数（spp）
    double lastMs = 0.0;        // 最近一次完成计时的 GPU 调度耗时（毫秒）
    uint32_t lightCount = 0;    // 本次调度参与显式采样的灯光数
    uint32_t textureLayers = 0; // 纹理数组总层数（含白色兜底层 0）
    bool denoiseEnabled = false;// 最近一帧是否启用了降噪
    int denoisePasses = 0;      // 最近一帧降噪遍数
};

// 全局单例式渐进路径追踪器（GL 资源懒创建，跨场景共享；相机/场景/参数变化自动清空累积）
class PathTracer {
public:
    PathTracer() = delete;

    // 主线程调用：根据当前 backend 分派（默认 GLSL compute，可切换到 OptiX RT Core）。
    static void Render(const TLASBuffer& tlas, const StaticScene& scene, const Camera* camera,
                       const PathTracerEnv& env, const std::vector<RTLight>& lights);

    // 原始 GLSL compute 渲染路径（backend 内部/兼容用途直接调用，避免递归分派）。
    static void RenderLegacy(const TLASBuffer& tlas, const StaticScene& scene, const Camera* camera,
                             const PathTracerEnv& env, const std::vector<RTLight>& lights);

    // 下一帧清空累积并从头开始采样（切换场景/重置按钮/动态场景几何更新使用）
    static void RequestReset();

    static PathTracerSettings& Settings();
    static const PathTracerStats& Stats();

    static bool IsReady();
    // 退出时释放全部 GL 资源（需 GL 上下文仍存活）
    static void Release();
};

} // namespace Cubewright::RT
