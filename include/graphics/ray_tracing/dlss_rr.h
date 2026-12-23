// include/graphics/ray_tracing/dlss_rr.h
// NVIDIA DLSS Ray Reconstruction（DLSS RR，NGX光线重建）Vulkan接入封装。
//
// 设计要点：
//   -输入为路径追踪每帧输出的线性HDR带噪颜色+ G-buffer引导（法线/粗糙度、线性深度、
//     屏幕空间运动向量、漫反射/镜面反照率、镜面命中距离、相机矩阵与小抖动）；
//   -输出为同分辨率的降噪+抗锯齿后线性HDR颜色（RGBA16F），替代NRD/À-Trous并跳过其历史；
//   -运行时动态加载ngx运行库（nvngx.dll / _nvngx.dll / nvngx_dlssd.dll），不静态链接任何
//     厂商库；设备或运行库不可用时IsAvailable()返回false，调用方回退NRD。
#pragma once
#include <cstdint>
#include "graphics/vk.h"

namespace Cubewright::RT {

// 每帧输入（全部为VK::ImgHandle，GENERAL布局，尺寸与输出一致；渲染分辨率为输出原尺寸DLAA档）
struct DlssRrInputs {
    VK::ImgHandle colorIn = 0;            // RGBA16F：当前帧线性HDR带噪辐射度
    VK::ImgHandle diffuseAlbedo = 0;      // RGBA16F：漫反射反照率（线性）
    VK::ImgHandle specularAlbedo = 0;     // RGBA16F：镜面反照率（线性，视角相关近似）
    VK::ImgHandle normalRoughness = 0;    // RGBA16F：世界空间归一化法线rgb +粗糙度a（ePacked）
    VK::ImgHandle depth = 0;              // R32F：正view-space线性深度（天空65504）
    VK::ImgHandle motionVectors = 0;      // RG16F：屏幕像素运动向量（prevUV-curUV，像素，y向下）
    VK::ImgHandle specularHitDistance = 0;// R32F：镜面首段命中距离（无/天空0或65504）
    VK::ImgHandle colorOut = 0;           // RGBA16F：输出降噪HDR颜色（STORAGE|SAMPLED）
    int width = 0;
    int height = 0;
    vec2 jitter{0.0f};                    // 当前帧子像素抖动（像素，与着色器光线生成一致，[-0.5,0.5]）
    mat4 worldToView{1.0f};               // 当前帧非抖动世界->视图
    mat4 viewToClip{1.0f};                // 当前帧非抖动视图->裁剪
    bool resetHistory = false;            // 历史失效（切场景/重置/分辨率变化等）：InReset=1
};

class DlssRrDenoiser {
public:
    DlssRrDenoiser() = delete;

    // 设备与运行库是否可用（首次调用尝试加载运行库并初始化NGX；失败后保持不可用直到Release）
    static bool IsAvailable();
    // 是否已完成初始化（不触发初始化）
    static bool IsInitialized();
    // 初始化/创建功能失败原因（UI提示与日志用）
    static const char* StatusString();
    // 在当前帧命令缓冲录制一次NGX评估（需先由Denoise内部保证功能与输入资源有效）
    static bool Denoise(const DlssRrInputs& in);
    // 释放当前分辨率的功能句柄（保留NGX初始化）；分辨率变化/图像重建前调用，下次Denoise按新尺寸重建
    static void ReleaseFeature();
    // 释放功能句柄、NGX与动态库（Vulkan设备仍有效时调用）
    static void Release();
};

} // namespace Cubewright::RT
