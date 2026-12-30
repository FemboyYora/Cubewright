// include/resources/material.h
// 统一PBR材质：光栅/混合/路径追踪共享同一份材质参数与贴图语义。
#pragma once
#include <algorithm>
#include <cmath>
#include "resources/fwd.h"

namespace Cubewright {

class Material {
public:
    // 统一材质参数（线性空间）：
    //   baseColor:基础色（Kd）；有基础色贴图时贴图优先，本字段作无贴图材质的底色
    //   specular:电介质镜面色（Ks）；metallic=1时按能量守恒混合到基础色
    //   emission:自发光（Ke）
    //   metallic:金属度[0,1]
    //   roughness:感知粗糙度[0,1]（光栅端换算Phong指数，路径追踪端直接用）
    //   opacity:不透明度[0,1]（与贴图alpha相乘）
    vec3 baseColor = vec3(0.8f, 0.8f, 0.8f);
    vec3 specular = vec3(0.5f, 0.5f, 0.5f);
    vec3 emission = vec3(0.0f, 0.0f, 0.0f);
    float metallic = 0.0f;
    float roughness = 0.5f;
    float opacity = 1.0f;
    // 为true时baseColor作为乘色tint与基础色贴图相乘（模型Lua颜色覆盖用；默认行为保持旧资产不变）
    bool baseColorOverride = false;

    // ---- 高级PBR参数（光栅近似与路径追踪物理BSDF共享同一语义） ----
    float ior = 1.5f;                    // 折射率（玻璃/透射材质，1.0..2.5）
    vec3 transmission = vec3(0.0f);      // 透射率rgb（Tf）：>0时按玻璃处理；颜色同时作为穿透着色
    float sheen = 0.0f;                  // 绒面/织物掠射光泽权重[0,1]
    float sheenRoughness = 0.5f;         // 绒面光泽粗糙度[0.05,1]
    float clearcoat = 0.0f;              // 清漆层权重[0,1]（第二层低粗糙度介质高光）
    float clearcoatRoughness = 0.04f;    // 清漆层粗糙度[0.01,1]
    float anisotropy = 0.0f;             // 各向异性强度[0,1]（沿切线拉长高光）
    float anisotropyRotation = 0.0f;     // 各向异性旋转（弧度）
    float fur = 0.0f;                    // 毛绒/绒毛掠射背散射权重[0,1]（路径追踪掠射瓣+光栅边缘光）

    // ---- MTL贴图映射（map_Kd/map_Ks/map_Bump/map_d/map_Ka/map_refl/map_Pr/map_Ke）----
    // 光栅/混合与路径追踪共享同一组贴图语义：
    //   baseColorMap(map_Kd): 基础色贴图（sRGB→线性）
    //   specularMap(map_Ks):  镜面颜色/强度遮罩（线性化后乘F0）
    //   normalMap(map_Bump):  切线空间法线贴图或灰度高程图（LinearData，不线性化）
    //   opacityMap(map_d):    不透明度遮罩（取R通道；LinearData）
    //   roughnessMap(map_Pr): 粗糙度遮罩（乘roughness；LinearData）
    //   ambientMap(map_Ka):   环境光/遮蔽贴图（取R通道乘漫反射，AO近似；LinearData）
    //   reflectionMap(map_refl): 反射遮罩/着色（乘F0与环境反射）
    //   emissiveMap(map_Ke):  自发光贴图（乘emission）
    TexturePtr baseColorMap;
    TexturePtr specularMap;
    TexturePtr normalMap;
    TexturePtr opacityMap;
    TexturePtr roughnessMap;
    TexturePtr ambientMap;
    TexturePtr reflectionMap;
    TexturePtr emissiveMap;
    bool normalMapIsHeight = false;      // map_Bump指向灰度高程/凹凸图而非切线空间法线图
    bool normalMapHasHeightAlpha = false; // normalMap为切线空间法线图，alpha通道附带POM灰度高程(1=凸起顶面)

    // 粗糙度与Phong/Blinn指数的互换（光栅光照库与旧资产兼容用）
    static float RoughnessFromShininess(float shininess) {
        const float n = shininess > 1.0f ? shininess : 1.0f;
        return std::clamp(std::sqrt(2.0f / (n + 2.0f)), 0.04f, 1.0f);
    }
    static float ShininessFromRoughness(float roughness) {
        const float r = std::clamp(roughness, 0.04f, 1.0f);
        return std::clamp(2.0f / (r * r) - 2.0f, 1.0f, 2048.0f);
    }
};
} // namespace Cubewright
