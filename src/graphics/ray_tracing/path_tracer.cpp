// src/graphics/ray_tracing/path_tracer.cpp
// 渐进式路径追踪器（Vulkan计算管线）：管理材质/灯光SSBO、UV/纹理数组、TLAS/BLAS绑定、
// HDR累积、主射线G-buffer（法线+粗糙度+材质ID/线性viewZ/2.5D运动向量/albedo）、
// NRD噪声输入（主命中按概率性lobe选择拆分diffuse/specular radiance+hitT，自发光/天空解耦）、
// À-Trous降噪管线与GPU计时；逐帧追加蒙特卡洛样本（NEE+Russian Roulette）。
#include "pch.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/ray_tracing/bvh.h"
#include "graphics/ray_tracing/frame.h"
#include "graphics/ray_tracing/gbuffer.h"
#include "graphics/ray_tracing/nrd.h"
#include "graphics/ray_tracing/dlss_rr.h"
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "graphics/vk.h"
#include "resources/texture.h"
#include "utils/paths.h"

#include <climits>
#include <cstring>
#include <iomanip>

// stb_image_resize2实现放在独立编译单元stb_image_resize_impl.cpp（-O2），
// 避免Debug构建下其内部未优化导致4K贴图缩放耗时数百毫秒。
#include "stb/stb_image_resize2.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kGroupSize = 8;        // 与rt_path_trace.slang/rt_denoise.slang的local_size一致
constexpr int kMaxSamplesPerFrame = 32;
constexpr int kMaxDenoisePasses = 5;
constexpr int kTextureArrayMaxSize = 1024; // 纹理数组每层边长上限（超过48层时降到512节省显存）
constexpr int kTextureArrayHighLayerThreshold = 48;
constexpr int kTextureArrayLowSize = 512;

const std::string kPathTraceSpv = Paths::ResourcePath("shaders/compute/rt_path_trace.comp.spv");
// 硬件光追变体（-DHW_RT=1）：同一源码，求交改走VK_KHR_ray_query（RT Core遍历GPU构建的BLAS/TLAS）
const std::string kPathTraceHwSpv = Paths::ResourcePath("shaders/compute/rt_path_trace_hw.comp.spv");
const std::string kDenoiseSpv = Paths::ResourcePath("shaders/compute/rt_denoise.comp.spv");
const std::string kNrdCompositeSpv = Paths::ResourcePath("shaders/compute/rt_nrd_composite.comp.spv");
const std::string kExposureSpv = Paths::ResourcePath("shaders/compute/rt_exposure.comp.spv");
constexpr int kExposureGrid = 64;                                  // 自动曝光采样网格64x64
constexpr int kExposureSampleCount = kExposureGrid * kExposureGrid; // 4096个log2亮度样本
constexpr float kExposureAdaptTau = 0.35f;                         // 自动曝光适应时间常数（秒）
constexpr float kExposureInitialLum = 0.18f;                       // 样本缓冲初值（中性灰，避免首帧曝光跳变）

// 与着色器内GpuMaterial的std430布局一致（vec3+float/uint各占16字节槽位）
static_assert(sizeof(RTMaterial) == 128, "RTMaterial 大小必须与着色器 GpuMaterial (128 字节) 一致");
static_assert(sizeof(RTLight) == 112, "RTLight 大小必须与着色器 GpuLight (112 字节) 一致");
static_assert(sizeof(RTVec2) == 8, "RTVec2 大小必须与着色器 vec2 数组步长一致");
static_assert(sizeof(RTInstance) == 16, "RTInstance 必须与着色器 uvec4 实例记录 (16 字节) 一致");

// 路径追踪UBO（404字节，偏移与rt_path_trace.comp.refl一致）
struct PtUbo {
    vec3 camPos;
    vec3 camRight;
    vec3 camUp;
    vec3 camFront;
    float tanHalfFovY;
    float aspect;
    float tMax;
    vec2 resolution;
    int sampleIndex;
    int samplesPerFrame;
    int maxDepth;
    int materialCount;
    int lightCount;
    int volumeCount;        // 参与介质体积数量（binding 27）
    int enableDirectLighting;
    int enableRR;
    int rrStartDepth;
    vec3 envSky;
    vec3 envGround;
    vec2 jitter;            // 帧级子像素抖动（像素，相对像素中心，[-0.5,0.5]）
    vec2 jitterPrev;        // 上一帧子像素抖动
    float denoisingRange;   // 去噪范围（相机远平面；天空viewZ为-2*denoisingRange）
    mat4 worldToView;       // 当前帧非抖动world->view
    mat4 worldToViewPrev;   // 上一帧非抖动world->view
    mat4 worldToClip;       // 当前帧非抖动world->clip
    mat4 worldToClipPrev;   // 上一帧非抖动world->clip
    uint32_t frameIndex;    // 单调递增渲染帧号（NRD frameIndex+lobe选择的逐帧Weyl抖动）
    uint32_t reprojectAccum; // 1=按逐像素运动向量重投影上一帧累积历史（动画/刚体几何更新且相机静止）
};
static_assert(sizeof(PtUbo) == 412, "PtUbo 大小必须与 rt_path_trace 反射 (412 字节) 一致");

// 降噪UBO（32字节，偏移与rt_denoise.comp.refl一致）
struct DenoiseUbo {
    vec2 resolution;
    float sampleCount;
    int firstPass;
    int stepSize;
    float strength;      // À-Trous边缘容差
    int lastPass;        // 1=最后一遍，与原始累积按blend混合
    float blend;         // 降噪强度0=无降噪→1=完全降噪
};
static_assert(sizeof(DenoiseUbo) == 32, "DenoiseUbo 大小必须与 rt_denoise 反射 (32 字节) 一致");

// NRD合成参数UBO（16字节：vec4.blend.x=降噪强度）
struct CompositeUbo {
    vec4 blend;
};
static_assert(sizeof(CompositeUbo) == 16, "CompositeUbo 大小必须与 rt_nrd_composite 反射 (16 字节) 一致");

// 自动曝光采样参数UBO（16字节，与rt_exposure反射一致）
struct ExposureUbo {
    float scale;   // 累积模式下1/样本数，其余为1
    float width;
    float height;
    float pad;
};
static_assert(sizeof(ExposureUbo) == 16, "ExposureUbo 大小必须与 rt_exposure 反射 (16 字节) 一致");

struct PathTracerState {
    VK::ComputePipeline compute{};
    VK::ComputePipeline computeHw{};       // 硬件光追变体（设备支持且开启“硬件加速”时使用）
    VK::ComputePipeline denoise{};
    VK::ComputePipeline nrdComposite{};    // NRD输出合成（diff/spec YCoCg解码+albedo重调制+emission叠加）
    VK::ComputePipeline exposurePipe{};    // 自动曝光亮度采样（HDR→64x64log2亮度SSBO）
    VkDescriptorSet ptSet = VK_NULL_HANDLE;
    // 降噪每一遍使用独立描述符集（同一命令缓冲内所有调度在提交后执行，
    // 若共用同一set会全部读取最后一次写入的绑定，导致ping-pong错误）
    VkDescriptorSet denoiseSets[kMaxDenoisePasses] = {};
    VkDescriptorSet nrdCompSet = VK_NULL_HANDLE;
    VkDescriptorSet exposureSet = VK_NULL_HANDLE;

    VK::ImgHandle accumImgs[2] = {0, 0};   // rgba32f HDR累积双缓冲（rgb=辐射度总和,a=样本数；当前/上一帧）
    VK::ImgHandle accumMeta[2] = {0, 0};   // r32f主命中视图空间Z元数据双缓冲（天空哨兵；动画重投影遮挡校验）
    int accumIndex = 0;                    // 当前帧写入的累积缓冲下标（1-accumIndex为上一帧）
    // 主射线G-buffer（布局见graphics/ray_tracing/gbuffer.h，每帧覆写）
    VK::ImgHandle gbufNormalRoughness = 0; // G0:R10G10B10A2_UNORM法线/线性粗糙度/材质ID（NRD兼容编码）
    VK::ImgHandle gbufViewZ = 0;           // G1:R32F线性viewZ（天空-2*denoisingRange）
    VK::ImgHandle gbufMotion = 0;          // G2:RGBA16F屏幕空间运动向量（像素MV+viewZ差；后处理运动模糊用）
    VK::ImgHandle gbufNrdMotion = 0;       // NRD专用RGBA16F世界空间运动向量（Xprev-X；静态几何为0）
    VK::ImgHandle gbufAlbedo = 0;          // G3:RGBA16F线性albedo+主命中掩码
    // NRD噪声输入（每帧首样本覆写；布局见graphics/ray_tracing/gbuffer.h）
    VK::ImgHandle nrdDiffuse = 0;          // RGBA16F:YCoCg(漫反射辐射度)+归一化hitT（未选中写0）
    VK::ImgHandle nrdSpecular = 0;         // RGBA16F:YCoCg(镜面辐射度)+归一化hitT（未选中写0）
    VK::ImgHandle nrdEmission = 0;         // RGBA16F:主命中自发光/天空辐射度+命中标记（与降噪解耦）
    VK::ImgHandle nrdOutDiff = 0;          // RGBA16F:NRD漫反射输出（YCoCg+occlusion）
    VK::ImgHandle nrdOutSpec = 0;          // RGBA16F:NRD镜面输出（YCoCg+occlusion）
    VK::ImgHandle nrdCompositeImg = 0;        // RGBA32F:NRD合成结果（线性辐射度，供PresentAccumulation）
    VK::ImgHandle denoiseImg[2] = {0, 0};  // À-Trous ping-pong输出图像
    // DLSS Ray Reconstruction引导/输入/输出（每帧由路径追踪写入，格式见rt_path_trace.slang）
    VK::ImgHandle dlssColorIn = 0;         // RGBA16F当前帧线性HDR辐射度
    VK::ImgHandle dlssDiffuseAlbedo = 0;   // RGBA16F漫反射反照率（线性）
    VK::ImgHandle dlssSpecularAlbedo = 0;  // RGBA16F镜面反照率（线性）
    VK::ImgHandle dlssNormalRoughness = 0; // RGBA16F法线rgb +粗糙度a
    VK::ImgHandle dlssDepth = 0;           // R32F正view-space线性深度（天空65504）
    VK::ImgHandle dlssMotion = 0;          // RG16F像素运动向量
    VK::ImgHandle dlssSpecHitDist = 0;     // R32F镜面首段命中距离
    VK::ImgHandle dlssOutput = 0;          // RGBA16F DLSS RR输出（线性HDR，供曝光/呈现采样）
    bool dlssHistoryActive = false;        // 上一渲染帧DLSS RR是否实际评估成功（历史连续性）
    bool dlssFailLogged = false;           // 评估失败日志只打印一次
    bool nrdHistoryActive = false;         // 上一渲染帧NRD是否实际运行（用于决定本帧是否需要重启历史）
    bool nrdInitLogged = false;            // NRD初始化失败日志只打印一次
    bool nrdDenoiseFailLogged = false;     // NRD记录失败日志只打印一次
    bool gbufLogged = false;               // G-buffer资源摘要（调试日志只打印一次）

    VK::BufHandle materialBuf = 0;         // RTMaterial数组
    VK::BufHandle lightBuf = 0;            // RTLight数组（空灯光时退化为1个哑元）
    VK::BufHandle volumeBuf = 0;           // RTVolume数组（参与介质体积；无体积时退化为1个哑元）
    VK::BufHandle instanceMotionBuf = 0;   // 动态实例运动矩阵（每实例4×vec4=64B：prevFromCur，列主序）
    bool motionWasTransition = false;      // 上一帧绑定的是快照切换矩阵（下一帧需恢复单位阵）
    // 硬件光追加速结构（GPU构建BLAS/TLAS）与状态
    VK::AccelHandle hwGeometryAccel = 0;      // 当前场景TLAS/BLAS句柄
    uint64_t hwAccelGeneration = 0;        // hwGeometryAccel对应的TLAS代际
    uint64_t hwBuildFailedGeneration = 0;  // 构建失败的代际（避免同快照每帧重试）
    VK::AccelHandle hwDummyAccel = 0;      // 占位加速结构（binding 19在软件模式下也需有效描述符）
    bool lastHwAcceleration = false;       // 上一帧的硬件加速开关（切换时重置累积与历史）
    bool hwPipelineFailed = false;         // 硬件光追内核创建失败（仅记录一次日志）
    VK::BufHandle ptUbo = 0;               // 路径追踪UBO
    VK::BufHandle denoiseUbos[kMaxDenoisePasses] = {}; // 降噪UBO（每遍独立缓冲，避免同一命令缓冲内互相覆盖）
    VK::BufHandle exposureSamplesBuf = 0;  // 自动曝光log2亮度样本（主机可见一致性内存，CPU回读上一帧）
    VK::BufHandle exposureUbo = 0;         // 自动曝光采样参数UBO
    VK::BufHandle nrdCompositeUbo = 0;     // NRD合成参数UBO（降噪强度blend）
    VK::ArrHandle texArray = 0;            // sampler2DArray漫反射纹理数组（层0白色兜底）
    int texArraySize = 0;

