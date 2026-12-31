// include/graphics/vk.h
// Cubewright Vulkan渲染后端公共接口。
//
// 设计要点：
//   -单图形队列、单帧在飞（BeginFrame等围栏后复用命令缓冲）；
//   -使用Vulkan1.3动态渲染（dynamic rendering），无VkRenderPass/VkFramebuffer；
//   -场景光栅化渲染到离屏RGBA8+D32F目标（BeginRasterPass/EndRasterPass）；
//     模型预览渲染到固定尺寸离屏目标（BeginPreviewRaster/EndPreviewRaster）；
//     帧末统一进入交换链呈现通道（Present*），在其上叠加ImGui；
//   -所有缓冲为主机可见一致性内存（HOST_VISIBLE|HOST_COHERENT）并常驻映射，简化上传；
//   -计算着色器（路径追踪/降噪/主射线调试）使用显式绑定的描述符集合。
#pragma once

// 仅在Windows下启用Win32平台声明；Linux/macOS由GLFW选择各自的表面扩展
#if defined(_WIN32) && !defined(VK_USE_PLATFORM_WIN32_KHR)
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>
#include <cstdint>
#include "graphics/display_settings.h"
#include <cstddef>
#include <functional>
#include <string>

struct GLFWwindow;

namespace Cubewright {
    class Shader;
}

