// resources/shaders/common/model_ubo.slang
// 模型光栅着色器共享的帧级Uniform块（Vulkan标量布局scalar block layout）。
// C++侧Shader通过Slang反射生成的成员偏移表按名字写入（见.tools/compile_shaders.py）。
// 由使用方在着色器中#include。
struct DirLight {
    float3 direction;
    float3 ambient;
    float3 diffuse;
    float3 specular;
    float sourceRadius;
    float sourceSoftness;
    float3 skyColor;
    float atmosphereThickness;
};

struct PointLight {
    float3 position;
    float3 direction;
    float3 ambient;
    float3 diffuse;
    float3 specular;
    float constant;
    float linear;
    float quadratic;
};

struct SpotLight {
    float3 position;
    float3 direction;
    float3 ambient;
    float3 diffuse;
    float3 specular;
    float cutOff;
    float outerCutOff;
    float constant;
    float linear;
    float quadratic;
};

struct SkyLight {
    float3 color;
    float intensity;
    float horizonBlend;
    float groundReflection;
    float cloudOpacity;
    float3 cloudColor;
};

struct AreaLight {
    float3 position;
    float3 direction;
    float3 right;
    float3 up;
    float2 halfSize;
    float3 color;
    float intensity;
};

struct FrameUBO {
    column_major float4x4 projection;
    column_major float4x4 view;
    column_major float4x4 model;
    column_major float4x4 lightSpaceMatrix;
    float3 viewPos;
    float _pad0;
    // 统一材质参数（每个网格绘制前由Mesh::Draw写入，RecordModelDraw按次复制到动态UBO）
    float3 matBaseColor;
    float matOpacity;
    float3 matSpecular;
    float matRoughness;
    float3 matEmission;
    float matMetallic;
    // 高级材质参数（与统一Material/路径追踪GpuMaterial语义一致）
    float3 matTransmission;
    float matIor;
    float matSheen;
    float matSheenRoughness;
    float matClearcoat;
    float matClearcoatRoughness;
    float matAnisotropy;
    float matFur;
    // MTL贴图映射开关（map_Ks/map_Bump/map_d/map_Ka/map_refl/map_Pr）
    float matHasSpecularMap;
    float matHasNormalMap;
    float matHasOpacityMap;
    float matHasAmbientMap;
    float matHasReflectionMap;
    float matHasRoughnessMap;
    float matNormalIsHeight;
    float matHasEmissiveMap;
    float matNormalHeightInAlpha;   // 法线贴图alpha通道携带POM高度
    int dir_count;
    int point_count;
    int spot_count;
    int sky_count;
    int area_count;
    DirLight dir_lights[16];
    PointLight point_lights[16];
    SpotLight spot_lights[16];
    SkyLight sky_lights[16];
    AreaLight area_lights[16];
};

[[vk::binding(0, 0)]] ConstantBuffer<FrameUBO> U;

// 3x3矩阵求逆（HLSL/Slang无内置inverse；用于模型法线矩阵transpose(inverse(model))）
float3x3 Inverse3x3(float3x3 m) {
    float3 a = m[0];
    float3 b = m[1];
    float3 c = m[2];
    float3 r0 = cross(b, c);
    float3 r1 = cross(c, a);
    float3 r2 = cross(a, b);
    float det = dot(a, r0);
    float invDet = 1.0 / det;
    return float3x3(r0 * invDet, r1 * invDet, r2 * invDet);
}