    int width = 0, height = 0;
    uint32_t sampleCount = 0;
    uint64_t materialHash = 0;
    size_t materialCount = 0;
    uint64_t lightHash = 0;
    uint32_t lightCount = 0;
    uint64_t volumeHash = 0;
    uint32_t volumeCount = 0;
    uint64_t textureHash = 0;
    uint32_t textureLayers = 0;

    // 上次渲染的几何/相机/参数快照：任一变化即清空累积
    uint64_t lastTlasGeneration = 0;
    size_t lastInstanceCount = 0;
    size_t lastTriangleCount = 0;
    vec3 lastCamPos{0.0f};
    vec3 lastCamFront{0.0f};
    vec3 lastCamUp{0.0f};
    vec3 lastCamRight{0.0f};
    float lastZoom = 0.0f;
    float lastTMax = 0.0f;
    int lastMaxDepth = 0;
    bool lastDirectLighting = true;
    bool lastRussianRoulette = true;
    int lastRRStartDepth = 2;
    vec3 lastEnvSky{0.0f};
    vec3 lastEnvGround{0.0f};
    bool hasSnapshot = false;

    bool initFailed = false;
    int logFrame = 0;
    PathTracerStats stats;
    // 自动曝光状态（CPU侧）：对上一帧样本得到的log2曝光系数做指数平滑适应
    bool autoExposureValid = false;
    float autoExposureLog2 = 0.0f;
};

PathTracerState g;

