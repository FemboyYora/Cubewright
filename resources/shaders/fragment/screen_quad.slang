// resources/shaders/fragment/screen_quad.slang (Vulkan / Slang)
struct PSIn {
    [[vk::location(0)]] float2 texCoords;
};

[[vk::binding(0, 0)]] Sampler2D<float4> screenTexture;

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    return screenTexture.Sample(inp.texCoords);
}
