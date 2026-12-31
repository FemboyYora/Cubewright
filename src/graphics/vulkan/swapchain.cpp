// src/graphics/vulkan/swapchain.cpp
// 交换链与帧呈现：交换链创建/重建，BeginFrame/EndFrame帧命令录制与提交，呈现通道（光栅/路径追踪/混合/调试）绘制，窗口截图回读。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include <cstring>

namespace Cubewright::VK {

// 交换链与呈现绘制
namespace {
bool CreateSwapchainInternal(VkSwapchainKHR old, VkSwapchainKHR* outSC) {
    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->phys, g->surface, &caps) != VK_SUCCESS) return false;

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, g->surface, &fmtCount, nullptr);
    if (fmtCount == 0) return false;
    std::vector<VkSurfaceFormatKHR> formats(fmtCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g->phys, g->surface, &fmtCount, formats.data());
    VkSurfaceFormatKHR chosen = formats[0];
    bool found = false;
    for (const auto& f : formats) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f; found = true; break;
        }
    }
    if (!found) {
        for (const auto& f : formats) {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM) { chosen = f; found = true; break; }
        }
    }
    if (!found) {
        for (const auto& f : formats) {
            if (f.format == VK_FORMAT_R8G8B8A8_UNORM) { chosen = f; found = true; break; }
        }
    }

    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX || ext.width == 0 || ext.height == 0) {
        int fbw = 0, fbh = 0;
        glfwGetFramebufferSize(g->window, &fbw, &fbh);
        if (fbw <= 0 || fbh <= 0) return false;
        ext.width = std::clamp(static_cast<uint32_t>(fbw), caps.minImageExtent.width, caps.maxImageExtent.width);
        ext.height = std::clamp(static_cast<uint32_t>(fbh), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (ext.width == 0 || ext.height == 0) return false;

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) imageCount = caps.maxImageCount;

    uint32_t pmCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, g->surface, &pmCount, nullptr);
    std::vector<VkPresentModeKHR> modes(pmCount);
    if (pmCount > 0) vkGetPhysicalDeviceSurfacePresentModesKHR(g->phys, g->surface, &pmCount, modes.data());
    VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR;
    if (!g->vsync) {
        bool hasMailbox = false, hasImmediate = false;
        for (auto m : modes) {
            if (m == VK_PRESENT_MODE_MAILBOX_KHR) hasMailbox = true;
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) hasImmediate = true;
        }
        if (hasMailbox) pm = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (hasImmediate) pm = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        const VkCompositeAlphaFlagBitsKHR cands[] = {
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR
        };
        for (auto c : cands) if (caps.supportedCompositeAlpha & c) { alpha = c; break; }
    }

    // 交换链图像作为截图回读源（若不支持TRANSFER_SRC则关闭截图拷贝）
    g->swapCanCapture = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;

    VkSwapchainCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface = g->surface;
    ci.minImageCount = imageCount;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    (g->swapCanCapture ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.queueFamilyIndexCount = 0;
    ci.pQueueFamilyIndices = nullptr;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = alpha;
    ci.presentMode = pm;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = old;

    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkResult r = vkCreateSwapchainKHR(g->device, &ci, nullptr, &sc);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateSwapchainKHR 失败: " << r << std::endl;
        return false;
    }
    g->swapFormat = chosen.format;
    g->swapExtent = ext;
    g->swapMinImageCount = imageCount;
    *outSC = sc;
    return true;
}

} // namespace

