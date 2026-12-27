// include/scenes/scene_importer.h
// 场景导入：解析场景文件（.cwscene，schema = cubewright.cwscene/1），把其中描述的
// 完整场景（meta / defaults / models / lights / volumes / entities / prefabs / scripts）与
// 资源文件复制到resources/scenes/<id>/，写入新的<id>.cwscene并做结构校验。
#pragma once

namespace Cubewright::Scenes {

struct SceneImportResult {
    string sceneId;    // 新场景目录名（同时写入场景文件的id）
    string sceneDir;   // 新场景目录路径
    int filesCopied = 0;
};

// 从manifestFile（.cwscene）导入场景到scenesRoot下新建的唯一目录；失败返回false并给出原因
bool ImportScenePackage(const string& manifestFile, const string& scenesRoot,
                        SceneImportResult& out, string& error);

} // namespace Cubewright::Scenes
