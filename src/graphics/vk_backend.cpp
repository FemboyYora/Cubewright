// src/graphics/vk_backend.cpp
// Cubewright Vulkan1.3渲染后端实现。
// 设计要点见include/graphics/vk.h。
#include "pch.h"
#include "graphics/vk.h"
#include "graphics/shader.h"

#ifndef GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#endif
#include <GLFW/glfw3native.h>
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>

namespace Cubewright::VK {
namespace {

constexpr int kPreviewSize = 1024;
constexpr VkDeviceSize kArenaBytes = 32ull * 1024ull * 1024ull;

// ---------------------------------------------------------------------------
// 内部资源包装
// ---------------------------------------------------------------------------
struct BufferObj {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    size_t size = 0;
    size_t allocSize = 0;
};

struct TextureObj {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    int w = 0, h = 0;
    uint32_t mips = 1;
    bool mipmaps = false;
    VkDescriptorSet imguiSet = VK_NULL_HANDLE;
    std::vector<uint8_t> cpu;
};

struct FloatObj {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    int w = 0, h = 0;
};

struct ArrayObj {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    int w = 0, h = 0;
    uint32_t layers = 0;
};

struct RenderTarget {
    VkImage color = VK_NULL_HANDLE;
    VkDeviceMemory colorMem = VK_NULL_HANDLE;
    VkImageView colorView = VK_NULL_HANDLE;
    VkImage depth = VK_NULL_HANDLE;
    VkDeviceMemory depthMem = VK_NULL_HANDLE;
    VkImageView depthView = VK_NULL_HANDLE;
    int w = 0, h = 0;
    VkImageLayout colorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct Staging {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    size_t size = 0;
};

enum class PresentKind { None, Raster, Accum, Hybrid, Debug };

struct PresentInfo {
    PresentKind kind = PresentKind::None;
    ImgHandle img0 = 0, img1 = 0;
    float exposure = 1.0f;
    float p0 = 0.0f, p1 = 0.0f;
    int mode = 0;
    int toneMap = 0;
    float saturation = 1.0f;
    float contrast = 1.0f;
    bool useAccum = false;
};

// ---------------------------------------------------------------------------
// 全局后端状态
// ---------------------------------------------------------------------------
struct Backend {
    GLFWwindow* window = nullptr;
    bool ready = false;

    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties devProps{};
    VkPhysicalDeviceMemoryProperties memProps{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    std::string versionStr;

    // 交换链
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> swapImages;
    std::vector<VkImageView> swapViews;
    std::vector<VkImageLayout> swapLayouts;
    VkFormat swapFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D swapExtent{0, 0};
    uint32_t swapMinImageCount = 2;
    bool swapDirty = false;
    bool vsync = true;
    uint32_t curImage = 0;
    bool swapCanCapture = false; // 交换链图像是否支持 TRANSFER_SRC（截图回读）

    // 截图回读
    bool captureRequested = false;      // 外部请求：下一帧 EndFrame 记录拷贝
    bool captureReady = false;          // 回读完成，等待 TakeScreenshot 取走
    Staging captureStaging;             // 交换链拷贝目标（host-visible，常驻映射）
    std::vector<uint8_t> capturePixels; // RGBA8（首行在上）
    uint32_t captureW = 0, captureH = 0;

    // 命令与同步
    VkCommandPool framePool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandPool uploadPool = VK_NULL_HANDLE;
    VkCommandBuffer uploadCmd = VK_NULL_HANDLE;
    VkFence uploadFence = VK_NULL_HANDLE;
    VkFence frameFence = VK_NULL_HANDLE;
    VkSemaphore semAcquire = VK_NULL_HANDLE;
    VkSemaphore semRender = VK_NULL_HANDLE;
    bool frameSubmitted = false;
    bool frameActive = false;
    bool deviceLost = false;      // 帧栅栏等待超时：判定GPU挂起，后续帧直接跳过

    // GPU计时
    VkQueryPool timerPool = VK_NULL_HANDLE;
    bool timerInFrame = false;
    bool timerPending = false;
    double lastGpuMs = 0.0;

    // 描述符
    VkDescriptorPool persistPool = VK_NULL_HANDLE;
    std::recursive_mutex descMutex;

    VkDescriptorSetLayout modelUboLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout modelTexLayout = VK_NULL_HANDLE;
    VkPipelineLayout modelPipeLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout copyLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout displayLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout debugLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout hybridLayout = VK_NULL_HANDLE;
    VkPipelineLayout layoutCopy = VK_NULL_HANDLE;
    VkPipelineLayout layoutDisplay = VK_NULL_HANDLE;
    VkPipelineLayout layoutDebug = VK_NULL_HANDLE;
    VkPipelineLayout layoutHybrid = VK_NULL_HANDLE;
    VkDescriptorSetLayout ptLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout denoiseLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout primaryLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout hybridOccLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout nrdCompLayout = VK_NULL_HANDLE; // NRD合成（diff/spec解码+albedo重调制+emission）
    VkDescriptorSetLayout exposureLayout = VK_NULL_HANDLE; // 自动曝光亮度采样（HDR输入+样本SSBO+参数UBO）

    VkDescriptorSet setCopy = VK_NULL_HANDLE;
    VkDescriptorSet setDisplay = VK_NULL_HANDLE;
    VkDescriptorSet setDebug = VK_NULL_HANDLE;
    VkDescriptorSet setHybrid = VK_NULL_HANDLE;

    VkPipeline pipeCopy = VK_NULL_HANDLE;
    VkPipeline pipeDisplay = VK_NULL_HANDLE;
    VkPipeline pipeDebug = VK_NULL_HANDLE;
    VkPipeline pipeHybrid = VK_NULL_HANDLE;

    VkSampler samplerLinearRepeat = VK_NULL_HANDLE;
    VkSampler samplerLinearClamp = VK_NULL_HANDLE;
    VkSampler samplerNearestClamp = VK_NULL_HANDLE;

    // 全屏三角形
    BufHandle quadBufH = 0;
    VkBuffer quadBuf = VK_NULL_HANDLE;

    // 模型常量缓冲Arena（动态偏移）
    BufHandle arenaBufH = 0;
    VkBuffer arenaBuf = VK_NULL_HANDLE;
    void* arenaMapped = nullptr;
    VkDeviceSize arenaSize = 0;
    VkDeviceSize arenaOffset = 0;
    VkDescriptorSet arenaSet = VK_NULL_HANDLE;

    // 离屏通道
    RenderTarget scene;
    RenderTarget preview;
    VkDescriptorSet previewImguiSet = VK_NULL_HANDLE;
    bool passActive = false;
    bool passPreview = false;
    int passW = 0, passH = 0;

    bool imguiReady = false;
    uint32_t imguiImageCount = 0;

    // 资源表
    std::unordered_map<BufHandle, BufferObj> buffers;
    uint32_t nextBuf = 1;
    std::unordered_map<TexHandle, TextureObj> textures;
    std::vector<TexHandle> pendingTexDeletes; // 延迟销毁队列（BeginFrame等待围栏后/Shutdown时处理）
    uint32_t nextTex = 1;
    std::unordered_map<ImgHandle, FloatObj> floats;
    uint32_t nextImg = 1;
    std::unordered_map<ArrHandle, ArrayObj> arrays;
    uint32_t nextArr = 1;

    // 视图->布局（采样描述符使用）
    std::unordered_map<VkImageView, VkImageLayout> viewLayouts;
    // 纹理句柄->模型绘制set1缓存
    std::unordered_map<TexHandle, VkDescriptorSet> texSetCache;

    TexHandle whiteTex = 0;
    Shader* activeShader = nullptr;

    PresentInfo present;
};

std::unique_ptr<Backend> g;
static void FlushPendingTextureDeletes() {
    if (!g || g->pendingTexDeletes.empty()) return;
    std::vector<TexHandle> pending;
    pending.swap(g->pendingTexDeletes);
    for (TexHandle h : pending) DestroyTexture(h);
}

// ---------------------------------------------------------------------------
// 基础工具
// ---------------------------------------------------------------------------
uint32_t FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) {
    for (uint32_t i = 0; i < g->memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) &&
            (g->memProps.memoryTypes[i].propertyFlags & props) == props)
            return i;
    }
    return UINT32_MAX;
}

bool AllocMem(const VkMemoryRequirements& req, VkMemoryPropertyFlags props, VkDeviceMemory* out) {
    uint32_t idx = FindMemoryType(req.memoryTypeBits, props);
    if (idx == UINT32_MAX) {
        std::cerr << "[VK] 找不到匹配的内存类型" << std::endl;
        return false;
    }
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = idx;
    VkResult r = vkAllocateMemory(g->device, &ai, nullptr, out);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkAllocateMemory 失败: " << r << std::endl;
        return false;
    }
    return true;
}

bool CreateImage(uint32_t w, uint32_t h, uint32_t mips, uint32_t layers, VkFormat fmt,
                 VkImageUsageFlags usage, VkImage* outImg, VkDeviceMemory* outMem) {
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = mips;
    ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(g->device, &ci, nullptr, &img) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateImage 失败" << std::endl;
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(g->device, img, &req);
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!AllocMem(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mem)) {
        vkDestroyImage(g->device, img, nullptr);
        return false;
    }
    if (vkBindImageMemory(g->device, img, mem, 0) != VK_SUCCESS) {
        vkFreeMemory(g->device, mem, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        return false;
    }
    *outImg = img;
    *outMem = mem;
    return true;
}

VkImageView CreateImageView(VkImage img, VkFormat fmt, VkImageViewType type,
                            VkImageAspectFlags aspect, uint32_t mips, uint32_t layers) {
    VkImageViewCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ci.image = img;
    ci.viewType = type;
    ci.format = fmt;
    ci.subresourceRange.aspectMask = aspect;
    ci.subresourceRange.baseMipLevel = 0;
    ci.subresourceRange.levelCount = mips;
    ci.subresourceRange.baseArrayLayer = 0;
    ci.subresourceRange.layerCount = layers;
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(g->device, &ci, nullptr, &view) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateImageView 失败" << std::endl;
        return VK_NULL_HANDLE;
    }
    return view;
}

