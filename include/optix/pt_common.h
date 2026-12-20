// optix_core/shaders/pt_common.h
// ---------------------------------------------------------------------------
// OptiX 设备端公共数据结构与常量。
// 布局与 C ABI (cubewright_optix.h) 及主工程 rt_scene.h 严格一一对应。
// ---------------------------------------------------------------------------
#pragma once

#include <optix.h>
#include <cuda_runtime.h>

// ---------------- 常量 ----------------
#define PI            3.14159265358979323846f
#define INV_PI        0.31830988618379067154f
#define TWO_PI        6.28318530717958647692f
#define INV_TWO_PI    0.15915494309189533577f
#define SURFACE_BIAS  1e-3f
#define ALPHA_CUTOFF  0.1f
#define T_MIN         1e-4f
#define FIREFLY_CLAMP 32.0f

// ---------------- 与主机 POD 对齐的设备结构 ----------------
struct DeviceMaterial {
    float    diffuse[3];
    float    opacity;
    float    specular[3];
    float    shininess;
    float    emission[3];
    unsigned int diffuseTexture;
};

struct DeviceLight {
    float positionType[4];
    float direction[4];
    float colorIntensity[4];
    float attenuation[4];
    float spot[4];
    float areaRight[4];
    float areaUp[4];
};

// ---------------- 启动参数（LaunchParams，位于设备全局内存，经指针访问） ----------------
struct LaunchParams {
    // 相机
    float3 camPos;
    float3 camRight;
    float3 camUp;
    float3 camFront;
    float  tanHalfFovY;
    float  aspect;
    float  tMax;

    // 输出缓冲（累积 RGBA32F：rgb = 辐射度和，a = 样本数）
    float4* accum;
    float4* guideNormalDepth;
    float4* guideAlbedo;
    float4* hdrOut;              // 归一化 HDR（供 AI Denoiser 输入），rgb=累积均值, a=1

    // 纹理：每层一个独立的 2D texture object（避免把层索引误当 mipmap LOD）
    cudaTextureObject_t* textures;   // 长度 textureLayerCount
    int    textureLayerCount;

    // 三角形几何（供 closesthit 按 primitiveIndex 算法线与插值 UV）
    const float4* triangles;         // 每三角形 3 个 float4 = (v0, e1, e2)，e1.w 存材质索引位模式
    const float4* normals;           // 每三角形 3 个 float4 = 平滑顶点法线 (xyz)，为 null 时用几何法线
    const float2* uvs;               // 每三角形 3 个 float2
    const unsigned int* triMaterial; // 每三角形一个场景级材质索引
    int    triCount;                 // 三角形总数（边界保护用）

    // 材质 / 灯光
    const DeviceMaterial* materials;
    int    materialCount;
    const DeviceLight* lights;
    int    lightCount;

    // 积分参数
    int    sampleIndex;
    int    samplesPerFrame;
    int    maxDepth;
    int    enableDirectLighting;
    int    enableRR;
    int    rrStartDepth;
    float  neeProbability;       // NEE 采样概率 (0..1)，贡献除以 p 保持无偏

    // 环境
    float3 envSky;
    float3 envGround;

    // 尺寸
    int    width;
    int    height;

    // 加速结构
    OptixTraversableHandle rootHandle;

    // 是否写引导图（仅 sampleIndex==0 的第一帧）
    int    writeGuide;

    // 单次光线追踪（混合渲染）专用：输出阴影/AO 遮蔽因子 float4
    float4* hybridOut;          // rgb = (阴影可见度, AO, 命中标记), a 未用
    int    hybridAoSamples;     // AO 射线数
    float  hybridAoRadius;      // AO 射线最大长度
};

// raygen SBT record：携带 LaunchParams 的设备指针。
// 参数本体由 host 分配到设备全局内存，每帧 cudaMemcpy 更新。
struct RaygenSBTData {
    OptixTraversableHandle handle;
    LaunchParams* params;
};

