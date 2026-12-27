// src/graphics/hybrid_renderer.cpp
// 混合渲染（Vulkan版）：光栅化到离屏场景通道，再由Vulkan计算着色器（rt_hybrid.comp）
// 对每个像素投射主射线/阴影射线/AO射线，生成遮蔽因子图像，最后在帧末合成通道中
// 将光栅化颜色×阴影可见度×AO输出到交换链。
#include "pch.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/ray_tracing/bvh.h"
#include "graphics/vk.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "utils/paths.h"

#include <cstring>

namespace Cubewright::RT {
namespace {

constexpr uint32_t kGroupSize = 8;
const std::string kHybridSpv = Paths::ResourcePath("shaders/spv/compute/rt_hybrid.comp.spv");

// 与rt_hybrid.comp.refl一致（成员偏移0..84）
struct HybridUbo {
    vec3 camPos;
    vec3 camRight;
    vec3 camUp;
    vec3 camFront;
    float tanHalfFovY;
    float aspect;
    float tMax;
    vec2 resolution;
    int aoSamples;
    float aoRadius;
    int lightCount;
    uint32_t frame;
};
static_assert(sizeof(HybridUbo) == 84, "HybridUbo 布局必须与 rt_hybrid.comp.refl 一致");

struct HybridState {
    VK::ComputePipeline pipe{};
    VkDescriptorSet set = VK_NULL_HANDLE;

    VK::ImgHandle occlusionImg = 0;
    VK::BufHandle materialBuf = 0;
    VK::BufHandle lightBuf = 0;
    VK::BufHandle uboBuf = 0;