bool CreateStaging(size_t bytes, Staging& s) {
    if (bytes == 0) bytes = 16;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g->device, &bci, nullptr, &s.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g->device, s.buf, &req);
    if (!AllocMem(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &s.mem)) {
        vkDestroyBuffer(g->device, s.buf, nullptr);
        s.buf = VK_NULL_HANDLE;
        return false;
    }
    if (vkBindBufferMemory(g->device, s.buf, s.mem, 0) != VK_SUCCESS) {
        vkFreeMemory(g->device, s.mem, nullptr);
        vkDestroyBuffer(g->device, s.buf, nullptr);
        s.mem = VK_NULL_HANDLE;
        s.buf = VK_NULL_HANDLE;
        return false;
    }
    if (vkMapMemory(g->device, s.mem, 0, VK_WHOLE_SIZE, 0, &s.mapped) != VK_SUCCESS) {
        vkFreeMemory(g->device, s.mem, nullptr);
        vkDestroyBuffer(g->device, s.buf, nullptr);
        s.mem = VK_NULL_HANDLE;
        s.buf = VK_NULL_HANDLE;
        s.mapped = nullptr;
        return false;
    }
    s.size = bytes;
    return true;
}

void DestroyStaging(Staging& s) {
    if (!g || g->device == VK_NULL_HANDLE) return;
    if (s.mapped) vkUnmapMemory(g->device, s.mem);
    if (s.buf) vkDestroyBuffer(g->device, s.buf, nullptr);
    if (s.mem) vkFreeMemory(g->device, s.mem, nullptr);
    s = Staging{};
}

void BarrierImage(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect,
                  uint32_t mips, uint32_t layers, VkImageLayout oldL, VkImageLayout newL) {
    VkImageMemoryBarrier2 b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = oldL;
    b.newLayout = newL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = mips;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = layers;
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

void FullBarrier(VkCommandBuffer cmd) {
    VkMemoryBarrier2 mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &d);
}

