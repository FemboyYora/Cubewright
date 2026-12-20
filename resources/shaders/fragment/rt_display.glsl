// resources/shaders/fragment/rt_display.glsl
// 路径追踪结果显示：读取累积纹理（rgb=辐射度总和, a=样本数）或降噪后的归一化辐射度纹理，
// 曝光 → ACES 色调映射 → gamma 编码，输出到屏幕。
// 顶点着色器复用 vertex/screen_quad.glsl。
//
// uniform:
//   uUseAccum = 1: uAccum 为 rgba32f 累积（rgb 总和, a 样本数），需除以样本数
//   uUseAccum = 0: uAccum 为降噪后的线性辐射度（rgb 已归一化，a 忽略）

#version 460 core

in vec2 TexCoords;
out vec4 FragColor;

uniform sampler2D uAccum;   // rgba32f 结果纹理（与视口等尺寸）
uniform float uExposure;    // 曝光（线性缩放，作用于色调映射之前）
uniform int   uUseAccum;    // 1 = 累积和需除以样本数；0 = 已归一化辐射度（降噪输出）

vec3 ACESFilm(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main() {
    const ivec2 p = ivec2(gl_FragCoord.xy);
    const vec4 acc = texelFetch(uAccum, p, 0);
    const float samples = max(acc.a, 1.0);
    const vec3 hdr = (uUseAccum != 0) ? (acc.rgb / samples) : acc.rgb;

    vec3 col = ACESFilm(hdr * uExposure);
    col = pow(col, vec3(1.0 / 2.2));
    FragColor = vec4(col, 1.0);
}
