// src/graphics/ray_tracing/render.cpp
// 光追主射线调试渲染器（Vulkan计算管线）：调度rt_primary.spv，并通过PresentDebug全屏显示。
#include "pch.h"
#include "graphics/ray_tracing/render.h"
#include "graphics/ray_tracing/bvh.h"
#include "graphics/vk.h"
#include "utils/paths.h"

#include <iomanip>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kGroupSize = 8; // 与rt_primary.slang的local_size一致
const std::string kPrimarySpv = Paths::ResourcePath("shaders/spv/compute/rt_primary.comp.spv");

// 主射线调试UBO（68字节，偏移与rt_primary.comp.refl一致）
struct PrimaryUbo {
    vec3 camPos;
    vec3 camRight;
    vec3 camUp;
    vec3 camFront;
    float tanHalfFovY;
    float aspect;
    float tMax;
    vec2 resolution;
};
static_assert(sizeof(PrimaryUbo) == 68, "PrimaryUbo 大小必须与 rt_primary 反射 (68 字节) 一致");

struct DebugRendererState {
    VK::ComputePipeline compute{};
    VkDescriptorSet set = VK_NULL_HANDLE;

    VK::ImgHandle primaryImg = 0; // rgba32f：法线+深度
    VK::ImgHandle statsImg = 0;   // rgba32f：遍历统计+材质索引
    VK::BufHandle statsBuf = 0;   // uint[4]全局计数
    VK::BufHandle uboBuf = 0;     // PrimaryUbo

    int width = 0, height = 0;
    int logFrame = 0;
    bool initFailed = false; // 着色器创建失败后不再每帧重试，避免刷屏
    DebugStats stats;
};

DebugRendererState g;

void DestroyImages() {
    if (g.primaryImg) { VK::DestroyFloatImage(g.primaryImg); g.primaryImg = 0; }
    if (g.statsImg) { VK::DestroyFloatImage(g.statsImg); g.statsImg = 0; }
    g.width = 0;
    g.height = 0;
}

void EnsureResources(int width, int height) {
    if (g.initFailed || !VK::IsReady()) return;
    if (g.compute.pipeline == VK_NULL_HANDLE) {
        g.compute = VK::CreateComputePipeline("primary", kPrimarySpv.c_str());
        if (g.compute.pipeline == VK_NULL_HANDLE) {
            std::cerr << "[RT] 主射线计算管线创建失败，光追调试视图不可用" << std::endl;
        }
    }
    if (g.compute.pipeline == VK_NULL_HANDLE) {
        g.initFailed = true;
        return;
    }
    if (g.set == VK_NULL_HANDLE) g.set = VK::AllocSet("primary", true);
    if (g.set == VK_NULL_HANDLE) {
        g.initFailed = true;
        return;
    }
    if (!g.statsBuf) {
        const uint32_t zeros[4] = {0u, 0u, 0u, 0u};
        g.statsBuf = VK::CreateStorageBuffer(zeros, sizeof(zeros));
    }
    if (!g.uboBuf) g.uboBuf = VK::CreateUniformBuffer(sizeof(PrimaryUbo));

    if (width != g.width || height != g.height || !g.primaryImg || !g.statsImg) {
        DestroyImages();
        g.primaryImg = VK::CreateFloatImage(width, height);
        g.statsImg = VK::CreateFloatImage(width, height);
        g.width = width;
        g.height = height;
    }
}

const char* ModeName(int mode) {
    switch (static_cast<DebugMode>(mode)) {
        case DebugMode::Normal: return "法线";
        case DebugMode::Depth: return "深度";
        case DebugMode::TraversalNodes: return "遍历节点数";
        case DebugMode::TriangleTests: return "三角形测试数";
        case DebugMode::MaterialId: return "材质ID";
        default: return "未知";
    }
}

} // namespace

DebugSettings& DebugRenderer::Settings() {
    static DebugSettings settings;
    return settings;
}

const DebugStats& DebugRenderer::Stats() {
    return g.stats;
}

bool DebugRenderer::IsReady() {
    return g.compute.pipeline != VK_NULL_HANDLE && !g.initFailed;
}

void DebugRenderer::Release() {
    if (g.set != VK_NULL_HANDLE) { VK::FreePersistentSet(g.set); g.set = VK_NULL_HANDLE; }
    VK::DestroyComputePipeline(g.compute);
    DestroyImages();
    if (g.statsBuf) { VK::DestroyBuffer(g.statsBuf); g.statsBuf = 0; }
    if (g.uboBuf) { VK::DestroyBuffer(g.uboBuf); g.uboBuf = 0; }
    g.stats = DebugStats{};
    g.logFrame = 0;
    g.initFailed = false;
}

