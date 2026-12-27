// include/graphics/ray_tracing/geometry_snapshot.h
// 光追几何快照：把当前所有模型的网格（LOD0）烘焙成一份只读的、世界空间三角形数据
// （顶点/法线/UV/材质索引+材质表+漫反射纹理表+实例区间+包围盒）。
// 纯CPU数据，不持有任何GPU资源；不感知场景何时变化，由调用方按需重新Build。
#pragma once
#include <cstddef>
#include <cstdint>
#include "resources/fwd.h"

namespace Cubewright {
class Model;
}

namespace Cubewright::RT {

// 与tinybvh::bvhvec4内存布局一致（16字节对齐、4个float）；在ray_tracing/bvh.cpp中有static_assert校验。
// 这样公开头文件无需包含TinyBVH，避免非SIMD编译单元触发其指令集告警。
struct alignas(16) RTVec4 {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
    RTVec4() = default;
    constexpr RTVec4(float px, float py, float pz, float pw) : x(px), y(py), z(pz), w(pw) {}
};

// 三角形角点的UV坐标（8字节，匹配std430中vec2数组的步长）。
struct alignas(8) RTVec2 {
    float x = 0.0f, y = 0.0f;
    RTVec2() = default;
    constexpr RTVec2(float px, float py) : x(px), y(py) {}
};

// 光追材质表条目：与统一Material字段一一对应（16字节对齐，128字节打包进SSBO）。
// 贴图层索引约定：0=无贴图（采样层0白色兜底）；normalTexture最高位为1表示灰度高程/凹凸图。
constexpr uint32_t kRTNormalHeightFlag = 0x80000000u;
struct alignas(16) RTMaterial {
    vec3 baseColor{0.8f};
    float opacity = 1.0f;
    vec3 specular{0.5f};
    float roughness = 0.5f;
    vec3 emission{0.0f};
    float metallic = 0.0f;
    vec3 transmission{0.0f};
    float ior = 1.5f;
    float sheen = 0.0f;
    float sheenRoughness = 0.5f;
    float clearcoat = 0.0f;
    float clearcoatRoughness = 0.04f;
    float anisotropy = 0.0f;
    float anisotropyRotation = 0.0f;
    float fur = 0.0f;
    // MTL贴图映射在纹理数组中的层索引（1基，0表示无贴图，保留层0为白色兜底）
    uint32_t diffuseTexture = 0;   // map_Kd
    uint32_t specularTexture = 0;  // map_Ks
    uint32_t normalTexture = 0;    // map_Bump（最高位kRTNormalHeightFlag=灰度高程图）
    uint32_t opacityTexture = 0;   // map_d
    uint32_t ambientTexture = 0;   // map_Ka
    uint32_t reflectionTexture = 0;// map_refl
    uint32_t roughnessTexture = 0; // map_Pr
    uint32_t emissiveTexture = 0;  // map_Ke
};

struct RTBounds {
    vec3 min{0.0f};
    vec3 max{0.0f};
    bool valid = false;
};

// 每个模型（实例）在全局三角形表中的一段连续区间与自身世界包围盒，供TLAS构建使用。
struct GeometryInstance {
    size_t firstTriangle = 0;
    size_t triangleCount = 0;
    RTBounds bounds;
    // 动态物体追踪：稳定实例标识（Model指针）+构建本快照时的模型矩阵（世界=modelMatrix*local）。
    // 相邻两次快照中key/firstTriangle/triangleCount相同即视为同一实例的刚体运动，
    // 可用M_prev*inverse(M_cur)把当前命中点还原到上一帧世界坐标，得到正确的运动向量。
    const void* modelKey = nullptr;
    mat4 modelMatrix{1.0f};
};

struct GeometryStats {
    size_t modelCount = 0;      // 贡献了有效三角形的模型数
    size_t instanceCount = 0;   // TLAS实例数（与modelCount一致，保留字段便于统计）
    size_t meshCount = 0;       // 贡献了有效三角形的网格数
    size_t sourceTriangles = 0; // 输入索引中的三角形总数（含被跳过的）
    size_t triangleCount = 0;   // 最终有效世界空间三角形数
    size_t skippedTriangles = 0;// 越界索引、非有限值或退化三角形
    size_t materialCount = 0;   // 含索引0的默认材质
    size_t texturedMaterialCount = 0; // 带漫反射贴图的材质数
    size_t textureCount = 0;    // 去重后的漫反射纹理数
    double buildMs = 0.0;
};

class GeometrySnapshot {
public:
    GeometrySnapshot() = default;

    // 从已完成加载的模型重建快照：使用LOD0基础网格，按模型当前模型矩阵变换到世界空间。
    // 不触碰Vulkan/GPU资源，可在工作线程或主线程调用；调用期间模型数据必须保持只读。
    void Build(const std::vector<::Cubewright::Model*>& models);
    void Clear();

    bool IsEmpty() const { return m_triangleMaterialIndices.empty(); }
    size_t TriangleCount() const { return m_triangleMaterialIndices.size(); }
    size_t MaterialCount() const { return m_materials.size(); }
    size_t TextureCount() const { return m_textures.size(); }

    // TinyBVH输入布局：每个三角形3个RTVec4，xyz为世界坐标，w恒为0。
    const std::vector<RTVec4>& GetTriangleVertices() const { return m_triangleVertices; }
    // 每个三角形对应的场景级材质索引；0保留给默认材质。
    const std::vector<uint32_t>& GetTriangleMaterialIndices() const { return m_triangleMaterialIndices; }
    // 每个三角形3个角点的UV（顺序与三角形列表一致：uv0,uv1,uv2）。
    const std::vector<RTVec2>& GetTriangleUVs() const { return m_triangleUVs; }
    // 每个三角形3个角点的世界空间平滑法线（xyz=法线，w=0；顺序与三角形列表一致）。
    // 供光追后端在命中点插值顶点法线，消除平面着色的多边形网格感。
    const std::vector<RTVec4>& GetTriangleNormals() const { return m_triangleNormals; }
    // 每个三角形3个角点的世界空间切线（xyz=切线，对应法线贴图TBN）
    const std::vector<RTVec4>& GetTriangleTangents() const { return m_triangleTangents; }
    // 去重后的漫反射纹理表（仅保持shared_ptr存活，GL上传由主线程完成）。
    const std::vector<TexturePtr>& GetTextures() const { return m_textures; }
    const std::vector<RTMaterial>& GetMaterials() const { return m_materials; }
    // 每个有三角形的模型对应一个实例区间（世界空间三角形区间+包围盒），按模型收集顺序排列。
    const std::vector<GeometryInstance>& GetInstances() const { return m_instances; }
    const RTBounds& GetBounds() const { return m_bounds; }
    const GeometryStats& GetStats() const { return m_stats; }

private:
    std::vector<RTVec4> m_triangleVertices;
    std::vector<RTVec4> m_triangleNormals;
    std::vector<RTVec4> m_triangleTangents;
    std::vector<uint32_t> m_triangleMaterialIndices;
    std::vector<RTVec2> m_triangleUVs;
    std::vector<GeometryInstance> m_instances;
    std::vector<TexturePtr> m_textures;
    std::vector<RTMaterial> m_materials;
    RTBounds m_bounds;
    GeometryStats m_stats;
};

} // namespace Cubewright::RT