// 交换链图像布局转换（与信号量等待/呈现阶段匹配）
void SwapBarrier(VkCommandBuffer cmd, VkImage img, VkImageLayout oldL, VkImageLayout newL) {
    VkImageMemoryBarrier2 b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    if (newL == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        b.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    } else {
        b.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        b.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        b.dstAccessMask = 0;
    }
    b.oldLayout = oldL;
    b.newLayout = newL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = 1;
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

// 显式阶段/访问的交换链图像布局转换（截图回读：渲染→拷贝→呈现）
void SwapBarrierEx(VkCommandBuffer cmd, VkImage img, VkImageLayout oldL, VkImageLayout newL,
                   VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                   VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.srcStageMask = srcStage;
    b.dstStageMask = dstStage;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldL;
    b.newLayout = newL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = 1;
    VkDependencyInfo d{};
    d.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

void BeginRendering(VkCommandBuffer cmd, VkImageView colorView, VkImageView depthView,
                    uint32_t w, uint32_t h, const VkClearValue& colorClear, bool clearDepth, bool flipY) {
    VkRenderingAttachmentInfo ca{};
    ca.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    ca.imageView = colorView;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ca.clearValue = colorClear;

    VkRenderingAttachmentInfo da{};
    da.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    da.imageView = depthView;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    da.loadOp = clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    da.clearValue.depthStencil.depth = 1.0f;
    da.clearValue.depthStencil.stencil = 0;

    VkRenderingInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.offset = {0, 0};
    ri.renderArea.extent = {w, h};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    if (depthView != VK_NULL_HANDLE) ri.pDepthAttachment = &da;
    vkCmdBeginRendering(cmd, &ri);

    VkViewport vp{};
    vp.x = 0.0f;
    vp.width = static_cast<float>(w);
    if (flipY) {
        // 负高度视口：把GL约定的y轴朝上映射到Vulkan帧缓冲（y向下）
        vp.y = static_cast<float>(h);
        vp.height = -static_cast<float>(h);
    } else {
        vp.y = 0.0f;
        vp.height = static_cast<float>(h);
    }
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);
    VkRect2D sc{};
    sc.offset = {0, 0};
    sc.extent = {w, h};
    vkCmdSetScissor(cmd, 0, 1, &sc);
}

// 立即提交一段短命令并同步等待（用于纹理/图像上传与初始化转换）
bool SubmitImmediate(const std::function<void(VkCommandBuffer)>& fn) {
    if (!g || g->device == VK_NULL_HANDLE || g->uploadCmd == VK_NULL_HANDLE) return false;
    vkWaitForFences(g->device, 1, &g->uploadFence, VK_TRUE, UINT64_MAX);
    vkResetFences(g->device, 1, &g->uploadFence);
    vkResetCommandPool(g->device, g->uploadPool, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(g->uploadCmd, &bi) != VK_SUCCESS) return false;
    fn(g->uploadCmd);
    if (vkEndCommandBuffer(g->uploadCmd) != VK_SUCCESS) return false;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g->uploadCmd;
    if (vkQueueSubmit(g->queue, 1, &si, g->uploadFence) != VK_SUCCESS) return false;
    vkWaitForFences(g->device, 1, &g->uploadFence, VK_TRUE, UINT64_MAX);
    return true;
}

// ---------------------------------------------------------------------------
// 资源查找与释放
// ---------------------------------------------------------------------------
BufferObj* FindBuf(BufHandle h) {
    if (!g) return nullptr;
    auto it = g->buffers.find(h);
    return it == g->buffers.end() ? nullptr : &it->second;
}

TextureObj* FindTex(TexHandle h) {
    if (!g) return nullptr;
    auto it = g->textures.find(h);
    return it == g->textures.end() ? nullptr : &it->second;
}

FloatObj* FindFloat(ImgHandle h) {
    if (!g) return nullptr;
    auto it = g->floats.find(h);
    return it == g->floats.end() ? nullptr : &it->second;
}

ArrayObj* FindArray(ArrHandle h) {
    if (!g) return nullptr;
    auto it = g->arrays.find(h);
    return it == g->arrays.end() ? nullptr : &it->second;
}

void DestroyBufferObj(BufferObj& b) {
    if (!g || g->device == VK_NULL_HANDLE) return;
    if (b.mapped && b.mem) vkUnmapMemory(g->device, b.mem);
    if (b.buf) vkDestroyBuffer(g->device, b.buf, nullptr);
    if (b.mem) vkFreeMemory(g->device, b.mem, nullptr);
    b = BufferObj{};
}

void DestroyTextureObj(TextureObj& t) {
    if (!g || g->device == VK_NULL_HANDLE) return;
    if (t.imguiSet != VK_NULL_HANDLE) {
        if (g->imguiReady) ImGui_ImplVulkan_RemoveTexture(t.imguiSet);
        t.imguiSet = VK_NULL_HANDLE;
    }
    if (t.view != VK_NULL_HANDLE) {
        g->viewLayouts.erase(t.view);
        vkDestroyImageView(g->device, t.view, nullptr);
        t.view = VK_NULL_HANDLE;
    }
    if (t.img != VK_NULL_HANDLE) {
        vkDestroyImage(g->device, t.img, nullptr);
        t.img = VK_NULL_HANDLE;
    }
    if (t.mem != VK_NULL_HANDLE) {
        vkFreeMemory(g->device, t.mem, nullptr);
        t.mem = VK_NULL_HANDLE;
    }
}

void DestroyTarget(RenderTarget& t) {
    if (!g || g->device == VK_NULL_HANDLE) { t = RenderTarget{}; return; }
    if (t.colorView) vkDestroyImageView(g->device, t.colorView, nullptr);
    if (t.color) vkDestroyImage(g->device, t.color, nullptr);
    if (t.colorMem) vkFreeMemory(g->device, t.colorMem, nullptr);
    if (t.depthView) vkDestroyImageView(g->device, t.depthView, nullptr);
    if (t.depth) vkDestroyImage(g->device, t.depth, nullptr);
    if (t.depthMem) vkFreeMemory(g->device, t.depthMem, nullptr);
    t = RenderTarget{};
}

bool CreateTargetResources(RenderTarget& t, int w, int h) {
    if (!CreateImage((uint32_t)w, (uint32_t)h, 1, 1, VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                     &t.color, &t.colorMem))
        return false;
    t.colorView = CreateImageView(t.color, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D,
                                  VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
    if (!t.colorView) { DestroyTarget(t); return false; }

    if (!CreateImage((uint32_t)w, (uint32_t)h, 1, 1, VK_FORMAT_D32_SFLOAT,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &t.depth, &t.depthMem)) {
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

bool EnsureSceneTargets(int w, int h) {
    if (!g) return false;
    RenderTarget& t = g->scene;
    if (t.color != VK_NULL_HANDLE && t.w == w && t.h == h) return true;
    // 旧目标可能被上一帧的绘制引用，但上一帧在BeginFrame已等待围栏完成
    DestroyTarget(t);
    if (!CreateTargetResources(t, w, h)) return false;
    return true;
}

// ---------------------------------------------------------------------------
// 描述符写入
// ---------------------------------------------------------------------------
VkImageLayout ViewLayout(VkImageView view) {
    if (!g) return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    auto it = g->viewLayouts.find(view);
    return it != g->viewLayouts.end() ? it->second : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void WriteSampledImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler) {
    if (!g || set == VK_NULL_HANDLE || view == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo ii{};
    ii.sampler = sampler;
    ii.imageView = view;
    ii.imageLayout = ViewLayout(view);
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

void WriteStorageImage(VkDescriptorSet set, uint32_t binding, VkImageView view) {
    if (!g || set == VK_NULL_HANDLE || view == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo ii{};
    ii.imageView = view;
    ii.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w.pImageInfo = &ii;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

void WriteBufferDesc(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, BufHandle buf) {
    if (!g || set == VK_NULL_HANDLE) return;
    BufferObj* b = FindBuf(buf);
    if (!b) return;
    VkDescriptorBufferInfo bi{};
    bi.buffer = b->buf;
    bi.offset = 0;
    bi.range = b->allocSize;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = type;
    w.pBufferInfo = &bi;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

VkDescriptorSet AllocSetInternal(VkDescriptorSetLayout layout) {
    if (!g || g->device == VK_NULL_HANDLE || g->persistPool == VK_NULL_HANDLE || layout == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = g->persistPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkResult r = vkAllocateDescriptorSets(g->device, &ai, &set);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkAllocateDescriptorSets 失败: " << r << std::endl;
        return VK_NULL_HANDLE;
    }
    return set;
}

VkDescriptorSet GetOrCreateTextureSet(TexHandle h) {
    if (!g) return VK_NULL_HANDLE;
    TextureObj* t = FindTex(h);
    if (!t) {
        h = g->whiteTex;
        t = FindTex(h);
    }
    if (!t) return VK_NULL_HANDLE;
    auto it = g->texSetCache.find(h);
    if (it != g->texSetCache.end()) return it->second;
    VkDescriptorSet set = AllocSetInternal(g->modelTexLayout);
    if (set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    WriteSampledImage(set, 0, t->view, g->samplerLinearRepeat);
    g->texSetCache.emplace(h, set);
    return set;
}

VkDescriptorSetLayout LayoutByName(const char* name) {
    if (!g || !name) return VK_NULL_HANDLE;
    const std::string n(name);
    if (n == "pt") return g->ptLayout;
    if (n == "denoise") return g->denoiseLayout;
    if (n == "primary") return g->primaryLayout;
    if (n == "hybridocc") return g->hybridOccLayout;
    if (n == "nrdcomp") return g->nrdCompLayout;
    if (n == "exposure") return g->exposureLayout;
    return VK_NULL_HANDLE;
}

// ---------------------------------------------------------------------------
// SPIR-V/管线
// ---------------------------------------------------------------------------
bool ReadFileWords(const std::string& path, std::vector<uint32_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const std::streamsize sz = f.tellg();
    if (sz <= 0 || (sz % 4) != 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz) / 4);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

VkShaderModule MakeShaderModule(const std::string& path) {
    std::vector<uint32_t> code;
    if (!ReadFileWords(path, code)) {
        std::cerr << "[VK] 无法读取 SPIR-V: " << path << std::endl;
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = code.size() * 4;
    ci.pCode = code.data();
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g->device, &ci, nullptr, &m) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateShaderModule 失败: " << path << std::endl;
        return VK_NULL_HANDLE;
    }
    return m;
}

// 全屏呈现管线（顶点：2D位置+UV；片元：采样+push constant）
bool CreateFullscreenPipeline(const std::string& vertPath, const std::string& fragPath,
                              VkDescriptorSetLayout setLayout, uint32_t pushSize,
                              VkPipeline* outPipe, VkPipelineLayout* outLayout) {
    VkPipelineLayoutCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    lci.setLayoutCount = 1;
    lci.pSetLayouts = &setLayout;
    VkPushConstantRange pcr{};
    if (pushSize > 0) {
        pcr.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr.offset = 0;
        pcr.size = pushSize;
        lci.pushConstantRangeCount = 1;
        lci.pPushConstantRanges = &pcr;
    }
    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(g->device, &lci, nullptr, &layout) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreatePipelineLayout 失败" << std::endl;
        return false;
    }
    VkShaderModule vm = MakeShaderModule(vertPath);
    VkShaderModule fm = MakeShaderModule(fragPath);
    if (vm == VK_NULL_HANDLE || fm == VK_NULL_HANDLE) {
        if (vm) vkDestroyShaderModule(g->device, vm, nullptr);
        if (fm) vkDestroyShaderModule(g->device, fm, nullptr);
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        return false;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vm;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fm;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = 4 * sizeof(float);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[2]{};
    attrs[0].location = 0;
    attrs[0].binding = 0;
    attrs[0].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[0].offset = 0;
    attrs[1].location = 1;
    attrs[1].binding = 0;
    attrs[1].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[1].offset = 8;
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 2;
    vi.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ia.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.depthClampEnable = VK_FALSE;
    rs.rasterizerDiscardEnable = VK_FALSE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = VK_FALSE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_FALSE;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.logicOpEnable = VK_FALSE;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkPipelineRenderingCreateInfo rend{};
    rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend.colorAttachmentCount = 1;
    rend.pColorAttachmentFormats = &g->swapFormat;

    VkGraphicsPipelineCreateInfo gci{};
    gci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gci.pNext = &rend;
    gci.stageCount = 2;
    gci.pStages = stages;
    gci.pVertexInputState = &vi;
    gci.pInputAssemblyState = &ia;
    gci.pViewportState = &vp;
    gci.pRasterizationState = &rs;
    gci.pMultisampleState = &ms;
    gci.pDepthStencilState = nullptr;
    gci.pColorBlendState = &cb;
    gci.pDynamicState = &ds;
    gci.layout = layout;
    gci.renderPass = VK_NULL_HANDLE;
    gci.subpass = 0;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(g->device, VK_NULL_HANDLE, 1, &gci, nullptr, &pipe);
    vkDestroyShaderModule(g->device, vm, nullptr);
    vkDestroyShaderModule(g->device, fm, nullptr);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] 创建全屏管线失败: " << vertPath << " + " << fragPath << " (" << r << ")" << std::endl;
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        return false;
    }
    *outPipe = pipe;
    *outLayout = layout;
    return true;
}

// ---------------------------------------------------------------------------
// 交换链
// ---------------------------------------------------------------------------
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

    // 交换链图像作为截图回读源（若不支持 TRANSFER_SRC 则关闭截图拷贝）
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

// ---------------------------------------------------------------------------
// 初始化子步骤
// ---------------------------------------------------------------------------
bool CreateInstanceAndSurface() {
    VkApplicationInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "Cubewright";
    ai.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    ai.pEngineName = "Cubewright";
    ai.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    ai.apiVersion = VK_API_VERSION_1_3;

    const char* exts[2] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;

    VkResult r = vkCreateInstance(&ici, nullptr, &g->instance);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateInstance 失败: " << r << std::endl;
        return false;
    }

    HWND hwnd = glfwGetWin32Window(g->window);
    if (!hwnd) {
        std::cerr << "[VK] 无法获取 Win32 窗口句柄" << std::endl;
        return false;
    }
    VkWin32SurfaceCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = GetModuleHandle(nullptr);
    sci.hwnd = hwnd;
    r = vkCreateWin32SurfaceKHR(g->instance, &sci, nullptr, &g->surface);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateWin32SurfaceKHR 失败: " << r << std::endl;
        return false;
    }
    return true;
}

bool PickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(g->instance, &count, nullptr);
    if (count == 0) {
        std::cerr << "[VK] 未发现任何 Vulkan 设备" << std::endl;
        return false;
    }
    std::vector<VkPhysicalDevice> devs(count);
    vkEnumeratePhysicalDevices(g->instance, &count, devs.data());

    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties chosenProps{};
    uint32_t chosenFamily = 0;
    int bestScore = -1;

    for (auto d : devs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) continue;

        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, qs.data());
        int fam = -1;
        for (uint32_t i = 0; i < qcount; ++i) {
            if (!(qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (!(qs[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(d, i, g->surface, &present);
            if (!present) continue;
            fam = static_cast<int>(i);
            break;
        }
        if (fam < 0) continue;

        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(d, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(d, nullptr, &extCount, exts.data());
        bool hasSwap = false;
        for (const auto& e : exts) {
            if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) { hasSwap = true; break; }
        }
        if (!hasSwap) continue;

        int score = 1;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 1000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 500;
        if (score > bestScore) {
            bestScore = score;
            chosen = d;
            chosenProps = props;
            chosenFamily = static_cast<uint32_t>(fam);
        }
    }

    if (chosen == VK_NULL_HANDLE) {
        std::cerr << "[VK] 找不到支持 Vulkan 1.3 与交换链的物理设备" << std::endl;
        return false;
    }
    g->phys = chosen;
    g->devProps = chosenProps;
    g->queueFamily = chosenFamily;
    vkGetPhysicalDeviceMemoryProperties(chosen, &g->memProps);
    return true;
}

bool CreateDevice() {
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = g->queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.scalarBlockLayout = VK_TRUE;
    f13.pNext = &f12;

    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f13;
    // G-buffer的R10G10B10A2_UNORM存储图像需要扩展存储图像格式能力（RTX20系及以上均支持）
    VkPhysicalDeviceFeatures avail{};
    vkGetPhysicalDeviceFeatures(g->phys, &avail);
    f2.features.shaderStorageImageExtendedFormats = avail.shaderStorageImageExtendedFormats;
    if (!avail.shaderStorageImageExtendedFormats) {
        std::cerr << "[VK] 设备不支持 shaderStorageImageExtendedFormats，"
                     "R10G10B10A2_UNORM 存储图像（G-buffer）可能不可用" << std::endl;
    }
    // NRD的SPIR-V需要无格式读写存储图像（R8/R16/R32等存储纹理不携带格式能力），以及描述符写入后读取
    f2.features.shaderStorageImageReadWithoutFormat = avail.shaderStorageImageReadWithoutFormat;
    f2.features.shaderStorageImageWriteWithoutFormat = avail.shaderStorageImageWriteWithoutFormat;
    if (!avail.shaderStorageImageReadWithoutFormat || !avail.shaderStorageImageWriteWithoutFormat) {
        std::cerr << "[VK] 设备不支持 shaderStorageImageRead/WriteWithoutFormat，NRD 降噪可能不可用" << std::endl;
    }
    // NRD部分SPIR-V模块使用16位整数类型计算tile/pixel索引，以及64位整数寻址
    f2.features.shaderInt16 = avail.shaderInt16;
    f2.features.shaderInt64 = avail.shaderInt64;
    if (!avail.shaderInt16 || !avail.shaderInt64) {
        std::cerr << "[VK] 设备不支持 shaderInt16/shaderInt64，NRD 降噪可能不可用" << std::endl;
    }

    const char* exts[1] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = exts;
    dci.pEnabledFeatures = nullptr;

    VkResult r = vkCreateDevice(g->phys, &dci, nullptr, &g->device);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateDevice 失败: " << r << std::endl;
        return false;
    }
    vkGetDeviceQueue(g->device, g->queueFamily, 0, &g->queue);

    const auto& p = g->devProps;
    std::string ver = "Vulkan " + std::to_string(VK_API_VERSION_MAJOR(p.apiVersion)) + "." +
                      std::to_string(VK_API_VERSION_MINOR(p.apiVersion)) + "." +
                      std::to_string(VK_API_VERSION_PATCH(p.apiVersion));
    if (p.deviceName[0]) ver += std::string(" - ") + p.deviceName;
    g->versionStr = ver;
    return true;
}

bool CreateCommandsAndSync() {
    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g->queueFamily;
    if (vkCreateCommandPool(g->device, &pci, nullptr, &g->framePool) != VK_SUCCESS) return false;
    if (vkCreateCommandPool(g->device, &pci, nullptr, &g->uploadPool) != VK_SUCCESS) return false;

    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    ai.commandPool = g->framePool;
    if (vkAllocateCommandBuffers(g->device, &ai, &g->cmd) != VK_SUCCESS) return false;
    ai.commandPool = g->uploadPool;
    if (vkAllocateCommandBuffers(g->device, &ai, &g->uploadCmd) != VK_SUCCESS) return false;

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateFence(g->device, &fci, nullptr, &g->uploadFence) != VK_SUCCESS) return false;
    fci.flags = 0;
    if (vkCreateFence(g->device, &fci, nullptr, &g->frameFence) != VK_SUCCESS) return false;

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(g->device, &sci, nullptr, &g->semAcquire) != VK_SUCCESS) return false;
    if (vkCreateSemaphore(g->device, &sci, nullptr, &g->semRender) != VK_SUCCESS) return false;

    VkQueryPoolCreateInfo qpci{};
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = 2;
    if (vkCreateQueryPool(g->device, &qpci, nullptr, &g->timerPool) != VK_SUCCESS) return false;
    return true;
}

VkSampler MakeSampler(VkFilter filter, VkSamplerMipmapMode mip, VkSamplerAddressMode addr) {
    VkSamplerCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = filter;
    ci.minFilter = filter;
    ci.mipmapMode = mip;
    ci.addressModeU = addr;
    ci.addressModeV = addr;
    ci.addressModeW = addr;
    ci.mipLodBias = 0.0f;
    ci.anisotropyEnable = VK_FALSE;
    ci.maxAnisotropy = 1.0f;
    ci.compareEnable = VK_FALSE;
    ci.compareOp = VK_COMPARE_OP_ALWAYS;
    ci.minLod = 0.0f;
    ci.maxLod = VK_LOD_CLAMP_NONE;
    ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    VkSampler s = VK_NULL_HANDLE;
    if (vkCreateSampler(g->device, &ci, nullptr, &s) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateSampler 失败" << std::endl;
        return VK_NULL_HANDLE;
    }
    return s;
}

bool CreateSamplers() {
    g->samplerLinearRepeat = MakeSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    g->samplerLinearClamp = MakeSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    g->samplerNearestClamp = MakeSampler(VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    return g->samplerLinearRepeat && g->samplerLinearClamp && g->samplerNearestClamp;
}

bool CreateDescriptorLayouts() {
    auto mk = [](const std::vector<VkDescriptorSetLayoutBinding>& bs) -> VkDescriptorSetLayout {
        VkDescriptorSetLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = static_cast<uint32_t>(bs.size());
        ci.pBindings = bs.data();
        VkDescriptorSetLayout l = VK_NULL_HANDLE;
        if (vkCreateDescriptorSetLayout(g->device, &ci, nullptr, &l) != VK_SUCCESS) {
            std::cerr << "[VK] vkCreateDescriptorSetLayout 失败" << std::endl;
            return VK_NULL_HANDLE;
        }
        return l;
    };
    const VkShaderStageFlags C = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags F = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkShaderStageFlags VF = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    const VkDescriptorType UBOD = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    const VkDescriptorType SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const VkDescriptorType CIS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType SIMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;

    g->modelUboLayout = mk({{0, UBOD, 1, VF, nullptr}});
    g->modelTexLayout = mk({{0, CIS, 1, F, nullptr}});
    g->copyLayout = mk({{0, CIS, 1, F, nullptr}});
    g->displayLayout = mk({{0, CIS, 1, F, nullptr}});
    g->debugLayout = mk({{0, CIS, 1, F, nullptr}, {1, CIS, 1, F, nullptr}});
    g->hybridLayout = mk({{0, CIS, 1, F, nullptr}, {1, CIS, 1, F, nullptr}});

    // 路径追踪描述符集（与rt_path_trace.slang的绑定约定一致）：
    //   0..6SSBO（TLAS节点/实例/BLAS节点/三角形/UV/材质/灯光），7sampler2DArray纹理数组，
    //   8HDR累积，9..12主射线G-buffer（法线+粗糙度/材质ID、线性viewZ、运动向量、albedo+命中掩码），
    //   13UBO参数，14SSBO平滑法线，
    //   15..17NRD输入（diffuse radiance+hitT、specular radiance+hitT、自发光/天空），
    //   18SSBO动态实例运动矩阵（每实例64B：prevFromCur，供运动向量重投影）
    std::vector<VkDescriptorSetLayoutBinding> pt;
    for (uint32_t i = 0; i < 7; ++i) pt.push_back({i, SSBO, 1, C, nullptr});
    pt.push_back({7, CIS, 1, C, nullptr});
    for (uint32_t i = 8; i <= 12; ++i) pt.push_back({i, SIMG, 1, C, nullptr});
    pt.push_back({13, UBO, 1, C, nullptr});
    pt.push_back({14, SSBO, 1, C, nullptr});
    for (uint32_t i = 15; i <= 17; ++i) pt.push_back({i, SIMG, 1, C, nullptr});
    pt.push_back({18, SSBO, 1, C, nullptr});
    g->ptLayout = mk(pt);

    // À-Trous降噪描述符集：0输入辐射度，1G0法线+粗糙度，2G1viewZ，3G3albedo+命中掩码，
    // 4输出图像，5UBO，6原始累积图像（末遍降噪强度混合用）
    g->denoiseLayout = mk({{0, CIS, 1, C, nullptr}, {1, CIS, 1, C, nullptr}, {2, CIS, 1, C, nullptr},
                           {3, CIS, 1, C, nullptr}, {4, SIMG, 1, C, nullptr}, {5, UBO, 1, C, nullptr},
                           {6, CIS, 1, C, nullptr}});

    std::vector<VkDescriptorSetLayoutBinding> pri;
    for (uint32_t i = 0; i < 5; ++i) pri.push_back({i, SSBO, 1, C, nullptr});
    pri.push_back({5, SIMG, 1, C, nullptr});
    pri.push_back({6, SIMG, 1, C, nullptr});
    pri.push_back({7, UBO, 1, C, nullptr});
    g->primaryLayout = mk(pri);

    std::vector<VkDescriptorSetLayoutBinding> hocc;
    for (uint32_t i = 0; i < 6; ++i) hocc.push_back({i, SSBO, 1, C, nullptr});
    hocc.push_back({6, SIMG, 1, C, nullptr});
    hocc.push_back({7, UBO, 1, C, nullptr});
    g->hybridOccLayout = mk(hocc);

    // NRD合成描述符集：0NRD diffuse输出（RGBA16F，YCoCg，已解调），1NRD specular输出（RGBA16F，YCoCg），
    // 2emission/天空（RGBA16F，a=命中掩码），3合成输出（RGBA32F线性辐射度），4G3albedo（RGBA16F，重调制），
    // 5/6本帧原始NRD噪声输入（降噪强度0..1混合），7合成参数UBO（blend）
    g->nrdCompLayout = mk({{0, CIS, 1, C, nullptr}, {1, CIS, 1, C, nullptr},
                           {2, CIS, 1, C, nullptr}, {3, SIMG, 1, C, nullptr},
                           {4, CIS, 1, C, nullptr}, {5, CIS, 1, C, nullptr},
                           {6, CIS, 1, C, nullptr}, {7, UBO, 1, C, nullptr}});

    // 自动曝光亮度采样：0最终HDR图像，164x64对数亮度样本（SSBO），2采样参数（UBO）
    g->exposureLayout = mk({{0, CIS, 1, C, nullptr}, {1, SSBO, 1, C, nullptr},
                            {2, UBO, 1, C, nullptr}});

    if (!g->modelUboLayout || !g->modelTexLayout || !g->copyLayout || !g->displayLayout ||
        !g->debugLayout || !g->hybridLayout || !g->ptLayout || !g->denoiseLayout || !g->primaryLayout ||
        !g->hybridOccLayout || !g->nrdCompLayout || !g->exposureLayout)
        return false;

    // 模型管线布局（set0=动态UBO，set1=漫反射贴图）
    VkDescriptorSetLayout modelSets[2] = {g->modelUboLayout, g->modelTexLayout};
    VkPipelineLayoutCreateInfo mlci{};
    mlci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    mlci.setLayoutCount = 2;
    mlci.pSetLayouts = modelSets;
    if (vkCreatePipelineLayout(g->device, &mlci, nullptr, &g->modelPipeLayout) != VK_SUCCESS) return false;
    return true;
}

bool CreateDescriptorPoolAndSets() {
    VkDescriptorPoolSize sizes[6] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
        // NRD描述符集：set0为独立的采样图像（SAMPLED_IMAGE）与存储图像（STORAGE_IMAGE），
        // set1采样器为不可变采样器+UBO（采样器不消耗池配额）
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 1024},
    };
    VkDescriptorPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pci.maxSets = 16384;
    pci.poolSizeCount = 6;
    pci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(g->device, &pci, nullptr, &g->persistPool) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateDescriptorPool 失败" << std::endl;
        return false;
    }
    g->setCopy = AllocSetInternal(g->copyLayout);
    g->setDisplay = AllocSetInternal(g->displayLayout);
    g->setDebug = AllocSetInternal(g->debugLayout);
    g->setHybrid = AllocSetInternal(g->hybridLayout);
    g->arenaSet = AllocSetInternal(g->modelUboLayout);
    return g->setCopy && g->setDisplay && g->setDebug && g->setHybrid && g->arenaSet;
}

bool CreateArenaAndQuad() {
    g->arenaSize = kArenaBytes;
    g->arenaBufH = CreateUniformBuffer(kArenaBytes);
    BufferObj* ab = FindBuf(g->arenaBufH);
    if (!ab) return false;
    g->arenaBuf = ab->buf;
    g->arenaMapped = ab->mapped;
    g->arenaOffset = 0;

    VkDescriptorBufferInfo bi{};
    bi.buffer = g->arenaBuf;
    bi.offset = 0;
    bi.range = kArenaBytes;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = g->arenaSet;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    w.pBufferInfo = &bi;
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);

    // 全屏三角形：NDC(-1,-1)为左上角，对应uv(0,0)
    const float verts[18] = {
        -1.0f, -1.0f,  0.0f, 0.0f,
         3.0f, -1.0f,  2.0f, 0.0f,
        -1.0f,  3.0f,  0.0f, 2.0f
    };
    g->quadBufH = CreateVertexBuffer(verts, sizeof(verts));
    BufferObj* qb = FindBuf(g->quadBufH);
    if (!qb) return false;
    g->quadBuf = qb->buf;
    return true;
}

bool CreateInternalPipelines() {
    const std::string base = "../resources/shaders/spv/";
    const std::string vs = base + "vertex/screen_quad.vert.spv";
    bool ok = true;
    ok &= CreateFullscreenPipeline(vs, base + "fragment/screen_quad.frag.spv", g->copyLayout, 0, &g->pipeCopy, &g->layoutCopy);
    ok &= CreateFullscreenPipeline(vs, base + "fragment/rt_display.frag.spv", g->displayLayout, 32, &g->pipeDisplay, &g->layoutDisplay);
    ok &= CreateFullscreenPipeline(vs, base + "fragment/rt_debug.frag.spv", g->debugLayout, 12, &g->pipeDebug, &g->layoutDebug);
    ok &= CreateFullscreenPipeline(vs, base + "fragment/hybrid_composite.frag.spv", g->hybridLayout, 8, &g->pipeHybrid, &g->layoutHybrid);
    return ok;
}

// ---------------------------------------------------------------------------
// 纹理上传辅助
// ---------------------------------------------------------------------------
void UploadTextureImage(VkImage img, VkBuffer staging, int w, int h, uint32_t mips, VkImageLayout oldLayout) {
    SubmitImmediate([&](VkCommandBuffer cmd) {
        if (oldLayout != VK_IMAGE_LAYOUT_GENERAL)
            BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1, oldLayout, VK_IMAGE_LAYOUT_GENERAL);
        VkBufferImageCopy reg{};
        reg.bufferOffset = 0;
        reg.bufferRowLength = 0;
        reg.bufferImageHeight = 0;
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.mipLevel = 0;
        reg.imageSubresource.baseArrayLayer = 0;
        reg.imageSubresource.layerCount = 1;
        reg.imageOffset = {0, 0, 0};
        reg.imageExtent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        vkCmdCopyBufferToImage(cmd, staging, img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        for (uint32_t i = 1; i < mips; ++i) {
            BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            VkImageBlit blit{};
            blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.srcSubresource.mipLevel = i - 1;
            blit.srcSubresource.baseArrayLayer = 0;
            blit.srcSubresource.layerCount = 1;
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {static_cast<int32_t>(std::max(1, w >> static_cast<int>(i - 1))),
                                  static_cast<int32_t>(std::max(1, h >> static_cast<int>(i - 1))), 1};
            blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.dstSubresource.mipLevel = i;
            blit.dstSubresource.baseArrayLayer = 0;
            blit.dstSubresource.layerCount = 1;
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {static_cast<int32_t>(std::max(1, w >> static_cast<int>(i))),
                                  static_cast<int32_t>(std::max(1, h >> static_cast<int>(i))), 1};
            vkCmdBlitImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, img, VK_IMAGE_LAYOUT_GENERAL,
                           1, &blit, VK_FILTER_LINEAR);
        }
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
}

bool BuildTextureObject(TextureObj& t, const uint8_t* rgba, int width, int height, bool mipmaps) {
    uint32_t mips = 1;
    if (mipmaps) {
        int m = std::max(width, height);
        while (m > 1) { m >>= 1; ++mips; }
    }
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), mips, 1,
                     VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     &img, &mem))
        return false;
    VkImageView view = CreateImageView(img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D,
                                       VK_IMAGE_ASPECT_COLOR_BIT, mips, 1);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return false;
    }
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(bytes, st)) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return false;
    }
    memcpy(st.mapped, rgba, bytes);
    UploadTextureImage(img, st.buf, width, height, mips, VK_IMAGE_LAYOUT_UNDEFINED);
    DestroyStaging(st);

    g->viewLayouts[view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    t.img = img;
    t.mem = mem;
    t.view = view;
    t.w = width;
    t.h = height;
    t.mips = mips;
    t.mipmaps = mipmaps;
    t.imguiSet = VK_NULL_HANDLE;
    t.cpu.assign(rgba, rgba + bytes);
    return true;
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
        case PresentKind::Raster: {
            if (g->scene.colorView == VK_NULL_HANDLE) break;
            WriteSampledImage(g->setCopy, 0, g->scene.colorView, g->samplerLinearClamp);
            drawQuad(g->pipeCopy, g->layoutCopy, g->setCopy, nullptr, 0);
            break;
        }
        case PresentKind::Accum: {
            FloatObj* f = FindFloat(p.img0);
            if (!f) break;
            WriteSampledImage(g->setDisplay, 0, f->view, g->samplerLinearClamp);
            // 32字节：曝光/累积模式/色调映射/饱和度/对比度+对齐留空（与rt_display.slang DisplayParams一致）
            struct DisplayPc {
                float exposure;
                int useAccum;
                int toneMap;
                float saturation;
                float contrast;
                float pad0, pad1, pad2;
            } pc{p.exposure, p.useAccum ? 1 : 0, p.toneMap, p.saturation, p.contrast, 0.0f, 0.0f, 0.0f};
            drawQuad(g->pipeDisplay, g->layoutDisplay, g->setDisplay, &pc, sizeof(pc));
            break;
        }
        case PresentKind::Hybrid: {
            FloatObj* f = FindFloat(p.img0);
            if (!f || g->scene.colorView == VK_NULL_HANDLE) break;
            WriteSampledImage(g->setHybrid, 0, g->scene.colorView, g->samplerLinearClamp);
            WriteSampledImage(g->setHybrid, 1, f->view, g->samplerLinearClamp);
            struct { float shadow; float ao; } pc{p.p0, p.p1};
            drawQuad(g->pipeHybrid, g->layoutHybrid, g->setHybrid, &pc, sizeof(pc));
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

} // namespace

// ===========================================================================
// 公共接口实现
// ===========================================================================

bool Init(GLFWwindow* window) {
    if (g && g->ready) return true;
    if (g) Shutdown();
    if (!window) {
        std::cerr << "[VK] Init: 窗口为空" << std::endl;
        return false;
    }
    g = std::make_unique<Backend>();
    g->window = window;

    if (!CreateInstanceAndSurface() || !PickPhysicalDevice() || !CreateDevice() ||
        !CreateCommandsAndSync() || !CreateSamplers() || !CreateDescriptorLayouts() ||
        !CreateDescriptorPoolAndSets() || !CreateArenaAndQuad()) {
        Shutdown();
        return false;
    }
    if (!RecreateSwapchain()) {
        std::cerr << "[VK] 交换链初始化失败" << std::endl;
        Shutdown();
        return false;
    }
    if (!CreateInternalPipelines()) {
        Shutdown();
        return false;
    }
    const uint8_t white[4] = {255, 255, 255, 255};
    g->whiteTex = CreateTextureRGBA(white, 1, 1, false);
    if (g->whiteTex == 0) {
        Shutdown();
        return false;
    }
    g->ready = true;
    std::cout << "[VK] Vulkan 渲染后端初始化完成: " << g->devProps.deviceName
              << " | " << g->versionStr << std::endl;
    return true;
}

void Shutdown() {
    if (!g) return;
    if (g->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g->device);
        FlushPendingTextureDeletes();
    }

    for (auto& kv : g->buffers) DestroyBufferObj(kv.second);
    g->buffers.clear();
    g->texSetCache.clear();
    for (auto& kv : g->textures) DestroyTextureObj(kv.second);
    g->textures.clear();
    for (auto& kv : g->floats) {
        FloatObj& f = kv.second;
        if (g->device != VK_NULL_HANDLE) {
            if (f.view) { g->viewLayouts.erase(f.view); vkDestroyImageView(g->device, f.view, nullptr); }
            if (f.img) vkDestroyImage(g->device, f.img, nullptr);
            if (f.mem) vkFreeMemory(g->device, f.mem, nullptr);
        }
    }
    g->floats.clear();
    for (auto& kv : g->arrays) {
        ArrayObj& a = kv.second;
        if (g->device != VK_NULL_HANDLE) {
            if (a.view) { g->viewLayouts.erase(a.view); vkDestroyImageView(g->device, a.view, nullptr); }
            if (a.img) vkDestroyImage(g->device, a.img, nullptr);
            if (a.mem) vkFreeMemory(g->device, a.mem, nullptr);
        }
    }
    g->arrays.clear();

    if (g->device != VK_NULL_HANDLE) {
        DestroyStaging(g->captureStaging);
        DestroyTarget(g->scene);
        DestroyTarget(g->preview);

        auto killPipe = [](VkPipeline& p) { if (p) { vkDestroyPipeline(g->device, p, nullptr); p = VK_NULL_HANDLE; } };
        auto killPL = [](VkPipelineLayout& p) { if (p) { vkDestroyPipelineLayout(g->device, p, nullptr); p = VK_NULL_HANDLE; } };
        auto killDSL = [](VkDescriptorSetLayout& p) { if (p) { vkDestroyDescriptorSetLayout(g->device, p, nullptr); p = VK_NULL_HANDLE; } };
        auto killSamp = [](VkSampler& p) { if (p) { vkDestroySampler(g->device, p, nullptr); p = VK_NULL_HANDLE; } };

        killPipe(g->pipeCopy);
        killPipe(g->pipeDisplay);
        killPipe(g->pipeDebug);
        killPipe(g->pipeHybrid);
        killPL(g->layoutCopy);
        killPL(g->layoutDisplay);
        killPL(g->layoutDebug);
        killPL(g->layoutHybrid);
        killPL(g->modelPipeLayout);

        if (g->persistPool) vkDestroyDescriptorPool(g->device, g->persistPool, nullptr);
        killDSL(g->modelUboLayout);
        killDSL(g->modelTexLayout);
        killDSL(g->copyLayout);
        killDSL(g->displayLayout);
        killDSL(g->debugLayout);
        killDSL(g->hybridLayout);
        killDSL(g->ptLayout);
        killDSL(g->denoiseLayout);
        killDSL(g->primaryLayout);
        killDSL(g->hybridOccLayout);
        killDSL(g->nrdCompLayout);
        killSamp(g->samplerLinearRepeat);
        killSamp(g->samplerLinearClamp);
        killSamp(g->samplerNearestClamp);

        if (g->timerPool) vkDestroyQueryPool(g->device, g->timerPool, nullptr);
        if (g->semAcquire) vkDestroySemaphore(g->device, g->semAcquire, nullptr);
        if (g->semRender) vkDestroySemaphore(g->device, g->semRender, nullptr);
        if (g->frameFence) vkDestroyFence(g->device, g->frameFence, nullptr);
        if (g->uploadFence) vkDestroyFence(g->device, g->uploadFence, nullptr);
        if (g->framePool) vkDestroyCommandPool(g->device, g->framePool, nullptr);
        if (g->uploadPool) vkDestroyCommandPool(g->device, g->uploadPool, nullptr);

        for (auto v : g->swapViews) if (v) vkDestroyImageView(g->device, v, nullptr);
        g->swapViews.clear();
        if (g->swapchain) vkDestroySwapchainKHR(g->device, g->swapchain, nullptr);
    }
    if (g->surface && g->instance) vkDestroySurfaceKHR(g->instance, g->surface, nullptr);
    if (g->device) vkDestroyDevice(g->device, nullptr);
    if (g->instance) vkDestroyInstance(g->instance, nullptr);
    g.reset();
}

