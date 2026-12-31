// src/graphics/ray_tracing/lights.cpp
// 光追灯光转换：把场景预制体灯光整理成GPU灯光列表（RTLight），并合成路径追踪的环境辐射（PathTracerEnv）。
#include "pch.h"
#include "graphics/ray_tracing/lights.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"


namespace Cubewright::RT {
namespace {
// 脚本环境天空覆盖（主线程读写）
bool s_EnvOverrideEnabled = false;
vec3 s_EnvOverrideSky(1.0f);
vec3 s_EnvOverrideGround(0.3f);

vec3 NormalizeOr(const vec3& v, const vec3& fallback) {
    const float len = glm::length(v);
    return len > 1e-6f ? v / len : fallback;
}

// 路径追踪的环境辐射需与光栅场景着色器一致：
// night.slang用0.08缩放光源ambient（原值1.5过强，会把夜晚冲成白天），
// generic.slang则用原值。从场景存档models[]首个模型的fragment shader判断（按路径缓存）。
float AmbientScaleForProject(const string& resourcePath) {
    static std::unordered_map<string, float> cache;
    auto it = cache.find(resourcePath);
    if (it != cache.end()) return it->second;
    float scale = 1.0f;
    if (const Projects::ProjectArchive* archive = Projects::Library().ArchiveByDir(resourcePath)) {
        if (!archive->models.empty() && archive->models[0].fragmentShader.find("night") != string::npos) {
            scale = 0.08f;
        }
    }
    cache[resourcePath] = scale;
    return scale;
}

} // namespace

std::vector<RTLight> BuildLightList(
    const std::vector<Prefabs::DirLight*>& dirLights,
    const std::vector<Prefabs::PointLight*>& pointLights,
    const std::vector<Prefabs::SpotLight*>& spotLights,
    const std::vector<Prefabs::AreaLight*>& areaLights) {
    std::vector<RTLight> lights;
    lights.reserve(dirLights.size() + pointLights.size() + spotLights.size() + areaLights.size());

    for (auto* light : dirLights) {
        if (!light) continue;
        const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
        if (glm::dot(color, color) < 1e-10f) continue;
        RTLight gpu;
        gpu.positionType = vec4(light->position, 0.0f);
        gpu.direction = vec4(NormalizeOr(light->direction, vec3(0.0f, -1.0f, 0.0f)), 0.0f);
        gpu.colorIntensity = vec4(color, 0.0f);
        lights.push_back(gpu);
    }

    for (auto* light : pointLights) {
        if (!light) continue;
        const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
        if (glm::dot(color, color) < 1e-10f) continue;
        RTLight gpu;
        gpu.positionType = vec4(light->position, 1.0f);
        gpu.colorIntensity = vec4(color, 0.0f);
        gpu.attenuation = vec4(light->constant, light->linear, light->quadratic, 0.0f);
        lights.push_back(gpu);
    }

    for (auto* light : spotLights) {
        if (!light) continue;
        const vec3 color = glm::max(light->diffuse, vec3(0.0f)) * std::max(light->intensity, 0.0f);
        if (glm::dot(color, color) < 1e-10f) continue;
        float cosInner = std::cos(glm::radians(light->cutOff));
        float cosOuter = std::cos(glm::radians(light->outerCutOff));
        if (!(cosInner > cosOuter)) {
            // 配置未给出有效锥角时回退到30°/45°默认聚光锥
            cosInner = 0.8660254f;
            cosOuter = 0.7071068f;
        }
        RTLight gpu;
        gpu.positionType = vec4(light->position, 2.0f);
        gpu.direction = vec4(NormalizeOr(light->direction, vec3(0.0f, -1.0f, 0.0f)), 0.0f);
        gpu.colorIntensity = vec4(color, 0.0f);
        gpu.attenuation = vec4(light->constant, light->linear, light->quadratic, 0.0f);
        gpu.spot = vec4(cosInner, cosOuter, 0.0f, 0.0f);
        lights.push_back(gpu);
    }

    for (auto* light : areaLights) {
        if (!light) continue;
        const vec3 color = glm::max(light->color, vec3(0.0f)) * std::max(light->intensity, 0.0f);
        if (glm::dot(color, color) < 1e-10f) continue;
        // 归一化切向，并把原始切向长度并入有效半宽高，保持与光栅近似一致的矩形范围
        vec3 right = light->right;
        float rightLen = glm::length(right);
        if (rightLen > 1e-6f) {
            right /= rightLen;
        } else {
            right = vec3(1.0f, 0.0f, 0.0f);
            rightLen = 1.0f;
        }
        vec3 up = light->up;
        float upLen = glm::length(up);
        if (upLen > 1e-6f) {
            up /= upLen;
        } else {
            up = vec3(0.0f, 0.0f, 1.0f);
            upLen = 1.0f;
        }
        const vec3 areaDir = NormalizeOr(light->direction, vec3(0.0f, -1.0f, 0.0f));
        RTLight gpu;
        gpu.positionType = vec4(light->position, 3.0f);
        gpu.direction = vec4(areaDir, 0.0f);
        gpu.colorIntensity = vec4(color, 0.0f);
        gpu.areaRight = vec4(right, light->halfSize.x * rightLen);
        gpu.areaUp = vec4(up, light->halfSize.y * upLen);
        lights.push_back(gpu);
    }

    return lights;
}

PathTracerEnv BuildEnvironment(
    const std::vector<Prefabs::DirLight*>& dirLights,
    const std::vector<Prefabs::SkyLight*>& skyLights,
    const string& projectResourcePath) {
    // 环境辐射取场景全局环境光：方向光ambient +天空光（漫射环境，经逃逸射线进入积分）
    vec3 ambient(0.0f);
    for (auto* light : dirLights) {
        if (light) ambient += light->ambient;
    }
    for (auto* light : skyLights) {
        if (light) ambient += light->color * light->intensity;
    }
    if (glm::dot(ambient, ambient) < 1e-6f) ambient = vec3(0.5f);

    const float scale = AmbientScaleForProject(projectResourcePath);
    PathTracerEnv env;
    env.sky = ambient * scale;
    env.ground = ambient * scale * 0.3f;
    return env;
}

void SetEnvironmentOverride(bool enabled, const vec3& sky, float groundScale) {
    s_EnvOverrideEnabled = enabled;
    if (!enabled) return;
    s_EnvOverrideSky = glm::max(sky, vec3(0.0f));
    s_EnvOverrideGround = s_EnvOverrideSky * std::max(groundScale, 0.0f);
}

PathTracerEnv ApplyEnvironmentOverride(const PathTracerEnv& env) {
    if (!s_EnvOverrideEnabled) return env;
    PathTracerEnv out = env;
    out.sky = s_EnvOverrideSky;
    out.ground = s_EnvOverrideGround;
    return out;
}

} // namespace Cubewright::RT