    int width = 0, height = 0;
    uint32_t frame = 0;
    bool computeFailed = false;
};

HybridState g;
HybridRenderer::Settings gParams;

void UploadStorage(VK::BufHandle& h, const void* data, size_t bytes) {
    if (bytes == 0) return;
    if (h && VK::GetBufferSize(h) >= bytes) {
        VK::UpdateBuffer(h, data, bytes);
    } else {
        if (h) VK::DestroyBuffer(h);
        h = VK::CreateStorageBuffer(data, bytes);
    }
}

bool EnsureCompute(int width, int height) {
    if (g.computeFailed || !VK::IsReady()) return false;
    if (g.pipe.pipeline == VK_NULL_HANDLE) {
        g.pipe = VK::CreateComputePipeline("hybridocc", kHybridSpv.c_str());
        if (g.pipe.pipeline == VK_NULL_HANDLE) {
            std::cerr << "[Hybrid] 遮蔽计算管线创建失败，退回无遮蔽合成" << std::endl;
            g.computeFailed = true;
            return false;
        }
    }
    if (g.set == VK_NULL_HANDLE) g.set = VK::AllocSet("hybridocc", true);
    if (g.set == VK_NULL_HANDLE) { g.computeFailed = true; return false; }
    if (!g.uboBuf) g.uboBuf = VK::CreateUniformBuffer(112);
    if (!g.materialBuf) {
        const uint8_t dummyMat[sizeof(RTMaterial)] = {};
        g.materialBuf = VK::CreateStorageBuffer(dummyMat, sizeof(dummyMat));
    }
    if (!g.lightBuf) {
        const uint8_t dummyLight[sizeof(RTLight)] = {};
        g.lightBuf = VK::CreateStorageBuffer(dummyLight, sizeof(dummyLight));
    }
    if (!g.occlusionImg || g.width != width || g.height != height) {
        if (g.occlusionImg) { VK::DestroyFloatImage(g.occlusionImg); g.occlusionImg = 0; }
        g.occlusionImg = VK::CreateFloatImage(width, height);
        if (!g.occlusionImg) { g.computeFailed = true; return false; }
        VK::ClearFloatImage(g.occlusionImg, 0.0f, 0.0f, 0.0f, 0.0f);
        g.width = width;
        g.height = height;
    }
    return g.pipe.pipeline != VK_NULL_HANDLE && g.occlusionImg != 0 &&
           g.uboBuf != 0 && g.materialBuf != 0 && g.lightBuf != 0;
}

// 无计算着色器时的回退：全零遮蔽因子（合成器输出纯光栅画面）
void EnsureFallback(int width, int height) {
    if (g.occlusionImg && g.width == width && g.height == height) return;
    if (g.occlusionImg) { VK::DestroyFloatImage(g.occlusionImg); g.occlusionImg = 0; }
    g.occlusionImg = VK::CreateFloatImage(width, height);
    if (g.occlusionImg) {
        VK::ClearFloatImage(g.occlusionImg, 0.0f, 0.0f, 0.0f, 0.0f);
        g.width = width;
        g.height = height;
    }
}

} // namespace

HybridRenderer::Settings& HybridRenderer::Params() { return gParams; }

bool HybridRenderer::BeginScene(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (!VK::IsReady()) return false;
    // 开始离屏场景光栅化通道（清除颜色/深度并设置视口；负高度视口对齐GL坐标约定）
    VK::BeginSceneRaster(width, height);
    return true;
}

void HybridRenderer::Composite(const TLASBuffer& tlas, const GeometrySnapshot& geometry,
                               const Camera* camera, const PathTracerEnv& env,
                               const std::vector<RTLight>& lights, int width, int height,
                               const VK::PostProcessContext& post) {
    (void)env;
    if (!VK::IsReady()) return;
    // 结束光栅化通道：场景颜色转入可采样布局
    VK::EndSceneRaster();
    if (width <= 0 || height <= 0) return;

    if (!camera || !tlas.IsValid() || !EnsureCompute(width, height)) {
        EnsureFallback(width, height);
        if (g.occlusionImg) VK::PresentHybrid(g.occlusionImg, 0.0f, 0.0f, RT::PathTracer::MakeDisplaySetup(), post);
        return;
    }

    // ----------上传材质/灯光SSBO----------
    const std::vector<RTMaterial>& materials = geometry.GetMaterials();
    const RTMaterial dummyMat{};
    UploadStorage(g.materialBuf,
                  materials.empty() ? static_cast<const void*>(&dummyMat) : static_cast<const void*>(materials.data()),
                  materials.empty() ? sizeof(RTMaterial) : materials.size() * sizeof(RTMaterial));

    const RTLight dummyLight{};
    UploadStorage(g.lightBuf,
                  lights.empty() ? static_cast<const void*>(&dummyLight) : static_cast<const void*>(lights.data()),
                  lights.empty() ? sizeof(RTLight) : lights.size() * sizeof(RTLight));

    // ----------绑定描述符----------
    VK::UpdateStorageBuffer(g.set, 0, tlas.GetTLASNodeSSBO());
    VK::UpdateStorageBuffer(g.set, 1, tlas.GetInstanceSSBO());
    VK::UpdateStorageBuffer(g.set, 2, tlas.GetBLASNodeSSBO());
    VK::UpdateStorageBuffer(g.set, 3, tlas.GetTriangleSSBO());
    VK::UpdateStorageBuffer(g.set, 4, g.materialBuf);
    VK::UpdateStorageBuffer(g.set, 5, g.lightBuf);
    VK::UpdateStorageImage(g.set, 6, VK::GetFloatView(g.occlusionImg));
    VK::UpdateUniformBuffer(g.set, 7, g.uboBuf);

    // ----------更新uniform----------
    HybridUbo ubo{};
    ubo.camPos = camera->Position;
    ubo.camRight = camera->direction.right;
    ubo.camUp = camera->direction.up;
    ubo.camFront = camera->direction.front;
    ubo.tanHalfFovY = std::tan(glm::radians(camera->attribute.zoom) * 0.5f);
    ubo.aspect = static_cast<float>(width) / static_cast<float>(height);
    ubo.tMax = camera->frustumPlane.far_plane;
    ubo.resolution = vec2(static_cast<float>(width), static_cast<float>(height));
    ubo.aoSamples = std::clamp(gParams.aoSamples, 1, 32);
    ubo.aoRadius = std::clamp(gParams.aoRadius, 0.01f, 1000.0f);
    ubo.lightCount = static_cast<int>(lights.size());
    ubo.frame = g.frame++;
    VK::UpdateBuffer(g.uboBuf, &ubo, sizeof(ubo));

    // ----------调度遮蔽计算----------
    const uint32_t gx = static_cast<uint32_t>((width + static_cast<int>(kGroupSize) - 1) / static_cast<int>(kGroupSize));
    const uint32_t gy = static_cast<uint32_t>((height + static_cast<int>(kGroupSize) - 1) / static_cast<int>(kGroupSize));
    VK::DispatchCompute(g.pipe, g.set, gx, gy, 1);

    // 提交混合呈现：EndFrame通道中光栅颜色×阴影×AO
    VK::PresentHybrid(g.occlusionImg, gParams.shadowStrength, gParams.aoStrength, RT::PathTracer::MakeDisplaySetup(), post);
}

bool HybridRenderer::IsReady() { return VK::IsReady(); }

void HybridRenderer::Release() {
    if (g.set != VK_NULL_HANDLE) { VK::FreePersistentSet(g.set); g.set = VK_NULL_HANDLE; }
    VK::DestroyComputePipeline(g.pipe);
    if (g.occlusionImg) { VK::DestroyFloatImage(g.occlusionImg); g.occlusionImg = 0; }
    if (g.materialBuf) { VK::DestroyBuffer(g.materialBuf); g.materialBuf = 0; }
    if (g.lightBuf) { VK::DestroyBuffer(g.lightBuf); g.lightBuf = 0; }
    if (g.uboBuf) { VK::DestroyBuffer(g.uboBuf); g.uboBuf = 0; }
    g.width = 0;
    g.height = 0;
    g.frame = 0;
    g.computeFailed = false;
}

} // namespace Cubewright::RT
