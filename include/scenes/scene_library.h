// include/scenes/scene_library.h
#pragma once
#include "scenes/scene.h"
#include "utils/defines.h"

namespace Cubewright::Scenes {

// 场景库：发现resources/scenes/下的场景配置、持有全部场景对象并记录当前场景。
class SceneLibrary {
public:
    SceneLibrary(const SceneLibrary&) = delete;
    SceneLibrary& operator=(const SceneLibrary&) = delete;
    ~SceneLibrary() = default;

    // 扫描sceneDir下的所有场景配置（已加载过的场景不会重复创建）
    void Load(const string& sceneDir = SCENE_CONF_PATH);

    // 清理并释放所有场景（程序退出时调用；可重复调用）
    void Shutdown();

    // 卸载当前场景并选中目标场景（分步加载的第1步，不触发资源初始化）
    bool PrepareScene(const string& sceneID);

    // 阻塞切换（供-testload等无UI阶段使用）
    void SwitchTo(const string& sceneID);

    // 从场景库移除指定目录的场景（场景文件夹被移走后调用）；返回是否找到并移除
    bool RemoveSceneByDir(const string& sceneDir);

    Scene* Current() const { return m_currentScene; }
    const std::unordered_map<string, Scene*>& All() const { return m_scenes; }
    // 按场景目录（SceneInfo.resourcePath）取已解析的场景存档；未找到返回nullptr
    const SceneArchive* ArchiveByDir(const string& sceneDir) const;
    // 同上但返回可写指针（保存场景状态时回写内存中的存档）
    SceneArchive* ArchiveByDirMutable(const string& sceneDir) const;

private:
    SceneLibrary() = default;

    void LoadSceneConfigs();
    void ParseScene(const std::filesystem::path& sceneDir);
    void CleanupCurrent();

    std::unordered_map<string, Scene*> m_scenes;
    Scene* m_currentScene = nullptr;
    string m_sceneDir;

    friend SceneLibrary& Library();
};

// 全局唯一场景库
SceneLibrary& Library();

} // namespace Cubewright::Scenes
