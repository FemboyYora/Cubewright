// resources/shaders/vertex/screen_quad.slang (Vulkan / Slang)
struct VSIn {
    [[vk::location(0)]] float2 aPos;
    [[vk::location(1)]] float2 aTexCoords;
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float2 texCoords;
};

[shader("vertex")]
VSOut main(VSIn inp) {
    VSOut outp;
    outp.pos = float4(inp.aPos, 0.0, 1.0);
    outp.texCoords = inp.aTexCoords;
    return outp;
}
