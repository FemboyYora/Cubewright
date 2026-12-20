// include/prefabs/lights.h
#pragma once
#include "prefabs/lights_fwd.h"

namespace Cubewright::Prefabs {

// 方向光（如太阳）
struct DirLight {
    string
        name = "方向光", id = "dir_light",
        type, iconPath, description;

    vec3
        position, direction, ambient, color,
        diffuse, specular, skyColor = vec3(0.4, 0.6, 0.8);

    float
        intensity = 1.0f, sourceRadius = 0.5f, sourceSoftness = 0.2f, atmosphereThickness = 0.5f;

    void Init();
    void SetShader(Shader& shader, int index = 0);
};

// 点光源（如灯泡）
struct PointLight {
    string
        name = "点光", id = "point_light",
        type, iconPath, description;

    vec3 position, direction, ambient, diffuse, specular, color;

    float intensity = 1.0f, constant, linear, quadratic;

    void Init();
    void SetShader(Shader& shader, int index = 0);
};

// 聚光
struct SpotLight {

    string
        name = "聚光", id = "spot_light",
        type, iconPath, description;

    vec3
        position, direction, ambient,
        diffuse, specular, color;
    
    float intensity = 1.0f, constant, linear, quadratic, cutOff, outerCutOff;

    void Init();
    void SetShader(Shader& shader, int index = 0);
};

struct SkyLight {
    string
        name = "天空光", id = "sky_light",
        type, iconPath, description;
    
    vec3 position, direction, color, cloudColor = vec3(0.9, 0.9, 0.95);

    float intensity, horizonBlend, groundReflection = 0.3f, cloudOpacity = 0.4f;

    void Init();
    void SetShader(Shader& shader, int index = 0);
};

// 面光（矩形区域光）：由位置、朝向和尺寸定义，着色器用多点采样近似
struct AreaLight {
    string name = "面光", id = "area_light", type, iconPath, description;

    vec3 position = vec3(0.0f);
    vec3 direction = vec3(0.0f, -1.0f, 0.0f); // 照射方向（法线）
    vec3 right = vec3(1.0f, 0.0f, 0.0f);      // 平面切向
    vec3 up = vec3(0.0f, 0.0f, 1.0f);         // 平面副切向
    vec2 halfSize = vec2(1.0f);               // 半宽/半高
    vec3 color = vec3(1.0f);
    float intensity = 1.0f;

    void Init();
    void SetShader(Shader& shader, int index = 0);
};

} // namespace Cubewright::Prefabs

#include "managers/light_mapper.inl"
