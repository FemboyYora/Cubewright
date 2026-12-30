// resources/shaders/fragment/model/lib/lighting.slang (Vulkan / Slang)
// 公共光照库：所有光源的定义与计算。场景着色器#include本文件即可复用。
// 光源数据由common/model_ubo.slang的FrameUBO（实例名U）提供。

#define LGP_MAX_LIGHTS 16

// 基础色贴图sRGB->线性（与路径追踪纹理数组的pow(2.2)线性化一致）
float3 LGP_SrgbToLinear(float3 c) {
    c = clamp(c, 0.0, 1.0);
    return pow(c, float3(2.2, 2.2, 2.2));
}

float3 LGP_BlinnPhong(float3 lightDir, float3 ambient, float3 diffuseColor, float3 specularColor,
                      float3 normal, float3 viewDir, float shininess) {
    float diff = max(dot(normal, lightDir), 0.0);
    float3 halfway = normalize(lightDir + viewDir);
    float spec = pow(max(dot(normal, halfway), 0.0), shininess);
    return ambient + diffuseColor * diff + specularColor * spec;
}

// 矩形面光：4x4采样近似面积积分
float3 LGP_Area(AreaLight light, float3 normal, float3 viewDir, float3 fragPos, float shininess) {
    float3 total = float3(0.0, 0.0, 0.0);
    const int N = 4;
    for (int i = 0; i < N; ++i) {
        for (int j = 0; j < N; ++j) {
            float2 uv = (float2(i, j) + 0.5) / float(N) * 2.0 - 1.0;
            float3 samplePos = light.position
                             + light.right * uv.x * light.halfSize.x
                             + light.up    * uv.y * light.halfSize.y;
            float3 toLight = samplePos - fragPos;
            float dist = length(toLight);
            float3 L = toLight / max(dist, 1e-4);
            float atten = 1.0 / (1.0 + 0.05 * dist * dist);
            total += LGP_BlinnPhong(L, float3(0.0, 0.0, 0.0), light.color, float3(0.0, 0.0, 0.0),
                                    normal, viewDir, shininess) * atten;
        }
    }
    return total / float(N * N) * light.intensity;
}

float3 LGP_ComputeLightingEx(float3 albedo, float3 normal, float3 viewDir, float3 fragPos,
                             float3 emitColor, float ambientBase, float exposure,
                             float shininess, float ambientScale, float3 tint,
                             float3 materialSpecular) {
    float3 lit = float3(ambientBase, ambientBase, ambientBase) * tint;

    // 方向光（月光/太阳，可多个）
    for (int i = 0; i < LGP_MAX_LIGHTS; ++i) {
        if (i >= U.dir_count) break;
        DirLight light = U.dir_lights[i];
        float3 L = normalize(-light.direction);
        lit += LGP_BlinnPhong(L, light.ambient * ambientScale,
                              light.diffuse, light.specular * materialSpecular,
                              normal, viewDir, shininess);
    }
    // 点光
    for (int i = 0; i < LGP_MAX_LIGHTS; ++i) {
        if (i >= U.point_count) break;
        PointLight light = U.point_lights[i];
        float3 toLight = light.position - fragPos;
        float dist = length(toLight);
        float3 L = toLight / max(dist, 1e-4);
        float atten = 1.0 / max(light.constant + light.linear * dist
                                + light.quadratic * dist * dist, 1e-4);
        lit += LGP_BlinnPhong(L, light.ambient * ambientScale,
                              light.diffuse, light.specular * materialSpecular,
                              normal, viewDir, shininess) * atten;
    }
    // 聚光
    for (int i = 0; i < LGP_MAX_LIGHTS; ++i) {
        if (i >= U.spot_count) break;
        SpotLight light = U.spot_lights[i];
        float3 toLight = light.position - fragPos;
        float dist = length(toLight);
        float3 L = toLight / max(dist, 1e-4);
        float theta = dot(L, normalize(-light.direction));
        float epsilon = light.cutOff - light.outerCutOff;
        float spotIntensity = clamp((theta - light.outerCutOff) / epsilon, 0.0, 1.0);
        float atten = 1.0 / max(light.constant + light.linear * dist
                                + light.quadratic * dist * dist, 1e-4);
        lit += LGP_BlinnPhong(L, light.ambient * ambientScale,
                              light.diffuse, light.specular * materialSpecular,
                              normal, viewDir, shininess) * atten * spotIntensity;
    }
    // 天空光
    for (int i = 0; i < LGP_MAX_LIGHTS; ++i) {
        if (i >= U.sky_count) break;
        SkyLight light = U.sky_lights[i];
        float up = clamp(normal.y * 0.5 + 0.5, 0.0, 1.0);
        float3 sky = lerp(light.color * light.groundReflection, light.color, up);
        lit += sky * light.intensity * ambientScale;
    }
    // 面光
    for (int i = 0; i < LGP_MAX_LIGHTS; ++i) {
        if (i >= U.area_count) break;
        lit += LGP_Area(U.area_lights[i], normal, viewDir, fragPos, shininess);
    }

    // 输出线性HDR（不再裁剪到1）：由统一后处理链完成曝光/色调映射/Bloom/sRGB编码
    return albedo * (lit * exposure) + emitColor;
}

