// include/projects/project_importer.h
// 场景导入：解析场景文件（.cwproj，schema = cubewright.cwproj/1），把其中描述的
// 完整场景（meta / defaults / models / lights / volumes / entities / prefabs / scripts）与
// 资源文件复制到项目根目录/<id>/，写入新的<id>.cwproj并做结构校验。
#pragma once

namespace Cubewright::Projects {

struct ProjectImportResult {
    string projectId;    // 新场景目录名（同时写入场景文件的id）
    string projectDir;   // 新场景目录路径
    int filesCopied = 0;
};

// 从manifestFile（.cwproj）导入场景到projectsRoot下新建的唯一目录；失败返回false并给出原因
bool ImportProjectPackage(const string& manifestFile, const string& projectsRoot,
                        ProjectImportResult& out, string& error);

} // namespace Cubewright::Projects
