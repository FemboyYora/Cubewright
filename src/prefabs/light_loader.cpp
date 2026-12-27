// src/prefabs/light_loader.cpp
// 光源配置加载：解析场景JSON中的各类光源字段并生成方向光/点光/聚光/天空光/面光对象。
#include "pch.h"
#include "prefabs/light_loader.h"

#include <type_traits>

namespace Cubewright::Prefabs {

namespace {

// 把JSON字段映射到具体光源结构体（按类型只解析该类型拥有的属性）
template<typename T>
void MapLightData(const json& j, T& data) {
    if (j.contains("name")) data.name = j["name"].get<string>();
    if (j.contains("id")) data.id = j["id"].get<string>();
    if (j.contains("type")) data.type = j["type"].get<string>();
    if (j.contains("icon_path")) data.iconPath = j["icon_path"].get<string>();
    if (j.contains("description")) data.description = j["description"].get<string>();
    if constexpr (!std::is_same_v<T, SkL>) {
        if (j.contains("intensity")) data.intensity = j["intensity"].get<float>();
    }

    if (j.contains("position")) {
        const auto& pos = j["position"];
        data.position = vec3(pos[0], pos[1], pos[2]);
    }
    if (j.contains("direction")) {
        const auto& dir = j["direction"];
        data.direction = vec3(dir[0], dir[1], dir[2]);
    }

    if constexpr (std::is_same_v<T, DL>) {
        if (j.contains("ambient")) {
            const auto& arr = j["ambient"];
            data.ambient = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("diffuse")) {
            const auto& arr = j["diffuse"];
            data.diffuse = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("specular")) {
            const auto& arr = j["specular"];
            data.specular = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("skyColor")) {
            const auto& arr = j["skyColor"];
            data.skyColor = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("sourceRadius")) data.sourceRadius = j["sourceRadius"].get<float>();
        if (j.contains("sourceSoftness")) data.sourceSoftness = j["sourceSoftness"].get<float>();
        if (j.contains("atmosphereThickness")) data.atmosphereThickness = j["atmosphereThickness"].get<float>();
    } else if constexpr (std::is_same_v<T, PL>) {
        if (j.contains("ambient")) {
            const auto& arr = j["ambient"];
            data.ambient = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("diffuse")) {
            const auto& arr = j["diffuse"];
            data.diffuse = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("specular")) {
            const auto& arr = j["specular"];
            data.specular = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("constant")) data.constant = j["constant"].get<float>();
        if (j.contains("linear")) data.linear = j["linear"].get<float>();
        if (j.contains("quadratic")) data.quadratic = j["quadratic"].get<float>();
    } else if constexpr (std::is_same_v<T, SL>) {
        if (j.contains("ambient")) {
            const auto& arr = j["ambient"];
            data.ambient = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("diffuse")) {
            const auto& arr = j["diffuse"];
            data.diffuse = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("specular")) {
            const auto& arr = j["specular"];
            data.specular = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("constant")) data.constant = j["constant"].get<float>();
        if (j.contains("linear")) data.linear = j["linear"].get<float>();
        if (j.contains("quadratic")) data.quadratic = j["quadratic"].get<float>();
        if (j.contains("cutOff")) data.cutOff = j["cutOff"].get<float>();
        if (j.contains("outerCutOff")) data.outerCutOff = j["outerCutOff"].get<float>();
    } else if constexpr (std::is_same_v<T, SkL>) {
        if (j.contains("color")) {
            const auto& arr = j["color"];
            data.color = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("cloudColor")) {
            const auto& arr = j["cloudColor"];
            data.cloudColor = vec3(arr[0], arr[1], arr[2]);
        }
        if (j.contains("intensity")) data.intensity = j["intensity"].get<float>();
        if (j.contains("horizonBlend")) data.horizonBlend = j["horizonBlend"].get<float>();
        if (j.contains("groundReflection")) data.groundReflection = j["groundReflection"].get<float>();
        if (j.contains("cloudOpacity")) data.cloudOpacity = j["cloudOpacity"].get<float>();
    } else if constexpr (std::is_same_v<T, AL>) {
        if (j.contains("color") && j["color"].is_array() && j["color"].size() >= 3) {
            data.color = vec3(j["color"][0].get<float>(), j["color"][1].get<float>(), j["color"][2].get<float>());
        } else if (j.contains("diffuse") && j["diffuse"].is_array() && j["diffuse"].size() >= 3) {
            data.color = vec3(j["diffuse"][0].get<float>(), j["diffuse"][1].get<float>(), j["diffuse"][2].get<float>());
        }
        if (j.contains("right") && j["right"].is_array() && j["right"].size() >= 3) {
            data.right = vec3(j["right"][0].get<float>(), j["right"][1].get<float>(), j["right"][2].get<float>());
        }
        if (j.contains("up") && j["up"].is_array() && j["up"].size() >= 3) {
            data.up = vec3(j["up"][0].get<float>(), j["up"][1].get<float>(), j["up"][2].get<float>());
        }
        if (j.contains("halfSize") && j["halfSize"].is_array() && j["halfSize"].size() >= 2) {
            data.halfSize = vec2(j["halfSize"][0].get<float>(), j["halfSize"][1].get<float>());
        } else if (j.contains("size") && j["size"].is_array() && j["size"].size() >= 2) {
            data.halfSize = vec2(j["size"][0].get<float>() * 0.5f, j["size"][1].get<float>() * 0.5f);
        }
    }
}

} // namespace

LightLoadResult LoadLightsFromJson(const json& config) {
    LightLoadResult result;
    if (!config.is_array()) {
        std::cerr << "错误：无效的灯光配置文件格式" << std::endl;
        return result;
    }

    for (const auto& item : config) {
        const string type = item.value("type", "");
        if (type == "prefab.dir_light") {
            auto* light = new DL();
            MapLightData(item, *light);
            result.dirLights.push_back(light);
        } else if (type == "prefab.point_light") {
            auto* light = new PL();
            MapLightData(item, *light);
            result.pointLights.push_back(light);
        } else if (type == "prefab.spot_light") {
            auto* light = new SL();
            MapLightData(item, *light);
            result.spotLights.push_back(light);
        } else if (type == "prefab.sky_light") {
            auto* light = new SkL();
            MapLightData(item, *light);
            result.skyLights.push_back(light);
        } else if (type == "prefab.area_light") {
            auto* light = new AL();
            MapLightData(item, *light);
            result.areaLights.push_back(light);
        } else if (!type.empty()) {
            std::cerr << "警告：未处理的光源类型: " << type << std::endl;
        }
    }
    return result;
}

} // namespace Cubewright::Prefabs
