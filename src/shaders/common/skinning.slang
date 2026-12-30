// src/shaders/common/skinning.slang
// GPU蒙皮：set0 binding1动态存储缓冲中的骨骼蒙皮矩阵行数据。
// 每骨骼8个vec4：0..2 = 点变换矩阵的3行（列主序mat4的行向量，dot(row, (p,1))），
// 4..6 = 法线/切线变换矩阵（inverse-transpose的转置）的3行；3/7为填充。
[[vk::binding(1, 0)]] StructuredBuffer<float4> gSkinRows;

struct SkinnedAttributes {
    float3 position;
    float3 normal;
    float3 tangent;
};

SkinnedAttributes SkinVertexAttributes(float3 pos, float3 normal, float3 tangent,
                                       float4 joints, float4 weights) {
    SkinnedAttributes out;
    out.position = pos;
    out.normal = normal;
    out.tangent = tangent;
    const float wsum = weights.x + weights.y + weights.z + weights.w;
    if (wsum <= 1e-5) return out;

    float3 pSum = float3(0.0, 0.0, 0.0);
    float3 nSum = float3(0.0, 0.0, 0.0);
    float3 tSum = float3(0.0, 0.0, 0.0);
    float used = 0.0;
    const float4 p4 = float4(pos, 1.0);
    const float4 n4 = float4(normal, 0.0);
    const float4 t4 = float4(tangent, 0.0);

    [unroll]
    for (int k = 0; k < 4; ++k) {
        const float w = weights[k];
        if (w <= 1e-6) continue;
        const int bone = int(joints[k] + 0.5);
        if (bone < 0) continue;
        const uint base = uint(bone) * 8u;
        const float3 bp = float3(dot(gSkinRows[base + 0u], p4),
                                 dot(gSkinRows[base + 1u], p4),
                                 dot(gSkinRows[base + 2u], p4));
        const float3 bn = float3(dot(gSkinRows[base + 4u], n4),
                                 dot(gSkinRows[base + 5u], n4),
                                 dot(gSkinRows[base + 6u], n4));
        const float3 bt = float3(dot(gSkinRows[base + 4u], t4),
                                 dot(gSkinRows[base + 5u], t4),
                                 dot(gSkinRows[base + 6u], t4));
        pSum += bp * w;
        nSum += bn * w;
        tSum += bt * w;
        used += w;
    }
    if (used > 1e-6) {
        const float inv = 1.0 / used;
        out.position = pSum * inv;
        const float nl2 = dot(nSum, nSum);
        out.normal = (nl2 > 1e-12) ? (nSum * rsqrt(nl2)) : normal;
        const float tl2 = dot(tSum, tSum);
        out.tangent = (tl2 > 1e-12) ? (tSum * rsqrt(tl2)) : tangent;
    }
    return out;
}
