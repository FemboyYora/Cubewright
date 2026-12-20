// resources/shaders/fragment/rt_debug.glsl
// 光追调试显示：读取主射线求交产出的两张 rgba32f 数据纹理，按 uMode 转换为屏幕颜色。
// 顶点着色器复用 vertex/screen_quad.glsl（位置直通 NDC + TexCoords）。
// 注意：视口尺寸与数据纹理尺寸一致，故用 texelFetch 按屏幕像素一一对应采样，避免过滤模糊。

#version 460 core

in vec2 TexCoords;
out vec4 FragColor;

uniform sampler2D uPrimary;   // rgb = 世界法线, a = 命中距离 t（未命中 -1）
uniform sampler2D uStats;     // r = 访问节点数, g = 盒测试数, b = 三角形测试数, a = 材质索引
uniform int   uMode;          // 0 法线 / 1 深度 / 2 遍历节点数 / 3 三角形测试数 / 4 材质 ID
uniform float uDepthRange;    // 深度热力图的满量程距离
uniform float uHeatGain;      // 热力图增益（乘在计数上再取 log2）

// inferno 近似多项式（线性到视觉较均匀的感知色带）
vec3 Inferno(float t) {
    t = clamp(t, 0.0, 1.0);
    const vec3 c0 = vec3(0.0002189403691192265, 0.001651004631001012, -0.01948089843709184);
    const vec3 c1 = vec3(0.1065134194856116, 0.5639564367884091, 3.932712388889277);
    const vec3 c2 = vec3(11.60249308247187, -3.972853965665698, -15.9423941062914);
    const vec3 c3 = vec3(-41.70399613139459, 17.43639888205313, 44.35414519872813);
    const vec3 c4 = vec3(77.162935699427, -33.40235894210092, -81.80730925738993);
    const vec3 c5 = vec3(-71.31942824499214, 32.62606426397723, 73.20951985803202);
    const vec3 c6 = vec3(25.13112622477341, -12.24266895238567, -23.07032500287172);
    return clamp(c0 + t * (c1 + t * (c2 + t * (c3 + t * (c4 + t * (c5 + t * c6))))), 0.0, 1.0);
}

vec3 Hsv2Rgb(vec3 c) {
    vec3 p = abs(fract(c.xxx + vec3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

void main() {
    const ivec2 p = ivec2(gl_FragCoord.xy);
    const vec4 pri = texelFetch(uPrimary, p, 0);
    const vec4 st  = texelFetch(uStats, p, 0);
    const bool hit = pri.a >= 0.0;

    const vec3 bg = vec3(0.055, 0.062, 0.078);
    vec3 col = bg;

    if (uMode == 0) {
        // 世界空间几何法线：n * 0.5 + 0.5，未命中显示背景色
        if (hit) col = pow(pri.rgb * 0.5 + 0.5, vec3(1.0 / 2.2));
    } else if (uMode == 1) {
        // 命中距离：t / depthRange 热力图（0.45 次幂让近处层次更清楚）
        if (hit) {
            const float d = clamp(pri.a / max(uDepthRange, 1e-3), 0.0, 1.0);
            col = Inferno(pow(d, 0.45));
        }
    } else if (uMode == 2) {
        // BVH 遍历：每像素访问的内部节点数热力图（对数刻度，满量程约 256 节点）
        const float v = clamp(log2(1.0 + max(st.r, 0.0) * max(uHeatGain, 1e-3)) / 8.0, 0.0, 1.0);
        col = Inferno(v) * (hit ? 1.0 : 0.35);
    } else if (uMode == 3) {
        // BVH 遍历：每像素三角形求交测试次数热力图（对数刻度）
        const float v = clamp(log2(1.0 + max(st.b, 0.0) * max(uHeatGain, 1e-3)) / 8.0, 0.0, 1.0);
        col = Inferno(v) * (hit ? 1.0 : 0.35);
    } else {
        // 材质索引伪彩色（黄金比例散列色相，便于核对材质映射）
        if (hit) {
            const float id = max(st.a, 0.0);
            const float h = fract(id * 0.61803398875 + 0.11);
            col = Hsv2Rgb(vec3(h, 0.62, 0.95));
        }
    }

    FragColor = vec4(col, 1.0);
}
