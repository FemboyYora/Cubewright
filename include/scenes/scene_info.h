// include/scenes/scene_info.h
// 场景元数据：对应 resources/scenes/<id>/scene_info.json。
#pragma once

namespace Cubewright::Scenes {

struct SceneInfo {
    string id, name, description,
    author, icon, previewImage,
    resourcePath;

    struct PrefabRef {
        string type, path;
    };
    std::vector<PrefabRef> prefabs;

    static SceneInfo FromJson(const json& j);
};

} // namespace Cubewright::Scenes
