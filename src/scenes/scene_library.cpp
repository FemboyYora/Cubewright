// src/scenes/scene_library.cpp
// 场景库管理：扫描场景目录创建场景对象，负责当前场景的准备、切换、清理与全局释放。
#include "pch.h"
#include "scenes/scene_library.h"
#include "scenes/scene_archive.h"
#include "loaders/model_initer.h"
#include "scripting/script_system.h"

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

// 解析场景文件（.cwscene）并创建对应的场景对象
void SceneLibrary::ParseScene(const fs::path& sceneDir) {
    const string sceneID = sceneDir.filename().string();
    if (m_scenes.find(sceneID) != m_scenes.end()) return;

    const std::shared_ptr<SceneArchive> archive = SceneArchive::Load(sceneDir.string());
    if (!archive || !archive->valid) {
        std::cerr << "[SceneArchive] 场景 \"" << sceneID << "\" 加载失败（"
                  << (archive ? archive->sourceFile : string("?")) << "）:" << std::endl;
        if (archive) archive->LogDiagnostics("SceneArchive", std::cerr);
        return;
    }
    if (!archive->warnings.empty()) {
        archive->LogDiagnostics("SceneArchive", std::cout, true);
    }

    SceneInfo info;
    info.id = archive->meta.id;
    // 保留原始名称（可为空）：主菜单显示端负责把空白名称回退为“未知”
    info.name = archive->meta.name;
    info.description = archive->meta.description;
    info.author = archive->meta.author;
    info.previewImage = archive->meta.preview;
    info.resourcePath = sceneDir.string();
    info.archive = archive;

    m_scenes[sceneID] = new Scene(info);
}

SceneArchive* SceneLibrary::ArchiveByDirMutable(const string& sceneDir) const {
    for (const auto& [id, scene] : m_scenes) {
        if (scene && scene->GetSceneInfo().resourcePath == sceneDir) return scene->GetSceneInfo().archive.get();
    }
    return nullptr;
}

const SceneArchive* SceneLibrary::ArchiveByDir(const string& sceneDir) const {
    return ArchiveByDirMutable(sceneDir);
}

bool SceneLibrary::RemoveSceneByDir(const string& sceneDir) {
    for (auto it = m_scenes.begin(); it != m_scenes.end(); ++it) {
        Scene* scene = it->second;
        if (!scene || scene->GetSceneInfo().resourcePath != sceneDir) continue;
        if (m_currentScene == scene) {
            CleanupCurrent();
        } else {
            scene->Cleanup();
        }
        delete scene;
        m_scenes.erase(it);
        return true;
    }
    return false;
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

// 卸载旧场景并选中目标场景（分步加载的第1步，不触发资源初始化）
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

// 切换场景（阻塞版，供-testload等无UI阶段使用）
void SceneLibrary::SwitchTo(const string& sceneID) {
    if (!PrepareScene(sceneID)) return;
    try {
        MIL::InitModels();
        Scripting::ScriptSystem::StartScene(m_currentScene);
    } catch (const std::exception& e) {
        std::cerr << "场景初始化失败: " << sceneID << " - " << e.what() << std::endl;
        m_currentScene = nullptr;
    }
}

} // namespace Cubewright::Scenes
