// resources/shaders/fragment/model/lib/lighting.slang (Vulkan / Slang)
// 公共光照库：所有光源的定义与计算。场景着色器 #include 本文件即可复用。
// 光源数据由 common/model_ubo.slang 的 FrameUBO（实例名 U）提供。

#define LGP_MAX_LIGHTS 16

float3 LGP_BlinnPhong(float3 lightDir, float3 ambient, float3 diffuseColor, float3 specularColor,
                      float3 normal, float3 viewDir, float shininess) {
    float diff = max(dot(normal, lightDir), 0.0);
    float3 halfway = normalize(lightDir + viewDir);
    float spec = pow(max(dot(normal, halfway), 0.0), shininess);
    return ambient + diffuseColor * diff + specularColor * spec;
}

// 矩形面光：4x4 采样近似面积积分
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
                             float shininess, float ambientScale, float3 tint) {
    float3 lit = float3(ambientBase, ambientBase, ambientBase) * tint;

    // 方向光（月光/太阳，可多个）
    for (int i = 0; i < LGP_MAX_LIGHTS; ++i) {
        if (i >= U.dir_count) break;
        DirLight light = U.dir_lights[i];
        float3 L = normalize(-light.direction);
        lit += LGP_BlinnPhong(L, light.ambient * ambientScale,
                              light.diffuse, light.specular,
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
                              light.diffuse, light.specular,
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
                              light.diffuse, light.specular,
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

    lit = clamp(lit * exposure, 0.0, 1.0);
    return albedo * lit + emitColor;
}

float3 LGP_ComputeLighting(float3 albedo, float3 normal, float3 viewDir, float3 fragPos,
                           float3 emitColor, float ambientBase, float exposure,
                           float shininess) {
    return LGP_ComputeLightingEx(albedo, normal, viewDir, fragPos, emitColor,
                                 ambientBase, exposure, shininess, 1.0, float3(1.0, 1.0, 1.0));
}
