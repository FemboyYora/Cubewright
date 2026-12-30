// include/resources/mesh.h
#pragma once
#include <memory>
#include <mutex>
#include <unordered_map>
#include "resources/fwd.h"

using UnsignedArray = std::vector<unsigned>;

namespace Cubewright {
// 向前声明
class Shader;

struct Vertex {
    vec3
        Position{0.0f}, Normal{0.0f},
        Tangent{0.0f}, emitColor{0.0f};
    vec2 TexCoords{0.0f};
    // 蒙皮：最多4个骨骼索引与权重（非蒙皮网格权重全0，着色器退化为原始顶点）
    vec4 joints{0.0f};
    vec4 weights{0.0f};
};
static_assert(sizeof(Vertex) == 88, "Vertex 布局必须与 Vulkan 管线顶点步长(88字节)一致");

// Morph target：顶点/法线位移增量（相对加载时的基础顶点）
struct MorphTargetData {
    string name;
    std::vector<vec3> positionDelta;
    std::vector<vec3> normalDelta;
};

using TexPtrArray = std::vector<TexturePtr>;
using VertexArray = std::vector<Vertex>;

// 一个额外的LOD层级几何（LOD0直接复用Mesh本身的Vertices/m_Indices/m_VBO）
struct LODGeometry {
    VertexArray Vertices;
    UnsignedArray Indices;
    unsigned VBO = 0, EBO = 0;   // Vulkan缓冲句柄（VK::BufHandle）
    size_t indexCount = 0;
};

class Mesh {
public:
    VertexArray Vertices;
    TexPtrArray m_textures;

    // 提供一个默认的构造函数
    Mesh();
    // 普通版本的构造函数
    Mesh(const VertexArray& vertices, const UnsignedArray& indices, const TexPtrArray& textures, MaterialPtr material);

    // 声明移动构造函数.
    // 注意：noexcept声明该函数​​不抛出异常​​，这是关键设计！若未标记noexcept，标准库（如std::vector扩容）可能回退到低效的拷贝操作.
    Mesh(Mesh&& other) noexcept;

    // 赋值运算符重载为移动操作
    Mesh& operator=(Mesh&& other) noexcept;

    // 禁用拷贝构造函数
    Mesh(const Mesh&) = delete;

    // 禁用拷贝赋值运算符（避免默认浅拷贝，即仅复制对象指针地址）
    Mesh& operator=(const Mesh&) = delete;

    // 构造函数的深拷贝实现(左移运算符重载)
    Mesh& operator<<(const Mesh& other);

    void Draw(Shader* shader) const;
    // 绘制指定LOD层级（0=原始，>0为简化级）。纹理/材质在所有层级间共享。
    // skinRows：骨骼蒙皮行数据（每骨骼8个vec4），非蒙皮模型传nullptr。
    void Draw(Shader* shader, int lodLevel, const std::vector<vec4>* skinRows = nullptr) const;
    void UpdateTextures(const TexPtrArray& newTextures);
    // 更新所有顶点的自发光颜色并刷新顶点缓冲（主线程调用）
    void UpdateEmitColor(const vec3& color);

    // ---------------- Morph target / 蒙皮 ----------------
    bool HasMorphTargets() const { return !m_MorphTargets.empty(); }
    bool HasSkinning() const { return m_HasSkinning; }
    void SetMorphTargets(std::vector<MorphTargetData> targets);
    void SetSkinning(bool skinned) { m_HasSkinning = skinned; }
    const std::vector<MorphTargetData>& GetMorphTargets() const { return m_MorphTargets; }
    // 按目标名权重计算morph后的顶点（基础+morph增量），刷新GPU VBO；返回是否有变化
    bool ApplyMorphWeights(const std::unordered_map<string, float>& weights);
    // 当前本地局部顶点：有morph时为morph结果，否则为基础Vertices
    const VertexArray& LocalVertices() const;
    // 主线程上传当前本地顶点到VBO（morph权重变化时调用）
    void UpdateGPUVertices();
    // 路径追踪/CPU用的当前帧局部顶点（蒙皮+morph结果）；返回共享快照指针（可能为空=使用Vertices）
    std::shared_ptr<const VertexArray> GetFrameVertices() const;
    // CPU蒙皮：用skinMatrices对LocalVertices做线性混合蒙皮并写入帧快照
    void BuildSkinnedFrame(const std::vector<mat4>& skinMatrices);
    // 仅morph（无骨骼）时把当前本地顶点设为帧快照
    void BuildMorphedFrame();
    // 尝试在VBO已上传但需要每帧刷新morph顶点时调用（UpdateGPUVertices已包含）
    // 在主线程创建顶点/索引缓冲并上传数据（异步加载时由主线程调用，可分帧推进）
    void UploadGL();
    // 本地几何（含全部LOD）上传到GPU需要复制的总字节数，供分帧上传估算进度/时间预算
    size_t UploadByteSize() const;

    // LOD：CPU阶段（IO线程）按ratios生成简化几何，不触碰GPU
    void BuildLODs(const std::vector<float>& ratios);
    bool HasLODs() const { return !m_LODs.empty(); }
    size_t LODCount() const { return m_LODs.size(); } // 不含LOD0
    size_t LODIndexCount(int level) const;            // 0=原始

    ~Mesh();

    // Getters
    const UnsignedArray& GetIndices() const;
    unsigned int GetVAO() const;
    unsigned int GetVBO() const;
    unsigned int GetEBO() const;
    unsigned int GetIndexCount() const;
    void ReleaseGLResources();   // 释放Vulkan缓冲资源
    void SetMaterial(MaterialPtr material) { m_Material = material; }
    MaterialPtr GetMaterial() const { return m_Material; }

private:
    unsigned m_VBO = 0, m_EBO = 0;   // Vulkan缓冲句柄（VK::BufHandle）
    size_t m_indexCount;
    mutable std::mutex m_TextureMutex;
    mutable std::mutex m_FrameMutex;
    MaterialPtr m_Material; // 网格材质（统一Material，光栅/路径追踪共享）
    UnsignedArray m_Indices;
    std::vector<LODGeometry> m_LODs; // 简化层级：m_LODs[0]对应LOD1
    std::vector<MorphTargetData> m_MorphTargets;
    VertexArray m_MorphedVertices;           // 非空=当前应用morph后的本地顶点（未蒙皮）
    bool m_HasSkinning = false;
    std::shared_ptr<const VertexArray> m_FrameVertices; // CPU评估后的局部帧顶点（含蒙皮/morph）
};
}   // namespace Cubewright