void WaitIdle() {
    if (g && g->device) {
        vkDeviceWaitIdle(g->device);
        FlushPendingTextureDeletes();
    }
}

bool IsReady() { return g && g->ready; }

const char* DeviceName() {
    if (g && g->phys) return g->devProps.deviceName;
    return "Vulkan 未初始化";
}

const char* VersionString() {
    if (g && !g->versionStr.empty()) return g->versionStr.c_str();
    return "Vulkan 未初始化";
}

void OnFramebufferResize() {
    if (g) g->swapDirty = true;
}

void SetVSync(bool vsync) {
    if (g && g->vsync != vsync) {
        g->vsync = vsync;
        g->swapDirty = true;
    }
}

bool InitImGuiBackend() {
    if (!g || !g->ready) return false;
    if (g->imguiReady) return true;
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = g->instance;
    info.PhysicalDevice = g->phys;
    info.Device = g->device;
    info.QueueFamily = g->queueFamily;
    info.Queue = g->queue;
    info.DescriptorPool = VK_NULL_HANDLE;
    info.DescriptorPoolSize = 256;
    info.RenderPass = VK_NULL_HANDLE;
    info.MinImageCount = g->swapMinImageCount < 2 ? 2 : g->swapMinImageCount;
    uint32_t imgCount = static_cast<uint32_t>(g->swapImages.size());
    if (imgCount < info.MinImageCount) imgCount = info.MinImageCount;
    info.ImageCount = imgCount;
    info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.UseDynamicRendering = true;
    info.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g->swapFormat;
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::cerr << "[VK] ImGui_ImplVulkan_Init 失败" << std::endl;
        return false;
    }
    g->imguiReady = true;
    g->imguiImageCount = imgCount;
    return true;
}

