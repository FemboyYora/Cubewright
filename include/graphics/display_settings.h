// include/graphics/display_settings.h
// 统一呈现/后处理参数：光栅化、混合渲染、路径追踪共用同一套曝光/色调映射/色彩调校/Bloom/
// 景深/运动模糊/体积雾与光束/镜头效果设置。
#pragma once

namespace Cubewright::VK {

struct DisplaySetup {
    float exposure = 1.0f;      // 曝光系数（线性HDR输入先乘该值；Bloom计算在同一曝光空间进行）
    int toneMap = 0;            // 色调映射：0=ACES Filmic，1=Reinhard，2=Linear(仅裁剪)
    float saturation = 1.0f;    // 饱和度（sRGB域，围绕Rec.709亮度缩放色度）
    float contrast = 1.0f;      // 对比度（sRGB域，围绕中灰0.5拉伸）
    bool bloomEnabled = false;  // 是否启用Bloom泛光
    float bloomIntensity = 0.45f; // Bloom叠加强度
    float bloomThreshold = 0.85f; // Bloom阈值（曝光后亮度）
    float bloomRadius = 0.5f;     // Bloom半径（0..1映射到采样半径）

    // ---- 景深（HDR线性空间、曝光前）----
    bool dofEnabled = false;
    bool dofAutoFocus = true;      // 自动对焦到画面中心深度
    float dofFocusDistance = 6.0f; // 手动对焦距离（世界单位）
    float dofAperture = 0.30f;     // 光圈强度（0..1）
    float dofMaxRadiusPx = 12.0f;  // 最大虚化半径（像素）

    // ---- 运动模糊（HDR线性空间、曝光前）----
    bool motionBlurEnabled = false;
    float motionBlurStrength = 0.5f; // 快门强度（0..1.5）

    // ---- 体积雾/光束（深度+屏幕空间径向散射）----
    bool fogEnabled = false;
    float fogDensity = 0.004f;      // 距离雾密度
    float fogMaxOpacity = 0.25f;    // 最大雾浓度
    float fogColorR = 0.55f, fogColorG = 0.65f, fogColorB = 0.82f; // 线性雾色
    float lightShaftIntensity = 0.25f; // 体积光束强度
    float lightShaftDecay = 0.92f;     // 光束沿程衰减
    float lightShaftThreshold = 0.80f; // 光束亮度阈值（曝光后）
    float sunScreenX = 0.5f, sunScreenY = 0.18f; // 太阳/主光屏幕UV
    float sunVisibility = 0.0f;                  // 太阳在画面内/边缘的可见度0..1（背对时关闭光束）

    // ---- 镜头效果（色调映射后sRGB域，色散/眩光在曝光前合成）----
    bool lensEffectsEnabled = false;
    float vignette = 0.22f;            // 暗角强度
    float chromaticAberration = 0.08f; // 色散强度
    float filmGrain = 0.015f;          // 胶片颗粒
    float lensFlareIntensity = 0.08f;  // 镜头眩光/鬼影强度
};

} // namespace Cubewright::VK