float envWeight(float ambientScale) { return clamp(ambientScale, 0.08, 1.0); }

// 视差遮挡映射(POM)：map_Bump为灰度高程图时沿切线空间视角方向步进高度场，返回可见表面UV。
// 与路径追踪ParallaxUV同算法、同高度基准(1.0为顶面)与强度常数，保证光栅/混合/路径追踪观感一致。
// 高度采样：matNormalIsHeight=纯灰度高程图(red)；否则法线贴图alpha通道携带高度（真实法线贴图+ POM）
float LGP_HeightAt(float2 uv) {
    const float4 s = texture_normal1.Sample(uv);
    return (U.matNormalIsHeight > 0.5) ? s.r : s.a;
}

float2 LGP_ParallaxUV(float2 uv, float3 N, float3 tangent, float3 viewDir) {
    if (U.matHasNormalMap <= 0.5 || (U.matNormalIsHeight <= 0.5 && U.matNormalHeightInAlpha <= 0.5)) return uv;
    N = normalize(N);
    float3 T = tangent - N * dot(tangent, N);
    if (dot(T, T) < 1e-10) {
        const float3 up = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = cross(up, N);
    }
    T = normalize(T);
    const float3 B = normalize(cross(N, T));
    float3 vt = float3(dot(viewDir, T), dot(viewDir, B), dot(viewDir, N));
    if (vt.z < 0.0) vt = -vt;
    if (length(vt.xy) < 0.025) return uv;
    const float kHeightScale = 0.010;
    const float2 shift = clamp(vt.xy / max(vt.z, 0.25), float2(-3.0, -3.0), float2(3.0, 3.0)) * kHeightScale;
    if (length(shift) < 0.0002) return uv;
    const float numLayers = lerp(20.0, 8.0, saturate(vt.z));
    const float layerDepth = 1.0 / numLayers;
    const float2 delta = shift / numLayers;
    float2 curUV = uv;
    float curLayer = 0.0;
    float depth = 1.0 - LGP_HeightAt(curUV);
    float2 prevUV = curUV;
    float prevDepth = depth;
    [loop] for (int i = 0; i < 24; ++i) {
        if (curLayer >= depth - 0.0004) break;
        prevUV = curUV;
        prevDepth = depth;
        curUV -= delta;
        curLayer += layerDepth;
        depth = 1.0 - LGP_HeightAt(curUV);
    }
    const float afterDepth = depth - curLayer;
    const float beforeDepth = prevDepth - (curLayer - layerDepth);
    const float w = saturate(afterDepth / max(afterDepth - beforeDepth, 1e-5));
    return lerp(prevUV, curUV, w);
}