void ShutdownImGuiBackend() {
    if (!g || !g->imguiReady) return;
    if (g->device) vkDeviceWaitIdle(g->device);
    ImGui_ImplVulkan_Shutdown();
    g->imguiReady = false;
    g->previewImguiSet = VK_NULL_HANDLE;
    for (auto& kv : g->textures) kv.second.imguiSet = VK_NULL_HANDLE;
}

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
            RenderTarget& t = g->scene;
            if (t.color != VK_NULL_HANDLE) {
                BarrierImage(cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
        }
        g->passPreview = false;
    }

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

    // 截图回读：等待本帧提交完成（仅有截图请求时同步，正常帧不等），把交换链像素转成 RGBA8 暂存。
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

// ---------------------------------------------------------------------------
// 缓冲区
// ---------------------------------------------------------------------------
static BufHandle CreateBufInternal(VkBufferUsageFlags usage, const void* data, size_t bytes) {
    if (!g || g->device == VK_NULL_HANDLE) return 0;
    const size_t allocSize = bytes < 16 ? 16 : bytes;
    BufferObj obj;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = allocSize;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g->device, &bci, nullptr, &obj.buf) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateBuffer 失败" << std::endl;
        return 0;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g->device, obj.buf, &req);
    if (!AllocMem(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &obj.mem)) {
        vkDestroyBuffer(g->device, obj.buf, nullptr);
        return 0;
    }
    if (vkBindBufferMemory(g->device, obj.buf, obj.mem, 0) != VK_SUCCESS ||
        vkMapMemory(g->device, obj.mem, 0, VK_WHOLE_SIZE, 0, &obj.mapped) != VK_SUCCESS) {
        if (obj.mapped) vkUnmapMemory(g->device, obj.mem);
        vkDestroyBuffer(g->device, obj.buf, nullptr);
        vkFreeMemory(g->device, obj.mem, nullptr);
        return 0;
    }
    obj.size = bytes;
    obj.allocSize = allocSize;
    if (obj.mapped) {
        if (data && bytes) memcpy(obj.mapped, data, bytes);
        else memset(obj.mapped, 0, allocSize);
    }
    const BufHandle h = g->nextBuf++;
    g->buffers.emplace(h, obj);
    return h;
}

