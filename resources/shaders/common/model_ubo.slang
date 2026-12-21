// resources/shaders/common/model_ubo.slang
// 模型光栅着色器共享的帧级 Uniform 块（Vulkan 标量布局 scalar block layout）。
// C++ 侧 Shader 通过 Slang 反射生成的成员偏移表按名字写入（见 .tools/compile_shaders.py）。
// 由使用方在着色器中 #include。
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

// 3x3 矩阵求逆（HLSL/Slang 无内置 inverse；用于模型法线矩阵 transpose(inverse(model))）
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