void DebugRenderer::Render(const TLASBuffer& tlas, const Camera* camera) {
    if (!camera || !tlas.IsValid()) return;
    if (!VK::IsReady()) return;

    const int width = WINDOW::GetWidth();
    const int height = WINDOW::GetHeight();
    if (width <= 0 || height <= 0) return;

    EnsureResources(width, height);
    if (!g.compute.pipeline || !g.set || !g.statsBuf || !g.uboBuf ||
        !g.primaryImg || !g.statsImg) return;

    const auto cpuStart = Clock::now();
    const DebugSettings& settings = Settings();

    // ----------1.回读上一帧统计（上一帧已由围栏保证完成），再清零当前帧计数----------
    uint32_t counters[4] = {0u, 0u, 0u, 0u};
    VK::ReadBuffer(g.statsBuf, counters, sizeof(counters));
    const uint32_t zeros[4] = {0u, 0u, 0u, 0u};
    VK::UpdateBuffer(g.statsBuf, zeros, sizeof(zeros));

    {
        const double pixelCount = static_cast<double>(width) * static_cast<double>(height);
        g.stats.valid = true;
        g.stats.width = width;
        g.stats.height = height;
        g.stats.avgNodes = static_cast<float>(counters[0] / pixelCount);
        g.stats.avgBoxTests = static_cast<float>(counters[1] / pixelCount);
        g.stats.avgTriTests = static_cast<float>(counters[2] / pixelCount);
        g.stats.hitRate = static_cast<float>(counters[3] / pixelCount);
    }

    // ----------2.绑定TLAS/BLAS SSBO、统计SSBO与输出图像----------
    // primary布局：0..3TLAS/BLAS（不含UV），4=统计SSBO，5/6输出图像，7UBO
    VK::UpdateStorageBuffer(g.set, 0, tlas.GetTLASNodeSSBO());
    VK::UpdateStorageBuffer(g.set, 1, tlas.GetInstanceSSBO());
    VK::UpdateStorageBuffer(g.set, 2, tlas.GetBLASNodeSSBO());
    VK::UpdateStorageBuffer(g.set, 3, tlas.GetTriangleSSBO());
    VK::UpdateStorageBuffer(g.set, 4, g.statsBuf);
    VK::UpdateStorageImage(g.set, 5, VK::GetFloatView(g.primaryImg));
    VK::UpdateStorageImage(g.set, 6, VK::GetFloatView(g.statsImg));
    VK::UpdateUniformBuffer(g.set, 7, g.uboBuf);

    // ----------3.更新计算着色器uniform----------
    PrimaryUbo ubo{};
    ubo.camPos = camera->Position;
    ubo.camRight = camera->direction.right;
    ubo.camUp = camera->direction.up;
    ubo.camFront = camera->direction.front;
    ubo.tanHalfFovY = std::tan(glm::radians(camera->attribute.zoom) * 0.5f);
    ubo.aspect = static_cast<float>(width) / static_cast<float>(height);
    ubo.tMax = camera->frustumPlane.far_plane;
    ubo.resolution = vec2(static_cast<float>(width), static_cast<float>(height));
    VK::UpdateBuffer(g.uboBuf, &ubo, sizeof(ubo));

    // ----------4.调度计算----------
    const uint32_t groupsX = static_cast<uint32_t>((width + static_cast<int>(kGroupSize) - 1) / static_cast<int>(kGroupSize));
    const uint32_t groupsY = static_cast<uint32_t>((height + static_cast<int>(kGroupSize) - 1) / static_cast<int>(kGroupSize));
    VK::TimerBegin();
    VK::DispatchCompute(g.compute, g.set, groupsX, groupsY, 1);
    VK::TimerEnd();

    // ----------5.提交调试显示选择（EndFrame中由全屏管线呈现）----------
    VK::PresentDebug(g.primaryImg, g.statsImg, settings.mode, settings.depthRange, settings.heatGain);

    const double gpuMs = VK::LastGpuTimeMs();
    if (DEBUG_INFO_LV > 0 && (++g.logFrame == 1 || g.logFrame % 60 == 0)) {
        const double cpuMs = std::chrono::duration<double, std::milli>(Clock::now() - cpuStart).count();
        std::cout << "[RT] 主射线调试(Vulkan, " << ModeName(settings.mode) << ", " << width << "x" << height
                  << "): 平均节点 " << std::fixed << std::setprecision(2) << g.stats.avgNodes
                  << ", 盒测试 " << g.stats.avgBoxTests
                  << ", 三角测试 " << g.stats.avgTriTests
                  << ", 命中率 " << (g.stats.hitRate * 100.0f) << "%"
                  << ", GPU " << gpuMs << " ms"
                  << ", 提交 " << cpuMs << " ms" << std::endl;
    }
}

} // namespace Cubewright::RT