BufHandle CreateStorageBuffer(const void* data, size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, data, bytes);
}
BufHandle CreateUniformBuffer(size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, nullptr, bytes);
}
BufHandle CreateVertexBuffer(const void* data, size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, data, bytes);
}
BufHandle CreateIndexBuffer(const void* data, size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_INDEX_BUFFER_BIT, data, bytes);
}

void UpdateBuffer(BufHandle h, const void* data, size_t bytes) {
    BufferObj* b = FindBuf(h);
    if (!b || !b->mapped || !data) return;
    const size_t n = bytes < b->size ? bytes : b->size;
    memcpy(b->mapped, data, n);
}

bool ReadBuffer(BufHandle h, void* out, size_t bytes) {
    BufferObj* b = FindBuf(h);
    if (!b || !b->mapped || !out || bytes == 0) return false;
    const size_t n = bytes < b->size ? bytes : b->size;
    memcpy(out, b->mapped, n);
    return true;
}

void DestroyBuffer(BufHandle h) {
    BufferObj* b = FindBuf(h);
    if (!b) return;
    DestroyBufferObj(*b);
    g->buffers.erase(h);
}

VkBuffer GetBuffer(BufHandle h) {
    BufferObj* b = FindBuf(h);
    return b ? b->buf : VK_NULL_HANDLE;
}

size_t GetBufferSize(BufHandle h) {
    BufferObj* b = FindBuf(h);
    return b ? b->size : 0;
}

// ---------------------------------------------------------------------------
// 2D纹理
// ---------------------------------------------------------------------------
TexHandle CreateTextureRGBA(const uint8_t* rgba, int width, int height, bool mipmaps) {
    if (!g || g->device == VK_NULL_HANDLE || !rgba || width <= 0 || height <= 0) return 0;
    TextureObj t;
    if (!BuildTextureObject(t, rgba, width, height, mipmaps)) return 0;
    const TexHandle h = g->nextTex++;
    g->textures.emplace(h, std::move(t));
    return h;
}

void UpdateTextureRGBA(TexHandle h, const uint8_t* rgba, int width, int height) {
    TextureObj* t = FindTex(h);
    if (!t || !rgba || width <= 0 || height <= 0) return;
    if (t->w != width || t->h != height) {
        const bool mipmaps = t->mipmaps;
        DestroyTextureObj(*t);
        auto it = g->texSetCache.find(h);
        if (it != g->texSetCache.end()) {
            FreePersistentSet(it->second);
            g->texSetCache.erase(it);
        }
        TextureObj fresh;
        if (!BuildTextureObject(fresh, rgba, width, height, mipmaps)) {
            // 重建失败：尽量恢复旧数据
            *t = std::move(fresh);
            return;
        }
        *t = std::move(fresh);
        return;
    }
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(bytes, st)) return;
    memcpy(st.mapped, rgba, bytes);
    UploadTextureImage(t->img, st.buf, width, height, t->mips, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    DestroyStaging(st);
    t->cpu.assign(rgba, rgba + bytes);
}

