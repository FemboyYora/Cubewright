// include/projects/project_archive.h
// 场景存档（ProjectArchive）：读取每个场景目录的唯一场景文件 <目录名>.cwproj（schema = cubewright.cwproj/1）。
// 该文件同时承载场景数据与资源文件列表（assets）。
// 解析结果带JSON路径级校验错误（如"$.models[0].transform.position[1]"），供加载器定位问题数据。
#pragma once

#include <memory>

namespace Cubewright::Projects {

// 单条解析问题（文件+ JSON路径+说明）
struct ArchiveError {
    string file;     // 相对场景目录的源文件名（<目录名>.cwproj或$ref指向的parts/xxx.json）
    string path;     // JSON路径，如"$.models[0].path"或"$.lights[2].attenuation.linear"
    string message;  // 人类可读说明

    string ToString() const { return file + ": " + path + ": " + message; }
};

struct ArchiveMeta {
    string id, name, description, author, version, preview;
    std::vector<string> tags;
};

// 默认相机（场景文件defaults.camera）
struct ArchiveCamera {
    bool present = false;
    vec3 position{0.0f};
    float yaw = 90.0f, pitch = 0.0f;
    float movementSpeed = 5.0f;
    float mouseSensitivity = 0.1f;
    float fov = 78.0f;
};

// 默认环境（预留：ambient与灯光方向光ambient等价，sky/ground为路径追踪逃逸辐射）
struct ArchiveEnvironment {
    bool present = false;
    vec3 ambient{0.0f};
    vec3 sky{0.6f, 0.65f, 0.75f};
    vec3 ground{0.15f, 0.13f, 0.11f};
};

// 模型实例（场景文件models[]；path/iconPath均相对场景根目录）
struct ArchiveModel {
    string id, name, type = "model.project", path, iconPath, description;
    // 可选：引用resources/prefabs/<prefab>/config.json中的共享模型（此时path可省略）
    string prefab;
    string vertexShader = "model/generic.slang";
    string fragmentShader = "model/generic.slang";
    vec3 position{0.0f}, rotation{0.0f}, scale{1.0f};
    bool loaded = true;          // 场景保存/加载状态：false=已卸载（保留条目与缩略图，可随时重新加载）
    bool lodEnabled = true;
    std::vector<float> lodRatios{0.40f, 0.15f};
    std::vector<float> lodThresholds{0.22f, 0.07f};
};

// 灯光实例（manifest类型化字段解析后转换为运行时灯光加载器可读的扁平条目）
struct ArchiveLight {
    string id, name, type;      // type: directional / point / spot / sky / area
    string sourceType;          // 源配置中的类型字符串（如point / directional）
    json loaderEntry;           // 运行时LoadLightsFromJson使用的条目（含prefab.*类型与扁平字段）
};

// 参与介质体积（场景文件volumes[]）
struct ArchiveVolume {
    string id, name;
    vec3 boundsMin{-1.0f}, boundsMax{1.0f};
    float density = 0.02f;
    vec3 albedo{0.92f};
    float anisotropy = 0.0f;
};

// 可交互实体（触发器/门/按钮等；组件数据保留原始JSON，供后续脚本/组件阶段消费）
struct ArchiveEntity {
    string id, name;
    json data;
};

struct ProjectArchive {
    bool valid = false;

    string projectId;      // 场景库key（目录名）
    string projectDir;     // 场景目录
    string sourceFile;   // 入口文件（<目录名>.cwproj）
    string schema = PROJECT_SCHEMA;

    ArchiveMeta meta;
    ArchiveCamera camera;
    ArchiveEnvironment environment;
    std::vector<ArchiveModel> models;
    std::vector<ArchiveLight> lights;
    std::vector<ArchiveVolume> volumes;
    std::vector<ArchiveEntity> entities;
    json prefabs = json::array(); // 编辑器放置的预制体实例（保存/重置由场景文件管理）
    json scripts = json::object(); // 脚本声明（预留）

    json raw; // 原始场景文件内容（保存编辑器状态时回写）

    std::vector<ArchiveError> errors;
    std::vector<ArchiveError> warnings;

    // 读取<projectDir>/<目录名>.cwproj。不会返回空指针；valid=false时errors给出全部问题。
    static std::shared_ptr<ProjectArchive> Load(const string& projectDir);

    const ArchiveModel* FindModel(const string& id) const;
    const ArchiveLight* FindLight(const string& id) const;
    // 把errors/warnings输出到日志（每条带 文件: JSON路径: 说明）
    void LogDiagnostics(const string& tag, std::ostream& os, bool includeWarnings = true) const;
};

// 场景目录内场景文件（<目录名>.cwproj）的路径；若目录内只有其它命名的单个.cwproj也兼容返回它
std::string ProjectFilePath(const std::string& projectDir);

// 把场景数据写入场景文件（自动设置schema = cubewright.cwproj/1并刷新assets文件列表）。
// doc会被原地更新（写入规范化后的schema与assets）。失败返回false并给出原因。
bool SaveProjectFile(const std::string& projectDir, json& doc, std::string& error);

} // namespace Cubewright::Projects
