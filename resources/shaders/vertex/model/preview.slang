// resources/shaders/vertex/model/preview.slang (Vulkan / Slang)
struct VSIn {
    [[vk::location(0)]] float3 aPos;
    [[vk::location(1)]] float3 aNormal;
    [[vk::location(2)]] float2 aTexCoords;
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float2 texCoords;
};

#include "../../common/model_ubo.slang"

[shader("vertex")]
VSOut main(VSIn inp) {
    VSOut o;
    float4 worldPos = mul(U.model, float4(inp.aPos, 1.0));
    o.pos = mul(U.projection, mul(U.view, worldPos));
    o.texCoords = inp.aTexCoords;
    return o;
}
