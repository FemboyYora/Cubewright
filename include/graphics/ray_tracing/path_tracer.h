// include/graphics/ray_tracing/path_tracer.h
// 渐进式路径追踪器：TLAS/BLAS两级遍历+迭代路径循环（次级射线）+蒙特卡洛积分+HDR累积+
// 漫反射贴图采样（纹理数组+alpha裁剪）+显式直接光采样（方向光/点光/聚光/面光）+
// 俄罗斯轮盘赌（Russian Roulette）+NVIDIA NRD REBLUR/引导图À-Trous降噪。
#pragma once
#include <cstdint>
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "graphics/ray_tracing/lights.h"
#include "graphics/display_settings.h"

namespace Cubewright {
class Camera;
}

namespace Cubewright::RT {

class TLASBuffer;

// 路径追踪参数：控制面板直接修改，下一帧生效
struct PathTracerSettings {
    int maxDepth = 4;            // 迭代路径循环最大交互次数（含主射线命中）
    float exposure = 0.45f;      // 手动曝光系数（自动曝光关闭时生效；色调映射前线性缩放，不重置累积）
    int toneMapMode = 0;         // 色调映射：0=ACES Filmic1=Reinhard2=Linear（仅呈现，不重置累积）
    // 外观调校（仅路径追踪着色/呈现，不改变场景数据）
    // 镜面强度倍率：缩放路径追踪使用的材质specular高光瓣。旧版材质缺省specular=0.5且
    // Phong瓣峰值远高于漫反射，会在聚光下给皮肤/头发/草地带来塑料/水晶般的油亮白膜；
    // 降低后皮肤与发丝更哑光、饱和色彩不被白色高光冲淡（改变时重传材质并重置累积）。
    float specularScale = 0.10f;
    float saturation = 1.15f;    // 呈现饱和度（色调映射后，围绕亮度缩放色度；1=原始，>1更浓）
    float contrast = 1.05f;      // 呈现对比度（sRGB域围绕中灰0.5做S形拉伸；1=原始）
    // 统一后处理Bloom（光栅/混合/路径追踪共用；阈值与半径在曝光空间定义）
    bool bloomEnabled = true;
    float bloomIntensity = 0.35f; // Bloom叠加强度
    float bloomThreshold = 0.80f; // Bloom阈值（曝光后亮度）
    float bloomRadius = 0.5f;     // Bloom半径0..1
    // 后处理栈：景深/运动模糊/体积雾与光束/镜头效果（光栅/混合/路径追踪共用）
    bool dofEnabled = true;
    bool dofAutoFocus = true;
    float dofFocusDistance = 6.0f;
    float dofAperture = 0.30f;
    float dofMaxRadiusPx = 12.0f;
    bool motionBlurEnabled = true;
    float motionBlurStrength = 0.5f;
    bool fogEnabled = true;
    float fogDensity = 0.004f;
    float fogMaxOpacity = 0.25f;
    float fogColor[3] = {0.55f, 0.65f, 0.82f};
    float lightShaftIntensity = 0.25f;
    float lightShaftDecay = 0.92f;
    float lightShaftThreshold = 0.80f;
    bool lensEffectsEnabled = true;
    float vignette = 0.22f;
    float chromaticAberration = 0.08f;
    float filmGrain = 0.015f;
    float lensFlareIntensity = 0.08f;
    bool autoExposure = false;   // 自动曝光：按场景对数平均亮度适应（时间常数约0.35s）
    float exposureTarget = 0.18f; // 自动曝光目标中灰（线性亮度）
    float exposureCompensation = 0.0f; // 自动曝光补偿（EV，曝光乘以2^EV）
    int samplesPerFrame = 1;     // 每帧每像素新增蒙特卡洛样本数（1..32）
    bool directLighting = true;  // 显式直接光采样（NEE）：方向光/点光/聚光/面光
    bool russianRoulette = true; // 俄罗斯轮盘赌（按吞吐量终止低贡献路径并补偿权重）
    int rrStartDepth = 2;        // 从第几次表面命中（0基）开始启用轮盘赌
    // 硬件加速：使用Vulkan硬件光线追踪（VK_KHR_acceleration_structure + VK_KHR_ray_query）：
    // GPU构建BLAS/TLAS，光线求交由RT Core / Ray Accelerator完成；设备不支持时选项不可用。
    bool hardwareAcceleration = false;
    // 降噪模式（下拉列表）：0=NVIDIA NRD REBLUR（默认），1=引导图À-Trous，2=无降噪，3=AI降噪（DLSS RR/FSR RR，需设备与运行库支持）
    int denoiseMode = 0;
    float denoiseStrength = 1.0f; // 降噪强度0..1："无降噪←→全降噪"（NRD与À-Trous均生效；不重置累积）
    // À-Trous详细参数（denoiseMode==1或NRD不可用回退时生效）
    int denoisePasses = 3;        // 迭代遍数1..5
    float atrousEdgeTolerance = 1.0f; // 边缘容差0.1..3.0，越大越平滑，越小越保边
    // NRD REBLUR详细参数（denoiseMode==0时生效；变化即时下发到NRD）
    bool nrdAntiFirefly = true;        // 抗萤火虫（enableAntiFirefly）
    int nrdMaxAccumFrames = 30;        // 最大线性累积帧数[1,63]
    int nrdMaxFastAccumFrames = 6;     // 快速历史累积帧数[0,nrdMaxAccumFrames]
    float nrdDiffusePrepassBlur = 30.0f;  // 漫反射预通过模糊半径（像素）[0,60]
    float nrdSpecularPrepassBlur = 50.0f; // 镜面预通过模糊半径（像素）[0,60]
    bool resetRequested = false; // 单向重置请求：渲染后自动清回
};

struct PathTracerStats {
    bool valid = false;
    int width = 0, height = 0;
    uint32_t sampleCount = 0;   // 当前累积的总样本数（spp）
    double lastMs = 0.0;        // 最近一次完成计时的GPU调度耗时（毫秒）
    uint32_t lightCount = 0;    // 本次调度参与显式采样的灯光数
    uint32_t textureLayers = 0; // 纹理数组总层数（含白色兜底层0）
    bool denoiseEnabled = false;// 最近一帧是否启用了降噪（denoiseMode!=2）
    bool nrdActive = false;     // 最近一帧NRD（REBLUR）是否生效（false且denoiseEnabled表示À-Trous）
    bool hardwareRayTracingActive = false; // 最近一帧是否使用硬件光追求交（RT Core/RayQuery）
    bool aiActive = false;                 // 最近一帧是否启用了AI降噪（DLSS RR）
    int denoisePasses = 0;      // 最近一帧À-Trous实际遍数（NRD生效或无降噪时为0）
    float effectiveExposure = 1.0f; // 最近一帧实际使用的曝光系数（手动值或自动曝光适应结果）
    float avgLuminance = 0.0f;  // 最近一次读取的场景对数平均亮度（自动曝光输入）
};

// 全局单例式渐进路径追踪器（Vulkan计算管线资源懒创建，跨场景共享；相机/场景/参数变化自动清空累积）
class PathTracer {
public:
    PathTracer() = delete;

