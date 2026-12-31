// src/graphics/vulkan/postprocess.cpp
// 统一后处理：景深/运动模糊/体积雾与光束计算、1/4分辨率Bloom计算，以及混合渲染的HDR合成中间目标。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include "utils/paths.h"

namespace Cubewright::VK {
namespace {

const std::string kBloomSpv = Paths::ResourcePath("shaders/compute/rt_bloom.comp.spv");
const std::string kPostFxSpv = Paths::ResourcePath("shaders/compute/rt_postfx.comp.spv");

// 与rt_bloom.slang的BloomParams(scalar布局)一致（32字节）
struct BloomUbo {
    float sourceW;
    float sourceH;
    float outputW;
    float outputH;
    float threshold;
    float radiusPx;
    float exposure;
    float pad;
};
static_assert(sizeof(BloomUbo) == 32, "BloomUbo大小必须与rt_bloom反射一致");

// 与rt_postfx.slang的PostFxParams(scalar布局)一致（240字节）
struct PostFxUbo {
    float resX, resY, nearZ, farZ;
    int dofEnabled, autoFocus;
    float focusDistance, dofAperture;
    float dofMaxRadius;
    int motionEnabled;
    float motionStrength;
    int motionSource;
    int fogEnabled;
    float fogDensity, fogMaxOpacity, shaftIntensity;
    float shaftDecay, shaftThreshold, exposure, fogR;
    float fogG, fogB, sunX, sunY;
    int useAccum, depthMode;
    float pad0, pad1;
    float invViewProj[16];
    float prevViewProj[16];
};
static_assert(sizeof(PostFxUbo) == 240, "PostFxUbo大小必须与rt_postfx反射一致");

bool g_bloomFailed = false;
bool g_postFxFailed = false;

bool EnsurePostTarget(int width, int height) {
    if (!g || width <= 0 || height <= 0) return false;
    RenderTarget& t = g->postTarget;
    if (t.color != VK_NULL_HANDLE && t.w == width && t.h == height) return true;
    DestroyTarget(t);
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, 1, kHdrColorFormat,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     &t.color, &t.colorMem))
        return false;
    t.colorView = CreateImageView(t.color, kHdrColorFormat, VK_IMAGE_VIEW_TYPE_2D,
                                  VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
    if (t.colorView == VK_NULL_HANDLE) {
        DestroyTarget(t);
        return false;
    }
    t.w = width;
    t.h = height;
    t.colorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    t.depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

bool PostFxNeeded(const DisplaySetup& d) {
    return d.dofEnabled || d.motionBlurEnabled || d.fogEnabled;
}

} // namespace

bool EnsurePostResources(int width, int height) {
    if (!g || !g->device || width <= 0 || height <= 0) return false;

    if (g->bloomPipe.pipeline == VK_NULL_HANDLE && !g_bloomFailed) {
        g->bloomPipe = CreateComputePipeline("bloom", kBloomSpv.c_str());
        if (g->bloomPipe.pipeline == VK_NULL_HANDLE) {
            g_bloomFailed = true;
            std::cerr << "[Post] Bloom计算管线创建失败（将关闭Bloom，其余色调链正常）" << std::endl;
        }
    }
    if (g->bloomPipe.pipeline == VK_NULL_HANDLE) return false;
    if (g->bloomUbo == 0) g->bloomUbo = CreateUniformBuffer(sizeof(BloomUbo));
    if (g->bloomUbo == 0 || g->setBloom == VK_NULL_HANDLE) return false;

    // 后处理栈资源（失败时不影响Bloom与色调链）
    if (g->postFxPipe.pipeline == VK_NULL_HANDLE && !g_postFxFailed) {
        g->postFxPipe = CreateComputePipeline("postfx", kPostFxSpv.c_str());
        if (g->postFxPipe.pipeline == VK_NULL_HANDLE) {
            g_postFxFailed = true;
            std::cerr << "[Post] 后处理栈计算管线创建失败（景深/运动模糊/体积雾将关闭）" << std::endl;
        }
    }
    if (g->postFxPipe.pipeline != VK_NULL_HANDLE) {
        if (g->postFxUbo == 0) g->postFxUbo = CreateUniformBuffer(sizeof(PostFxUbo));
        if (g->postFxImg != 0 && (g->postFxW != width || g->postFxH != height)) {
            DestroyFloatImage(g->postFxImg);
            g->postFxImg = 0;
        }
        if (g->postFxImg == 0) {
            g->postFxImg = CreateStorageImage(width, height, kHdrColorFormat);
            if (g->postFxImg == 0) {
                std::cerr << "[Post] 后处理输出图像创建失败" << std::endl;
            } else {
                g->postFxW = width;
                g->postFxH = height;
            }
        }
    }

    const int bw = std::max(1, (width + 3) / 4);
    const int bh = std::max(1, (height + 3) / 4);
    if (g->bloomImg != 0 && (g->bloomW != bw || g->bloomH != bh)) {
        DestroyFloatImage(g->bloomImg);
        g->bloomImg = 0;
    }
    if (g->bloomImg == 0) {
        g->bloomImg = CreateStorageImage(bw, bh, kHdrColorFormat);
        if (g->bloomImg == 0) {
            std::cerr << "[Post] Bloom输出图像创建失败" << std::endl;
            return false;
        }
        g->bloomW = bw;
        g->bloomH = bh;
    }
    return true;
}

bool ComputePostFx(VkImageView sourceView, VkImageView depthView, VkImageView motionView,
                   int motionSource, int width, int height, const DisplaySetup& display,
                   const PostProcessContext& post, bool useAccum, VkImageView* outView) {
    if (!g || sourceView == VK_NULL_HANDLE || depthView == VK_NULL_HANDLE ||
        motionView == VK_NULL_HANDLE || width <= 0 || height <= 0 || !outView)
        return false;
    *outView = VK_NULL_HANDLE;
    if (!PostFxNeeded(display)) return false;
    if (!EnsurePostResources(width, height)) return false;
    if (!g->frameActive || g->postFxPipe.pipeline == VK_NULL_HANDLE || g->postFxUbo == 0 ||
        g->postFxImg == 0 || g->setPostFx == VK_NULL_HANDLE)
        return false;

    PostFxUbo ubo{};
    ubo.resX = static_cast<float>(width);
    ubo.resY = static_cast<float>(height);
    ubo.nearZ = std::max(post.nearZ, 1e-4f);
    ubo.farZ = std::max(post.farZ, ubo.nearZ + 1e-3f);
    ubo.dofEnabled = display.dofEnabled ? 1 : 0;
    ubo.autoFocus = display.dofAutoFocus ? 1 : 0;
    ubo.focusDistance = std::clamp(display.dofFocusDistance, 0.1f, 500.0f);
    ubo.dofAperture = std::clamp(display.dofAperture, 0.0f, 1.0f);
    ubo.dofMaxRadius = std::clamp(display.dofMaxRadiusPx, 0.0f, 32.0f);
    ubo.motionEnabled = display.motionBlurEnabled ? 1 : 0;
    ubo.motionStrength = std::clamp(display.motionBlurStrength, 0.0f, 1.5f);
    ubo.motionSource = motionSource;
    ubo.fogEnabled = display.fogEnabled ? 1 : 0;
    ubo.fogDensity = std::clamp(display.fogDensity, 0.0f, 0.2f);
    ubo.fogMaxOpacity = std::clamp(display.fogMaxOpacity, 0.0f, 1.0f);
    ubo.shaftIntensity = std::clamp(display.lightShaftIntensity, 0.0f, 3.0f);
    ubo.shaftDecay = std::clamp(display.lightShaftDecay, 0.5f, 0.999f);
    ubo.shaftThreshold = std::clamp(display.lightShaftThreshold, 0.0f, 8.0f);
    ubo.exposure = std::clamp(display.exposure, 1e-4f, 4096.0f);
    ubo.fogR = std::clamp(display.fogColorR, 0.0f, 4.0f);
    ubo.fogG = std::clamp(display.fogColorG, 0.0f, 4.0f);
    ubo.fogB = std::clamp(display.fogColorB, 0.0f, 4.0f);
    ubo.sunX = display.sunScreenX;
    ubo.sunY = display.sunScreenY;
    ubo.useAccum = useAccum ? 1 : 0;
    ubo.depthMode = post.depthMode;
    std::memcpy(ubo.invViewProj, post.invViewProj, sizeof(float) * 16);
    std::memcpy(ubo.prevViewProj, post.prevViewProj, sizeof(float) * 16);
    UpdateBuffer(g->postFxUbo, &ubo, sizeof(ubo));

    UpdateSampledImage(g->setPostFx, 0, sourceView, g->samplerLinearClamp);
    UpdateSampledImage(g->setPostFx, 1, depthView, g->samplerNearestClamp);
    UpdateSampledImage(g->setPostFx, 2, motionView, g->samplerNearestClamp);
    UpdateStorageImage(g->setPostFx, 3, GetFloatView(g->postFxImg));
    UpdateUniformBuffer(g->setPostFx, 4, g->postFxUbo);
    const uint32_t gx = static_cast<uint32_t>((width + 7) / 8);
    const uint32_t gy = static_cast<uint32_t>((height + 7) / 8);
    DispatchCompute(g->postFxPipe, g->setPostFx, gx, gy, 1);
    *outView = GetFloatView(g->postFxImg);
    return *outView != VK_NULL_HANDLE;
}

bool ComputeBloom(VkImageView sourceView, int width, int height, const DisplaySetup& display) {
    if (!g || sourceView == VK_NULL_HANDLE || width <= 0 || height <= 0 || !display.bloomEnabled)
        return false;
    if (!EnsurePostResources(width, height)) return false;
    if (!g->frameActive || g->bloomPipe.pipeline == VK_NULL_HANDLE || g->bloomUbo == 0 ||
        g->bloomImg == 0 || g->setBloom == VK_NULL_HANDLE)
        return false;

    BloomUbo ubo{};
    ubo.sourceW = static_cast<float>(width);
    ubo.sourceH = static_cast<float>(height);
    ubo.outputW = static_cast<float>(g->bloomW);
    ubo.outputH = static_cast<float>(g->bloomH);
    ubo.threshold = std::clamp(display.bloomThreshold, 0.0f, 16.0f);
    ubo.radiusPx = 8.0f + std::clamp(display.bloomRadius, 0.0f, 1.0f) * 56.0f;
    ubo.exposure = std::clamp(display.exposure, 1e-4f, 4096.0f);
    ubo.pad = 0.0f;
    UpdateBuffer(g->bloomUbo, &ubo, sizeof(ubo));

    UpdateSampledImage(g->setBloom, 0, sourceView, g->samplerLinearClamp);
    UpdateStorageImage(g->setBloom, 1, GetFloatView(g->bloomImg));
    UpdateUniformBuffer(g->setBloom, 2, g->bloomUbo);
    const uint32_t gx = static_cast<uint32_t>((g->bloomW + 7) / 8);
    const uint32_t gy = static_cast<uint32_t>((g->bloomH + 7) / 8);
    DispatchCompute(g->bloomPipe, g->setBloom, gx, gy, 1);
    return true;
}

bool PrepareHybridComposite(VkImageView colorSourceView, VkImageView occlusionView,
                            int width, int height, float shadowStrength, float aoStrength) {
    if (!g || !g->frameActive || colorSourceView == VK_NULL_HANDLE || occlusionView == VK_NULL_HANDLE)
        return false;
    if (!EnsurePostTarget(width, height)) return false;
    if (g->pipeHybrid == VK_NULL_HANDLE || g->setHybrid == VK_NULL_HANDLE) return false;

    RenderTarget& t = g->postTarget;
    VkCommandBuffer cmd = g->cmd;
    if (t.colorLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     t.colorLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        t.colorLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    VkClearValue clear{};
    clear.color.float32[0] = 0.02f;
    clear.color.float32[1] = 0.02f;
    clear.color.float32[2] = 0.02f;
    clear.color.float32[3] = 1.0f;
    BeginRendering(cmd, t.colorView, VK_NULL_HANDLE, static_cast<uint32_t>(width),
                   static_cast<uint32_t>(height), clear, false, false);

    WriteSampledImage(g->setHybrid, 0, colorSourceView, g->samplerLinearClamp);
    WriteSampledImage(g->setHybrid, 1, occlusionView, g->samplerLinearClamp);
    struct HybridPc { float shadow; float ao; } pc{shadowStrength, aoStrength};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipeHybrid);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->layoutHybrid, 0, 1,
                            &g->setHybrid, 0, nullptr);
    vkCmdPushConstants(cmd, g->layoutHybrid, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &g->quadBuf, &off);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);

    BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    return true;
}

