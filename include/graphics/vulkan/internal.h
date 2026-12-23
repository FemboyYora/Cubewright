// include/graphics/vulkan/internal.h
// Vulkan后端内部共享定义：资源包装结构、全局后端状态Backend、跨文件内部辅助函数声明。
// 仅由src/graphics/vulkan/*.cpp包含；对外接口仍为include/graphics/vk.h。
#pragma once
#include <cstddef>
#include <cstdint>
#include "graphics/vk.h"
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>

namespace Cubewright::VK {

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
    bool supportsRayTracing = false; // VK_KHR_acceleration_structure + VK_KHR_ray_query已启用
    bool hasNgxExtBufferDeviceAddress = false; // NGX需要的VK_EXT_buffer_device_address已启用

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
    bool swapCanCapture = false; // 交换链图像是否支持TRANSFER_SRC（截图回读）

    // 截图回读
    bool captureRequested = false;      // 外部请求：下一帧EndFrame记录拷贝
    bool captureReady = false;          // 回读完成，等待TakeScreenshot取走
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

// 全局后端状态（定义于context.cpp）
extern std::unique_ptr<Backend> g;

// 交换链（由context.cpp的Init调用）
bool RecreateSwapchain();

// ----------------内存/资源辅助----------------
bool AllocMem(const VkMemoryRequirements& req, VkMemoryPropertyFlags props, VkDeviceMemory* out);
bool CreateImage(uint32_t w, uint32_t h, uint32_t mips, uint32_t layers, VkFormat fmt,
                 VkImageUsageFlags usage, VkImage* outImg, VkDeviceMemory* outMem);
VkImageView CreateImageView(VkImage img, VkFormat fmt, VkImageViewType type,
                            VkImageAspectFlags aspect, uint32_t mips, uint32_t layers);
bool CreateStaging(size_t bytes, Staging& s);
void DestroyStaging(Staging& s);
void FlushPendingTextureDeletes();
BufferObj* FindBuf(BufHandle h);
TextureObj* FindTex(TexHandle h);
FloatObj* FindFloat(ImgHandle h);
ArrayObj* FindArray(ArrHandle h);
void DestroyBufferObj(BufferObj& b);
void DestroyTextureObj(TextureObj& t);
void DestroyTarget(RenderTarget& t);

// ----------------命令录制/同步辅助----------------
void BarrierImage(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect,
                  uint32_t mips, uint32_t layers, VkImageLayout oldL, VkImageLayout newL);
void FullBarrier(VkCommandBuffer cmd);
void SwapBarrier(VkCommandBuffer cmd, VkImage img, VkImageLayout oldL, VkImageLayout newL);
void SwapBarrierEx(VkCommandBuffer cmd, VkImage img, VkImageLayout oldL, VkImageLayout newL,
                   VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                   VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);
void BeginRendering(VkCommandBuffer cmd, VkImageView colorView, VkImageView depthView,
                    uint32_t w, uint32_t h, const VkClearValue& colorClear, bool clearDepth, bool flipY);
bool SubmitImmediate(const std::function<void(VkCommandBuffer)>& fn);

// ----------------描述符辅助----------------
void WriteSampledImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler);
void WriteStorageImage(VkDescriptorSet set, uint32_t binding, VkImageView view);
void WriteBufferDesc(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, BufHandle buf);
VkDescriptorSet AllocSetInternal(VkDescriptorSetLayout layout);
VkDescriptorSet GetOrCreateTextureSet(TexHandle h);
VkDescriptorSetLayout LayoutByName(const char* name);

// ----------------管线----------------
bool CreateInternalPipelines();

// ----------------硬件光追加速结构（raytracing.cpp） ----------------
void DestroyAllAccelerations();

} // namespace Cubewright::VK