    // 主线程调用：记录一帧路径追踪（Vulkan计算管线+NRD/À-Trous降噪+呈现提交）。
    static void Render(const TLASBuffer& tlas, const GeometrySnapshot& geometry,
                       const Camera* camera, const PathTracerEnv& env,
                       const std::vector<RTLight>& lights,
                       const std::vector<RTVolume>& volumes);

    // 下一帧清空累积并从头开始采样（切换场景/重置按钮/动态场景几何更新使用）
    static void RequestReset();

    // 纹理数组是否仍在分帧更新（大模型导入/卸载期间）；进度0..1
    static bool IsTextureUpdatePending();
    static float GetTextureUpdateProgress();
    // 路径追踪是否已用指定代际的TLAS完成一帧（纹理数组/材质已与当前场景同步）；模型操作进度界面使用
    static bool IsSyncedWithTlas(uint64_t tlasGeneration);

    static PathTracerSettings& Settings();
    static const PathTracerStats& Stats();
    // 统一呈现参数（曝光/色调映射/色彩调校/Bloom）：供光栅、混合、路径追踪共享
    static VK::DisplaySetup MakeDisplaySetup();

    static bool IsReady();
    // 当前是否确实使用硬件光追内核（设置开启+设备支持+内核创建成功）：
    // 用于几何更新器判断是否可以跳过仅供软件BVH使用的CPU TinyBVH节点构建。
    static bool HardwareAccelerationUsable();
    // AI降噪（DLSS RR / FSR RR）是否可用：需设备具备AI硬件加速且工程集成对应厂商运行库。
    // 当前构建未集成NVIDIA NGX（DLSS RR）与AMD FidelityFX（FSR RR）后端，恒为false，
    // 设置界面据此将“AI降噪”选项置灰，路径追踪回退NRD REBLUR / À-Trous。
    static bool AiDenoiseAvailable();
    // AI降噪不可用/回退原因（供设置界面提示）
    static const char* AiDenoiseStatus();
    // 加载收尾预热（主线程，逐帧调用）：提前创建计算管线/描述符/图像与NRD实例，
    // 避免场景切换完成后的第一帧一次性初始化导致界面卡住/未响应。返回true表示核心资源已就绪。
    static bool PrewarmStep();
    // 预热场景材质与漫反射纹理数组（逐帧调用，每帧处理一层未缓存贴图）；返回[0,1]进度，1表示完成
    static float PrewarmTexturesStep(const GeometrySnapshot& geometry);
    // 重置纹理预热进度（每次场景加载开始时调用）
    static void ResetPrewarm();
    // 退出时释放全部Vulkan计算资源（需后端仍存活）
    static void Release();
};

} // namespace Cubewright::RT
