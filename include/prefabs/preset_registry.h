// include/prefabs/preset_registry.h
// 预设库数据表：7个预制体的元数据+可编辑参数，取代硬编码数组。
#pragma once
#include "prefabs/geometry.h"

namespace Cubewright { class Model; }

namespace Cubewright::Prefabs {

enum class PresetType { Primitive, DirLight, SpotLight, PointLight, AreaLight, CustomModel };

// 一个预制体的元数据（内置项显示名走语言文件，自定义模型名来自json）
struct PresetEntry {
    string id;             // 稳定标识
    string nameKey;        // 语言键（如"preset.preset_0"）或直接显示名
    int category;          // 1=几何体2=光源3=自定义模型
    PresetType type;
    PrimitiveKind primitive; // 仅type==Primitive有效
    // 自定义模型（type==CustomModel）资源路径，已含前缀的完整相对路径
    string modelPath, iconPath, description;
    // 自定义模型config.json中的基础调整：缩放倍率（与用户缩放相乘）和旋转偏移（角度，与用户旋转相加）
    vec3 adjustScale = vec3(1.0f);
    vec3 adjustRotation = vec3(0.0f);
};

// 取预制体显示名（内置走语言系统，自定义直接用json的name）
string PresetName(const PresetEntry& entry);

// 可编辑参数（模型变换+颜色材质+光源强度/尺寸）
struct PresetParams {
    vec3 position = vec3(0.0f);
    bool absolutePos = false;   // false=相对相机前方偏移（UI显示"-"），true=绝对世界坐标
    vec3 rotation = vec3(0.0f); // 角度
    // 光源朝向（0表示未设置）。放置时记录实际方向，避免重建时受相机朝向影响
    vec3 lightDirection = vec3(0.0f);
    vec3 scale = vec3(1.0f);
    vec4 baseColor = vec4(1.0f);
    vec3 emission = vec3(0.0f);
    float emissionStrength = 0.0f;
    float intensity = 10.0f;    // 光源强度（内部按/10换算）
    vec2 lightSize = vec2(2.0f); // 面光半宽高
    // 光源衰减与聚光锥角（保留自定义光源配置；缺省值与旧版预制体行为一致）
    float lightConstant = 1.0f;
    float lightLinear = 0.09f;
    float lightQuadratic = 0.032f;
    float spotCutOff = 15.0f;
    float spotOuterCutOff = 25.0f;
    // 光源环境项系数（与强度换算值相乘得到ambient；各分量为0时按旧版默认比例，仅方向光默认0.1）
    vec3 lightAmbient = vec3(0.0f);

    // 几何体材质参数（仅PresetType::Primitive使用；与统一Material字段一一对应）
    float metallic = 0.0f;       // 金属度0..1
    float roughness = 0.24f;     // 粗糙度0.04..1（默认≈RoughnessFromShininess(32)）
    float specular = 0.5f;       // 反射强度/镜面反射倍率0..1
    float transmission = 0.0f;   // 透光率（透射权重）0..1
    float ior = 1.5f;            // 折射率1.0..2.5
    float clearcoat = 0.0f;      // 清漆层0..1
    float sheen = 0.0f;          // 绒面光泽0..1
    float fur = 0.0f;            // 毛绒层0..1
};

// 全部预制体（静态表，7项）
const std::vector<PresetEntry>& AllPresets();

// 放置：根据预制体类型+参数，在当前场景相机前方创建实例
// preloadedModel：加载收尾恢复存档时传入预加载好的自定义模型，避免同步加载
// asyncCustomModel：运行期点击放置自定义模型时异步加载（加载完成后自动登记实例，不阻塞当前帧）
bool PlacePreset(const PresetEntry& entry, const PresetParams& params, class Camera* camera,
                 ::Cubewright::Model* preloadedModel = nullptr, bool asyncCustomModel = true);

// 场景文件（.cwproj的prefabs[]）中的自定义模型预制体预加载描述（加载阶段与场景模型并行异步加载）
struct CustomPrefabPreload {
    string key;               // 匹配存档条目的键
    string modelPath;         // 模型文件完整路径
    Utils::ModelConfig config;
};
std::vector<CustomPrefabPreload> CollectCustomPrefabLoads(const string& projectDir);

// 最近放置的对象（供“应用设置”修改）。放置时自动记录。
// 一个handle对应一个已放置实例；类型与PresetEntry.type一致。
struct PlacedHandle {
    PresetType type = PresetType::Primitive;
    void* object = nullptr;
    TexturePtr solidTexture = nullptr; // 仅几何体：纯色纹理，用于改色
    vec3 basePos = vec3(0.0f);         // 放置基准点（相机前方），应用位置偏移时叠加
    // 自定义模型config.json的基础调整（仅type==CustomModel有效）
    vec3 adjustScale = vec3(1.0f);
    vec3 adjustRotation = vec3(0.0f);
    explicit operator bool() const { return object != nullptr; }
};

// 取最近放置的对象（无则返回空handle）
PlacedHandle LastPlaced();

// 把当前参数应用到指定已放置对象（变换/颜色/自发光/光源强度与尺寸）
// updateVisual=false时跳过几何体颜色纹理/自发光的重上传，仅更新变换——供拖拽transform时每帧轻量实时调用
bool ApplyParams(const PlacedHandle& handle, const PresetParams& params, bool updateVisual = true);

// 已放置的预制体实例（供编辑面板“预制体列表”展示与编辑）
struct PlacedInstance {
    string id;          // 稳定唯一id，如"point_light_2"
    string name;        // 显示名，自动编号："点光"、"点光2"...
    string typeName;    // 类型可读名，如"点光"
    PresetType type;
    int presetIndex = 0; // 对应AllPresets()的下标
    PlacedHandle handle;
    PresetParams params;
    PresetParams initialParams; // 放置时的初值（供编辑页“撤销”重置）
};

// 所有已放置实例（放置时自动追加，按类型自动编号）
// 返回可写引用：编辑面板二级页面需要就地修改实例参数
std::vector<PlacedInstance>& GetInstances();
// 更新指定实例的参数（同时作用到场景对象）
bool UpdateInstance(size_t index, const PresetParams& params);
// 清空实例记录（场景切换时调用）
void ClearInstances();
// 删除实例（同时从场景中移除对象）
bool DeleteInstance(size_t index);
// 模型对象被外部删除（如模型列表）时，移除引用它的几何/自定义模型预制体记录，避免预制体列表悬空指针
bool ForgetModelInstance(::Cubewright::Model* model);
// 克隆实例（复制参数新建一个，名称自动编号）
bool CloneInstance(size_t index);
// 传送实例到相机前方
bool TeleportInstanceToCamera(size_t index, Camera* camera);
// 传送相机到实例位置
bool TeleportCameraToInstance(size_t index, Camera* camera);

// 场景编辑状态持久化：保存当前所有模型变换+预制体实例到<projectDir>/<目录名>.cwproj（models[]/prefabs[]）
bool SaveProjectState(const string& projectDir);
// 载入场景编辑状态：恢复场景文件models[]的变换并按prefabs[]重建预制体实例（场景基础资源加载后调用）
bool LoadProjectState(const string& projectDir);
// 场景是否有未保存的改动
bool IsProjectDirty();
void MarkProjectDirty(bool dirty = true);
// 读取场景文件defaults.camera并重置相机到初始视角
bool ResetCameraForProject(const string& projectDir, Camera* camera);

} // namespace Cubewright::Prefabs
