// src/projects/project_library.cpp
// 场景库管理：扫描场景目录创建场景对象，负责当前场景的准备、切换、清理与全局释放。
#include "pch.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "loaders/model_initer.h"
#include "scripting/script_system.h"

namespace fs = std::filesystem;

namespace Cubewright::Projects {

ProjectLibrary& Library() {
    static ProjectLibrary instance;
    return instance;
}

void ProjectLibrary::Load(const string& projectDir) {
    m_projectDir = projectDir;
    LoadProjectConfigs();
}

void ProjectLibrary::LoadProjectConfigs() {
    std::error_code ec;
    if (!fs::exists(m_projectDir, ec) || !fs::is_directory(m_projectDir, ec)) {
        std::cerr << "[ProjectLibrary] 项目目录不存在: " << m_projectDir << std::endl;
        return;
    }
    for (const auto& entry : fs::directory_iterator(m_projectDir, ec)) {
        if (ec) break;
        std::error_code dirEc;
        if (!entry.is_directory(dirEc) || dirEc) continue;
        ParseProject(entry.path());
    }
}

// 解析场景文件（.cwproj）并创建对应的场景对象
void ProjectLibrary::ParseProject(const fs::path& projectDir) {
    const string projectID = projectDir.filename().string();
    if (m_projects.find(projectID) != m_projects.end()) return;

    const std::shared_ptr<ProjectArchive> archive = ProjectArchive::Load(projectDir.string());
    if (!archive || !archive->valid) {
        std::cerr << "[ProjectArchive] 项目 \"" << projectID << "\" 加载失败（"
                  << (archive ? archive->sourceFile : string("?")) << "）:" << std::endl;
        if (archive) archive->LogDiagnostics("ProjectArchive", std::cerr);
        return;
    }
    if (!archive->warnings.empty()) {
        archive->LogDiagnostics("ProjectArchive", std::cout, true);
    }

    ProjectInfo info;
    info.id = archive->meta.id;
    // 保留原始名称（可为空）：主菜单显示端负责把空白名称回退为“未知”
    info.name = archive->meta.name;
    info.description = archive->meta.description;
    info.author = archive->meta.author;
    info.previewImage = archive->meta.preview;
    info.resourcePath = projectDir.string();
    info.archive = archive;

    m_projects[projectID] = new Project(info);
}

ProjectArchive* ProjectLibrary::ArchiveByDirMutable(const string& projectDir) const {
    for (const auto& [id, project] : m_projects) {
        if (project && project->GetProjectInfo().resourcePath == projectDir) return project->GetProjectInfo().archive.get();
    }
    return nullptr;
}

const ProjectArchive* ProjectLibrary::ArchiveByDir(const string& projectDir) const {
    return ArchiveByDirMutable(projectDir);
}

bool ProjectLibrary::RemoveProjectByDir(const string& projectDir) {
    for (auto it = m_projects.begin(); it != m_projects.end(); ++it) {
        Project* project = it->second;
        if (!project || project->GetProjectInfo().resourcePath != projectDir) continue;
        if (m_currentProject == project) {
            CleanupCurrent();
        } else {
            project->Cleanup();
        }
        delete project;
        m_projects.erase(it);
        return true;
    }
    return false;
}

void ProjectLibrary::CleanupCurrent() {
    if (m_currentProject) m_currentProject->Cleanup();
    m_currentProject = nullptr;
}

void ProjectLibrary::Shutdown() {
    CleanupCurrent();
    for (auto& [id, project] : m_projects) {
        if (!project) continue;
        project->Cleanup();
        delete project;
    }
    m_projects.clear();
    m_projectDir.clear();
}

// 卸载旧场景并选中目标场景（分步加载的第1步，不触发资源初始化）
bool ProjectLibrary::PrepareProject(const string& projectID) {
    auto it = m_projects.find(projectID);
    if (it == m_projects.end()) {
        std::cerr << "项目不存在: " << projectID << std::endl;
        return false;
    }
    CleanupCurrent();
    m_currentProject = it->second;
    return true;
}

// 切换场景（阻塞版，供-testload等无UI阶段使用）
void ProjectLibrary::SwitchTo(const string& projectID) {
    if (!PrepareProject(projectID)) return;
    try {
        MIL::InitModels();
        Scripting::ScriptSystem::StartProject(m_currentProject);
    } catch (const std::exception& e) {
        std::cerr << "项目初始化失败: " << projectID << " - " << e.what() << std::endl;
        m_currentProject = nullptr;
    }
}

} // namespace Cubewright::Projects
