// include/projects/project_info.h
// 场景元数据：运行时由场景文件（.cwproj）解析结果生成的轻量描述，供场景库/主菜单/加载器使用。
#pragma once

namespace Cubewright::Projects {

struct ProjectArchive; // 见projects/project_archive.h

struct ProjectInfo {
    string id, name, description, author, previewImage, resourcePath;
    std::shared_ptr<ProjectArchive> archive; // 场景存档（.cwproj解析结果）
};

} // namespace Cubewright::Projects