bool RecreateSwapchain() {
    if (!g || g->device == VK_NULL_HANDLE || g->window == nullptr) return false;
    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(g->window, &fbw, &fbh);
    if (fbw <= 0 || fbh <= 0) return false;   // 最小化

    vkDeviceWaitIdle(g->device);

    VkSwapchainKHR newSC = VK_NULL_HANDLE;
    if (!CreateSwapchainInternal(g->swapchain, &newSC)) return false;

    for (auto v : g->swapViews) if (v) vkDestroyImageView(g->device, v, nullptr);
    g->swapViews.clear();
    g->swapImages.clear();
    g->swapLayouts.clear();
    if (g->swapchain != VK_NULL_HANDLE) vkDestroySwapchainKHR(g->device, g->swapchain, nullptr);
    g->swapchain = newSC;

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(g->device, g->swapchain, &count, nullptr);
    if (count == 0) return false;
    g->swapImages.resize(count);
    vkGetSwapchainImagesKHR(g->device, g->swapchain, &count, g->swapImages.data());
    g->swapViews.resize(count, VK_NULL_HANDLE);
    g->swapLayouts.assign(count, VK_IMAGE_LAYOUT_UNDEFINED);
    for (uint32_t i = 0; i < count; ++i) {
        g->swapViews[i] = CreateImageView(g->swapImages[i], g->swapFormat, VK_IMAGE_VIEW_TYPE_2D,
                                          VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        if (g->swapViews[i] == VK_NULL_HANDLE) return false;
    }
    g->swapDirty = false;
    return true;
}

// 统一后处理预处理：混合模式先合成到RGBA16F中间目标，随后按需计算Bloom并绑定显示描述符。
// 必须在交换链BeginRendering之前调用（内部可能切换渲染目标/调度计算）。
void PreparePostPass(int width, int height) {
    if (!g) return;
    PresentInfo& p = g->present;
    p.displayReady = false;
    if (p.kind == PresentKind::None || p.kind == PresentKind::Debug) return;

    VkImageView sourceView = VK_NULL_HANDLE;
    if (p.kind == PresentKind::Raster) {
        if (g->project.colorView != VK_NULL_HANDLE) sourceView = g->project.colorView;
    } else if (p.kind == PresentKind::Hybrid) {
        FloatObj* occ = FindFloat(p.img0);
        if (g->project.colorView != VK_NULL_HANDLE && occ &&
            PrepareHybridComposite(g->project.colorView, occ->view, width, height, p.p0, p.p1)) {
            sourceView = g->postTarget.colorView;
        } else if (g->project.colorView != VK_NULL_HANDLE) {
            // 回退：混合合成失败时直接显示线性HDR场景（无阴影/AO叠加）
            sourceView = g->project.colorView;
        }
    } else if (p.kind == PresentKind::Accum) {
        FloatObj* f = FindFloat(p.img0);
        if (f) sourceView = f->view;
    }
    if (sourceView == VK_NULL_HANDLE) return;

    const bool resourcesOk = EnsurePostResources(width, height);

    // 后处理栈（景深/运动模糊/体积雾与光束）：在Bloom和色调映射之前对线性HDR场景处理
    VkImageView depthView = VK_NULL_HANDLE;
    if (p.post.depth != 0) {
        if (FloatObj* d = FindFloat(p.post.depth)) depthView = d->view;
    } else if ((p.kind == PresentKind::Raster || p.kind == PresentKind::Hybrid) &&
               g->project.depthView != VK_NULL_HANDLE) {
        depthView = g->project.depthView;
    }
    VkImageView motionView = VK_NULL_HANDLE;
    int motionSource = 0;
    if (p.post.motion != 0) {
        if (FloatObj* m = FindFloat(p.post.motion)) {
            motionView = m->view;
            motionSource = 1;
        }
    } else if (p.post.cameraMotion) {
        motionSource = 2; // 光栅/混合：用viewProj+深度重建相机运动
    }
    if (depthView != VK_NULL_HANDLE && resourcesOk) {
        if (motionView == VK_NULL_HANDLE) {
            if (TextureObj* wt = FindTex(g->whiteTex)) motionView = wt->view;
        }
        if (motionView != VK_NULL_HANDLE) {
            VkImageView postView = VK_NULL_HANDLE;
            if (ComputePostFx(sourceView, depthView, motionView, motionSource, width, height,
                              p.display, p.post, p.kind == PresentKind::Accum && p.useAccum,
                              &postView) && postView != VK_NULL_HANDLE) {
                sourceView = postView;
            }
        }
    }

    bool bloomOk = false;
    if (resourcesOk && p.display.bloomEnabled)
        bloomOk = ComputeBloom(sourceView, width, height, p.display);
    p.display.bloomEnabled = bloomOk;

    WriteSampledImage(g->setDisplay, 0, sourceView, g->samplerLinearClamp);
    VkImageView bloomView = (g->bloomImg != 0) ? GetFloatView(g->bloomImg) : VK_NULL_HANDLE;
    if (bloomView == VK_NULL_HANDLE) {
        if (TextureObj* wt = FindTex(g->whiteTex)) bloomView = wt->view;
    }
    if (bloomView == VK_NULL_HANDLE) return;
    WriteSampledImage(g->setDisplay, 1, bloomView, g->samplerLinearClamp);
    p.displayReady = true;
}

void DrawPresent(VkCommandBuffer cmd) {
    PresentInfo& p = g->present;
    if (p.kind == PresentKind::None) return;

    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(g->swapExtent.width);
    vp.height = static_cast<float>(g->swapExtent.height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    VkRect2D sc{};
    sc.offset = {0, 0};
    sc.extent = g->swapExtent;

    auto drawQuad = [&](VkPipeline pipe, VkPipelineLayout layout, VkDescriptorSet set,
                        const void* pc, uint32_t pcSize) {
        if (pipe == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        if (pcSize > 0) vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, pcSize, pc);
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &g->quadBuf, &off);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    };

    switch (p.kind) {
        case PresentKind::Raster:
        case PresentKind::Accum:
        case PresentKind::Hybrid: {
            if (!p.displayReady) break;
            // 统一显示：曝光/色调映射/sRGB/饱和度对比度/Bloom/镜头效果/体积光束（96字节，与rt_display.slang一致）
            struct DisplayPc {
                float exposure;
                int useAccum;
                int toneMap;
                float saturation;
                float contrast;
                float bloomIntensity;
                int bloomEnabled;
                int lensEnabled;
                float vignette;
                float chromaticAberration;
                float filmGrain;
                float flareIntensity;
                float time;
                float aspect;
                float sunX;
                float sunY;
                float sunVisibility;
                float shaftIntensity;
                float shaftDecay;
                float lensPad0;
                float lensPad1;
                float lensPad2;
            } pc{p.display.exposure,
                 (p.kind == PresentKind::Accum && p.useAccum) ? 1 : 0,
                 p.display.toneMap,
                 p.display.saturation,
                 p.display.contrast,
                 p.display.bloomIntensity,
                 p.display.bloomEnabled ? 1 : 0,
                 p.display.lensEffectsEnabled ? 1 : 0,
                 p.display.vignette,
                 p.display.chromaticAberration,
                 p.display.filmGrain,
                 p.display.lensFlareIntensity,
                 static_cast<float>(ImGui::GetTime()),
                 g->swapExtent.height > 0 ? static_cast<float>(g->swapExtent.width) /
                                                static_cast<float>(g->swapExtent.height)
                                          : 1.0f,
                 p.display.sunScreenX,
                 p.display.sunScreenY,
                 p.display.fogEnabled ? p.display.sunVisibility : 0.0f,
                 p.display.lightShaftIntensity,
                 p.display.lightShaftDecay,
                 0.0f,
                 0.0f,
                 0.0f};
            drawQuad(g->pipeDisplay, g->layoutDisplay, g->setDisplay, &pc, sizeof(pc));
            break;
        }
        case PresentKind::Debug: {
            FloatObj* f0 = FindFloat(p.img0);
            FloatObj* f1 = FindFloat(p.img1);
            if (!f0 || !f1) break;
            WriteSampledImage(g->setDebug, 0, f0->view, g->samplerLinearClamp);
            WriteSampledImage(g->setDebug, 1, f1->view, g->samplerLinearClamp);
            struct { int mode; float depthRange; float heatGain; } pc{p.mode, p.p0, p.p1};
            drawQuad(g->pipeDebug, g->layoutDebug, g->setDebug, &pc, sizeof(pc));
            break;
        }
        default:
            break;
    }
}


// 公共接口：帧生命周期
bool BeginFrame() {
    if (!g || !g->ready) return false;
    if (g->deviceLost) return false;

    if (g->frameSubmitted) {
        // 有限等待上一帧栅栏（10秒）：正常帧耗时为毫秒级；若GPU异常挂起（驱动超时），
        // 不至于让主线程永久阻塞在无限等待上，超时后请求关闭窗口走正常清理退出流程。
        const VkResult wr = vkWaitForFences(g->device, 1, &g->frameFence, VK_TRUE,
                                            10ull * 1000ull * 1000ull * 1000ull);
        if (wr == VK_TIMEOUT) {
            std::cerr << "[VK] 等待上一帧栅栏超时（GPU 无响应），请求退出" << std::endl;
            g->deviceLost = true;
            glfwSetWindowShouldClose(g->window, GLFW_TRUE);
            return false;
        }
        g->frameSubmitted = false;
        if (g->timerPending) {
            uint64_t ts[2] = {0, 0};
            VkResult qr = vkGetQueryPoolResults(g->device, g->timerPool, 0, 2, sizeof(ts), ts,
                                                sizeof(uint64_t),
                                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            if (qr == VK_SUCCESS && ts[1] >= ts[0]) {
                g->lastGpuMs = static_cast<double>(ts[1] - ts[0]) *
                               static_cast<double>(g->devProps.limits.timestampPeriod) / 1e6;
            }
            g->timerPending = false;
        }
    }

    // 上一帧围栏已等待：安全释放此前登记的延迟纹理
    FlushPendingTextureDeletes();

    g->present = PresentInfo{};
    g->frameActive = false;
    g->passActive = false;
    g->passPreview = false;

    if (g->swapDirty || g->swapchain == VK_NULL_HANDLE) {
        if (!RecreateSwapchain()) return false;
    }

    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(g->window, &fbw, &fbh);
    if (fbw <= 0 || fbh <= 0) return false;

    uint32_t idx = 0;
    VkResult r = vkAcquireNextImageKHR(g->device, g->swapchain, UINT64_MAX, g->semAcquire, VK_NULL_HANDLE, &idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        if (!RecreateSwapchain()) return false;
        r = vkAcquireNextImageKHR(g->device, g->swapchain, UINT64_MAX, g->semAcquire, VK_NULL_HANDLE, &idx);
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        if (r == VK_ERROR_OUT_OF_DATE_KHR) g->swapDirty = true;
        return false;
    }
    g->curImage = idx;

    vkResetCommandPool(g->device, g->framePool, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(g->cmd, &bi) != VK_SUCCESS) return false;

    g->frameActive = true;
    g->arenaOffset = 0;
    g->timerInFrame = false;
    // 帧首全局屏障：保证上一帧的设备写入对本帧可见
    FullBarrier(g->cmd);
    return true;
}

void EndFrame() {
    if (!g || !g->frameActive) return;
    VkCommandBuffer cmd = g->cmd;

    // 若场景/预览通道尚未收尾，补结束并转可采样布局
    if (g->passActive) {
        vkCmdEndRendering(cmd);
        g->passActive = false;
        if (g->passPreview) {
            RenderTarget& t = g->preview;
            BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        } else {
            RenderTarget& t = g->project;
            if (t.color != VK_NULL_HANDLE) {
                BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            if (t.depth != VK_NULL_HANDLE && t.depthLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                BarrierImage(cmd, t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1,
                             t.depthLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                t.depthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
        }
        g->passPreview = false;
    }

    // 统一后处理：Bloom计算/混合HDR合成必须在交换链渲染通道之前完成
    PreparePostPass(static_cast<int>(g->swapExtent.width), static_cast<int>(g->swapExtent.height));

    const uint32_t idx = g->curImage;
    VkImage swapImg = g->swapImages[idx];
    VkImageView swapView = g->swapViews[idx];

    SwapBarrier(cmd, swapImg, g->swapLayouts[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    g->swapLayouts[idx] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkClearValue clear{};
    clear.color.float32[0] = 0.1f;
    clear.color.float32[1] = 0.1f;
    clear.color.float32[2] = 0.1f;
    clear.color.float32[3] = 1.0f;
    BeginRendering(cmd, swapView, VK_NULL_HANDLE, g->swapExtent.width, g->swapExtent.height, clear, false, false);

    DrawPresent(cmd);

    if (g->imguiReady) {
        ImDrawData* dd = ImGui::GetDrawData();
        if (dd) ImGui_ImplVulkan_RenderDrawData(dd, cmd);
    }

    vkCmdEndRendering(cmd);

    // 截图：把交换链最终画面（Present* + ImGui）拷贝到常驻映射缓冲，随后仍转回呈现布局。
    const uint32_t capW = g->swapExtent.width, capH = g->swapExtent.height;
    bool captureRecorded = false;
    if (g->captureRequested) {
        g->captureRequested = false;
        const size_t capBytes = static_cast<size_t>(capW) * capH * 4;
        if (!g->swapCanCapture) {
            std::cerr << "[VK] 截图失败：当前交换链不支持 TRANSFER_SRC" << std::endl;
        } else if (capW > 0 && capH > 0) {
            if (g->captureStaging.buf == VK_NULL_HANDLE || g->captureStaging.size != capBytes) {
                DestroyStaging(g->captureStaging);
                if (!CreateStaging(capBytes, g->captureStaging)) {
                    std::cerr << "[VK] 截图失败：回读缓冲区创建失败" << std::endl;
                }
            }
            if (g->captureStaging.buf != VK_NULL_HANDLE && g->captureStaging.size >= capBytes) {
                SwapBarrierEx(cmd, swapImg,
                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                VkBufferImageCopy region{};
                region.bufferOffset = 0;
                region.bufferRowLength = 0;
                region.bufferImageHeight = 0;
                region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                region.imageSubresource.mipLevel = 0;
                region.imageSubresource.baseArrayLayer = 0;
                region.imageSubresource.layerCount = 1;
                region.imageOffset = {0, 0, 0};
                region.imageExtent = {capW, capH, 1};
                vkCmdCopyImageToBuffer(cmd, swapImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       g->captureStaging.buf, 1, &region);
                SwapBarrierEx(cmd, swapImg,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                              VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                              VK_PIPELINE_STAGE_2_NONE, 0);
                captureRecorded = true;
            }
        }
    }
    if (!captureRecorded)
        SwapBarrier(cmd, swapImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    g->swapLayouts[idx] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        g->frameActive = false;
        return;
    }

    VkSemaphoreSubmitInfo waitSI{};
    waitSI.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    waitSI.semaphore = g->semAcquire;
    waitSI.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    waitSI.deviceIndex = 0;

    VkCommandBufferSubmitInfo cbSI{};
    cbSI.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cbSI.commandBuffer = cmd;
    cbSI.deviceMask = 0;

    VkSemaphoreSubmitInfo sigSI{};
    sigSI.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    sigSI.semaphore = g->semRender;
    sigSI.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    sigSI.deviceIndex = 0;

    VkSubmitInfo2 si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si.waitSemaphoreInfoCount = 1;
    si.pWaitSemaphoreInfos = &waitSI;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbSI;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = &sigSI;

    vkResetFences(g->device, 1, &g->frameFence);
    VkResult r = vkQueueSubmit2(g->queue, 1, &si, g->frameFence);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkQueueSubmit2 失败: " << r << std::endl;
        g->frameActive = false;
        g->timerPending = false;
        return;
    }
    g->frameSubmitted = true;
    g->frameActive = false;

    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &g->semRender;
    pi.swapchainCount = 1;
    pi.pSwapchains = &g->swapchain;
    pi.pImageIndices = &idx;
    VkResult pr = vkQueuePresentKHR(g->queue, &pi);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) g->swapDirty = true;

    // 截图回读：等待本帧提交完成（仅有截图请求时同步，正常帧不等），把交换链像素转成RGBA8暂存。
    if (captureRecorded) {
        const VkResult wr = vkWaitForFences(g->device, 1, &g->frameFence, VK_TRUE,
                                            5ull * 1000ull * 1000ull * 1000ull);
        if (wr == VK_SUCCESS && g->captureStaging.mapped) {
            const size_t pixels = static_cast<size_t>(capW) * capH;
            const uint8_t* src = static_cast<const uint8_t*>(g->captureStaging.mapped);
            g->capturePixels.resize(pixels * 4);
            if (g->swapFormat == VK_FORMAT_B8G8R8A8_UNORM) {
                for (size_t i = 0; i < pixels; ++i) {
                    g->capturePixels[i * 4 + 0] = src[i * 4 + 2];
                    g->capturePixels[i * 4 + 1] = src[i * 4 + 1];
                    g->capturePixels[i * 4 + 2] = src[i * 4 + 0];
                    g->capturePixels[i * 4 + 3] = src[i * 4 + 3];
                }
            } else {
                std::memcpy(g->capturePixels.data(), src, pixels * 4);
            }
            g->captureW = capW;
            g->captureH = capH;
            g->captureReady = true;
        } else {
            std::cerr << "[VK] 截图失败：等待回读帧完成超时或映射无效" << std::endl;
        }
    }
}

void RequestScreenshot() {
    if (g) g->captureRequested = true;
}

bool TakeScreenshot(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    if (!g || !g->captureReady) return false;
    rgba = std::move(g->capturePixels);
    width = g->captureW;
    height = g->captureH;
    g->capturePixels.clear();
    g->captureW = g->captureH = 0;
    g->captureReady = false;
    return true;
}

VkCommandBuffer Cmd() { return g ? g->cmd : VK_NULL_HANDLE; }
VkDevice Device() { return g ? g->device : VK_NULL_HANDLE; }
VkFormat SwapchainFormat() { return g ? g->swapFormat : VK_FORMAT_UNDEFINED; }
VkExtent2D SwapchainExtent() { return g ? g->swapExtent : VkExtent2D{0, 0}; }

// 呈现选择
void PresentRaster(const DisplaySetup& display, const PostProcessContext& post) {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Raster;
    g->present.display = display;
    g->present.post = post;
}

void PresentAccumulation(ImgHandle img, const DisplaySetup& display, bool useAccum,
                         const PostProcessContext& post) {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Accum;
    g->present.img0 = img;
    g->present.useAccum = useAccum;
    g->present.display = display;
    g->present.post = post;
}

void PresentHybrid(ImgHandle occlusion, float shadowStrength, float aoStrength,
                   const DisplaySetup& display, const PostProcessContext& post) {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Hybrid;
    g->present.img0 = occlusion;
    g->present.p0 = shadowStrength;
    g->present.p1 = aoStrength;
    g->present.display = display;
    g->present.post = post;
}

void PresentDebug(ImgHandle primary, ImgHandle stats, int mode, float depthRange, float heatGain) {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Debug;
    g->present.img0 = primary;
    g->present.img1 = stats;
    g->present.mode = mode;
    g->present.p0 = depthRange;
    g->present.p1 = heatGain;
}

} // namespace Cubewright::VK