bool SameVec3(const vec3& a, const vec3& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

uint64_t HashBytes(uint64_t hash, const void* data, size_t byteCount) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < byteCount; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

uint64_t HashMaterials(const std::vector<RTMaterial>& materials, float specularScale) {
    uint64_t hash = 1469598103934665603ull; // FNV-1a 64-bit
    hash = HashBytes(hash, &specularScale, sizeof(specularScale));
    return HashBytes(hash, materials.data(), materials.size() * sizeof(RTMaterial));
}

uint64_t HashLights(const std::vector<RTLight>& lights) {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = lights.size();
    hash = HashBytes(hash, &count, sizeof(count));
    if (!lights.empty()) hash = HashBytes(hash, lights.data(), lights.size() * sizeof(RTLight));
    return hash;
}

uint64_t HashVolumes(const std::vector<RTVolume>& volumes) {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = volumes.size();
    hash = HashBytes(hash, &count, sizeof(count));
    if (!volumes.empty()) hash = HashBytes(hash, volumes.data(), volumes.size() * sizeof(RTVolume));
    return hash;
}

// 材质/灯光纹理等变化检测：纹理句柄或有效状态变化时触发重建（加载完成后的首次可用也会触发）
uint64_t HashTextures(const std::vector<TexturePtr>& textures) {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = textures.size();
    hash = HashBytes(hash, &count, sizeof(count));
    for (const TexturePtr& tex : textures) {
        uint64_t id = tex ? static_cast<uint64_t>(tex->ID.load()) : 0;
        uint64_t valid = tex ? static_cast<uint64_t>(tex->m_Valid.load()) : 0;
        uint64_t version = tex ? static_cast<uint64_t>(tex->ContentVersion.load()) : 0;
        hash = HashBytes(hash, &id, sizeof(id));
        hash = HashBytes(hash, &valid, sizeof(valid));
        hash = HashBytes(hash, &version, sizeof(version));
    }
    return hash;
}

void UploadMaterials(const std::vector<RTMaterial>& materials, float specularScale) {
    if (materials.empty()) {
        if (g.materialBuf) { VK::DestroyBuffer(g.materialBuf); g.materialBuf = 0; }
        return;
    }
    // 外观调校：把材质specular高光按倍率缩放后再上传（仅影响路径追踪，不改场景原始材质）。
    // 缺省材质specular=0.5/shininess=32的Phong峰值约为漫反射BRDF的8倍，聚光下
    // 会在皮肤/头发/草地上形成一整层白色油亮高光；缩放后高光更克制、漫反射本色更突出。
    std::vector<RTMaterial> scaled = materials;
    const float s = std::clamp(specularScale, 0.0f, 4.0f);
    for (RTMaterial& m : scaled) m.specular *= s;
    const size_t bytes = scaled.size() * sizeof(RTMaterial);
    if (g.materialBuf && VK::GetBufferSize(g.materialBuf) >= bytes) {
        VK::UpdateBuffer(g.materialBuf, scaled.data(), bytes);
    } else {
        if (g.materialBuf) VK::DestroyBuffer(g.materialBuf);
        g.materialBuf = VK::CreateStorageBuffer(scaled.data(), bytes);
    }
}

void UploadLights(const std::vector<RTLight>& lights) {
    alignas(16) RTLight dummy{};
    const size_t count = lights.empty() ? 1 : lights.size();
    const size_t bytes = count * sizeof(RTLight);
    const void* src = lights.empty() ? static_cast<const void*>(&dummy) : static_cast<const void*>(lights.data());
    if (g.lightBuf && VK::GetBufferSize(g.lightBuf) >= bytes) {
        VK::UpdateBuffer(g.lightBuf, src, bytes);
    } else {
        if (g.lightBuf) VK::DestroyBuffer(g.lightBuf);
        g.lightBuf = VK::CreateStorageBuffer(src, bytes);
    }
    g.lightCount = static_cast<uint32_t>(lights.size());
}

void UploadVolumes(const std::vector<RTVolume>& volumes) {
    alignas(16) RTVolume dummy{};
    const size_t count = volumes.empty() ? 1 : volumes.size();
    const size_t bytes = count * sizeof(RTVolume);
    const void* src = volumes.empty() ? static_cast<const void*>(&dummy) : static_cast<const void*>(volumes.data());
    if (g.volumeBuf && VK::GetBufferSize(g.volumeBuf) >= bytes) {
        VK::UpdateBuffer(g.volumeBuf, src, bytes);
    } else {
        if (g.volumeBuf) VK::DestroyBuffer(g.volumeBuf);
        g.volumeBuf = VK::CreateStorageBuffer(src, bytes);
    }
    g.volumeCount = static_cast<uint32_t>(volumes.size());
}

// 纹理数组层内容缓存：同一贴图（文件按路径、纯色按对象+内容版本）只做一次
// 缩放+sRGB->线性转换；场景切换/增删预制体/改色时只重建变化的层，避免整张数组重新处理耗时近秒。
struct LayerCacheEntry {
    std::vector<uint8_t> bytes;
    uint64_t version = ~0ull;
    uint32_t texId = 0;
    int size = 0;
};
static std::unordered_map<std::string, LayerCacheEntry> s_layerCache;

struct GpuArrayState {
    VK::ArrHandle arr = 0;
    int size = 0;
    uint32_t layers = 0;
    std::vector<std::pair<std::string, uint64_t>> layerKeys; // 每层上次上传的缓存键与内容版本
};
static GpuArrayState s_gpuArray;

// 纹理数组分帧更新状态（见StepTextureArrayUpdate）：大模型导入/卸载时避免一次性重建/上传整张数组卡死主线程
struct TexArrayUpdateState {
    bool active = false;
    uint64_t targetHash = 0;
    int size = 0;
    uint32_t layers = 0;
    bool layoutChange = false;
    VK::ArrHandle newArr = 0;          // 布局切换时正在填充的新数组（完成后原子替换g.texArray）
    std::vector<uint8_t> newArrUploaded; // 新数组各层是否已上传（白底初始化，只标记有效贴图层）
    float progress = 0.0f;
};
static TexArrayUpdateState s_texUpd;

void AbortTextureUpdateState() {
    if (s_texUpd.newArr) {
        VK::DestroyTextureArray(s_texUpd.newArr);
        s_texUpd.newArr = 0;
    }
    s_texUpd = TexArrayUpdateState{};
}

void DestroyTextureArray() {
    AbortTextureUpdateState();
    if (g.texArray) {
        VK::DestroyTextureArray(g.texArray);
        g.texArray = 0;
    }
    g.texArraySize = 0;
    g.textureLayers = 0;
    g.textureHash = 0;
    s_gpuArray = GpuArrayState{};
}

// 构建漫反射纹理数组：层0白色兜底，其余层按材质表diffuseTexture索引一一对应。
// RGB做sRGB->线性解码（alpha保留原始值用于裁剪），尺寸统一缩放到固定边长以支持sampler2DArray。
// 纹理数组的缩放/线性化是加载与编辑时的CPU热点：仅对该段开启O2，避免Debug构建下逐像素循环过慢
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize("O2")
#endif
static const unsigned char* SrgbToLinearLut() {
    static unsigned char lut[256];
    static bool built = false;
    if (!built) {
        for (int i = 0; i < 256; ++i) {
            const double lin = std::pow(static_cast<double>(i) / 255.0, 2.2) * 255.0;
            lut[i] = static_cast<unsigned char>(std::lround(std::clamp(lin, 0.0, 255.0)));
        }
        built = true;
    }
    return lut;
}

static std::string LayerCacheKey(const TexturePtr& tex, int size) {
    const bool solid = tex->Path == "procedural_solid" || tex->Path.empty();
    return (solid ? "mem:" + std::to_string(reinterpret_cast<uintptr_t>(tex.get()))
                  : "file:" + tex->Path) + ":" + std::to_string(size) + (tex->LinearData ? ":lin" : ":srgb");
}

static bool BuildLayerBytes(const TexturePtr& tex, int size, std::vector<uint8_t>& out) {
    const unsigned char* lut = SrgbToLinearLut();
    const size_t layerBytes = static_cast<size_t>(size) * static_cast<size_t>(size) * 4;
    out.assign(layerBytes, 0);
    const VK::TexHandle id = tex->ID.load();
    const uint8_t* src = nullptr;
    int srcW = 0, srcH = 0;
    size_t srcBytes = 0;
    if (id == 0 || !VK::GetTextureCPUPtr(id, &src, srcW, srcH, srcBytes)) return false;
    if (!src || srcW <= 0 || srcH <= 0 ||
        static_cast<size_t>(srcW) * static_cast<size_t>(srcH) * 4 > srcBytes) return false;

    const size_t pixelCount = static_cast<size_t>(size) * static_cast<size_t>(size);
    if (srcW == 1 && srcH == 1) {
        // 纯色贴图（预制体基础颜色）：颜色贴图线性化1个像素并铺满整层；数据贴图保持原始值
        const uint8_t px[4] = {tex->LinearData ? src[0] : lut[src[0]], tex->LinearData ? src[1] : lut[src[1]],
                               tex->LinearData ? src[2] : lut[src[2]], src[3]};
        uint32_t packed = 0;
        std::memcpy(&packed, px, 4);
        uint32_t* dst = reinterpret_cast<uint32_t*>(out.data());
        for (size_t i = 0; i < pixelCount; ++i) dst[i] = packed;
        return true;
    }
    if (srcW == size && srcH == size) {
        std::memcpy(out.data(), src, layerBytes);
    } else if (!stbir_resize_uint8_linear(src, srcW, srcH, 0,
                                          out.data(), size, size, 0, STBIR_RGBA)) {
        return false;
    }
    // 颜色贴图线性化RGB（alpha不动，供alpha裁剪）；法线/粗糙度/透明度/遮蔽等数据贴图保留原始字节
    if (!tex->LinearData) {
        uint8_t* p = out.data();
        for (size_t i = 0; i < pixelCount; ++i, p += 4) {
            p[0] = lut[p[0]];
            p[1] = lut[p[1]];
            p[2] = lut[p[2]];
        }
    }
    return true;
}

struct TexStepResult {
    bool done = false;      // 本次调用完成了目标纹理集合的更新（GPU数组已与目标一致）
    bool canRender = false; // 本帧能否继续执行路径追踪（布局切换未完成前旧数组层数与新材质不一致，必须跳过）
};

// 分帧推进漫反射纹理数组更新：每帧只做有限数量的层缓存构建（缩放+sRGB线性化）与分批GPU上传。
//  - 布局不变（层数/尺寸一致）：只增量上传内容变化的层，期间可继续使用旧层内容渲染；
//  - 布局变化（层数/尺寸变化/首次创建）：新建白底数组，按层分批上传，全部完成后才替换旧数组。
static TexStepResult StepTextureArrayUpdate(const std::vector<TexturePtr>& textures, uint64_t targetHash, double budgetMs) {
    const auto t0 = Clock::now();
    auto elapsedMs = [&]() {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    };
    const int size = (textures.size() > kTextureArrayHighLayerThreshold) ? kTextureArrayLowSize : kTextureArrayMaxSize;
    const uint32_t layerCount = static_cast<uint32_t>(textures.size() + 1);
    const size_t layerBytes = static_cast<size_t>(size) * static_cast<size_t>(size) * 4;
    const string whiteKey = "white:" + std::to_string(size);

    if (!s_texUpd.active || s_texUpd.targetHash != targetHash) {
        AbortTextureUpdateState();
        s_texUpd.active = true;
        s_texUpd.targetHash = targetHash;
    }

    // 白色兜底缓存（层0与无效/未就绪贴图的层）
    {
        auto wit = s_layerCache.find(whiteKey);
        if (wit == s_layerCache.end() || wit->second.size != size || wit->second.bytes.size() != layerBytes) {
            LayerCacheEntry we;
            we.bytes.assign(layerBytes, 255);
            we.version = 0;
            we.texId = 0;
            we.size = size;
            s_layerCache[whiteKey] = std::move(we);
        }
    }

    struct LayerDesired {
        std::string key = "";
        uint64_t version = 0;
        uint32_t texId = 0;
        bool valid = false; // true=真实贴图；false=白色兜底
    };
    std::vector<LayerDesired> desired(layerCount);
    desired[0] = {whiteKey, 0, 0, false};
    std::unordered_set<std::string> liveKeys;
    liveKeys.insert(whiteKey);
    auto cacheEntryMatches = [&](const LayerDesired& d) -> bool {
        if (!d.valid) return true;
        auto it = s_layerCache.find(d.key);
        return it != s_layerCache.end() && it->second.size == size &&
               it->second.bytes.size() == layerBytes && it->second.version == d.version &&
               it->second.texId == d.texId;
    };

    // 每帧最多为有限数量的未缓存层做CPU预处理（大贴图缩放/线性化单层也可能耗时数十毫秒）
    constexpr int kMaxLayerBuildsPerStep = 4;
    int builtLayers = 0;
    size_t validLayerCount = 0;
    size_t cachedValidCount = 0;
    for (size_t i = 0; i < textures.size(); ++i) {
        const TexturePtr& tex = textures[i];
        const uint32_t layer = static_cast<uint32_t>(i + 1);
        if (!tex || !tex->m_Valid.load() || tex->State.load() != Texture::LoadState::Ready ||
            tex->ID.load() == 0) {
            desired[layer] = {whiteKey, 0, 0, false};
            continue;
        }
        LayerDesired d;
        d.key = LayerCacheKey(tex, size);
        d.version = tex->ContentVersion.load(std::memory_order_acquire);
        d.texId = tex->ID.load();
        d.valid = true;
        liveKeys.insert(d.key);
        ++validLayerCount;
        if (!cacheEntryMatches(d)) {
            const bool withinBudget = builtLayers == 0 || elapsedMs() < budgetMs;
            if (builtLayers < kMaxLayerBuildsPerStep && withinBudget) {
                std::vector<uint8_t> bytes;
                if (BuildLayerBytes(tex, size, bytes)) {
                    LayerCacheEntry e;
                    e.bytes = std::move(bytes);
                    e.version = d.version;
                    e.texId = d.texId;
                    e.size = size;
                    s_layerCache[d.key] = std::move(e);
                } else {
                    if (DEBUG_INFO_LV > 0) {
                        std::cerr << "[RT] 纹理数组: 读取失败，层 " << layer << " 使用白色兜底: "
                                  << tex->Path << std::endl;
                    }
                    d = {whiteKey, 0, 0, false};
                    --validLayerCount; // 构建失败的层退回白色兜底，不计入有效层（避免进度永远到不了100%）
                }
                ++builtLayers;
            }
        }
        desired[layer] = std::move(d);
        if (desired[layer].valid && cacheEntryMatches(desired[layer])) ++cachedValidCount;
    }

    // 清理已消失的纯色贴图缓存条目（指针可能被复用）；文件贴图按路径保留加速跨场景重载
    for (auto it = s_layerCache.begin(); it != s_layerCache.end(); ) {
        if (it->first.rfind("mem:", 0) == 0 && !liveKeys.count(it->first)) it = s_layerCache.erase(it);
        else ++it;
    }
    // 控制缓存上限（每层约4MB）：超过64层时淘汰当前未使用的条目
    if (s_layerCache.size() > 64) {
        for (auto it = s_layerCache.begin(); it != s_layerCache.end() && s_layerCache.size() > 64; ) {
            if (!liveKeys.count(it->first)) it = s_layerCache.erase(it);
            else ++it;
        }
    }

    const float cacheFrac = validLayerCount > 0
        ? static_cast<float>(cachedValidCount) / static_cast<float>(validLayerCount) : 1.0f;
    constexpr size_t kMaxUploadBytesPerBatch = 16ull * 1024 * 1024;
    constexpr size_t kMaxLayersPerBatch = 16;

    const bool layoutSame = g.texArray != 0 && s_gpuArray.arr == g.texArray &&
                            s_gpuArray.size == size && s_gpuArray.layers == layerCount &&
                            s_gpuArray.layerKeys.size() == layerCount;
    if (!layoutSame) {
        // ---- 层数/尺寸变化或首次创建：在新数组上分帧填充，全部完成后再替换 ----
        if (s_texUpd.newArr != 0 && (s_texUpd.size != size || s_texUpd.layers != layerCount)) {
            VK::DestroyTextureArray(s_texUpd.newArr);
            s_texUpd.newArr = 0;
        }
        if (s_texUpd.newArr == 0) {
            VK::ArrHandle arr = VK::CreateTextureArrayBlank(size, size, layerCount);
            if (arr == 0) {
                std::cerr << "[RT] 纹理数组创建失败: " << size << "x" << size << " x " << layerCount << " 层" << std::endl;
                s_texUpd.active = false;
                s_texUpd.progress = 0.0f;
                g.textureHash = targetHash; // 避免每帧重复重试同一失败目标
                return {true, g.texArray != 0};
            }
            s_texUpd.newArr = arr;
            s_texUpd.size = size;
            s_texUpd.layers = layerCount;
            s_texUpd.layoutChange = true;
            s_texUpd.newArrUploaded.assign(layerCount, 0);
            s_texUpd.newArrUploaded[0] = 1; // 白底即层0（以及所有白色兜底层）的内容
        }
        std::vector<uint32_t> todo;
        for (uint32_t layer = 1; layer < layerCount; ++layer) {
            const LayerDesired& d = desired[layer];
            if (!d.valid) continue; // 白底数组已为白色，无需上传
            if (s_texUpd.newArrUploaded[layer]) continue;
            if (cacheEntryMatches(d)) todo.push_back(layer);
        }
        size_t idx = 0;
        size_t uploadedBatches = 0;
        while (idx < todo.size()) {
            if (uploadedBatches > 0 && elapsedMs() >= budgetMs) break;
            std::vector<uint32_t> batch;
            std::vector<const uint8_t*> ptrs;
            size_t batchBytes = 0;
            while (idx < todo.size() && batch.size() < kMaxLayersPerBatch &&
                   (batch.empty() || batchBytes + layerBytes <= kMaxUploadBytesPerBatch)) {
                const uint32_t layer = todo[idx++];
                auto cit = s_layerCache.find(desired[layer].key);
                if (cit == s_layerCache.end() || cit->second.bytes.size() != layerBytes) continue;
                batch.push_back(layer);
                ptrs.push_back(cit->second.bytes.data());
                batchBytes += layerBytes;
            }
            if (batch.empty()) break;
            VK::UpdateTextureArrayLayers(s_texUpd.newArr, batch.data(), ptrs.data(),
                                         static_cast<uint32_t>(batch.size()), size, size);
            for (uint32_t layer : batch) s_texUpd.newArrUploaded[layer] = 1;
            ++uploadedBatches;
        }
        size_t uploadedValidCount = 0;
        for (uint32_t layer = 1; layer < layerCount; ++layer) {
            if (desired[layer].valid && s_texUpd.newArrUploaded[layer]) ++uploadedValidCount;
        }
        const float uploadFrac = validLayerCount > 0
            ? static_cast<float>(uploadedValidCount) / static_cast<float>(validLayerCount) : 1.0f;
        s_texUpd.progress = std::clamp(0.5f * cacheFrac + 0.5f * uploadFrac, 0.0f, 1.0f);
        if (uploadedValidCount < validLayerCount) {
            return {false, false}; // 仍有层未缓存/未上传：跳过本帧追踪（由进度遮罩覆盖）
        }
        // 全部有效层已上传：原子替换旧数组
        VK::ArrHandle old = g.texArray;
        g.texArray = s_texUpd.newArr;
        s_texUpd.newArr = 0;
        g.texArraySize = size;
        g.textureLayers = layerCount;
        if (old) VK::DestroyTextureArray(old);
        s_gpuArray.arr = g.texArray;
        s_gpuArray.size = size;
        s_gpuArray.layers = layerCount;
        s_gpuArray.layerKeys.resize(layerCount);
        for (uint32_t layer = 0; layer < layerCount; ++layer) {
            s_gpuArray.layerKeys[layer] = {desired[layer].key, desired[layer].version};
        }
        s_texUpd.active = false;
        s_texUpd.layoutChange = false;
        s_texUpd.progress = 1.0f;
        if (DEBUG_INFO_LV > 0) {
            std::cout << "[RT] 纹理数组: 重建完成，层 " << layerCount << " (已加载 " << validLayerCount
                      << ", 白色兜底 " << (textures.size() - validLayerCount) << "), 每层 "
                      << size << "x" << size << " RGBA8 (RGB 线性化)" << std::endl;
        }
        return {true, true};
    }

    // ---- 布局不变：仅增量上传内容变化的层（旧层内容仍可安全渲染，无需暂停追踪）----
    std::vector<uint32_t> todo;
    for (uint32_t layer = 0; layer < layerCount; ++layer) {
        const LayerDesired& d = desired[layer];
        const auto& cur = s_gpuArray.layerKeys[layer];
        if (cur.first == d.key && cur.second == d.version) continue;
        if (cacheEntryMatches(d)) todo.push_back(layer);
    }
    size_t idx = 0;
    size_t uploadedBatches = 0;
    while (idx < todo.size()) {
        if (uploadedBatches > 0 && elapsedMs() >= budgetMs) break;
        std::vector<uint32_t> batch;
        std::vector<const uint8_t*> ptrs;
        size_t batchBytes = 0;
        while (idx < todo.size() && batch.size() < kMaxLayersPerBatch &&
               (batch.empty() || batchBytes + layerBytes <= kMaxUploadBytesPerBatch)) {
            const uint32_t layer = todo[idx++];
            auto cit = s_layerCache.find(desired[layer].key);
            if (cit == s_layerCache.end() || cit->second.bytes.size() != layerBytes) continue;
            batch.push_back(layer);
            ptrs.push_back(cit->second.bytes.data());
            batchBytes += layerBytes;
        }
        if (batch.empty()) break;
        VK::UpdateTextureArrayLayers(g.texArray, batch.data(), ptrs.data(),
                                     static_cast<uint32_t>(batch.size()), size, size);
        for (uint32_t layer : batch) {
            s_gpuArray.layerKeys[layer] = {desired[layer].key, desired[layer].version};
        }
        ++uploadedBatches;
    }
    bool allUploaded = true;
    size_t uploadedValidCount = 0;
    for (uint32_t layer = 0; layer < layerCount; ++layer) {
        const LayerDesired& d = desired[layer];
        const auto& cur = s_gpuArray.layerKeys[layer];
        const bool same = (cur.first == d.key && cur.second == d.version);
        if (!same) allUploaded = false;
        if (d.valid && same) ++uploadedValidCount;
    }
    const float uploadFrac = validLayerCount > 0
        ? static_cast<float>(uploadedValidCount) / static_cast<float>(validLayerCount) : 1.0f;
    s_texUpd.progress = std::clamp(0.5f * cacheFrac + 0.5f * uploadFrac, 0.0f, 1.0f);
    if (allUploaded) {
        g.texArraySize = size;
        g.textureLayers = layerCount;
        s_texUpd.active = false;
        s_texUpd.progress = 1.0f;
        if (DEBUG_INFO_LV > 1) {
            std::cout << "[RT] 纹理数组增量更新完成: 层 " << layerCount << " (已加载 " << validLayerCount << ")"
                      << ", 每层 " << size << "x" << size << std::endl;
        }
        return {true, true};
    }
    return {false, g.texArray != 0};
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

void DestroyResources() {
    auto delImg = [](VK::ImgHandle& img) {
        if (img) { VK::DestroyFloatImage(img); img = 0; }
    };
    delImg(g.accumImgs[0]);
    delImg(g.accumImgs[1]);
    delImg(g.accumMeta[0]);
    delImg(g.accumMeta[1]);
    delImg(g.gbufNormalRoughness);
    delImg(g.gbufViewZ);
    delImg(g.gbufMotion);
    delImg(g.gbufNrdMotion);
    delImg(g.gbufAlbedo);
    delImg(g.nrdDiffuse);
    delImg(g.nrdSpecular);
    delImg(g.nrdEmission);
    delImg(g.nrdOutDiff);
    delImg(g.nrdOutSpec);
    delImg(g.nrdCompositeImg);
    delImg(g.denoiseImg[0]);
    delImg(g.denoiseImg[1]);
    delImg(g.dlssColorIn);
    delImg(g.dlssDiffuseAlbedo);
    delImg(g.dlssSpecularAlbedo);
    delImg(g.dlssNormalRoughness);
    delImg(g.dlssDepth);
    delImg(g.dlssMotion);
    delImg(g.dlssSpecHitDist);
    delImg(g.dlssOutput);
    g.width = 0;
    g.height = 0;
    g.sampleCount = 0;
    g.accumIndex = 0;
    g.nrdHistoryActive = false;
    g.dlssHistoryActive = false;
    g.dlssFailLogged = false;
    g.gbufLogged = false;
    g.hasSnapshot = false;
    g.autoExposureValid = false;
}

void EnsureResources(int width, int height) {
    if (g.initFailed || !VK::IsReady()) return;

    if (g.compute.pipeline == VK_NULL_HANDLE) {
        g.compute = VK::CreateComputePipeline("pt", kPathTraceSpv.c_str());
        if (g.compute.pipeline == VK_NULL_HANDLE) {
            std::cerr << "[RT] 路径追踪计算管线创建失败，路径追踪视图不可用" << std::endl;
        }
    }
    // 硬件光追内核（仅设备支持VK_KHR_acceleration_structure + VK_KHR_ray_query时尝试创建）
    if (VK::SupportsRayTracing() && g.computeHw.pipeline == VK_NULL_HANDLE && !g.hwPipelineFailed) {
        g.computeHw = VK::CreateComputePipeline("pt", kPathTraceHwSpv.c_str());
        if (g.computeHw.pipeline == VK_NULL_HANDLE) {
            g.hwPipelineFailed = true;
            std::cerr << "[RT] 硬件光追路径追踪管线创建失败，将回退软件 BVH" << std::endl;
        } else if (DEBUG_INFO_LV > 0) {
            std::cout << "[RT] 硬件光追内核已就绪: rt_path_trace_hw.comp.spv" << std::endl;
        }
    }
    if (g.denoise.pipeline == VK_NULL_HANDLE) {
        g.denoise = VK::CreateComputePipeline("denoise", kDenoiseSpv.c_str());
        if (g.denoise.pipeline == VK_NULL_HANDLE) {
            std::cerr << "[RT] 路径追踪降噪计算管线创建失败，路径追踪视图不可用" << std::endl;
        }
    }
    if (g.nrdComposite.pipeline == VK_NULL_HANDLE) {
        g.nrdComposite = VK::CreateComputePipeline("nrdcomp", kNrdCompositeSpv.c_str());
        if (g.nrdComposite.pipeline == VK_NULL_HANDLE) {
            std::cerr << "[RT] NRD 合成计算管线创建失败，降噪将回退 À-Trous" << std::endl;
        }
    }
    if (g.exposurePipe.pipeline == VK_NULL_HANDLE) {
        g.exposurePipe = VK::CreateComputePipeline("exposure", kExposureSpv.c_str());
        if (g.exposurePipe.pipeline == VK_NULL_HANDLE) {
            std::cerr << "[RT] 自动曝光采样管线创建失败，自动曝光不可用（手动曝光正常）" << std::endl;
        }
    }
    if (g.compute.pipeline == VK_NULL_HANDLE || g.denoise.pipeline == VK_NULL_HANDLE) {
        g.initFailed = true;
        return;
    }

    if (g.ptSet == VK_NULL_HANDLE) g.ptSet = VK::AllocSet("pt", true);
    for (int i = 0; i < kMaxDenoisePasses; ++i) {
        if (g.denoiseSets[i] == VK_NULL_HANDLE) g.denoiseSets[i] = VK::AllocSet("denoise", true);
    }
    if (g.nrdCompSet == VK_NULL_HANDLE && g.nrdComposite.pipeline != VK_NULL_HANDLE) {
        g.nrdCompSet = VK::AllocSet("nrdcomp", true);
    }
    if (g.exposureSet == VK_NULL_HANDLE && g.exposurePipe.pipeline != VK_NULL_HANDLE) {
        g.exposureSet = VK::AllocSet("exposure", true);
    }
    bool setsOk = (g.ptSet != VK_NULL_HANDLE);
    for (int i = 0; i < kMaxDenoisePasses; ++i) setsOk = setsOk && (g.denoiseSets[i] != VK_NULL_HANDLE);
    if (!setsOk) {
        g.initFailed = true;
        return;
    }

    if (!g.ptUbo) g.ptUbo = VK::CreateUniformBuffer(sizeof(PtUbo));
    for (int i = 0; i < kMaxDenoisePasses; ++i) {
        if (!g.denoiseUbos[i]) g.denoiseUbos[i] = VK::CreateUniformBuffer(sizeof(DenoiseUbo));
    }
    if (!g.exposureUbo) g.exposureUbo = VK::CreateUniformBuffer(sizeof(ExposureUbo));
    if (!g.nrdCompositeUbo) g.nrdCompositeUbo = VK::CreateUniformBuffer(sizeof(CompositeUbo));
    if (!g.exposureSamplesBuf) {
        // 初值填log2(0.18)（中性灰）：首帧尚无GPU采样结果时读回等价于1x曝光，避免启动闪白/闪黑
        const std::vector<float> init(kExposureSampleCount, std::log2(kExposureInitialLum));
        g.exposureSamplesBuf = VK::CreateStorageBuffer(init.data(), init.size() * sizeof(float));
    }

    if (width != g.width || height != g.height || !g.accumImgs[0] || !g.accumImgs[1] ||
        !g.accumMeta[0] || !g.accumMeta[1] ||
        !g.gbufNormalRoughness || !g.gbufViewZ || !g.gbufMotion || !g.gbufNrdMotion || !g.gbufAlbedo ||
        !g.nrdDiffuse || !g.nrdSpecular || !g.nrdEmission ||
        !g.nrdOutDiff || !g.nrdOutSpec || !g.nrdCompositeImg ||
        !g.denoiseImg[0] || !g.denoiseImg[1] ||
        !g.dlssColorIn || !g.dlssDiffuseAlbedo || !g.dlssSpecularAlbedo ||
        !g.dlssNormalRoughness || !g.dlssDepth || !g.dlssMotion || !g.dlssSpecHitDist ||
        !g.dlssOutput) {
        // 分辨率变化：先释放按旧分辨率分配的NRD纹理池/管线与DLSS RR功能句柄（下次使用按新分辨率重建）
        if (width != g.width || height != g.height) {
            NrdDenoiser::Release();
            DlssRrDenoiser::ReleaseFeature();
        }
        DestroyResources();
        g.accumImgs[0] = VK::CreateFloatImage(width, height);
        g.accumImgs[1] = VK::CreateFloatImage(width, height);
        g.accumMeta[0] = VK::CreateStorageImage(width, height, VK_FORMAT_R32_SFLOAT);
        g.accumMeta[1] = VK::CreateStorageImage(width, height, VK_FORMAT_R32_SFLOAT);
        g.gbufNormalRoughness = VK::CreateStorageImage(width, height, kGBufNormalRoughnessFormat);
        g.gbufViewZ = VK::CreateStorageImage(width, height, kGBufViewZFormat);
        g.gbufMotion = VK::CreateStorageImage(width, height, kGBufMotionFormat);
        g.gbufNrdMotion = VK::CreateStorageImage(width, height, kGBufMotionFormat);
        g.gbufAlbedo = VK::CreateStorageImage(width, height, kGBufAlbedoFormat);
        g.nrdDiffuse = VK::CreateStorageImage(width, height, kNrdRadianceHitDistFormat);
        g.nrdSpecular = VK::CreateStorageImage(width, height, kNrdRadianceHitDistFormat);
        g.nrdEmission = VK::CreateStorageImage(width, height, kNrdEmissionFormat);
        g.nrdOutDiff = VK::CreateStorageImage(width, height, kNrdRadianceHitDistFormat);
        g.nrdOutSpec = VK::CreateStorageImage(width, height, kNrdRadianceHitDistFormat);
        g.nrdCompositeImg = VK::CreateFloatImage(width, height);
        g.denoiseImg[0] = VK::CreateFloatImage(width, height);
        g.denoiseImg[1] = VK::CreateFloatImage(width, height);
        // DLSS RR引导缓冲：输入（线性HDR/法线+粗糙度/线性深度/运动向量/镜面命中距离）与输出
        g.dlssColorIn = VK::CreateStorageImage(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
        g.dlssDiffuseAlbedo = VK::CreateStorageImage(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
        g.dlssSpecularAlbedo = VK::CreateStorageImage(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
        g.dlssNormalRoughness = VK::CreateStorageImage(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
        g.dlssDepth = VK::CreateStorageImage(width, height, VK_FORMAT_R32_SFLOAT);
        g.dlssMotion = VK::CreateStorageImage(width, height, VK_FORMAT_R16G16_SFLOAT);
        g.dlssSpecHitDist = VK::CreateStorageImage(width, height, VK_FORMAT_R32_SFLOAT);
        g.dlssOutput = VK::CreateStorageImage(width, height, VK_FORMAT_R16G16B16A16_SFLOAT);
        g.width = width;
        g.height = height;
        // 新分配的累积图像内容未定义，下一帧sampleIndex=0会重置（着色器以uSampleIndex==0清空）
        if (!g.accumImgs[0] || !g.accumImgs[1] || !g.accumMeta[0] || !g.accumMeta[1] ||
            !g.gbufNormalRoughness || !g.gbufViewZ || !g.gbufMotion || !g.gbufNrdMotion || !g.gbufAlbedo ||
            !g.nrdDiffuse || !g.nrdSpecular || !g.nrdEmission ||
            !g.nrdOutDiff || !g.nrdOutSpec || !g.nrdCompositeImg) {
            std::cerr << "[RT] 主射线 G-buffer / NRD 输入输出创建失败（需 storage image 支持："
                         "A2B10G10R10_UNORM_PACK32 / R32_SFLOAT / R16G16B16A16_SFLOAT），路径追踪不可用"
                      << std::endl;
            g.initFailed = true;
            return;
        }
        if (DEBUG_INFO_LV > 0 && !g.gbufLogged) {
            g.gbufLogged = true;
            const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
            std::cout << "[RT] G-buffer 创建: " << width << "x" << height
                      << " | G0 法线+粗糙度+材质ID A2B10G10R10_UNORM(" << pixels * 4 << " B)"
                      << ", G1 viewZ R32F(" << pixels * 4 << " B)"
                      << ", G2 MV RGBA16F 2.5D(" << pixels * 8 << " B)"
                      << ", G3 albedo+hit RGBA16F(" << pixels * 8 << " B)"
                      << " | NRD 输入: diffuse YCoCg+hitT RGBA16F(" << pixels * 8 << " B)"
                      << ", specular YCoCg+hitT RGBA16F(" << pixels * 8 << " B)"
                      << ", emission RGBA16F(" << pixels * 8 << " B)"
                      << " | 合计 " << pixels * 48 << " B" << std::endl;
        }
    }
}

} // namespace

PathTracerSettings& PathTracer::Settings() {
    static PathTracerSettings settings;
    return settings;
}

const PathTracerStats& PathTracer::Stats() {
    return g.stats;
}

VK::DisplaySetup PathTracer::MakeDisplaySetup() {
    const PathTracerSettings& s = Settings();
    VK::DisplaySetup d;
    d.exposure = std::clamp(s.exposure, 0.01f, 16.0f);
    d.toneMap = std::clamp(s.toneMapMode, 0, 2);
    d.saturation = std::clamp(s.saturation, 0.0f, 3.0f);
    d.contrast = std::clamp(s.contrast, 0.25f, 2.0f);
    d.bloomEnabled = s.bloomEnabled;
    d.bloomIntensity = std::clamp(s.bloomIntensity, 0.0f, 4.0f);
    d.bloomThreshold = std::clamp(s.bloomThreshold, 0.0f, 8.0f);
    d.bloomRadius = std::clamp(s.bloomRadius, 0.0f, 1.0f);
    d.dofEnabled = s.dofEnabled;
    d.dofAutoFocus = s.dofAutoFocus;
    d.dofFocusDistance = std::clamp(s.dofFocusDistance, 0.1f, 500.0f);
    d.dofAperture = std::clamp(s.dofAperture, 0.0f, 1.0f);
    d.dofMaxRadiusPx = std::clamp(s.dofMaxRadiusPx, 0.0f, 32.0f);
    d.motionBlurEnabled = s.motionBlurEnabled;
    d.motionBlurStrength = std::clamp(s.motionBlurStrength, 0.0f, 1.5f);
    d.fogEnabled = s.fogEnabled;
    d.fogDensity = std::clamp(s.fogDensity, 0.0f, 0.2f);
    d.fogMaxOpacity = std::clamp(s.fogMaxOpacity, 0.0f, 1.0f);
    d.fogColorR = std::clamp(s.fogColor[0], 0.0f, 4.0f);
    d.fogColorG = std::clamp(s.fogColor[1], 0.0f, 4.0f);
    d.fogColorB = std::clamp(s.fogColor[2], 0.0f, 4.0f);
    d.lightShaftIntensity = std::clamp(s.lightShaftIntensity, 0.0f, 3.0f);
    d.lightShaftDecay = std::clamp(s.lightShaftDecay, 0.5f, 0.999f);
    d.lightShaftThreshold = std::clamp(s.lightShaftThreshold, 0.0f, 8.0f);
    d.lensEffectsEnabled = s.lensEffectsEnabled;
    d.vignette = std::clamp(s.vignette, 0.0f, 1.0f);
    d.chromaticAberration = std::clamp(s.chromaticAberration, 0.0f, 1.0f);
    d.filmGrain = std::clamp(s.filmGrain, 0.0f, 0.2f);
    d.lensFlareIntensity = std::clamp(s.lensFlareIntensity, 0.0f, 1.0f);
    return d;
}

bool PathTracer::AiDenoiseAvailable() {
    // AI降噪：已接入NVIDIA DLSS Ray Reconstruction（NGX动态加载，RTX 20系+）。
    // 运行库位于程序目录或PDT-C/bin（nvngx.dll / nvngx_dlssd.dll）；设备或运行库不满足时返回false。
    // AMD FidelityFX FSR RR尚无公开可用的独立运行库接入，当前仅支持DLSS RR。
    return DlssRrDenoiser::IsAvailable();
}

const char* PathTracer::AiDenoiseStatus() {
    return DlssRrDenoiser::StatusString();
}

bool PathTracer::IsReady() {
    return g.compute.pipeline != VK_NULL_HANDLE && g.denoise.pipeline != VK_NULL_HANDLE && !g.initFailed;
}

void PathTracer::RequestReset() {
    Settings().resetRequested = true;
}

bool PathTracer::HardwareAccelerationUsable() {
    return VK::SupportsRayTracing() && Settings().hardwareAcceleration &&
           g.computeHw.pipeline != VK_NULL_HANDLE;
}

bool PathTracer::IsTextureUpdatePending() {
    return s_texUpd.active;
}

float PathTracer::GetTextureUpdateProgress() {
    return s_texUpd.active ? std::clamp(s_texUpd.progress, 0.0f, 1.0f) : 1.0f;
}

bool PathTracer::IsSyncedWithTlas(uint64_t tlasGeneration) {
    return tlasGeneration != 0 && g.lastTlasGeneration == tlasGeneration && !s_texUpd.active;
}

void PathTracer::Release() {
    ResetPrewarm();
    FrameContext::Get().Reset();
    DlssRrDenoiser::Release();
    NrdDenoiser::Release();
    if (g.ptSet != VK_NULL_HANDLE) { VK::FreePersistentSet(g.ptSet); g.ptSet = VK_NULL_HANDLE; }
    for (int i = 0; i < kMaxDenoisePasses; ++i) {
        if (g.denoiseSets[i] != VK_NULL_HANDLE) { VK::FreePersistentSet(g.denoiseSets[i]); g.denoiseSets[i] = VK_NULL_HANDLE; }
    }
    if (g.nrdCompSet != VK_NULL_HANDLE) { VK::FreePersistentSet(g.nrdCompSet); g.nrdCompSet = VK_NULL_HANDLE; }
    if (g.exposureSet != VK_NULL_HANDLE) { VK::FreePersistentSet(g.exposureSet); g.exposureSet = VK_NULL_HANDLE; }
    VK::DestroyComputePipeline(g.compute);
    VK::DestroyComputePipeline(g.computeHw);
    if (g.hwGeometryAccel) { VK::DestroyAcceleration(g.hwGeometryAccel); g.hwGeometryAccel = 0; }
    if (g.hwDummyAccel) { VK::DestroyAcceleration(g.hwDummyAccel); g.hwDummyAccel = 0; }
    VK::DestroyComputePipeline(g.denoise);
    VK::DestroyComputePipeline(g.nrdComposite);
    VK::DestroyComputePipeline(g.exposurePipe);
    DestroyResources();
    DestroyTextureArray();
    s_layerCache.clear();
    if (g.materialBuf) { VK::DestroyBuffer(g.materialBuf); g.materialBuf = 0; }
    if (g.lightBuf) { VK::DestroyBuffer(g.lightBuf); g.lightBuf = 0; }
    if (g.volumeBuf) { VK::DestroyBuffer(g.volumeBuf); g.volumeBuf = 0; }
    if (g.instanceMotionBuf) { VK::DestroyBuffer(g.instanceMotionBuf); g.instanceMotionBuf = 0; }
    if (g.ptUbo) { VK::DestroyBuffer(g.ptUbo); g.ptUbo = 0; }
    if (g.exposureSamplesBuf) { VK::DestroyBuffer(g.exposureSamplesBuf); g.exposureSamplesBuf = 0; }
    if (g.exposureUbo) { VK::DestroyBuffer(g.exposureUbo); g.exposureUbo = 0; }
    if (g.nrdCompositeUbo) { VK::DestroyBuffer(g.nrdCompositeUbo); g.nrdCompositeUbo = 0; }
    for (int i = 0; i < kMaxDenoisePasses; ++i) {
        if (g.denoiseUbos[i]) { VK::DestroyBuffer(g.denoiseUbos[i]); g.denoiseUbos[i] = 0; }
    }
    g = PathTracerState{};
}

// 纹理预热进度状态（仅主线程使用）
static const GeometrySnapshot* s_prewarmGeometry = nullptr;
static size_t s_prewarmIndex = 0;
static bool s_prewarmMatDone = false;

void PathTracer::ResetPrewarm() {
    s_prewarmGeometry = nullptr;
    s_prewarmIndex = 0;
    s_prewarmMatDone = false;
}

bool PathTracer::PrewarmStep() {
    if (g.initFailed || !VK::IsReady()) return true;
    const int width = WINDOW::GetWidth();
    const int height = WINDOW::GetHeight();
    if (width <= 0 || height <= 0) return true;
    EnsureResources(width, height);
    if (!g.compute.pipeline || !g.denoise.pipeline) return true;
    // 默认NRD降噪：提前创建REBLUR实例/纹理池/管线（不可用时回退À-Trous，不阻塞加载）
    if (Settings().denoiseMode == 0 && !NrdDenoiser::IsReady() && !NrdDenoiser::HasFailed()) {
        NrdDenoiser::Init(width, height);
    }
    return true;
}

float PathTracer::PrewarmTexturesStep(const GeometrySnapshot& geometry) {
    if (g.initFailed || !VK::IsReady()) return 1.0f;
    if (s_prewarmGeometry != &geometry) {
        s_prewarmGeometry = &geometry;
        s_prewarmIndex = 0;
        s_prewarmMatDone = false;
    }
    const std::vector<RTMaterial>& materials = geometry.GetMaterials();
    const float prewarmSpecScale = std::clamp(Settings().specularScale, 0.0f, 4.0f);
    if (!materials.empty() && (!s_prewarmMatDone || g.materialBuf == 0)) {
        UploadMaterials(materials, prewarmSpecScale);
        g.materialHash = HashMaterials(materials, prewarmSpecScale);
        g.materialCount = materials.size();
        s_prewarmMatDone = true;
    }
    // 分帧构建层缓存并分批上传纹理数组（每帧有限预算，避免大场景加载时一次性同步重建卡住画面）
    const std::vector<TexturePtr>& textures = geometry.GetTextures();
    const uint64_t textureHash = HashTextures(textures);
    if (textureHash != g.textureHash || g.texArray == 0 || s_texUpd.active) {
        const TexStepResult step = StepTextureArrayUpdate(textures, textureHash, 8.0);
        if (!step.done) {
            return std::clamp(s_texUpd.progress, 0.0f, 0.99f);
        }
        g.textureHash = textureHash;
    }
    s_prewarmGeometry = nullptr;
    s_prewarmIndex = 0;
    s_prewarmMatDone = false;
    return 1.0f;
}

void PathTracer::Render(const TLASBuffer& tlas, const GeometrySnapshot& geometry,
                        const Camera* camera, const PathTracerEnv& env,
                        const std::vector<RTLight>& lights,
                        const std::vector<RTVolume>& volumes) {
    if (!camera || !tlas.IsValid() || geometry.IsEmpty()) return;
    if (!VK::IsReady()) return;

    const int width = WINDOW::GetWidth();
    const int height = WINDOW::GetHeight();
    if (width <= 0 || height <= 0) return;

    EnsureResources(width, height);
    if (!g.compute.pipeline || !g.denoise.pipeline) return;
    if (!g.accumImgs[0] || !g.accumImgs[1] || !g.accumMeta[0] || !g.accumMeta[1] ||
        !g.gbufNormalRoughness || !g.gbufViewZ || !g.gbufMotion || !g.gbufNrdMotion ||
        !g.gbufAlbedo || !g.nrdDiffuse || !g.nrdSpecular || !g.nrdEmission ||
        !g.denoiseImg[0] || !g.denoiseImg[1]) return;

    const auto cpuStart = Clock::now();
    PathTracerSettings& settings = Settings();
    const int spp = std::clamp(settings.samplesPerFrame, 1, kMaxSamplesPerFrame);
    const int maxDepth = std::clamp(settings.maxDepth, 1, 64);
    const bool directLighting = settings.directLighting;
    const bool enableRR = settings.russianRoulette;
    const int rrStartDepth = std::clamp(settings.rrStartDepth, 0, 63);
    // 降噪模式：0=NRD REBLUR，1=引导图À-Trous，2=无降噪，3=AI降噪（DLSS RR/FSR RR，需厂商运行库）
    // AI模式在运行库未集成/设备不支持时自动回退NRD，避免出现无降噪的退化结果。
    int denoiseMode = std::clamp(settings.denoiseMode, 0, 3);
    if (denoiseMode == 3 && !PathTracer::AiDenoiseAvailable()) {
        denoiseMode = 0;
        settings.denoiseMode = 0; // 同步回下拉显示，避免停在不可用项
    }
    const bool denoiseEnabled = denoiseMode != 2;
    const float denoiseStrength = std::clamp(settings.denoiseStrength, 0.0f, 1.0f);
    const int denoisePasses = std::clamp(settings.denoisePasses, 1, kMaxDenoisePasses);
    const float atrousEdgeTolerance = std::clamp(settings.atrousEdgeTolerance, 0.05f, 10.0f);
    const bool hwSupported = VK::SupportsRayTracing();
    const bool hwRequested = hwSupported && settings.hardwareAcceleration && g.computeHw.pipeline != VK_NULL_HANDLE;

    // ----------1.材质SSBO：材质变化时重新上传（并重置累积）----------
    const std::vector<RTMaterial>& materials = geometry.GetMaterials();
    if (materials.empty()) return;
    const float specularScale = std::clamp(settings.specularScale, 0.0f, 4.0f);
    const uint64_t materialHash = HashMaterials(materials, specularScale);
    const bool materialChanged =
        (materialHash != g.materialHash) || (materials.size() != g.materialCount);
    if (materialChanged) {
        UploadMaterials(materials, specularScale);
        g.materialHash = materialHash;
        g.materialCount = materials.size();
    }
    if (!g.materialBuf) return;

    // ----------2.漫反射纹理数组：分帧增量更新（大模型导入/卸载时避免一次性重建/上传卡住主线程）----------
    const std::vector<TexturePtr>& textures = geometry.GetTextures();
    const uint64_t textureHash = HashTextures(textures);
    const bool texturesChanged = (textureHash != g.textureHash) || (g.texArray == 0) || s_texUpd.active;
    bool textureUpdateCompleted = false;
    if (texturesChanged) {
        const TexStepResult step = StepTextureArrayUpdate(textures, textureHash, 6.0);
        if (step.done) {
            g.textureHash = textureHash;
            textureUpdateCompleted = true;
        }
        // 布局切换（层数/尺寸变化）期间旧数组无法匹配新材质的纹理索引：跳过本帧追踪（由全屏进度遮罩覆盖）
        if (!step.canRender) return;
    }
    if (!g.texArray) return;

    // ----------3.灯光SSBO：灯光列表变化时上传（并重置累积）----------
    const uint64_t lightHash = HashLights(lights);
    const bool lightsChanged = (lightHash != g.lightHash) || (lights.size() != g.lightCount);
    if (lightsChanged) {
        UploadLights(lights);
        g.lightHash = lightHash;
    }
    if (!g.lightBuf) UploadLights(lights);

    // ----------3.5参与介质体积SSBO：体积列表变化时上传（并重置累积/历史）----------
    const uint64_t volumeHash = HashVolumes(volumes);
    const bool volumesChanged = (volumeHash != g.volumeHash) || (volumes.size() != g.volumeCount);
    if (volumesChanged) {
        UploadVolumes(volumes);
        g.volumeHash = volumeHash;
    }
    if (!g.volumeBuf) UploadVolumes(volumes);

    // ----------4.历史重置策略：区分渐进累积重置与NRD历史重置----------
    // -accumReset：清空渐进累积/样本计数（相机运动、任何几何快照变化等都会触发；无降噪模式使用）
    // -historyReset：场景内容/参数型变化（材质/纹理/灯光/环境/积分参数/显式重置/拓扑变化），
    //   NRD需要CLEAR_AND_RESTART；而“仅实例刚体变换”的几何快照切换不置位historyReset，
    //   由G2运动向量（实例prevFromCur矩阵）做时域重投影，NRD历史得以延续。
    const bool explicitReset = settings.resetRequested;
    const uint64_t tlasGeneration = tlas.GetGeneration();
    const bool snapshotSwitched = (tlasGeneration != g.lastTlasGeneration);
    const bool geometryChanged = snapshotSwitched ||
                                 tlas.InstanceCount() != g.lastInstanceCount ||
                                 tlas.TriangleCount() != g.lastTriangleCount;
    bool accumReset = explicitReset || materialChanged || texturesChanged || textureUpdateCompleted ||
                      lightsChanged || volumesChanged || !g.hasSnapshot;
    bool historyReset = accumReset;
    settings.resetRequested = false;
    // 动画/刚体连续更新标记：实例集合/顺序/几何区间完全一致（逐顶点运动向量连续）时，
    // 相机静止且无其他内容重置的情况下，渐进累积不再整帧清零，而由着色器按运动向量重投影历史
    // （遮挡/出入画像素逐像素剔除），使关闭降噪时动画场景也能像静态场景一样随时间收敛。
    bool rigidGeometrySwitch = false;

    if (geometryChanged) {
        // 仅当实例集合/顺序/几何区间完全一致（纯刚体平移/旋转/缩放）时保留NRD历史
        const bool rigidOnly = snapshotSwitched && tlas.IsLastTransitionRigid();
        if (rigidOnly) {
            rigidGeometrySwitch = true;
        } else {
            accumReset = true;
            historyReset = true;
        }
        if (DEBUG_INFO_LV > 0) {
            if (rigidOnly) {
                std::cout << "[RT] 几何快照切换: 仅实例刚体变换 (" << tlas.InstanceCount()
                          << " 实例，prevFromCur 运动向量重投影，NRD 历史保留)" << std::endl;
            } else {
                std::cout << "[RT] 几何快照切换: 实例集合/几何拓扑变化 (重置 NRD 历史)" << std::endl;
            }
        }
    }
    const bool cameraChanged =
        !SameVec3(camera->Position, g.lastCamPos) ||
        !SameVec3(camera->direction.front, g.lastCamFront) ||
        !SameVec3(camera->direction.up, g.lastCamUp) ||
        !SameVec3(camera->direction.right, g.lastCamRight) ||
        camera->attribute.zoom != g.lastZoom ||
        camera->frustumPlane.far_plane != g.lastTMax;
    if (cameraChanged) {
        accumReset = true;
    }
    if (maxDepth != g.lastMaxDepth || directLighting != g.lastDirectLighting ||
        enableRR != g.lastRussianRoulette || rrStartDepth != g.lastRRStartDepth) {
        accumReset = true;
        historyReset = true;
    }
    if (!SameVec3(env.sky, g.lastEnvSky) || !SameVec3(env.ground, g.lastEnvGround)) {
        accumReset = true;
        historyReset = true;
    }
    // 软件BVH <->硬件光追切换：数据通路改变，清空渐进累积与NRD历史
    if (hwRequested != g.lastHwAcceleration) {
        accumReset = true;
        historyReset = true;
    }

    if (accumReset) {
        g.sampleCount = 0;
    }
    // 相机静止且无内容/参数重置时，动画/刚体的连续几何快照切换使用历史重投影而非清零累积
    const bool reprojectAccum = rigidGeometrySwitch && !accumReset;

    // 记录本次快照（材质/几何/相机/环境/积分参数），供下一帧检测变化
    g.lastTlasGeneration = tlas.GetGeneration();
    g.lastInstanceCount = tlas.InstanceCount();
    g.lastTriangleCount = tlas.TriangleCount();
    g.lastCamPos = camera->Position;
    g.lastCamFront = camera->direction.front;
    g.lastCamUp = camera->direction.up;
    g.lastCamRight = camera->direction.right;
    g.lastZoom = camera->attribute.zoom;
    g.lastTMax = camera->frustumPlane.far_plane;
    g.lastMaxDepth = maxDepth;
    g.lastDirectLighting = directLighting;
    g.lastRussianRoulette = enableRR;
    g.lastRRStartDepth = rrStartDepth;
    g.lastEnvSky = env.sky;
    g.lastEnvGround = env.ground;
    g.lastHwAcceleration = hwRequested;
    g.hasSnapshot = true;

    // ----------4.5帧上下文：相机矩阵、Halton抖动、上一帧快照与历史连续性----------
    FrameContext& frameCtx = FrameContext::Get();
    frameCtx.Begin(*camera, width, height, explicitReset);
    if (!frameCtx.HistoryValid() && DEBUG_INFO_LV > 0) {
        std::cout << "[RT] 相机帧历史重置: " << frameCtx.LastCutReason()
                  << " (帧 " << frameCtx.FrameIndex() << ")" << std::endl;
    }

    // ----------5.更新路径追踪UBO/描述符并调度计算----------
    PtUbo ubo{};
    ubo.camPos = camera->Position;
    ubo.camRight = camera->direction.right;
    ubo.camUp = camera->direction.up;
    ubo.camFront = camera->direction.front;
    ubo.tanHalfFovY = std::tan(glm::radians(camera->attribute.zoom) * 0.5f);
    ubo.aspect = static_cast<float>(width) / static_cast<float>(height);
    ubo.tMax = camera->frustumPlane.far_plane;
    ubo.resolution = vec2(static_cast<float>(width), static_cast<float>(height));
    ubo.sampleIndex = static_cast<int>(g.sampleCount);
    ubo.samplesPerFrame = spp;
    ubo.maxDepth = maxDepth;
    ubo.materialCount = static_cast<int>(materials.size());
    ubo.lightCount = static_cast<int>(g.lightCount);
    ubo.volumeCount = static_cast<int>(g.volumeCount);
    ubo.enableDirectLighting = directLighting ? 1 : 0;
    ubo.enableRR = enableRR ? 1 : 0;
    ubo.rrStartDepth = rrStartDepth;
    ubo.envSky = env.sky;
    ubo.envGround = env.ground;
    ubo.jitter = frameCtx.Jitter();
    ubo.jitterPrev = frameCtx.HasPrevious() ? frameCtx.PrevJitter() : frameCtx.Jitter();
    ubo.denoisingRange = camera->frustumPlane.far_plane; // 天空viewZ=-2*denoisingRange，按NRD约定跳过
    ubo.worldToView = frameCtx.Current().worldToView;
    ubo.worldToViewPrev = frameCtx.HasPrevious() ? frameCtx.Previous().worldToView
                                                  : frameCtx.Current().worldToView;
    ubo.worldToClip = frameCtx.Current().worldToClip;
    ubo.worldToClipPrev = frameCtx.HasPrevious() ? frameCtx.Previous().worldToClip
                                                  : frameCtx.Current().worldToClip;
    ubo.frameIndex = static_cast<uint32_t>(frameCtx.FrameIndex());
    ubo.reprojectAccum = reprojectAccum ? 1u : 0u;
    VK::UpdateBuffer(g.ptUbo, &ubo, sizeof(ubo));

    // ----------5.5动态实例运动矩阵（pt binding18）----------
    // 快照切换帧：上传TLASBuffer计算的prevFromCur（上一快照模型矩阵×当前模型矩阵的逆），
    // 着色器据此把当前命中点还原到上一帧世界坐标；非刚性切换退化为单位阵（本帧已全屏重置历史）。
    // 其余帧恢复单位阵：上一帧渲染的就是当前快照，静态/动态实例相对位移均为0。
    {
        const size_t instCount = tlas.InstanceCount();
        const bool useTransition = snapshotSwitched && tlas.IsLastTransitionRigid() &&
                                   instCount > 0 &&
                                   tlas.GetTransitionMotion().size() == instCount;
        if (snapshotSwitched || g.motionWasTransition) {
            std::vector<mat4> motion;
            if (useTransition) {
                motion = tlas.GetTransitionMotion();
            } else {
                motion.assign(std::max<size_t>(instCount, 1), mat4(1.0f));
            }
            const size_t bytes = motion.size() * sizeof(mat4);
            if (!g.instanceMotionBuf || VK::GetBufferSize(g.instanceMotionBuf) < bytes) {
                if (g.instanceMotionBuf) VK::DestroyBuffer(g.instanceMotionBuf);
                g.instanceMotionBuf = VK::CreateStorageBuffer(motion.data(), bytes);
            } else {
                VK::UpdateBuffer(g.instanceMotionBuf, motion.data(), bytes);
            }
            g.motionWasTransition = useTransition;
        }
        if (!g.instanceMotionBuf) {
            const mat4 ident(1.0f);
            g.instanceMotionBuf = VK::CreateStorageBuffer(&ident, sizeof(ident));
        }
    }

    // ----------5.6硬件光追加速结构（GPU构建BLAS/TLAS，仅设备支持时创建）----------
    bool hwActive = false;
    if (hwSupported) {
        // 占位加速结构：软件模式或场景AS尚未就绪时保证binding 19有有效描述符
        if (!g.hwDummyAccel) {
            const float tri[9] = {0.0f, -1.0e5f, 0.0f, 1.0f, -1.0e5f, 0.0f, 0.0f, -1.0e5f, 1.0f};
            const uint32_t off0 = 0, cnt0 = 1;
            g.hwDummyAccel = VK::CreateGeometryAcceleration(tri, 1, &off0, &cnt0, 1);
        }
        // 场景快照变化后按需（重新）构建：从TLASBuffer的三角形/实例SSBO读取世界空间几何
        if (hwRequested && g.hwAccelGeneration != tlasGeneration &&
            g.hwBuildFailedGeneration != tlasGeneration) {
            const auto hwStart = Clock::now();
            const size_t instCount = tlas.InstanceCount();
            const size_t triCount = tlas.TriangleCount();
            // 直接使用IO线程在GeometryTLAS中预先展开的CPU顶点/区间缓存：
            // 不再从映射的GPU VB/SSBO回读（BAR未缓存读取在独显上可达数十毫秒）。
            const std::vector<float>& hwVerts = tlas.GetHardwareTriangleVertices();
            const std::vector<uint32_t>& triOffsets = tlas.GetHardwareInstanceTriOffsets();
            const std::vector<uint32_t>& triCounts = tlas.GetHardwareInstanceTriCounts();
            const bool dataOk = triCount > 0 && instCount > 0 &&
                                hwVerts.size() == triCount * 9 &&
                                triOffsets.size() == instCount && triCounts.size() == instCount &&
                                tlas.GetTriangleSSBO() != 0 && tlas.GetInstanceSSBO() != 0;
            if (dataOk) {
                // 拓扑一致时优先refit（UPDATE）：只更新顶点变化的实例BLAS与TLAS；
                // 拓扑变化/无句柄/失败时销毁旧句柄并做完整构建。
                VK::AccelHandle h = 0;
                bool refit = false;
                if (g.hwGeometryAccel) {
                    if (VK::UpdateGeometryAcceleration(g.hwGeometryAccel, hwVerts.data(),
                                                    static_cast<uint32_t>(triCount), triOffsets.data(),
                                                    triCounts.data(), static_cast<uint32_t>(instCount))) {
                        h = g.hwGeometryAccel;
                        refit = true;
                    } else {
                        VK::DestroyAcceleration(g.hwGeometryAccel);
                        g.hwGeometryAccel = 0;
                    }
                }
                if (!h) {
                    h = VK::CreateGeometryAcceleration(
                        hwVerts.data(), static_cast<uint32_t>(triCount), triOffsets.data(), triCounts.data(),
                        static_cast<uint32_t>(instCount));
                }
                if (h) {
                    g.hwGeometryAccel = h;
                    g.hwAccelGeneration = tlasGeneration;
                    if (DEBUG_INFO_LV > 0) {
                        const double hwMs = std::chrono::duration<double, std::milli>(
                            Clock::now() - hwStart).count();
                        std::cout << "[RT] 硬件光追加速结构: 实例 " << instCount
                                  << ", 三角形 " << triCount
                                  << (refit ? ", GPU BLAS/TLAS refit(增量更新) "
                                            : ", GPU BLAS/TLAS 完整构建 ")
                                  << std::fixed << std::setprecision(1) << hwMs << " ms" << std::endl;
                    }
                } else {
                    g.hwBuildFailedGeneration = tlasGeneration;
                    std::cerr << "[RT] 硬件光追加速结构构建失败，回退软件 BVH" << std::endl;
                }
            } else {
                g.hwBuildFailedGeneration = tlasGeneration;
                std::cerr << "[RT] 硬件光追加速结构: 场景几何数据无效，回退软件 BVH" << std::endl;
            }
        }
        hwActive = hwRequested && g.hwGeometryAccel != 0 && g.hwAccelGeneration == tlasGeneration;
    }

    tlas.BindToSet(g.ptSet, 0);
    VK::UpdateStorageBuffer(g.ptSet, 14, tlas.GetNormalSSBO());
    VK::UpdateStorageBuffer(g.ptSet, 28, tlas.GetTangentSSBO());
    VK::UpdateStorageBuffer(g.ptSet, 29, tlas.GetPrevPositionSSBO());
    VK::UpdateStorageBuffer(g.ptSet, 18, g.instanceMotionBuf);
    if (hwSupported) {
        const VK::AccelHandle boundAS = hwActive ? g.hwGeometryAccel : (g.hwDummyAccel ? g.hwDummyAccel : g.hwGeometryAccel);
        if (boundAS) VK::UpdateAccelerationStructure(g.ptSet, 19, boundAS);
    }
    VK::UpdateStorageBuffer(g.ptSet, 5, g.materialBuf);
    VK::UpdateStorageBuffer(g.ptSet, 6, g.lightBuf);
    VK::UpdateStorageBuffer(g.ptSet, 27, g.volumeBuf);
    VK::UpdateSampledImage(g.ptSet, 7, VK::GetArrayView(g.texArray), VK::GetArraySampler(g.texArray));
    const int curAccum = g.accumIndex;
    const int prevAccum = 1 - curAccum;
    VK::UpdateStorageImage(g.ptSet, 8, VK::GetFloatView(g.accumImgs[curAccum]));
    VK::UpdateStorageImage(g.ptSet, 32, VK::GetFloatView(g.accumMeta[curAccum]));
    VK::UpdateSampledImage(g.ptSet, 30, VK::GetFloatView(g.accumImgs[prevAccum]), VK::LinearClampSampler());
    VK::UpdateSampledImage(g.ptSet, 31, VK::GetFloatView(g.accumMeta[prevAccum]), VK::NearestClampSampler());
    VK::UpdateStorageImage(g.ptSet, 9, VK::GetFloatView(g.gbufNormalRoughness));
    VK::UpdateStorageImage(g.ptSet, 10, VK::GetFloatView(g.gbufViewZ));
    VK::UpdateStorageImage(g.ptSet, 11, VK::GetFloatView(g.gbufMotion));
    VK::UpdateStorageImage(g.ptSet, 33, VK::GetFloatView(g.gbufNrdMotion));
    VK::UpdateStorageImage(g.ptSet, 12, VK::GetFloatView(g.gbufAlbedo));
    VK::UpdateStorageImage(g.ptSet, 15, VK::GetFloatView(g.nrdDiffuse));
    VK::UpdateStorageImage(g.ptSet, 16, VK::GetFloatView(g.nrdSpecular));
    VK::UpdateStorageImage(g.ptSet, 17, VK::GetFloatView(g.nrdEmission));
    // DLSS RR引导缓冲写入目标（binding 20..26）
    VK::UpdateStorageImage(g.ptSet, 20, VK::GetFloatView(g.dlssColorIn));
    VK::UpdateStorageImage(g.ptSet, 21, VK::GetFloatView(g.dlssDiffuseAlbedo));
    VK::UpdateStorageImage(g.ptSet, 22, VK::GetFloatView(g.dlssSpecularAlbedo));
    VK::UpdateStorageImage(g.ptSet, 23, VK::GetFloatView(g.dlssNormalRoughness));
    VK::UpdateStorageImage(g.ptSet, 24, VK::GetFloatView(g.dlssDepth));
    VK::UpdateStorageImage(g.ptSet, 25, VK::GetFloatView(g.dlssMotion));
    VK::UpdateStorageImage(g.ptSet, 26, VK::GetFloatView(g.dlssSpecHitDist));
    VK::UpdateUniformBuffer(g.ptSet, 13, g.ptUbo);

    const uint32_t groupsX = static_cast<uint32_t>((width + static_cast<int>(kGroupSize) - 1) / static_cast<int>(kGroupSize));
    const uint32_t groupsY = static_cast<uint32_t>((height + static_cast<int>(kGroupSize) - 1) / static_cast<int>(kGroupSize));

    VK::TimerBegin();
    {
        const VK::ComputePipeline& ptPipe = hwActive ? g.computeHw : g.compute;
        VK::DispatchCompute(ptPipe, g.ptSet, groupsX, groupsY, 1);
    }

    g.sampleCount += static_cast<uint32_t>(spp);

    // ----------6.降噪：AI（DLSS RR）/ NRD（REBLUR_DIFFUSE_SPECULAR）/ À-Trous ----------
    VK::ImgHandle finalImg = g.accumImgs[curAccum];
    int finalUseAccum = 1;
    bool nrdOk = false;
    bool aiOk = false;
    if (denoiseEnabled && denoiseMode == 3) {
        // AI降噪：跳过NRD，把带噪辐射度+ G-buffer引导直接喂给DLSS Ray Reconstruction
        DlssRrInputs ai{};
        ai.colorIn = g.dlssColorIn;
        ai.diffuseAlbedo = g.dlssDiffuseAlbedo;
        ai.specularAlbedo = g.dlssSpecularAlbedo;
        ai.normalRoughness = g.dlssNormalRoughness;
        ai.depth = g.dlssDepth;
        ai.motionVectors = g.dlssMotion;
        ai.specularHitDistance = g.dlssSpecHitDist;
        ai.colorOut = g.dlssOutput;
        ai.width = width;
        ai.height = height;
        ai.jitter = frameCtx.Jitter();
        ai.worldToView = frameCtx.Current().worldToView;
        // NGX（Vulkan）约定：ViewToClip必须是输出到Vulkan裁剪空间（NDC Y向下）的矩阵，
        // 与官方DLSS RR示例的proj[1][1] *= -1一致；本项目光线生成用Y向上的NDC，
        // 因此仅在传给NGX的副本上翻转投影Y轴，而深度/法线/运动向量仍出自同一实际投影（Y已换到屏幕向下）。
        ai.viewToClip = frameCtx.Current().viewToClip;
        ai.viewToClip[1][1] *= -1.0f;
        ai.resetHistory = historyReset || !frameCtx.HistoryValid() || !g.dlssHistoryActive;
        aiOk = DlssRrDenoiser::Denoise(ai);
        if (aiOk) {
            g.dlssFailLogged = false;
            finalImg = g.dlssOutput;
            finalUseAccum = 0;
            // NGX在本帧命令缓冲内录制了读写这些引导/输出图像的管线：确保后续曝光/呈现看到结果
            VK::ComputeBarrier();
        } else if (!g.dlssFailLogged) {
            g.dlssFailLogged = true;
            std::cerr << "[DLSS-RR] 本帧评估失败，回退 À-Trous: " << DlssRrDenoiser::StatusString() << std::endl;
        }
    }
    g.dlssHistoryActive = aiOk;
    const bool wantNrd = denoiseEnabled && denoiseMode == 0 &&
                         g.nrdComposite.pipeline != VK_NULL_HANDLE && g.nrdCompSet != VK_NULL_HANDLE &&
                         g.nrdCompositeUbo != 0;
    if (wantNrd) {
        if (!NrdDenoiser::IsReady() && !NrdDenoiser::HasFailed()) {
            if (!NrdDenoiser::Init(width, height) && !g.nrdInitLogged) {
                g.nrdInitLogged = true;
                std::cerr << "[NRD] 初始化失败（" << NrdDenoiser::StatusString()
                          << "），降噪回退 À-Trous" << std::endl;
            }
        }
        if (NrdDenoiser::IsReady()) {
            NrdFrameParams np{};
            np.camera = frameCtx.Current();
            np.cameraPrev = frameCtx.HasPrevious() ? frameCtx.Previous() : frameCtx.Current();
            np.hasPrev = frameCtx.HasPrevious();
            np.jitter = frameCtx.Jitter();
            np.jitterPrev = frameCtx.HasPrevious() ? frameCtx.PrevJitter() : frameCtx.Jitter();
            // 仅内容/重置/帧历史断裂或上一帧NRD未运行时重启历史；普通相机运动与刚体实例运动交给运动向量重投影
            np.resetHistory = historyReset || !frameCtx.HistoryValid() || !g.nrdHistoryActive;
            np.frameIndex = frameCtx.FrameIndex();
            np.width = width;
            np.height = height;
            np.denoisingRange = camera->frustumPlane.far_plane;
            // REBLUR可调参数：变化时NrdDenoiser内部重新SetDenoiserSettings（不重建管线）
            np.reblur.antiFirefly = settings.nrdAntiFirefly;
            np.reblur.maxAccumulatedFrameNum = settings.nrdMaxAccumFrames;
            np.reblur.maxFastAccumulatedFrameNum = settings.nrdMaxFastAccumFrames;
            np.reblur.diffusePrepassBlurRadius = settings.nrdDiffusePrepassBlur;
            np.reblur.specularPrepassBlurRadius = settings.nrdSpecularPrepassBlur;
            nrdOk = NrdDenoiser::Denoise(np, g.gbufNormalRoughness, g.gbufViewZ, g.gbufNrdMotion,
                                         g.nrdDiffuse, g.nrdSpecular, g.nrdOutDiff, g.nrdOutSpec);
            if (!nrdOk && !g.nrdDenoiseFailLogged) {
                g.nrdDenoiseFailLogged = true;
                std::cerr << "[NRD] 本帧降噪记录失败（历史已重启，后续帧重试），本帧回退 À-Trous" << std::endl;
            }
            if (nrdOk) {
                // NRD输出合成：diff/spec YCoCg解码+albedo重调制+降噪强度混合+emission叠加
                const VkSampler smp = VK::LinearRepeatSampler();
                CompositeUbo cu{};
                cu.blend = vec4(denoiseStrength, 0.0f, 0.0f, 0.0f);
                VK::UpdateBuffer(g.nrdCompositeUbo, &cu, sizeof(cu));
                VK::UpdateSampledImage(g.nrdCompSet, 0, VK::GetFloatView(g.nrdOutDiff), smp);
                VK::UpdateSampledImage(g.nrdCompSet, 1, VK::GetFloatView(g.nrdOutSpec), smp);
                VK::UpdateSampledImage(g.nrdCompSet, 2, VK::GetFloatView(g.nrdEmission), smp);
                VK::UpdateStorageImage(g.nrdCompSet, 3, VK::GetFloatView(g.nrdCompositeImg));
                VK::UpdateSampledImage(g.nrdCompSet, 4, VK::GetFloatView(g.gbufAlbedo), smp);
                VK::UpdateSampledImage(g.nrdCompSet, 5, VK::GetFloatView(g.nrdDiffuse), smp);
                VK::UpdateSampledImage(g.nrdCompSet, 6, VK::GetFloatView(g.nrdSpecular), smp);
                VK::UpdateUniformBuffer(g.nrdCompSet, 7, g.nrdCompositeUbo);
                // 8：透射主命中像素绕过NRD，合成端直接读取渐进累积结果
                VK::UpdateSampledImage(g.nrdCompSet, 8, VK::GetFloatView(g.accumImgs[curAccum]), smp);
                VK::DispatchCompute(g.nrdComposite, g.nrdCompSet, groupsX, groupsY, 1);
                finalImg = g.nrdCompositeImg;
                finalUseAccum = 0;
            }
        } else if (NrdDenoiser::HasFailed() && !g.nrdInitLogged) {
            g.nrdInitLogged = true;
            std::cerr << "[NRD] 不可用（" << NrdDenoiser::StatusString()
                      << "），降噪回退 À-Trous" << std::endl;
        }
    }
    g.nrdHistoryActive = nrdOk;
    if (!nrdOk && !aiOk && denoiseEnabled) {
        // À-Trous回退路径（同时作为NRD不可用时的降噪方案，保持原有行为）
        VK::ImgHandle inputImg = g.accumImgs[curAccum];
        VkSampler denoiseSampler = VK::LinearRepeatSampler();
        for (int pass = 0; pass < denoisePasses; ++pass) {
            const VK::ImgHandle outputImg = g.denoiseImg[pass & 1];
            DenoiseUbo du{};
            du.resolution = vec2(static_cast<float>(width), static_cast<float>(height));
            du.sampleCount = static_cast<float>(g.sampleCount);
            du.firstPass = (pass == 0) ? 1 : 0;
            du.stepSize = 1 << pass;
            du.strength = atrousEdgeTolerance;
            du.lastPass = (pass == denoisePasses - 1) ? 1 : 0;
            du.blend = denoiseStrength;
            VK::BufHandle dubo = g.denoiseUbos[pass];
            if (!dubo) return;
            VK::UpdateBuffer(dubo, &du, sizeof(du));

            VkDescriptorSet dset = g.denoiseSets[pass];
            VK::UpdateSampledImage(dset, 0, VK::GetFloatView(inputImg), denoiseSampler);
            VK::UpdateSampledImage(dset, 1, VK::GetFloatView(g.gbufNormalRoughness), denoiseSampler);
            VK::UpdateSampledImage(dset, 2, VK::GetFloatView(g.gbufViewZ), denoiseSampler);
            VK::UpdateSampledImage(dset, 3, VK::GetFloatView(g.gbufAlbedo), denoiseSampler);
            VK::UpdateStorageImage(dset, 4, VK::GetFloatView(outputImg));
            VK::UpdateUniformBuffer(dset, 5, dubo);
            VK::UpdateSampledImage(dset, 6, VK::GetFloatView(g.accumImgs[curAccum]), denoiseSampler);

            VK::DispatchCompute(g.denoise, dset, groupsX, groupsY, 1);
            inputImg = outputImg;
        }
        finalImg = inputImg;
        finalUseAccum = 0;
    }

    // ----------6.5呈现策略：自动曝光（对数平均亮度+指数平滑适应）----------
    // 上一帧调度写入的64x64log2亮度样本在BeginFrame等待围栏后已可读；本帧样本由下方pass覆盖写入。
    const bool exposureReady = g.exposurePipe.pipeline != VK_NULL_HANDLE &&
                               g.exposureSet != VK_NULL_HANDLE && g.exposureSamplesBuf && g.exposureUbo;
    float avgLuminance = 0.0f;
    if (exposureReady) {
        alignas(16) float samples[kExposureSampleCount];
        if (VK::ReadBuffer(g.exposureSamplesBuf, samples, sizeof(samples))) {
            double sum = 0.0;
            for (int i = 0; i < kExposureSampleCount; ++i) sum += static_cast<double>(samples[i]);
            avgLuminance = std::exp2(static_cast<float>(sum / static_cast<double>(kExposureSampleCount)));
        }
    }

    const float manualExposure = std::clamp(settings.exposure, 0.01f, 16.0f);
    float effectiveExposure = manualExposure;
    const int toneMapMode = std::clamp(settings.toneMapMode, 0, 2);
    if (settings.autoExposure && exposureReady) {
        // 内容重置当帧读到的仍是上一场景的亮度样本：跳过适应，下一帧用新场景样本直接吸附
        if (!historyReset && avgLuminance > 1e-6f) {
            const float target = std::clamp(settings.exposureTarget, 0.005f, 4.0f);
            const float desiredLog2 = std::log2(std::clamp(target / avgLuminance, 1e-4f, 1e4f));
            if (!g.autoExposureValid) {
                g.autoExposureLog2 = desiredLog2; // 首次/切场景/重新开启后直接吸附到目标曝光
                g.autoExposureValid = true;
            } else {
                // 与帧率无关的指数平滑：时间常数约0.35s（亮→暗适应稍慢，避免闪烁）
                const float dt = std::clamp(TIME::GetDeltaTime(), 1.0f / 240.0f, 0.25f);
                const float k = 1.0f - std::exp(-dt / kExposureAdaptTau);
                g.autoExposureLog2 += (desiredLog2 - g.autoExposureLog2) * k;
            }
        }
        if (historyReset) g.autoExposureValid = false;
        const float compEV = std::clamp(settings.exposureCompensation, -8.0f, 8.0f);
        effectiveExposure = std::clamp(std::exp2(g.autoExposureLog2 + compEV), 1.0f / 4096.0f, 4096.0f);
    } else {
        g.autoExposureValid = false;
    }

    // 本帧亮度采样pass：读取最终呈现图像，写入4096个log2亮度样本供下一帧自动曝光使用
    if (exposureReady) {
        ExposureUbo eu{};
        eu.scale = (finalUseAccum != 0) ? (1.0f / static_cast<float>(std::max<uint32_t>(g.sampleCount, 1u))) : 1.0f;
        eu.width = static_cast<float>(width);
        eu.height = static_cast<float>(height);
        VK::UpdateBuffer(g.exposureUbo, &eu, sizeof(eu));
        VK::UpdateSampledImage(g.exposureSet, 0, VK::GetFloatView(finalImg), VK::LinearRepeatSampler());
        VK::UpdateStorageBuffer(g.exposureSet, 1, g.exposureSamplesBuf);
        VK::UpdateUniformBuffer(g.exposureSet, 2, g.exposureUbo);
        const uint32_t expGroups = static_cast<uint32_t>(kExposureGrid / static_cast<int>(kGroupSize));
        VK::DispatchCompute(g.exposurePipe, g.exposureSet, expGroups, expGroups, 1);
    }

    VK::TimerEnd();

    g.stats.sampleCount = g.sampleCount;
    g.stats.lightCount = g.lightCount;
    g.stats.textureLayers = g.textureLayers;
    g.stats.denoiseEnabled = denoiseEnabled;
    g.stats.nrdActive = nrdOk;
    g.stats.hardwareRayTracingActive = hwActive;
    g.stats.aiActive = aiOk;
    g.stats.denoisePasses = (denoiseEnabled && !nrdOk && !aiOk) ? denoisePasses : 0;
    g.stats.effectiveExposure = effectiveExposure;
    g.stats.avgLuminance = avgLuminance;
    g.stats.valid = true;
    g.stats.width = width;
    g.stats.height = height;
    // 最近一次完成的GPU计时（上一帧提交的计时结果，当前帧计时将在下一帧可读）
    g.stats.lastMs = VK::LastGpuTimeMs();

    // ----------7.提交显示选择：在EndFrame交换链通道中做曝光/色调映射/色彩调校/sRGB呈现----------
    const float saturation = std::clamp(settings.saturation, 0.0f, 3.0f);
    const float contrast = std::clamp(settings.contrast, 0.25f, 2.0f);
    // 统一呈现：路径追踪实际曝光（含自动曝光）覆盖共享设置，Bloom与色调链在EndFrame统一执行
    VK::DisplaySetup display = MakeDisplaySetup();
    display.exposure = effectiveExposure;
    display.toneMap = toneMapMode;
    display.saturation = saturation;
    display.contrast = contrast;
    // 体积光束的高处光源屏幕位置：采用稳定的顶置近似（不随相机朝向突然切换），
    // 避免方向光投影在特定角度从屏外跳到屏内时产生突兀的光束/残影变化。
    display.sunScreenX = 0.5f;
    display.sunScreenY = 0.16f;
    display.sunVisibility = 1.0f;
    VK::PostProcessContext post;
    post.depth = g.gbufViewZ;
    post.motion = g.gbufMotion;
    post.depthMode = 1; // G1存储的是负viewZ；天空为大负值
    post.nearZ = camera->frustumPlane.near_plane;
    post.farZ = camera->frustumPlane.far_plane;
    post.cameraMotion = false; // 路径追踪使用G-buffer逐像素运动向量（含动态物体/相机）
    VK::PresentAccumulation(finalImg, display, finalUseAccum != 0, post);
    // 双缓冲交换：本帧写入缓冲成为下一帧的“上一帧历史”
    g.accumIndex = 1 - g.accumIndex;

    if (DEBUG_INFO_LV > 0 && (++g.logFrame == 1 || g.logFrame % 60 == 0)) {
        static const char* kToneNames[3] = {"ACES", "Reinhard", "Linear"};
        std::ostringstream exposureInfo;
        exposureInfo << std::fixed << std::setprecision(3) << effectiveExposure;
        if (settings.autoExposure) {
            exposureInfo << "(自动, 画面平均亮度 " << avgLuminance << ")";
        } else {
            exposureInfo << "(手动)";
        }
        std::ostringstream denoiseInfo;
        if (denoiseEnabled) {
            if (aiOk) {
                denoiseInfo << "开(AI 降噪 DLSS RR";
            } else if (nrdOk) {
                denoiseInfo << "开(NRD REBLUR, " << NrdDenoiser::LastDispatchCount() << " dispatch";
            } else {
                denoiseInfo << "开(À-Trous " << denoisePasses << "遍";
            }
            denoiseInfo << std::fixed << std::setprecision(2) << ", 强度 " << denoiseStrength << ")";
        } else {
            denoiseInfo << "关";
        }
        const double cpuMs = std::chrono::duration<double, std::milli>(Clock::now() - cpuStart).count();
        std::cout << "[RT] 路径追踪(Vulkan): 累积 " << g.sampleCount << " spp"
                  << " (每帧 +" << spp << "), 帧 " << frameCtx.FrameIndex()
                  << ", 抖动 (" << std::fixed << std::setprecision(3) << frameCtx.Jitter().x
                  << ", " << frameCtx.Jitter().y << ")"
                  << ", 历史 " << (frameCtx.HistoryValid() ? "连续" : "重置")
                  << ", 最大深度 " << maxDepth
                  << ", " << width << "x" << height
                  << ", 灯光 " << g.lightCount << " (直接光采样 " << (directLighting ? "开" : "关") << ")"
                  << ", 轮盘赌 " << (enableRR ? ("开(起始命中 " + std::to_string(rrStartDepth) + ")") : "关")
                  << ", 降噪 " << denoiseInfo.str()
                  << ", 曝光 " << exposureInfo.str()
                  << ", 色调映射 " << kToneNames[toneMapMode]
                  << ", 饱和度 " << std::fixed << std::setprecision(2) << saturation
                  << ", 对比度 " << contrast
                  << ", Bloom " << (display.bloomEnabled ? ("开(" + std::to_string(display.bloomIntensity) + ")") : "关")
                  << ", 镜面强度 " << specularScale
                  << ", TLAS 实例 " << tlas.InstanceCount() << " / 三角形 " << tlas.TriangleCount()
                  << ", 纹理层 " << g.textureLayers
                  << ", 求交 " << (hwActive ? "硬件光线追踪(RT Core/RayQuery)" : "软件 BVH")
                  << ", G-buffer 4通道(法线/粗糙度/材质ID, viewZ, 2.5D MV, albedo)"
                  << ", NRD 输入(瓣拆分 diffuse/specular + 归一化 hitT, diffuse albedo 解调/重调制, 自发光/天空解耦)"
                  << ", GPU " << std::fixed << std::setprecision(2) << g.stats.lastMs << " ms"
                  << ", 提交 " << cpuMs << " ms" << std::endl;
    }
}

} // namespace Cubewright::RT
