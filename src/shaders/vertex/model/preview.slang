// resources/shaders/vertex/model/preview.slang (Vulkan / Slang)
// 模型/预制体详情预览：与场景模型一致的属性传递（位置/法线/UV/切线/自发光），
// 使预览片元着色器可以复用统一材质与贴图映射。
struct VSIn {
    [[vk::location(0)]] float3 aPos;
    [[vk::location(1)]] float3 aNormal;
    [[vk::location(2)]] float2 aTexCoords;
    [[vk::location(3)]] float3 aTangent;
    [[vk::location(4)]] float3 aEmitColor;
    [[vk::location(5)]] float4 aJoints;
    [[vk::location(6)]] float4 aWeights;
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float3 fragPos;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 texCoords;
    [[vk::location(3)]] float3 emitColor;
    [[vk::location(4)]] float3 tangent;
};

#include "../../common/model_ubo.slang"
#include "../../common/skinning.slang"

[shader("vertex")]
VSOut main(VSIn inp) {
    VSOut o;
    const SkinnedAttributes skinned = SkinVertexAttributes(inp.aPos, inp.aNormal, inp.aTangent,
                                                           inp.aJoints, inp.aWeights);
    float4 worldPos = mul(U.model, float4(skinned.position, 1.0));
    o.fragPos = worldPos.xyz;
    float3x3 normalMat = transpose(Inverse3x3((float3x3)U.model));
    o.normal = mul(normalMat, skinned.normal);
    o.texCoords = inp.aTexCoords;
    o.emitColor = inp.aEmitColor;
    o.tangent = mul(normalMat, skinned.tangent);
    o.pos = mul(U.projection, mul(U.view, worldPos));
    return o;
}
