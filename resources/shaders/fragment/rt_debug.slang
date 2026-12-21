// resources/shaders/fragment/rt_debug.slang (Vulkan / Slang)
struct DebugParams {
    int uMode;
    float uDepthRange;
    float uHeatGain;
};

[[vk::push_constant]] ConstantBuffer<DebugParams> PC;

struct PSIn {
    float4 svPos : SV_Position;
    [[vk::location(0)]] float2 texCoords;
};

[[vk::binding(0, 0)]] Sampler2D<float4> uPrimary;
[[vk::binding(1, 0)]] Sampler2D<float4> uStats;

float3 Inferno(float t) {
    t = clamp(t, 0.0, 1.0);
    const float3 c0 = float3(0.0002189403691192265, 0.001651004631001012, -0.01948089843709184);
    const float3 c1 = float3(0.1065134194856116, 0.5639564367884091, 3.932712388889277);
    const float3 c2 = float3(11.60249308247187, -3.972853965665698, -15.9423941062914);
    const float3 c3 = float3(-41.70399613139459, 17.43639888205313, 44.35414519872813);
    const float3 c4 = float3(77.162935699427, -33.40235894210092, -81.80730925738993);
    const float3 c5 = float3(-71.31942824499214, 32.62606426397723, 73.20951985803202);
    const float3 c6 = float3(25.13112622477341, -12.24266895238567, -23.07032500287172);
    return clamp(c0 + t * (c1 + t * (c2 + t * (c3 + t * (c4 + t * (c5 + t * c6))))), 0.0, 1.0);
}

float3 Hsv2Rgb(float3 c) {
    float3 p = abs(frac(c.xxx + float3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * lerp(float3(1.0, 1.0, 1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

[shader("fragment")]
float4 main(PSIn inp) : SV_Target {
    uint rw = 0, rh = 1;
    uPrimary.GetDimensions(rw, rh);
    const int2 p = int2(int(inp.svPos.x), int(rh) - 1 - int(inp.svPos.y));
    const float4 pri = uPrimary.Load(int3(p, 0));
    const float4 st  = uStats.Load(int3(p, 0));
    const bool hit = pri.a >= 0.0;

    const float3 bg = float3(0.055, 0.062, 0.078);
    float3 col = bg;

    if (PC.uMode == 0) {
        if (hit) col = pow(pri.rgb * 0.5 + 0.5, float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
    } else if (PC.uMode == 1) {
        if (hit) {
            const float d = clamp(pri.a / max(PC.uDepthRange, 1e-3), 0.0, 1.0);
            col = Inferno(pow(d, 0.45));
        }
    } else if (PC.uMode == 2) {
        const float v = clamp(log2(1.0 + max(st.r, 0.0) * max(PC.uHeatGain, 1e-3)) / 8.0, 0.0, 1.0);
        col = Inferno(v) * (hit ? 1.0 : 0.35);
    } else if (PC.uMode == 3) {
        const float v = clamp(log2(1.0 + max(st.b, 0.0) * max(PC.uHeatGain, 1e-3)) / 8.0, 0.0, 1.0);
        col = Inferno(v) * (hit ? 1.0 : 0.35);
    } else {
        if (hit) {
            const float id = max(st.a, 0.0);
            const float h = frac(id * 0.61803398875 + 0.11);
            col = Hsv2Rgb(float3(h, 0.62, 0.95));
        }
    }

    return float4(col, 1.0);
}