void DestroyTexture(TexHandle h) {
    if (!g) return;
    auto it = g->textures.find(h);
    if (it == g->textures.end()) return;
    auto ct = g->texSetCache.find(h);
    if (ct != g->texSetCache.end()) {
        FreePersistentSet(ct->second);
        g->texSetCache.erase(ct);
    }
    DestroyTextureObj(it->second);
    g->textures.erase(it);
}

bool GetTextureCPU(TexHandle h, int& width, int& height, std::vector<uint8_t>& rgba) {
    TextureObj* t = FindTex(h);
    if (!t || t->cpu.empty()) return false;
    width = t->w;
    height = t->h;
    rgba = t->cpu;
    return true;
}

bool GetTextureCPUPtr(TexHandle h, const uint8_t** data, int& width, int& height, size_t& bytes) {
    TextureObj* t = FindTex(h);
    if (!t || t->cpu.empty() || !data) return false;
    width = t->w;
    height = t->h;
    bytes = t->cpu.size();
    *data = t->cpu.data();
    return true;
}

void DestroyTextureDeferred(TexHandle h) {
    if (!g || h == 0) return;
    g->pendingTexDeletes.push_back(h);
}

uint64_t GetImGuiTextureId(TexHandle h) {
    if (!g || !g->imguiReady) return 0;
    TextureObj* t = FindTex(h);
    if (!t) return 0;
    if (t->imguiSet == VK_NULL_HANDLE) {
        t->imguiSet = ImGui_ImplVulkan_AddTexture(g->samplerLinearClamp, t->view,
                                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(t->imguiSet));
}

TexHandle WhiteTexture() { return g ? g->whiteTex : 0; }

// ---------------------------------------------------------------------------
// 纹理数组
// ---------------------------------------------------------------------------
ArrHandle CreateTextureArrayRGBA(const uint8_t* rgba, int width, int height, uint32_t layers) {
    if (!g || g->device == VK_NULL_HANDLE || !rgba || width <= 0 || height <= 0 || layers == 0) return 0;
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, layers,
                     VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &img, &mem))
        return 0;
    VkImageView view = CreateImageView(img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                       VK_IMAGE_ASPECT_COLOR_BIT, 1, layers);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    const size_t layerBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(layerBytes * layers, st)) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    memcpy(st.mapped, rgba, layerBytes * layers);
    SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkBufferImageCopy> regs(layers);
        for (uint32_t i = 0; i < layers; ++i) {
            regs[i] = VkBufferImageCopy{};
            regs[i].bufferOffset = layerBytes * i;
            regs[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            regs[i].imageSubresource.mipLevel = 0;
            regs[i].imageSubresource.baseArrayLayer = i;
            regs[i].imageSubresource.layerCount = 1;
            regs[i].imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        }
        vkCmdCopyBufferToImage(cmd, st.buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, layers, regs.data());
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    DestroyStaging(st);

    ArrayObj a;
    a.img = img;
    a.mem = mem;
    a.view = view;
    a.w = width;
    a.h = height;
    a.layers = layers;
    g->viewLayouts[view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const ArrHandle h = g->nextArr++;
    g->arrays.emplace(h, a);
    return h;
}

void UpdateTextureArrayLayers(ArrHandle h, const uint32_t* layers, const uint8_t* const* data,
                              uint32_t count, int width, int height) {
    if (!g || !layers || !data || count == 0 || width <= 0 || height <= 0) return;
    ArrayObj* a = FindArray(h);
    if (!a || width != a->w || height != a->h) return;
    const size_t layerBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(layerBytes * count, st)) return;
    for (uint32_t i = 0; i < count; ++i) {
        if (!data[i] || layers[i] >= a->layers) { DestroyStaging(st); return; }
        memcpy(static_cast<uint8_t*>(st.mapped) + layerBytes * i, data[i], layerBytes);
    }
    SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, a->img, VK_IMAGE_ASPECT_COLOR_BIT, 1, a->layers,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkBufferImageCopy> regs(count);
        for (uint32_t i = 0; i < count; ++i) {
            regs[i] = VkBufferImageCopy{};
            regs[i].bufferOffset = layerBytes * i;
            regs[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            regs[i].imageSubresource.mipLevel = 0;
            regs[i].imageSubresource.baseArrayLayer = layers[i];
            regs[i].imageSubresource.layerCount = 1;
            regs[i].imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        }
        vkCmdCopyBufferToImage(cmd, st.buf, a->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, regs.data());
        BarrierImage(cmd, a->img, VK_IMAGE_ASPECT_COLOR_BIT, 1, a->layers,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    DestroyStaging(st);
    g->viewLayouts[a->view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void DestroyTextureArray(ArrHandle h) {
    ArrayObj* a = FindArray(h);
    if (!a) return;
    if (g && g->device != VK_NULL_HANDLE) {
        if (a->view) { g->viewLayouts.erase(a->view); vkDestroyImageView(g->device, a->view, nullptr); }
        if (a->img) vkDestroyImage(g->device, a->img, nullptr);
        if (a->mem) vkFreeMemory(g->device, a->mem, nullptr);
    }
    g->arrays.erase(h);
}

VkImageView GetArrayView(ArrHandle h) {
    ArrayObj* a = FindArray(h);
    return a ? a->view : VK_NULL_HANDLE;
}

VkSampler GetArraySampler(ArrHandle h) {
    ArrayObj* a = FindArray(h);
    if (!a) return VK_NULL_HANDLE;
    return g->samplerLinearRepeat;
}

// ---------------------------------------------------------------------------
// 浮点图像
// ---------------------------------------------------------------------------
ImgHandle CreateStorageImage(int width, int height, VkFormat format) {
    if (!g || g->device == VK_NULL_HANDLE || width <= 0 || height <= 0 ||
        format == VK_FORMAT_UNDEFINED)
        return 0;
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(g->phys, format, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        std::cerr << "[VK] 图像格式不支持 storage image: " << static_cast<int>(format) << std::endl;
        return 0;
    }
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, 1, format,
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     &img, &mem))
        return 0;
    VkImageView view = CreateImageView(img, format, VK_IMAGE_VIEW_TYPE_2D,
                                       VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    const bool ok = SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    });
    if (!ok) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    FloatObj f;
    f.img = img;
    f.mem = mem;
    f.view = view;
    f.format = format;
    f.w = width;
    f.h = height;
    g->viewLayouts[view] = VK_IMAGE_LAYOUT_GENERAL;
    const ImgHandle h = g->nextImg++;
    g->floats.emplace(h, f);
    return h;
}

ImgHandle CreateFloatImage(int width, int height) {
    return CreateStorageImage(width, height, VK_FORMAT_R32G32B32A32_SFLOAT);
}

void ClearFloatImage(ImgHandle h, float cr, float cg, float cb, float ca) {
    if (!g) return;
    FloatObj* f = FindFloat(h);
    if (!f || g->device == VK_NULL_HANDLE) return;
    VkClearColorValue cv{};
    cv.float32[0] = cr; cv.float32[1] = cg; cv.float32[2] = cb; cv.float32[3] = ca;
    SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, f->img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        VkImageSubresourceRange range{};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.baseMipLevel = 0; range.levelCount = 1;
        range.baseArrayLayer = 0; range.layerCount = 1;
        vkCmdClearColorImage(cmd, f->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
    });
}

void DestroyFloatImage(ImgHandle h) {
    if (!g) return;
    auto it = g->floats.find(h);
    if (it == g->floats.end()) return;
    FloatObj& f = it->second;
    if (g->device != VK_NULL_HANDLE) {
        if (f.view) { g->viewLayouts.erase(f.view); vkDestroyImageView(g->device, f.view, nullptr); }
        if (f.img) vkDestroyImage(g->device, f.img, nullptr);
        if (f.mem) vkFreeMemory(g->device, f.mem, nullptr);
    }
    g->floats.erase(it);
}

VkImageView GetFloatView(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->view : VK_NULL_HANDLE;
}

int GetFloatWidth(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->w : 0;
}

int GetFloatHeight(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->h : 0;
}

// ---------------------------------------------------------------------------
// 场景/预览通道
// ---------------------------------------------------------------------------
void BeginSceneRaster(int width, int height) {
    if (!g || !g->frameActive || width <= 0 || height <= 0) return;
    if (g->passActive) {
        // 隐式结束上一个通道
        if (g->passPreview) EndPreviewRaster();
        else EndSceneRaster();
    }
    if (!EnsureSceneTargets(width, height)) return;
    RenderTarget& t = g->scene;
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
    BeginRendering(cmd, t.colorView, t.depthView, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                   clear, true, true);
    g->passActive = true;
    g->passPreview = false;
    g->passW = width;
    g->passH = height;
}

