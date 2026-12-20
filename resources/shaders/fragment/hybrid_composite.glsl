// resources/shaders/fragment/hybrid_composite.glsl
// 单次光线追踪 + 混合渲染的合成 pass：
//   光栅化颜色 × 光追阴影可见度 × AO，得到带硬阴影/环境光遮蔽的最终画面。
#version 460 core

out vec4 FragColor;
in vec2 TexCoords;

uniform sampler2D uScene;     // 光栅化画面（RGBA8）
uniform sampler2D uOcclusion; // 光追遮蔽因子 rgba32f：r=阴影可见度 g=AO b=命中标记
uniform float uShadowStrength; // 阴影强度 0..1
uniform float uAOStrength;     // AO 强度 0..1

void main() {
    vec3 scene = texture(uScene, TexCoords).rgb;
    vec4 occ = texture(uOcclusion, TexCoords);

    // 未命中（背景，b=0）时遮蔽因子退化为 1，不影响背景
    float hit = occ.b;
    float shadow = mix(1.0, occ.r, hit * uShadowStrength);
    float ao = mix(1.0, occ.g, hit * uAOStrength);

    // 遮蔽因子下限：避免暗场景/自遮蔽把模型压成纯黑。
    // 0.55 保证即使 AO 完全失效（细薄模型自遮蔽），仍保留 55% 基础亮度，
    // 阴影/AO 只作为温和的明暗补充，不破坏原有着色。
    shadow = max(shadow, 0.55);
    ao = max(ao, 0.55);

    FragColor = vec4(scene * shadow * ao, 1.0);
}
