// resources/shaders/vertex/model/generic.slang (Vulkan / Slang)
struct VSIn {
    [[vk::location(0)]] float3 aPos;
    [[vk::location(1)]] float3 aNormal;
    [[vk::location(2)]] float2 aTexCoords;
    [[vk::location(3)]] float3 aTangent;
    [[vk::location(4)]] float3 aEmitColor;
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float3 fragPos;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 texCoords;
    [[vk::location(3)]] float4 fragPosLightSpace;
    [[vk::location(4)]] float3 emitColor;
    [[vk::location(5)]] float3 tangent;
};

#include "../../common/model_ubo.slang"

[shader("vertex")]
VSOut main(VSIn inp) {
    VSOut o;
    float4 worldPos = mul(U.model, float4(inp.aPos, 1.0));
    o.fragPos = worldPos.xyz;
    float3x3 normalMat = transpose(Inverse3x3((float3x3)U.model));
    o.normal = mul(normalMat, inp.aNormal);
    o.texCoords = inp.aTexCoords;
    o.emitColor = inp.aEmitColor;
    o.tangent = mul(normalMat, inp.aTangent);
    o.fragPosLightSpace = mul(U.lightSpaceMatrix, worldPos);
    o.pos = mul(U.projection, mul(U.view, worldPos));
    return o;
}