namespace Cubewright::VK {

using TexHandle = uint32_t;
using BufHandle = uint32_t;
using ImgHandle = uint32_t;
using ArrHandle = uint32_t;

// ----------------生命周期----------------
bool Init(GLFWwindow* window);
void Shutdown();
void WaitIdle();
bool IsReady();
const char* DeviceName();
const char* VersionString();
void OnFramebufferResize();          // 交换链失效时下次BeginFrame重建
void SetVSync(bool vsync);
void SetRasterClearColor(float r, float g, float b); // 场景光栅通道清屏底色（默认0.1灰）
// 原生Vulkan句柄（NGX/DLSS RR等外部Vulkan中间件初始化用）
VkInstance Instance();
VkPhysicalDevice PhysicalDevice();
VkQueue Queue();
uint32_t QueueFamily();
bool InitImGuiBackend();             // ImGui::CreateContext之后调用（初始化imgui_impl_vulkan）
void ShutdownImGuiBackend();

// ----------------帧----------------
bool BeginFrame();                   // 等待上一帧、获取交换链图像、开始录制命令；窗口最小化返回false
void EndFrame();                     // 呈现通道（当前Present*结果+ImGui）→提交→呈现
VkCommandBuffer Cmd();
VkDevice Device();
VkFormat SwapchainFormat();
VkExtent2D SwapchainExtent();

// ----------------缓冲区（全部常驻映射，主机可见一致性内存）----------------
BufHandle CreateStorageBuffer(const void* data, size_t bytes);
BufHandle CreateUniformBuffer(size_t bytes);
BufHandle CreateVertexBuffer(const void* data, size_t bytes);
BufHandle CreateIndexBuffer(const void* data, size_t bytes);
void UpdateBuffer(BufHandle h, const void* data, size_t bytes);
bool ReadBuffer(BufHandle h, void* out, size_t bytes);   // 从常驻映射内存回读（调用前需保证GPU已写完，如上一帧完成）
void DestroyBuffer(BufHandle h);
VkBuffer GetBuffer(BufHandle h);
size_t GetBufferSize(BufHandle h);

// ----------------2D纹理（RGBA8）----------------
// rgba为RGBA8连续像素（首行对应图像顶部）；mipmaps=true时生成完整mip链
TexHandle CreateTextureRGBA(const uint8_t* rgba, int width, int height, bool mipmaps);
void UpdateTextureRGBA(TexHandle h, const uint8_t* rgba, int width, int height);
void DestroyTexture(TexHandle h);
void DestroyTextureDeferred(TexHandle h);   // 延后到帧首（上一帧围栏完成后）销毁，避免在主线程阻塞等待GPU
bool GetTextureCPU(TexHandle h, int& width, int& height, std::vector<uint8_t>& rgba);
bool GetTextureCPUPtr(TexHandle h, const uint8_t** data, int& width, int& height, size_t& bytes);
uint64_t GetImGuiTextureId(TexHandle h);   // 返回ImGui纹理ID（VkDescriptorSet）；失败为0
TexHandle WhiteTexture();                  // 1x1白色默认纹理

// ----------------纹理数组（路径追踪漫反射贴图数组，RGBA8）----------------
ArrHandle CreateTextureArrayRGBA(const uint8_t* rgba, int width, int height, uint32_t layers);
// 创建全白初始内容（无初始像素上传）的纹理数组，供分帧调用UpdateTextureArrayLayers填充各层
ArrHandle CreateTextureArrayBlank(int width, int height, uint32_t layers);
// 增量更新纹理数组中的若干层（尺寸需与原数组一致；一次提交完成，避免整张数组重建）
void UpdateTextureArrayLayers(ArrHandle h, const uint32_t* layers, const uint8_t* const* data,
                              uint32_t count, int width, int height);
void DestroyTextureArray(ArrHandle h);
VkImageView GetArrayView(ArrHandle h);
VkSampler GetArraySampler(ArrHandle h);

// ----------------存储/采样2D图像（布局GENERAL，STORAGE|SAMPLED双用途）----------------
// 指定VkFormat创建2D图像（要求设备支持该格式的storage image）；用于累积/G-buffer/降噪中间结果。
ImgHandle CreateStorageImage(int width, int height, VkFormat format);
ImgHandle CreateFloatImage(int width, int height); // 等价于CreateStorageImage(w,h,VK_FORMAT_R32G32B32A32_SFLOAT)
void ClearFloatImage(ImgHandle h, float r, float g, float b, float a = 0.0f); // 清为指定颜色（全图，GENERAL布局）
void DestroyFloatImage(ImgHandle h);
VkImageView GetFloatView(ImgHandle h);
VkImage GetFloatImage(ImgHandle h);
VkFormat GetFloatFormat(ImgHandle h);
int GetFloatWidth(ImgHandle h);
int GetFloatHeight(ImgHandle h);

// ----------------场景光栅化离屏通道----------------
void BeginRasterPass(int width, int height);   // 开始场景通道（清除颜色/深度，设置视口）
void EndRasterPass();                          // 结束场景通道并转入可采样布局
// 光栅材质贴图集：与modelTexLayout binding 0..6一一对应（缺失项绑定白色/忽略）
struct ModelTextureSet {
    TexHandle diffuse = 0;    // binding 0: map_Kd
    TexHandle specular = 0;   // binding 1: map_Ks
    TexHandle normal = 0;     // binding 2: map_Bump / normal
    TexHandle opacity = 0;    // binding 3: map_d
    TexHandle ambient = 0;    // binding 4: map_Ka
    TexHandle reflection = 0; // binding 5: map_refl
    TexHandle roughness = 0;  // binding 6: map_Pr
    TexHandle emissive = 0;   // binding 7: map_Ke
};
// 在当前通道内记录一次网格绘制（shader提供管线与UBO描述符，纹理集为统一材质的多贴图映射）
// skinRows/skinBoneCount：可选蒙皮矩阵行数据（每骨骼8个vec4，共count*128字节），经set0 binding1的
// 动态存储缓冲传入顶点着色器；为空时绑定单位骨骼（非蒙皮模型保持原样）。
void RecordModelDraw(Shader* shader, BufHandle vb, BufHandle ib, uint32_t indexCount, const ModelTextureSet& textures,
                     const void* skinRows = nullptr, uint32_t skinBoneCount = 0);
// 当前激活的模型着色器（Shader::Use()设置；预览渲染等场景以它覆盖传入的shader）
void SetActiveShader(Shader* shader);
Shader* GetActiveShader();

// ----------------模型预览离屏通道（固定1024x1024）----------------
void BeginPreviewRaster();
void EndPreviewRaster();
uint64_t PreviewImGuiId();                      // 预览图像对应的ImGui纹理ID

// ----------------呈现选择（在EndFrame中绘制到交换链）----------------
// 场景深度/运动来源（供景深/运动模糊/体积雾等后处理使用）：
//   depth=0时，光栅/混合自动使用离屏场景深度；路径追踪需显式传入G-buffer viewZ。
//   depthMode: 0=NDC深度[0,1]（光栅场景深度）；1=线性viewZ（路径追踪G1，命中为负值，天空为大负值）。
//   motion=0且cameraMotion=true时光栅/混合用当前/上一帧viewProj与深度做相机重投影；路径追踪传G-buffer运动向量。
struct PostProcessContext {
    ImgHandle depth = 0;
    ImgHandle motion = 0;
    int depthMode = 0;
    float nearZ = 0.1f;
    float farZ = 1000.0f;
    bool cameraMotion = false;
    float prevViewProj[16] = {};
    float invViewProj[16] = {};
};

// 统一呈现链路：HDR场景 → 景深/运动模糊/体积雾与光束 → Bloom → 镜头效果/曝光/色调映射/调色 → sRGB → 抖动
void PresentRaster(const DisplaySetup& display, const PostProcessContext& post = PostProcessContext{}); // 光栅化场景（RGBA16F线性HDR）统一后处理呈现
void PresentAccumulation(ImgHandle img, const DisplaySetup& display, bool useAccum,
                         const PostProcessContext& post = PostProcessContext{}); // 路径追踪结果（HDR累积或DLSS输出）
void PresentHybrid(ImgHandle occlusion, float shadowStrength, float aoStrength,
                   const DisplaySetup& display, const PostProcessContext& post = PostProcessContext{}); // 混合合成到HDR中间目标后走统一后处理
void PresentDebug(ImgHandle primary, ImgHandle stats, int mode, float depthRange, float heatGain);

// ----------------截图回读----------------
// 请求下一帧在呈现前把交换链最终画面（含Present*与ImGui）拷贝并回读到CPU。
// 回读结果为RGBA8（首行对应图像顶部），通过TakeScreenshot取走（取走后清空）。
void RequestScreenshot();
bool TakeScreenshot(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

// ----------------计算管线/描述符----------------
struct ComputePipeline {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
};
// layoutName: "pt" | "denoise" | "primary"
ComputePipeline CreateComputePipeline(const char* layoutName, const char* spvPath);
void DestroyComputePipeline(ComputePipeline& pipe);
VkDescriptorSet AllocSet(const char* layoutName, bool persistent);
VkDescriptorSet AllocPersistentSetRaw(VkDescriptorSetLayout layout);  // 供Shader使用（销毁时释放）
void FreePersistentSet(VkDescriptorSet set);
void UpdateSampledImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler);
void UpdateStorageImage(VkDescriptorSet set, uint32_t binding, VkImageView view);
void UpdateStorageBuffer(VkDescriptorSet set, uint32_t binding, BufHandle buf);
void UpdateUniformBuffer(VkDescriptorSet set, uint32_t binding, BufHandle buf);
void BindCompute(const ComputePipeline& pipe, VkDescriptorSet set);
void DispatchCompute(const ComputePipeline& pipe, VkDescriptorSet set, uint32_t gx, uint32_t gy, uint32_t gz);
void ComputeBarrier();               // 当前帧命令缓冲插入全局计算内存屏障（NRD逐调度使用）
void PushConstants(VkPipelineLayout layout, VkShaderStageFlags stages, const void* data, uint32_t size);
// 在主线程立即录制并同步提交一段短命令（如NGX功能创建/权重上传），返回是否成功
bool RunImmediate(const std::function<void(VkCommandBuffer)>& fn);

// ----------------硬件光线追踪（VK_KHR_acceleration_structure + VK_KHR_ray_query）----------------
// 设备可用性：初始化时检测扩展与特性，支持则启用并可在路径追踪中选用“硬件加速”。
bool SupportsRayTracing();

using AccelHandle = uint32_t;
// 用世界空间三角形数据（每三角形9个float：v0,v1,v2，三角形顺序与gTris/路径追踪槽位一致）
// 在GPU上构建两级加速结构并持久保留顶点/实例/scratch缓冲（ALLOW_UPDATE）：
//   -每个实例一个BLAS（实例区间由instanceTriOffset/instanceTriCount给出，顺序与TLAS实例号一致）
//   -一个TLAS（实例自定义索引=实例号，几何标记为不透明，由着色器按alpha裁切）
// 内部同步提交并等待构建完成（即时命令缓冲），成功返回非0句柄。
AccelHandle CreateGeometryAcceleration(const float* trianglesWorld, uint32_t triangleCount,
                                    const uint32_t* instanceTriOffset, const uint32_t* instanceTriCountArr,
                                    uint32_t instanceCount);
// 拓扑一致时对已有加速结构做refit（UPDATE模式）：只重算顶点发生变化的实例BLAS并同步更新TLAS，
// 静态实例BLAS保持不动；数据写入持久顶点缓冲的原设备地址。
// 返回true表示更新成功；拓扑（实例数/三角形区间）不一致、句柄无效或提交失败时返回false，
// 调用方应销毁旧句柄并重新调用CreateGeometryAcceleration做完整构建。
bool UpdateGeometryAcceleration(AccelHandle h, const float* trianglesWorld, uint32_t triangleCount,
                             const uint32_t* instanceTriOffset, const uint32_t* instanceTriCountArr,
                             uint32_t instanceCount);
void DestroyAcceleration(AccelHandle h);
bool IsAccelerationValid(AccelHandle h);
void UpdateAccelerationStructure(VkDescriptorSet set, uint32_t binding, AccelHandle h);

// ----------------GPU计时----------------
void TimerBegin();
void TimerEnd();
double LastGpuTimeMs();

// ----------------图形管线（供Shader类使用）----------------
bool CreateModelPipeline(const std::string& vertSpv, const std::string& fragSpv, VkPipeline* outPipeline);
VkDescriptorSetLayout ModelUniformSetLayout();
VkDescriptorSetLayout ModelTextureSetLayout();
VkSampler LinearRepeatSampler();
VkSampler LinearClampSampler();
VkSampler NearestClampSampler();

} // namespace Cubewright::VK