void DestroyPostProcess() {
    if (!g) return;
    if (g->postFxImg != 0) { DestroyFloatImage(g->postFxImg); g->postFxImg = 0; }
    if (g->postFxUbo != 0) { DestroyBuffer(g->postFxUbo); g->postFxUbo = 0; }
    if (g->postFxPipe.pipeline != VK_NULL_HANDLE) DestroyComputePipeline(g->postFxPipe);
    if (g->setPostFx != VK_NULL_HANDLE) { FreePersistentSet(g->setPostFx); g->setPostFx = VK_NULL_HANDLE; }
    if (g->bloomImg != 0) { DestroyFloatImage(g->bloomImg); g->bloomImg = 0; }
    if (g->bloomUbo != 0) { DestroyBuffer(g->bloomUbo); g->bloomUbo = 0; }
    if (g->bloomPipe.pipeline != VK_NULL_HANDLE) DestroyComputePipeline(g->bloomPipe);
    if (g->setBloom != VK_NULL_HANDLE) { FreePersistentSet(g->setBloom); g->setBloom = VK_NULL_HANDLE; }
    DestroyTarget(g->postTarget);
    g->bloomW = g->bloomH = 0;
    g->postFxW = g->postFxH = 0;
    g_bloomFailed = false;
    g_postFxFailed = false;
}

} // namespace Cubewright::VK
