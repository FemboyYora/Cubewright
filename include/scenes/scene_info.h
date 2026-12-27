// include/scenes/scene_info.h
// 场景元数据：运行时由场景文件（.cwscene）解析结果生成的轻量描述，供场景库/主菜单/加载器使用。
#pragma once

namespace Cubewright::Scenes {

struct SceneArchive; // 见scenes/scene_archive.h

struct SceneInfo {
    string id, name, description, author, icon, previewImage, resourcePath;
    std::shared_ptr<SceneArchive> archive; // 场景存档（.cwscene解析结果）
};

} // namespace Cubewright::Scenes