void EndSceneRaster() {
    if (!g || !g->frameActive || !g->passActive || g->passPreview) return;
    vkCmdEndRendering(g->cmd);
    g->passActive = false;
    RenderTarget& t = g->scene;
    if (t.color != VK_NULL_HANDLE) {
        BarrierImage(g->cmd, t.color, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        t.colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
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

void RecordModelDraw(Shader* shader, BufHandle vbH, BufHandle ibH, uint32_t indexCount, TexHandle diffuseTex) {
    if (!g || !g->frameActive || !g->passActive) return;
    Shader* s = g->activeShader ? g->activeShader : shader;
    if (!s || !s->IsValid()) return;
    BufferObj* vb = FindBuf(vbH);
    BufferObj* ib = FindBuf(ibH);
    if (!vb || !ib || indexCount == 0) return;

    const uint32_t uboSize = s->GetUboSize();
    const void* uboData = s->GetUboData();
    if (!uboData || uboSize == 0) return;

    VkDeviceSize align = static_cast<VkDeviceSize>(g->devProps.limits.minUniformBufferOffsetAlignment);
    if (align == 0) align = 64;
    const VkDeviceSize off = (g->arenaOffset + align - 1) & ~(align - 1);
    if (off + uboSize > g->arenaSize) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::cerr << "[VK] 模型常量 Arena 溢出，部分模型绘制被跳过" << std::endl;
        }
        return;
    }
    memcpy(static_cast<uint8_t*>(g->arenaMapped) + off, uboData, uboSize);
    g->arenaOffset = off + uboSize;

    VkDescriptorSet texSet = GetOrCreateTextureSet(diffuseTex);
    if (texSet == VK_NULL_HANDLE) return;

    VkCommandBuffer cmd = g->cmd;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s->GetPipeline());
    uint32_t dyn = static_cast<uint32_t>(off);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->modelPipeLayout, 0, 1,
                            &g->arenaSet, 1, &dyn);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->modelPipeLayout, 1, 1,
                            &texSet, 0, nullptr);
    VkDeviceSize vboff = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vb->buf, &vboff);
    vkCmdBindIndexBuffer(cmd, ib->buf, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, indexCount, 1, 0, 0, 0);
}

// ---------------------------------------------------------------------------
// 呈现选择
// ---------------------------------------------------------------------------
void PresentRaster() {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Raster;
}

void PresentAccumulation(ImgHandle img, float exposure, bool useAccum, int toneMap,
                         float saturation, float contrast) {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Accum;
    g->present.img0 = img;
    g->present.exposure = exposure;
    g->present.useAccum = useAccum;
    g->present.toneMap = toneMap;
    g->present.saturation = saturation;
    g->present.contrast = contrast;
}

void PresentHybrid(ImgHandle occlusion, float shadowStrength, float aoStrength) {
    if (!g) return;
    g->present = PresentInfo{};
    g->present.kind = PresentKind::Hybrid;
    g->present.img0 = occlusion;
    g->present.p0 = shadowStrength;
    g->present.p1 = aoStrength;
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

// ---------------------------------------------------------------------------
// 计算管线与描述符
// ---------------------------------------------------------------------------
ComputePipeline CreateComputePipeline(const char* layoutName, const char* spvPath) {
    ComputePipeline out{};
    if (!g || g->device == VK_NULL_HANDLE) return out;
    VkDescriptorSetLayout setLayout = LayoutByName(layoutName);
    if (setLayout == VK_NULL_HANDLE) {
        std::cerr << "[VK] 未知计算描述符布局: " << (layoutName ? layoutName : "null") << std::endl;
        return out;
    }
    VkShaderModule mod = MakeShaderModule(spvPath ? spvPath : "");
    if (mod == VK_NULL_HANDLE) return out;

    VkPipelineLayoutCreateInfo lci{};
    lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    lci.setLayoutCount = 1;
    lci.pSetLayouts = &setLayout;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(g->device, &lci, nullptr, &layout) != VK_SUCCESS) {
        vkDestroyShaderModule(g->device, mod, nullptr);
        return out;
    }

    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = mod;
    ci.stage.pName = "main";
    ci.layout = layout;

    VkResult r = vkCreateComputePipelines(g->device, VK_NULL_HANDLE, 1, &ci, nullptr, &out.pipeline);
    vkDestroyShaderModule(g->device, mod, nullptr);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateComputePipelines 失败: " << (spvPath ? spvPath : "null")
                  << " (" << r << ")" << std::endl;
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        return ComputePipeline{};
    }
    out.layout = layout;
    out.setLayout = setLayout;
    return out;
}

void DestroyComputePipeline(ComputePipeline& pipe) {
    if (g && g->device != VK_NULL_HANDLE) {
        if (pipe.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(g->device, pipe.pipeline, nullptr);
        if (pipe.layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(g->device, pipe.layout, nullptr);
    }
    pipe = ComputePipeline{};
}

VkDescriptorSet AllocSet(const char* layoutName, bool persistent) {
    (void)persistent;
    if (!g) return VK_NULL_HANDLE;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    return AllocSetInternal(LayoutByName(layoutName));
}

VkDescriptorSet AllocPersistentSetRaw(VkDescriptorSetLayout layout) {
    if (!g) return VK_NULL_HANDLE;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    return AllocSetInternal(layout);
}

void FreePersistentSet(VkDescriptorSet set) {
    if (!g || g->device == VK_NULL_HANDLE || g->persistPool == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkFreeDescriptorSets(g->device, g->persistPool, 1, &set);
}

void UpdateSampledImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler) {
    WriteSampledImage(set, binding, view, sampler);
}

void UpdateStorageImage(VkDescriptorSet set, uint32_t binding, VkImageView view) {
    WriteStorageImage(set, binding, view);
}

void UpdateStorageBuffer(VkDescriptorSet set, uint32_t binding, BufHandle buf) {
    WriteBufferDesc(set, binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, buf);
}

void UpdateUniformBuffer(VkDescriptorSet set, uint32_t binding, BufHandle buf) {
    WriteBufferDesc(set, binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, buf);
}

void BindCompute(const ComputePipeline& pipe, VkDescriptorSet set) {
    if (!g || !g->frameActive || pipe.pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    vkCmdBindPipeline(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
    vkCmdBindDescriptorSets(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, 0, 1, &set, 0, nullptr);
}

void DispatchCompute(const ComputePipeline& pipe, VkDescriptorSet set, uint32_t gx, uint32_t gy, uint32_t gz) {
    if (!g || !g->frameActive || pipe.pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    if (gx == 0 || gy == 0 || gz == 0) return;
    vkCmdBindPipeline(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
    vkCmdBindDescriptorSets(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(g->cmd, gx, gy, gz);
    // 调度后全局屏障：保证后续采样/调度看到写入结果
    FullBarrier(g->cmd);
}

void ComputeBarrier() {
    if (!g || !g->frameActive) return;
    FullBarrier(g->cmd);
}

void PushConstants(VkPipelineLayout layout, VkShaderStageFlags stages, const void* data, uint32_t size) {
    if (!g || !g->frameActive || layout == VK_NULL_HANDLE || !data || size == 0) return;
    vkCmdPushConstants(g->cmd, layout, stages, 0, size, data);
}

// ---------------------------------------------------------------------------
// GPU计时
// ---------------------------------------------------------------------------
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

// ---------------------------------------------------------------------------
// 模型图形管线
// ---------------------------------------------------------------------------
bool CreateModelPipeline(const std::string& vertSpv, const std::string& fragSpv, VkPipeline* outPipeline) {
    if (!g || g->device == VK_NULL_HANDLE || !outPipeline) return false;
    *outPipeline = VK_NULL_HANDLE;
    VkShaderModule vm = MakeShaderModule(vertSpv);
    VkShaderModule fm = MakeShaderModule(fragSpv);
    if (vm == VK_NULL_HANDLE || fm == VK_NULL_HANDLE) {
        if (vm) vkDestroyShaderModule(g->device, vm, nullptr);
        if (fm) vkDestroyShaderModule(g->device, fm, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vm;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fm;
    stages[1].pName = "main";

    // Vertex: Position(0), Normal(1), Tangent(3), emitColor(4), TexCoords(2)
    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(float) * 14;   // 56字节
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[5]{};
    attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};    // Position
    attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};   // Normal
    attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 48};      // TexCoords
    attrs[3] = {3, 0, VK_FORMAT_R32G32B32_SFLOAT, 24};   // Tangent
    attrs[4] = {4, 0, VK_FORMAT_R32G32B32_SFLOAT, 36};   // emitColor

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 5;
    vi.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    ia.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.depthClampEnable = VK_FALSE;
    rs.rasterizerDiscardEnable = VK_FALSE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = VK_FALSE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo dss{};
    dss.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_LESS;
    dss.depthBoundsTestEnable = VK_FALSE;
    dss.stencilTestEnable = VK_FALSE;
    dss.minDepthBounds = 0.0f;
    dss.maxDepthBounds = 1.0f;

    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.logicOpEnable = VK_FALSE;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkFormat colorFmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat depthFmt = VK_FORMAT_D32_SFLOAT;
    VkPipelineRenderingCreateInfo rend{};
    rend.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend.colorAttachmentCount = 1;
    rend.pColorAttachmentFormats = &colorFmt;
    rend.depthAttachmentFormat = depthFmt;

    VkGraphicsPipelineCreateInfo gci{};
    gci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gci.pNext = &rend;
    gci.stageCount = 2;
    gci.pStages = stages;
    gci.pVertexInputState = &vi;
    gci.pInputAssemblyState = &ia;
    gci.pViewportState = &vp;
    gci.pRasterizationState = &rs;
    gci.pMultisampleState = &ms;
    gci.pDepthStencilState = &dss;
    gci.pColorBlendState = &cb;
    gci.pDynamicState = &ds;
    gci.layout = g->modelPipeLayout;
    gci.renderPass = VK_NULL_HANDLE;
    gci.subpass = 0;

    VkResult r = vkCreateGraphicsPipelines(g->device, VK_NULL_HANDLE, 1, &gci, nullptr, outPipeline);
    vkDestroyShaderModule(g->device, vm, nullptr);
    vkDestroyShaderModule(g->device, fm, nullptr);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] 创建模型管线失败: " << vertSpv << " + " << fragSpv << " (" << r << ")" << std::endl;
        *outPipeline = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

VkDescriptorSetLayout ModelUniformSetLayout() { return g ? g->modelUboLayout : VK_NULL_HANDLE; }
VkDescriptorSetLayout ModelTextureSetLayout() { return g ? g->modelTexLayout : VK_NULL_HANDLE; }
VkSampler LinearRepeatSampler() { return g ? g->samplerLinearRepeat : VK_NULL_HANDLE; }

} // namespace Cubewright::VK
