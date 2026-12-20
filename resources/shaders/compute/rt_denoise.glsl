// resources/shaders/compute/rt_denoise.glsl
// À-Trous 边缘保留降噪（5x5 可分离高斯核 + 法线/深度/albedo 引导图边缘停止）。
// 由 PathTracer 在多个尺度（stepSize = 1, 2, 4, ...）上 ping-pong 迭代调用；
// 第一遍输入为累积和（需除以样本数），后续遍输入为上一遍输出的归一化辐射度。
//
// 绑定约定（独立命名空间）：
//   纹理单元 0: uInput            待滤波图像（第一遍 rgba32f 累积和；后续为归一化辐射度）
//   纹理单元 1: uGuideNormalDepth rgba32f：world normal + 主命中距离（未命中 -1）
//   纹理单元 2: uGuideAlbedo      rgba32f：albedo + 命中标记（1/0）
//   图像 binding 0: gOutput       rgba32f：滤波结果（归一化辐射度）

#version 460 core

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 0) uniform sampler2D uInput;
layout(binding = 1) uniform sampler2D uGuideNormalDepth;
layout(binding = 2) uniform sampler2D uGuideAlbedo;
layout(rgba32f, binding = 0) writeonly uniform image2D gOutput;

uniform vec2  uResolution; // 图像尺寸（与视口一致）
uniform float uSampleCount; // 已累积样本数（第一遍归一化累积和）
uniform int   uFirstPass;   // 1: uInput 为累积和（rgb 需除以 uSampleCount）
uniform int   uStepSize;    // À-Trous 采样步长（1, 2, 4, ...）
uniform float uStrength;    // 降噪强度：越大边缘容差越大（更平滑），越小越保边

// 5x5 À-Trous 核（b3 样条：[1 4 6 4 1]/16 的二维可分离形式）
float KernelWeight(int dx, int dy) {
    const float wx = (dx == 0) ? 6.0 : ((abs(dx) == 1) ? 4.0 : 1.0);
    const float wy = (dy == 0) ? 6.0 : ((abs(dy) == 1) ? 4.0 : 1.0);
    return wx * wy;
}

void main() {
    const ivec2 res = ivec2(uResolution);
    const uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= uint(res.x) || gid.y >= uint(res.y)) return;
    const ivec2 p = ivec2(gid);

    const float invSamples = (uFirstPass != 0) ? 1.0 / max(uSampleCount, 1.0) : 1.0;
    const float strength = max(uStrength, 0.05);

    const vec3 centerRad = texelFetch(uInput, p, 0).rgb * invSamples;
    const vec4 centerND = texelFetch(uGuideNormalDepth, p, 0);
    const vec4 centerAlb = texelFetch(uGuideAlbedo, p, 0);
    const vec3 nC = centerND.xyz;
    const float dC = centerND.w;
    const vec3 aC = centerAlb.rgb;
    const float hitC = centerAlb.a;

    // 法线幂次与深度/反照率容差随强度缩放
    const float normalPower = 48.0 / strength;
    const float depthSigma = 0.04 * strength;
    const float albedoSigma = 0.15 * strength;

    vec3 sumColor = vec3(0.0);
    float sumWeight = 0.0;

    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const ivec2 q = clamp(p + ivec2(dx, dy) * uStepSize,
                                  ivec2(0), res - 1);
            const vec4 nAlb = texelFetch(uGuideAlbedo, q, 0);
            if (nAlb.a != hitC) continue; // 物体/天空边界直接阻断

            const vec3 radN = texelFetch(uInput, q, 0).rgb * invSamples;
            float w = KernelWeight(dx, dy);

            if (hitC > 0.5) {
                const vec4 nND = texelFetch(uGuideNormalDepth, q, 0);
                const float nd = max(dot(nC, nND.xyz), 0.0);
                w *= pow(nd, normalPower);
                // 相对深度差（远处/近处尺度自适应）
                const float dz = abs(dC - nND.w) / max(depthSigma * max(dC, 0.1), 1e-3);
                w *= exp(-dz);
                // 线性 albedo 差异
                const float da = dot(abs(aC - nAlb.rgb), vec3(0.333333));
                w *= exp(-da / max(albedoSigma, 1e-3));
            } else {
                // 天空/环境区：hit 已区分边界，仅按环境辐射差异限制
                const float dl = dot(abs(centerRad - radN), vec3(0.333333));
                w *= exp(-dl / max(0.5 * strength, 1e-3));
            }

            if (w <= 0.0) continue;
            sumColor += w * radN;
            sumWeight += w;
        }
    }

    const vec3 result = (sumWeight > 1e-6) ? (sumColor / sumWeight) : centerRad;
    imageStore(gOutput, p, vec4(max(result, vec3(0.0)), 1.0));
}
