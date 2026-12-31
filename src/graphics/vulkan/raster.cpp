// src/graphics/vulkan/raster.cpp
// 离屏光栅通道与模型绘制：场景/预览RenderTarget创建与按需重建、Begin/EndRasterPass、模型网格绘制记录、当前激活着色器，以及GPU计时。
#include "pch.h"
#include "graphics/vulkan/internal.h"

namespace Cubewright::VK {

namespace { float g_RasterClearColor[3] = {0.1f, 0.1f, 0.1f}; }
void SetRasterClearColor(float r, float g, float b) { g_RasterClearColor[0] = r; g_RasterClearColor[1] = g; g_RasterClearColor[2] = b; }

// 离屏目标管理
namespace {
bool CreateTargetResources(RenderTarget& t, int w, int h) {
    if (!CreateImage((uint32_t)w, (uint32_t)h, 1, 1, kHdrColorFormat,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     &t.color, &t.colorMem))
        return false;
    t.colorView = CreateImageView(t.color, kHdrColorFormat, VK_IMAGE_VIEW_TYPE_2D,
                                  VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
    if (!t.colorView) { DestroyTarget(t); return false; }

    if (!CreateImage((uint32_t)w, (uint32_t)h, 1, 1, VK_FORMAT_D32_SFLOAT,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     &t.depth, &t.depthMem)) {
        DestroyTarget(t);
        return false;
    }
    t.depthView = CreateImageView(t.depth, VK_FORMAT_D32_SFLOAT, VK_IMAGE_VIEW_TYPE_2D,
                                  VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1);
    if (!t.depthView) { DestroyTarget(t); return false; }
    t.w = w;
    t.h = h;
    t.colorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    t.depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

bool EnsurePreviewTargets() {
    if (!g) return false;
    RenderTarget& t = g->preview;
    if (t.color != VK_NULL_HANDLE && t.w == kPreviewSize && t.h == kPreviewSize) return true;
    DestroyTarget(t);
    if (!CreateTargetResources(t, kPreviewSize, kPreviewSize)) return false;
    const bool ok = SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        BarrierImage(cmd, t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    });
    if (!ok) { DestroyTarget(t); return false; }
    t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    t.depthLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    return true;
}

bool EnsureProjectTargets(int w, int h) {
    if (!g) return false;
    RenderTarget& t = g->project;
    if (t.color != VK_NULL_HANDLE && t.w == w && t.h == h) return true;
    // 旧目标可能被上一帧的绘制引用，但上一帧在BeginFrame已等待围栏完成
    DestroyTarget(t);
    if (!CreateTargetResources(t, w, h)) return false;
    return true;
}
} // namespace

// 场景/预览通道与模型绘制
void BeginRasterPass(int width, int height) {
    if (!g || !g->frameActive || width <= 0 || height <= 0) return;
    if (g->passActive) {
        // 隐式结束上一个通道
        if (g->passPreview) EndPreviewRaster();
        else EndRasterPass();
    }
    if (!EnsureProjectTargets(width, height)) return;
    RenderTarget& t = g->project;
    VkCommandBuffer cmd = g->cmd;
    if (t.colorLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     t.colorLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        t.colorLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (t.depthLayout != VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL) {
        BarrierImage(cmd, t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1,
                     t.depthLayout, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
        t.depthLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    }
    VkClearValue clear{};
    clear.color.float32[0] = g_RasterClearColor[0];
    clear.color.float32[1] = g_RasterClearColor[1];
    clear.color.float32[2] = g_RasterClearColor[2];
    clear.color.float32[3] = 1.0f;
    BeginRendering(cmd, t.colorView, t.depthView, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                   clear, true, true);
    g->passActive = true;
    g->passPreview = false;
    g->passW = width;
    g->passH = height;
}

void EndRasterPass() {
    if (!g || !g->frameActive || !g->passActive || g->passPreview) return;
    vkCmdEndRendering(g->cmd);
    g->passActive = false;
    RenderTarget& t = g->project;
    if (t.color != VK_NULL_HANDLE) {
        BarrierImage(g->cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    // 深度转入只读采样布局：统一后处理（景深/运动模糊/体积雾）读取场景深度
    if (t.depth != VK_NULL_HANDLE && t.depthLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        BarrierImage(g->cmd, t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1,
                     t.depthLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        t.depthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
}

void BeginPreviewRaster() {
    if (!g || !g->frameActive || g->passActive) return;
    if (!EnsurePreviewTargets()) return;
    RenderTarget& t = g->preview;
    VkCommandBuffer cmd = g->cmd;
    if (t.colorLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     t.colorLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        t.colorLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (t.depthLayout != VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL) {
        BarrierImage(cmd, t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1,
                     t.depthLayout, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
        t.depthLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    }
    VkClearValue clear{};
    clear.color.float32[0] = 0.1f;
    clear.color.float32[1] = 0.1f;
    clear.color.float32[2] = 0.1f;
    clear.color.float32[3] = 1.0f;
    BeginRendering(cmd, t.colorView, t.depthView, kPreviewSize, kPreviewSize, clear, true, true);
    g->passActive = true;
    g->passPreview = true;
    g->passW = kPreviewSize;
    g->passH = kPreviewSize;
}

void EndPreviewRaster() {
    if (!g || !g->frameActive || !g->passActive || !g->passPreview) return;
    vkCmdEndRendering(g->cmd);
    g->passActive = false;
    g->passPreview = false;
    RenderTarget& t = g->preview;
    if (t.color != VK_NULL_HANDLE) {
        BarrierImage(g->cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
}

uint64_t PreviewImGuiId() {
    if (!g || !g->imguiReady) return 0;
    if (!EnsurePreviewTargets()) return 0;
    if (g->previewImguiSet == VK_NULL_HANDLE) {
        g->previewImguiSet = ImGui_ImplVulkan_AddTexture(g->samplerLinearClamp, g->preview.colorView,
                                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(g->previewImguiSet));
}

void SetActiveShader(Shader* shader) {
    if (g) g->activeShader = shader;
}

Shader* GetActiveShader() {
    return g ? g->activeShader : nullptr;
}

void RecordModelDraw(Shader* shader, BufHandle vbH, BufHandle ibH, uint32_t indexCount,
                     const ModelTextureSet& textures, const void* skinRows, uint32_t skinBoneCount) {
    if (!g || !g->frameActive || !g->passActive) return;
    Shader* s = g->activeShader ? g->activeShader : shader;
    if (!s || !s->IsValid()) return;
    BufferObj* vb = FindBuf(vbH);
    BufferObj* ib = FindBuf(ibH);
    if (!vb || !ib || indexCount == 0) return;

    const uint32_t uboSize = s->GetUboSize();
    const void* uboData = s->GetUboData();
    if (!uboData || uboSize == 0) return;

    VkDeviceSize uboAlign = static_cast<VkDeviceSize>(g->devProps.limits.minUniformBufferOffsetAlignment);
    if (uboAlign == 0) uboAlign = 64;
    const VkDeviceSize uboOff = (g->arenaOffset + uboAlign - 1) & ~(uboAlign - 1);
    if (uboOff + uboSize > g->arenaSize) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::cerr << "[VK] 模型常量 Arena 溢出，部分模型绘制被跳过" << std::endl;
        }
        return;
    }
    memcpy(static_cast<uint8_t*>(g->arenaMapped) + uboOff, uboData, uboSize);
    g->arenaOffset = uboOff + uboSize;

    // 蒙皮行数据：每骨骼8个vec4（3行点变换矩阵+ 3行法线矩阵+填充），不足时使用单位骨骼
    VkDeviceSize skinAlign = static_cast<VkDeviceSize>(g->devProps.limits.minStorageBufferOffsetAlignment);
    if (skinAlign == 0) skinAlign = 256;
    const VkDeviceSize skinOff = (g->arenaOffset + skinAlign - 1) & ~(skinAlign - 1);
    const VkDeviceSize skinBytes = (skinRows && skinBoneCount > 0)
                                       ? static_cast<VkDeviceSize>(skinBoneCount) * 8ull * 16ull
                                       : 8ull * 16ull;
    if (skinOff + skinBytes > g->arenaSize) {
        static bool warnedSkin = false;
        if (!warnedSkin) {
            warnedSkin = true;
            std::cerr << "[VK] 模型蒙皮 Arena 溢出，部分模型绘制被跳过" << std::endl;
        }
        return;
    }
    if (skinRows && skinBoneCount > 0) {
        memcpy(static_cast<uint8_t*>(g->arenaMapped) + skinOff, skinRows, static_cast<size_t>(skinBytes));
    } else {
        // 单位骨骼：点矩阵与法线矩阵均为单位阵（8个vec4）
        float ident[8][4] = {
            {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1},
            {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}
        };
        memcpy(static_cast<uint8_t*>(g->arenaMapped) + skinOff, ident, sizeof(ident));
    }
    g->arenaOffset = skinOff + skinBytes;

    VkDescriptorSet texSet = GetOrCreateTextureSet(textures);
    if (texSet == VK_NULL_HANDLE) return;

    VkCommandBuffer cmd = g->cmd;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s->GetPipeline());
    // set0包含binding0(动态UBO) 与binding1(动态SSBO)，动态偏移顺序按绑定号排列
    uint32_t dyn[2] = {static_cast<uint32_t>(uboOff), static_cast<uint32_t>(skinOff)};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->modelPipeLayout, 0, 1,
                            &g->arenaSet, 2, dyn);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->modelPipeLayout, 1, 1,
                            &texSet, 0, nullptr);
    VkDeviceSize vboff = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vb->buf, &vboff);
    vkCmdBindIndexBuffer(cmd, ib->buf, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, indexCount, 1, 0, 0, 0);
}

// GPU计时
void TimerBegin() {
    if (!g || !g->frameActive || g->timerInFrame) return;
    vkCmdResetQueryPool(g->cmd, g->timerPool, 0, 2);
    vkCmdWriteTimestamp2(g->cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g->timerPool, 0);
    g->timerInFrame = true;
}

void TimerEnd() {
    if (!g || !g->frameActive || !g->timerInFrame) return;
    vkCmdWriteTimestamp2(g->cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, g->timerPool, 1);
    g->timerInFrame = false;
    g->timerPending = true;
}

double LastGpuTimeMs() {
    return g ? g->lastGpuMs : 0.0;
}

} // namespace Cubewright::VK
