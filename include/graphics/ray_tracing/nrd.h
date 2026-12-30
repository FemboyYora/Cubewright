// include/graphics/ray_tracing/nrd.h
// NVIDIA NRD（REBLUR_DIFFUSE_SPECULAR）Vulkan计算管线封装。
//
// 设计要点：
//   -与后端vk.h解耦：NRD的SPIR-V由libNRD.a内嵌提供，管线/描述符布局/纹理池
//     在本模块内直接基于VK::Device()/VK::Cmd()与VK公共接口创建；
//   -固定一个REBLUR_DIFFUSE_SPECULAR实例（identifier0），降噪输入为路径追踪写入的
//     G-buffer（法线/粗糙度/材质ID、viewZ、2.5D运动向量）与YCoCg噪声输入
//     （diffuse/specular radiance+归一化hitT），输出为同分辨率RGBA16F降噪辐射度；
//   -描述符布局与NRD SPIR-V绑定一致：
//       set0（资源空间）：binding3..9存储图像（最多7）、binding20..37采样图像（最多18）
//       set1（常量/采样器空间）：binding0/1不可变采样器（NEAREST/LINEAR CLAMP），binding2UBO
//   -每次dispatch使用独立描述符集与独立常量缓冲（同一命令缓冲内顺序执行，不能共用会被
//     后续vkUpdateDescriptorSets覆盖的描述符）;
//   -逐dispatch插入全局计算内存屏障（VK::ComputeBarrier），保证pass间可见性。
#pragma once
#include <cstdint>
#include "graphics/vk.h"
#include "graphics/ray_tracing/frame.h"

namespace Cubewright::RT {

// NRD REBLUR可调参数（PathTracerSettings->NRD）。每帧随NrdFrameParams传入，
// 与上次实际应用的参数不同时重新调用nrd::SetDenoiserSettings（无需重建管线/重置历史）。
struct NrdReblurParams {
    bool  antiFirefly = true;             // 抗萤火虫（enableAntiFirefly）
    int   maxAccumulatedFrameNum = 30;    // 最大线性累积帧数[1,63]
    int   maxFastAccumulatedFrameNum = 6; // 快速历史累积帧数[0,maxAccumulatedFrameNum]
    float diffusePrepassBlurRadius = 30.0f;  // 漫反射预通过/预累积模糊半径（像素，0关闭）[0,60]
    float specularPrepassBlurRadius = 50.0f; // 镜面预通过模糊半径（像素，0关闭）[0,60]

    bool SameAs(const NrdReblurParams& o) const {
        return antiFirefly == o.antiFirefly &&
               maxAccumulatedFrameNum == o.maxAccumulatedFrameNum &&
               maxFastAccumulatedFrameNum == o.maxFastAccumulatedFrameNum &&
               diffusePrepassBlurRadius == o.diffusePrepassBlurRadius &&
               specularPrepassBlurRadius == o.specularPrepassBlurRadius;
    }
};

// NRD每帧参数（由PathTracer根据FrameContext填写）
struct NrdFrameParams {
    RTFrameCamera camera;       // 当前帧相机（非抖动矩阵）
    RTFrameCamera cameraPrev;   // 上一帧相机（历史无效时可与当前相同）
    bool hasPrev = false;
    vec2 jitter{0.0f};          // 当前帧子像素抖动（像素，相对像素中心，[-0.5,0.5]）
    vec2 jitterPrev{0.0f};      // 上一帧子像素抖动
    bool resetHistory = false;  // 历史失效：本帧以CLEAR_AND_RESTART清空历史
    uint32_t frameIndex = 0;    // 单调递增渲染帧号（NRD frameIndex，驱动Weyl旋转序列）
    int width = 0, height = 0;
    float denoisingRange = 1.0f; // 有效去噪范围（abs(viewZ)>=该值的天空像素被跳过）
    NrdReblurParams reblur;      // REBLUR可调参数（变化时自动重新应用）
};

// NRD降噪器（全局单例状态，主线程调用）
class NrdDenoiser {
public:
    NrdDenoiser() = delete;

    // 创建NRD实例、纹理池、描述符布局与全部计算管线；幂等（同分辨率已就绪直接返回true）
    static bool Init(int width, int height);
    // 释放全部NRD与Vulkan资源（需VK设备仍存活；退出/分辨率变化时调用）
    static void Release();

    static bool IsReady();
    static bool HasFailed();     // 初始化失败（Release前不再重复尝试，调用方回退À-Trous）
    static int Width();
    static int Height();
    static uint32_t LastDispatchCount();
    static const char* StatusString(); // 初始化摘要/失败原因（日志用）

    // 在当前帧命令缓冲记录NRD全部dispatch（含清空历史时的Clear pass）：
    //   gbufNormalRoughness:G0（A2B10G10R10_UNORM，法线/粗糙度/材质ID）
    //   gbufViewZ:G1（R32F，带符号线性viewZ）
    //   gbufMotion:世界空间运动向量（RGBA16F，XYZ=上一帧世界坐标-当前世界坐标；NRD 3D模式）
    //   inDiffuse/inSpecular:RGBA16F，YCoCg(radiance)+归一化hitT
    //   outDiffuse/outSpec:RGBA16F，YCoCg(radiance)+occlusion（与输入图像分离）
    // 返回false时调用方应回退À-Trous（未就绪/资源不匹配/记录过程出错）。
    static bool Denoise(const NrdFrameParams& params,
                        VK::ImgHandle gbufNormalRoughness,
                        VK::ImgHandle gbufViewZ,
                        VK::ImgHandle gbufMotion,
                        VK::ImgHandle inDiffuse,
                        VK::ImgHandle inSpecular,
                        VK::ImgHandle outDiffuse,
                        VK::ImgHandle outSpecular);
};

} // namespace Cubewright::RT