// 高级PBR材质的光栅近似：清漆层、各向异性增强高光、绒面/毛绒掠射边缘光、透射玻璃的环境反射与染色。
// 与路径追踪的物理BSDF共享同一组材质参数、尽量保持观感一致（光栅端为实时近似）。
float3 LGP_ShadeAdvanced(float3 baseAlbedo, float3 normal, float3 viewDir, float3 fragPos,
                         float3 tangent, float2 uv,
                         float ambientBase, float exposure, float ambientScale, float3 tint) {
    const float metal = clamp(U.matMetallic, 0.0, 1.0);
    const float transAmt = clamp(max(U.matTransmission.r, max(U.matTransmission.g, U.matTransmission.b)), 0.0, 1.0);

    // 贴图映射采样（缺失时由绑定白色纹理+开关保证恒等）
    const float3 specMap = (U.matHasSpecularMap > 0.5) ? LGP_SrgbToLinear(texture_specular1.Sample(uv).rgb) : float3(1.0, 1.0, 1.0);
    const float3 reflMap = (U.matHasReflectionMap > 0.5) ? LGP_SrgbToLinear(texture_reflection1.Sample(uv).rgb) : float3(1.0, 1.0, 1.0);
    const float roughMap = (U.matHasRoughnessMap > 0.5) ? clamp(texture_roughness1.Sample(uv).r, 0.02, 1.0) : 1.0;
    const float aoMap = (U.matHasAmbientMap > 0.5) ? clamp(texture_ambient1.Sample(uv).r, 0.0, 1.0) : 1.0;

    const float rough = clamp(U.matRoughness * roughMap, 0.04, 1.0);
    const float shin = clamp(2.0 / (rough * rough) - 2.0, 1.0, 2048.0);
    const float3 spec = lerp(max(U.matSpecular, float3(0.0, 0.0, 0.0)), max(baseAlbedo, float3(0.0, 0.0, 0.0)), metal) * specMap * reflMap;

    // 法线映射：map_Bump为切线空间法线图时直接变换；为灰度高程/凹凸图时由相邻高度差构造法线
    float3 N = normalize(normal);
    float3 T = tangent - N * dot(tangent, N);
    const float tLen = length(T);
    if (tLen < 1e-4) {
        const float3 up = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = normalize(cross(up, N));
    } else {
        T = T / tLen;
    }
    const float3 B = normalize(cross(N, T));
    if (U.matHasNormalMap > 0.5) {
        if (U.matNormalIsHeight > 0.5) {
            const float eps = 1.0 / 256.0;
            const float hC = texture_normal1.Sample(uv).r;
            const float hU = texture_normal1.Sample(uv + float2(eps, 0.0)).r;
            const float hV = texture_normal1.Sample(uv + float2(0.0, eps)).r;
            const float3 nH = normalize(float3((hC - hU) * 10.0, (hC - hV) * 10.0, 1.0));
            N = normalize(T * nH.x + B * nH.y + N * nH.z);
        } else {
            const float3 nT = texture_normal1.Sample(uv).rgb * 2.0 - 1.0;
            N = normalize(T * nT.x + B * nT.y + N * nT.z);
        }
    }
    const float NoV = saturate(dot(N, viewDir));

    if (transAmt > 0.02) {
        // 玻璃/透射近似：染色的内透射光照+菲涅尔环境反射+高光
        const float3 glassTint = max(baseAlbedo, float3(0.0, 0.0, 0.0)) * max(U.matTransmission, float3(0.04, 0.04, 0.04));
        float3 inside = LGP_ComputeLightingEx(glassTint, N, viewDir, fragPos, float3(0.0, 0.0, 0.0),
                                              ambientBase * 0.7, exposure, shin, ambientScale, tint, spec);
        const float f0 = pow((clamp(U.matIor, 1.0, 2.5) - 1.0) / (clamp(U.matIor, 1.0, 2.5) + 1.0), 2.0);
        const float fres = f0 + (1.0 - f0) * pow(1.0 - NoV, 5.0);
        const float3 envRefl = tint * float3(0.25, 0.30, 0.38) * envWeight(ambientScale);
        float3 col = inside * (1.0 - fres * 0.6) + envRefl * fres * (0.6 + 0.8 * spec);
        // 镜面直射高光
        col += LGP_ComputeLightingEx(float3(0.0, 0.0, 0.0), N, viewDir, fragPos, float3(0.0, 0.0, 0.0),
                                     0.0, exposure, shin * 1.5, ambientScale, tint, spec * 0.55);
        return max(col, float3(0.0, 0.0, 0.0));
    }

    const float3 baseClamped = max(baseAlbedo, float3(0.0, 0.0, 0.0));
    // 光栅端金属为实时近似：保留一部分基础色漫反射，避免无环境光/高光时整块发黑
    const float3 diffuseAlbedo = baseClamped * (1.0 - 0.85 * metal) * aoMap;
    float3 col = LGP_ComputeLightingEx(diffuseAlbedo, N, viewDir, fragPos, float3(0.0, 0.0, 0.0),
                                       ambientBase, exposure, shin, ambientScale, tint, spec);
    // 金属环境反射近似：即使场景没有强直射高光，也能显示金属基础色与柔和的环境亮度
    if (metal > 0.001) {
        const float envStrength = 0.35 + 0.65 * envWeight(ambientScale);
        const float3 envTint = max(tint * (envStrength * (0.55 + 0.45 * ambientBase)), float3(0.16, 0.16, 0.18));
        const float3 f0 = baseClamped * max(specMap * reflMap, float3(0.25, 0.25, 0.25));
        const float fres = pow(1.0 - NoV, 5.0);
        col += f0 * envTint * (0.55 + 0.45 * fres) * metal;
        col += baseClamped * envTint * metal * 0.22 * aoMap; // 基础色保底
    }
    // map_refl反射遮罩：带反射图材质叠加环境反射（光栅端用环境色×反射图×F0近似）
    if (U.matHasReflectionMap > 0.5) {
        const float3 envRefl = tint * float3(0.20, 0.25, 0.34) * envWeight(ambientScale);
        col += envRefl * reflMap * max(spec, float3(0.10, 0.10, 0.10)) * (0.30 + 0.70 * NoV) * 1.6;
    }

    // 清漆层：第二层低粗糙度介质高光（F0≈0.04，随清漆权重增强）
    const float cc = clamp(U.matClearcoat, 0.0, 1.0);
    if (cc > 0.001) {
        const float ccr = clamp(U.matClearcoatRoughness, 0.01, 1.0);
        const float ccShin = clamp(2.0 / (ccr * ccr) - 2.0, 4.0, 4096.0);
        col += LGP_ComputeLightingEx(float3(0.0, 0.0, 0.0), N, viewDir, fragPos, float3(0.0, 0.0, 0.0),
                                     0.0, exposure, ccShin, 1.0, tint, float3(0.06, 0.06, 0.06) * (0.4 + 0.6 * cc))
               * (1.0 + 2.2 * cc);
    }

    // 各向异性：叠加沿主方向的更锐利拉长高光
    const float aniso = clamp(U.matAnisotropy, 0.0, 1.0);
    if (aniso > 0.001) {
        const float anisoShin = clamp(shin * (1.0 + aniso * 3.0), 2.0, 4096.0);
        col += LGP_ComputeLightingEx(float3(0.0, 0.0, 0.0), N, viewDir, fragPos, float3(0.0, 0.0, 0.0),
                                     0.0, exposure, anisoShin, 1.0, tint, spec * aniso * 0.75);
    }

    // 绒面/毛绒：掠射角边缘光+漫反射绒毛雾感
    const float sheenW = clamp(clamp(U.matSheen, 0.0, 1.0) + clamp(U.matFur, 0.0, 1.0), 0.0, 1.0);
    if (sheenW > 0.001) {
        const float3 sheenCol = lerp(float3(1.0, 1.0, 1.0), max(baseAlbedo, float3(0.0, 0.0, 0.0)), 0.5);
        const float sr = clamp(U.matSheenRoughness, 0.05, 1.0);
        const float rim = pow(1.0 - NoV, lerp(3.2, 1.7, sr)) * sheenW;
        const float sheenShin = clamp(2.0 / (sr * sr) - 2.0, 2.0, 64.0);
        float3 sheenLit = LGP_ComputeLightingEx(sheenCol, N, viewDir, fragPos, float3(0.0, 0.0, 0.0),
                                                0.28, 1.0, sheenShin, ambientScale, tint, float3(0.04, 0.04, 0.04));
        col += sheenLit * rim * (0.55 + 0.9 * clamp(U.matFur, 0.0, 1.0));
        col += sheenCol * rim * (0.10 + 0.10 * ambientBase) * exposure;
    }
    return max(col, float3(0.0, 0.0, 0.0));
}

