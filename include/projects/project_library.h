// include/projects/project_library.h
#pragma once
#include "projects/project.h"
#include "utils/defines.h"

namespace Cubewright::Projects {

// 场景库：发现项目根目录/下的场景配置、持有全部场景对象并记录当前场景。
class ProjectLibrary {
public:
    ProjectLibrary(const ProjectLibrary&) = delete;
    ProjectLibrary& operator=(const ProjectLibrary&) = delete;
    ~ProjectLibrary() = default;

    // 扫描projectDir下的所有场景配置（已加载过的场景不会重复创建）
    void Load(const string& projectDir = PROJECT_DIR);

    // 清理并释放所有场景（程序退出时调用；可重复调用）
    void Shutdown();

    // 卸载当前场景并选中目标场景（分步加载的第1步，不触发资源初始化）
    bool PrepareProject(const string& projectID);

    // 阻塞切换（供-testload等无UI阶段使用）
    void SwitchTo(const string& projectID);

    // 从场景库移除指定目录的场景（场景文件夹被移走后调用）；返回是否找到并移除
    bool RemoveProjectByDir(const string& projectDir);

    Project* Current() const { return m_currentProject; }
    const std::unordered_map<string, Project*>& All() const { return m_projects; }
    // 按场景目录（ProjectInfo.resourcePath）取已解析的场景存档；未找到返回nullptr
    const ProjectArchive* ArchiveByDir(const string& projectDir) const;
    // 同上但返回可写指针（保存场景状态时回写内存中的存档）
    ProjectArchive* ArchiveByDirMutable(const string& projectDir) const;

private:
    ProjectLibrary() = default;

    void LoadProjectConfigs();
    void ParseProject(const std::filesystem::path& projectDir);
    void CleanupCurrent();

    std::unordered_map<string, Project*> m_projects;
    Project* m_currentProject = nullptr;
    string m_projectDir;

    friend ProjectLibrary& Library();
};

// 全局唯一场景库
ProjectLibrary& Library();

} // namespace Cubewright::Projects
