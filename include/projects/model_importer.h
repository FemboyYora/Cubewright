// include/projects/model_importer.h
// 模型导入：直接选择模型文件（OBJ / FBX / glTF / GLB等），自动收集其MTL / glTF缓冲与贴图，
// 复制进当前场景的models/<id>/目录，并把模型条目追加到场景文件的models[]。
#pragma once

namespace Cubewright::Projects {

struct ArchiveModel; // 见projects/project_archive.h

// 需要复制的一个文件（src=本地绝对路径；dstRel=相对models/<id>/的目标路径）
struct PackageFile {
    string src;
    string dstRel;
};

// 解析后的模型包（描述“要导入什么、从哪来、复制到哪”）
struct ModelPackage {
    string sourceFile;           // 用户选择的模型文件
    string name;                 // 默认显示名（模型文件名去扩展名）
    string modelFile;            // 模型文件绝对路径
    string modelFileName;        // 复制到models/<id>/后的文件名（保持原文件名）
    string previewFile;          // 预览图绝对路径（可为空）

    std::vector<PackageFile> auxFiles;     // 附属文件（MTL / glTF .bin等）
    std::vector<PackageFile> textureFiles; // 贴图：统一复制到models/<id>/textures/<文件名>
    std::vector<string> warnings;          // 非致命提示（缺失贴图、重名跳过等）

    int totalFileCount() const {
        return 1 + static_cast<int>(auxFiles.size()) + static_cast<int>(textureFiles.size())
             + (previewFile.empty() ? 0 : 1);
    }
};

// 从所选模型文件自动构建导入包（扫描MTL / glTF依赖与同目录贴图）；失败返回false并写入原因。
// 耗时（大OBJ流式扫描）可在工作线程调用。
bool BuildModelPackage(const string& sourceFile, ModelPackage& out, string& error);

// 后台导入任务（文件复制/预览图写出在IO线程进行，主线程轮询进度与完成状态）
struct ModelImportJob;

// 启动异步导入（主线程调用，立即返回）：校验参数、生成唯一模型id与目录、在IO线程复制
// 模型/材质/贴图并写出预览图；返回任务对象（参数非法时返回空并写error）。
std::shared_ptr<ModelImportJob> StartImportModelPackage(
    const string& projectDir, const ModelPackage& pkg,
    const string& displayName, const string& description,
    const vec3& worldPosition, string& error);

// 查询后台任务状态/进度（主线程）
bool IsImportJobDone(const ModelImportJob& job);
float GetImportJobProgress(const ModelImportJob& job);
bool GetImportJobResult(const ModelImportJob& job, bool& success, string& error);

// 主线程确认：把已完成复制任务的条目追加到场景文件的models[]并同步内存存档；
// 成功时outEntry为新建的模型存档条目。失败时回滚删除已复制的模型目录。
bool CommitImportModelPackage(const string& projectDir, const std::shared_ptr<ModelImportJob>& job,
                              ArchiveModel& outEntry, string& error);

// 把模型条目写入场景文件models[]并同步内存存档（用于回收站操作回滚等场景）
bool AddModelEntryToProject(const string& projectDir, const ArchiveModel& am, string& error);

// 从场景文件models[]移除指定id的模型条目并同步内存存档（支持$ref外链段落）；
// 不负责移动模型文件夹
bool RemoveModelEntryFromProject(const string& projectDir, const string& modelId, string& error);

} // namespace Cubewright::Projects