// ---------------- 伪随机（PCG hash，与 GLSL 完全一致） ----------------
__device__ __forceinline__ unsigned int PCGHash(unsigned int v)
{
    unsigned int state = v * 747796405u + 2891336453u;
    unsigned int word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

__device__ __forceinline__ float Rand(unsigned int& state)
{
    state = PCGHash(state);
    return float(state) * (1.0f / 4294967296.0f);
}

__device__ __forceinline__ unsigned int MakeSeed(unsigned int px, unsigned int py,
                                                  unsigned int sampleIndex)
{
    unsigned int h = PCGHash(px + 0x9e3779b9u * (py + 1u));
    return PCGHash(h ^ (sampleIndex * 0x85ebca6bu));
}

// ---------------- float2 运算符 ----------------
__device__ __forceinline__ float2 operator+(const float2& a, const float2& b)
{ return make_float2(a.x + b.x, a.y + b.y); }
__device__ __forceinline__ float2 operator-(const float2& a, const float2& b)
{ return make_float2(a.x - b.x, a.y - b.y); }
__device__ __forceinline__ float2 operator*(const float2& a, float s)
{ return make_float2(a.x * s, a.y * s); }
__device__ __forceinline__ float2 operator*(float s, const float2& a)
{ return a * s; }
__device__ __forceinline__ float2 operator-(const float2& a, float s)
{ return make_float2(a.x - s, a.y - s); }

// ---------------- float3 运算符 ----------------
__device__ __forceinline__ float3 operator+(const float3& a, const float3& b)
{ return make_float3(a.x + b.x, a.y + b.y, a.z + b.z); }
__device__ __forceinline__ float3 operator-(const float3& a, const float3& b)
{ return make_float3(a.x - b.x, a.y - b.y, a.z - b.z); }
__device__ __forceinline__ float3 operator*(const float3& a, float s)
{ return make_float3(a.x * s, a.y * s, a.z * s); }
__device__ __forceinline__ float3 operator*(float s, const float3& a)
{ return a * s; }
__device__ __forceinline__ float3 operator*(const float3& a, const float3& b)
{ return make_float3(a.x * b.x, a.y * b.y, a.z * b.z); }
__device__ __forceinline__ float3 operator/(const float3& a, float s)
{ return make_float3(a.x / s, a.y / s, a.z / s); }
__device__ __forceinline__ float3& operator+=(float3& a, const float3& b)
{ a.x += b.x; a.y += b.y; a.z += b.z; return a; }
__device__ __forceinline__ float3& operator*=(float3& a, float s)
{ a.x *= s; a.y *= s; a.z *= s; return a; }
__device__ __forceinline__ float3& operator*=(float3& a, const float3& b)
{ a.x *= b.x; a.y *= b.y; a.z *= b.z; return a; }
__device__ __forceinline__ float3& operator/=(float3& a, float s)
{ a.x /= s; a.y /= s; a.z /= s; return a; }

__device__ __forceinline__ float dot3(const float3& a, const float3& b)
{ return a.x * b.x + a.y * b.y + a.z * b.z; }

__device__ __forceinline__ float3 cross3(const float3& a, const float3& b)
{ return make_float3(a.y * b.z - a.z * b.y,
                     a.z * b.x - a.x * b.z,
                     a.x * b.y - a.y * b.x); }

__device__ __forceinline__ float length3(const float3& a)
{ return sqrtf(dot3(a, a)); }

__device__ __forceinline__ float3 normalize3(const float3& a)
{
    const float inv = 1.0f / fmaxf(length3(a), 1e-12f);
    return a * inv;
}

__device__ __forceinline__ float3 maxf3(const float3& a, float s)
{ return make_float3(fmaxf(a.x, s), fmaxf(a.y, s), fmaxf(a.z, s)); }

__device__ __forceinline__ void BuildONB(const float3& n, float3& t, float3& b)
{
    const float3 up = fabsf(n.z) < 0.999f ? make_float3(0.0f, 0.0f, 1.0f)
                                          : make_float3(1.0f, 0.0f, 0.0f);
    t = normalize3(cross3(up, n));
    b = cross3(n, t);
}

__device__ __forceinline__ float3 reflect3(const float3& wi, const float3& n)
{
    return wi - n * (2.0f * dot3(wi, n));
}
