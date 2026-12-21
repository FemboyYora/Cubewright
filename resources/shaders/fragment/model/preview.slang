// resources/shaders/fragment/model/preview.slang (Vulkan / Slang)
struct PSIn {
    [[vk::location(0)]] float2 texCoords;
};

[[vk::binding(0, 1)]] Sampler2D<float4> texture_diffuse1;

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    float4 texColor = texture_diffuse1.Sample(inp.texCoords);
    if (texColor.a < 0.1) discard;

    const float3 lightDir = float3(0.4949, 0.9898, 0.6929);
    float3 ambient = float3(0.2, 0.2, 0.2);
    float diff = max(dot(float3(0.0, 1.0, 0.0), lightDir), 0.0);
    float3 diffuse = diff * float3(0.8, 0.8, 0.8);

    float3 result = (ambient + diffuse) * texColor.rgb;
    return float4(result, texColor.a);
}
