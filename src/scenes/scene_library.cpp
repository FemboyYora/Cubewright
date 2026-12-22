// src/scenes/scene_library.cpp
// 场景库管理：扫描场景目录创建场景对象，负责当前场景的准备、切换、清理与全局释放。
#include "pch.h"
#include "scenes/scene_library.h"
#include "loaders/model_initer.h"

namespace fs = std::filesystem;

namespace Cubewright::Scenes {

SceneLibrary& Library() {
    static SceneLibrary instance;
    return instance;
}

void SceneLibrary::Load(const string& sceneDir) {
    m_sceneDir = sceneDir;
    LoadSceneConfigs();
}

void SceneLibrary::LoadSceneConfigs() {
    std::error_code ec;
    if (!fs::exists(m_sceneDir, ec) || !fs::is_directory(m_sceneDir, ec)) {
        std::cerr << "[SceneLibrary] 场景目录不存在: " << m_sceneDir << std::endl;
        return;
    }
    for (const auto& entry : fs::directory_iterator(m_sceneDir, ec)) {
        if (ec) break;
        std::error_code dirEc;
        if (!entry.is_directory(dirEc) || dirEc) continue;
        ParseScene(entry.path());
    }
}

// 解析 scene_info.json 并创建对应的场景对象
void SceneLibrary::ParseScene(const fs::path& sceneDir) {
    const string sceneID = sceneDir.filename().string();
    if (m_scenes.find(sceneID) != m_scenes.end()) return;

    const fs::path configPath = sceneDir / "scene_info.json";
    if (!fs::exists(configPath)) {
        std::cerr << "错误: 场景配置文件不存在: " << configPath << std::endl;
        return;
    }

    try {
        std::ifstream file(configPath);
        string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        json config = json::parse(content);

        SceneInfo info = SceneInfo::FromJson(config);
        info.resourcePath = sceneDir.string();
        if (config.contains("preview_image")) {
            info.previewImage = config["preview_image"].get<string>();
        }

        m_scenes[sceneID] = new Scene(info);
    } catch (const std::exception& e) {
        std::cerr << "加载场景失败: " << sceneDir << " - " << e.what() << std::endl;
    }
}

void SceneLibrary::CleanupCurrent() {
    if (m_currentScene) m_currentScene->Cleanup();
    m_currentScene = nullptr;
}

void SceneLibrary::Shutdown() {
    CleanupCurrent();
    for (auto& [id, scene] : m_scenes) {
        if (!scene) continue;
        scene->Cleanup();
        delete scene;
    }
    m_scenes.clear();
    m_sceneDir.clear();
}

// 卸载旧场景并选中目标场景（分步加载的第 1 步，不触发资源初始化）
bool SceneLibrary::PrepareScene(const string& sceneID) {
    auto it = m_scenes.find(sceneID);
    if (it == m_scenes.end()) {
        std::cerr << "场景不存在: " << sceneID << std::endl;
        return false;
    }
    CleanupCurrent();
    m_currentScene = it->second;
    return true;
}

// 切换场景（阻塞版，供 -testload 等无 UI 阶段使用）
void SceneLibrary::SwitchTo(const string& sceneID) {
    if (!PrepareScene(sceneID)) return;
    try {
        MIL::InitModels();
    } catch (const std::exception& e) {
        std::cerr << "场景初始化失败: " << sceneID << " - " << e.what() << std::endl;
        m_currentScene = nullptr;
    }
}

} // namespace Cubewright::Scenes
