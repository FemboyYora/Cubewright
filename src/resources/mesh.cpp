// src/resources/mesh.cpp
// 网格资源：保存CPU顶点/索引与材质贴图、生成LOD，并在主线程上传VBO/EBO及按LOD绘制。
#include "pch.h"
#include "resources/texture.h"
#include "resources/material.h"
#include "resources/place_holder.h"
#include "prefabs/prefab_factory.h"
#include "graphics/lod.h"
#include "graphics/vk.h"

namespace Cubewright {

// 外部变量声明
extern bool DEBUG_SYNC_MODE;

// 普通版本的构造函数（只保存CPU数据，不做任何GPU调用）
// 原因：异步加载时网格在IO工作线程构造，GPU资源改由主线程调用UploadGL()创建。
Mesh::Mesh(
    const VertexArray& vertices, const UnsignedArray& indices,
    const TexPtrArray& textures, MaterialPtr material
)   : m_textures(textures),
      m_indexCount(indices.size()),
      m_Material(material),
      m_VBO(0), m_EBO(0)
{
    m_Indices = indices;
    this->Vertices = vertices;
}

// 上传一份几何数据到Vulkan缓冲，写出VBO/EBO。仅主线程调用。
static void UploadGeometry(
    const VertexArray& vertices, const UnsignedArray& indices,
    unsigned& vbo, unsigned& ebo
) {
    if (vbo != 0 || ebo != 0 || vertices.empty() || indices.empty()) return;
    vbo = VK::CreateVertexBuffer(vertices.data(), vertices.size() * sizeof(Vertex));
    ebo = VK::CreateIndexBuffer(indices.data(), indices.size() * sizeof(unsigned));
    if (vbo == 0 || ebo == 0) {
        std::cerr << "[错误] 网格顶点/索引缓冲创建失败!" << std::endl;
    }
}

// 在主线程创建并上传GPU资源（含所有LOD层级）
void Mesh::UploadGL() {
    UploadGeometry(Vertices, m_Indices, m_VBO, m_EBO);
    for (auto& lod : m_LODs)
        UploadGeometry(lod.Vertices, lod.Indices, lod.VBO, lod.EBO);
}

// CPU阶段生成简化网格（可在IO工作线程调用，无任何GPU操作）
void Mesh::BuildLODs(const std::vector<float>& ratios) {
    m_LODs.clear();
    if (Vertices.empty() || m_Indices.empty()) return;

    // 小网格简化收益极小，跳过以节省内存与加载时间
    if (m_Indices.size() < 300) return;

    extern unsigned int DEBUG_INFO_LV;
    m_LODs.reserve(ratios.size());
    for (float r : ratios) {
        VertexArray sv;
        UnsignedArray si;
        LOD_QEMSimplify(Vertices, m_Indices, r, sv, si);
        if (sv.empty() || si.empty()) continue;

        LODGeometry lod;
        lod.Vertices = std::move(sv);
        lod.Indices = std::move(si);
        lod.indexCount = lod.Indices.size();
        m_LODs.push_back(std::move(lod));

        if (DEBUG_INFO_LV > 1)
            std::cout << "[LOD] 生成层级 ratio=" << r
                      << " 顶点 " << Vertices.size() << "->" << m_LODs.back().Vertices.size()
                      << " 索引 " << m_Indices.size() << "->" << lod.indexCount << std::endl;
    }
}

size_t Mesh::LODIndexCount(int level) const {
    if (level <= 0) return m_indexCount;
    const size_t i = static_cast<size_t>(level - 1);
    return i < m_LODs.size() ? m_LODs[i].indexCount : m_indexCount;
}

// 提供一个默认的构造函数
Mesh::Mesh()
    : m_textures{}, m_Indices{},
      m_indexCount(0), m_VBO(0), m_EBO(0)
{}

// 纹理更新
void Mesh::UpdateTextures(const TexPtrArray& newTextures) {
    if(!DEBUG_SYNC_MODE) std::lock_guard lock(m_TextureMutex);
    m_textures = newTextures;
}

// 更新所有顶点的自发光颜色并刷新顶点缓冲（主线程调用）
void Mesh::UpdateEmitColor(const vec3& color) {
    if (Vertices.empty()) return;
    for (auto& v : Vertices) v.emitColor = color;
    if (m_VBO != 0) {
        VK::UpdateBuffer(static_cast<VK::BufHandle>(m_VBO), Vertices.data(), Vertices.size() * sizeof(Vertex));
    }
}

// 渲染循环中网格绘制（默认LOD0）
void Mesh::Draw(Shader* shader) const {
    Draw(shader, 0);
}

// 绘制指定LOD层级；纹理/材质共享，仅切换几何缓冲/索引数
void Mesh::Draw(Shader* shader, int lodLevel) const {
    // 选中该层级的几何
    unsigned vbo = m_VBO;
    unsigned ebo = m_EBO;
    unsigned indexCount = static_cast<unsigned>(m_indexCount);
    if (lodLevel > 0 && !m_LODs.empty()) {
        const size_t idx = static_cast<size_t>(lodLevel - 1);
        if (idx < m_LODs.size()) {
            const auto& lod = m_LODs[idx];
            vbo = lod.VBO;
            ebo = lod.EBO;
            indexCount = static_cast<unsigned>(lod.indexCount);
        }
    }

    // 缓冲惰性创建：Draw一定在主线程，可安全上传GPU资源
    if (vbo == 0 || ebo == 0) {
        const_cast<Mesh*>(this)->UploadGL();
        vbo = m_VBO;
        ebo = m_EBO;
        indexCount = static_cast<unsigned>(m_indexCount);
        if (lodLevel > 0 && !m_LODs.empty()) {
            const size_t idx = static_cast<size_t>(lodLevel - 1);
            if (idx < m_LODs.size()) {
                vbo = m_LODs[idx].VBO;
                ebo = m_LODs[idx].EBO;
                indexCount = static_cast<unsigned>(m_LODs[idx].indexCount);
            }
        }
        if (vbo == 0 || ebo == 0) {
            std::cerr << "[错误] 无效的网格缓冲!" << std::endl;
            return;
        }
    }

    // 选择漫反射贴图（Vulkan着色器只需texture_diffuse1）
    VK::TexHandle diffuse = 0;
    for (const auto& tex : m_textures) {
        if (!tex || !tex->m_Valid.load(std::memory_order_acquire)) continue;
        if (tex->Type.rfind("texture_diffuse", 0) == 0) {
            diffuse = static_cast<VK::TexHandle>(tex->ID.load());
            break;
        }
    }
    if (diffuse == 0) {
        for (const auto& tex : m_textures) {
            if (!tex || !tex->m_Valid.load(std::memory_order_acquire)) continue;
            diffuse = static_cast<VK::TexHandle>(tex->ID.load());
            break;
        }
    }
    // 无任何贴图的材质（例如只写了Kd底色的树叶材质Leaf_Small）：用材质底色生成1x1纯色贴图，
    // 否则会绑定白色兜底纹理导致光栅化下树叶显示为白色（路径追踪使用材质底色，故正常为绿色）。
    if (diffuse == 0 && m_Material) {
        if (!m_FallbackTexture) {
            const vec3 color = glm::clamp(m_Material->diffuse, vec3(0.0f), vec3(1.0f));
            const float alpha = glm::clamp(m_Material->opacity, 0.0f, 1.0f);
            m_FallbackTexture = Prefabs::CreateSolidTexture(color, alpha);
        }
        if (m_FallbackTexture) diffuse = static_cast<VK::TexHandle>(m_FallbackTexture->ID.load());
    }

    VK::RecordModelDraw(shader,
                        static_cast<VK::BufHandle>(vbo),
                        static_cast<VK::BufHandle>(ebo),
                        indexCount,
                        diffuse);
    extern unsigned int DEBUG_INFO_LV;
    LODStats::Record(lodLevel, indexCount / 3);
}

// 构造函数的移动实现
Mesh::Mesh(Mesh&& other) noexcept
    : Vertices(std::move(other.Vertices)),
      m_Indices(std::move(other.m_Indices)),
      m_textures(std::move(other.m_textures)),
      m_VBO(other.m_VBO), m_EBO(other.m_EBO),
      m_indexCount(other.m_indexCount),
      m_Material(other.m_Material),
      m_FallbackTexture(std::move(other.m_FallbackTexture)),
      m_LODs(std::move(other.m_LODs))
{
    other.m_VBO = other.m_EBO = 0;
    other.m_indexCount = 0;
}

// 将等号重载为移动
Mesh& Mesh::operator=(Mesh&& other) noexcept {
    if(this != &other) {
        ReleaseGLResources();

        Vertices = std::move(other.Vertices);
        m_Indices = std::move(other.m_Indices);
        m_textures = std::move(other.m_textures);
        m_VBO = other.m_VBO;
        m_EBO = other.m_EBO;
        m_indexCount = other.m_indexCount;
        m_Material = other.m_Material;
        m_FallbackTexture = std::move(other.m_FallbackTexture);
        m_LODs = std::move(other.m_LODs);

        other.m_VBO = other.m_EBO = 0;
        other.m_indexCount = 0;
    }
    return *this;
}

// 构造函数的深拷贝实现(左移运算符重载)
Mesh& Mesh::operator<<(const Mesh& other) {
    // 将other的数据拷贝到this这里
    Vertices = other.Vertices;
    m_Indices = other.m_Indices;
    m_textures = other.m_textures;
    m_indexCount = other.m_indexCount;
    m_Material = other.m_Material;
    m_FallbackTexture = other.m_FallbackTexture;

    // 重新生成Vulkan缓冲资源
    m_VBO = 0;
    m_EBO = 0;
    UploadGeometry(Vertices, m_Indices, m_VBO, m_EBO);
    return *this;
}

void Mesh::ReleaseGLResources() {
    if (m_VBO) {
        VK::DestroyBuffer(static_cast<VK::BufHandle>(m_VBO));
        m_VBO = 0;
    }
    if (m_EBO) {
        VK::DestroyBuffer(static_cast<VK::BufHandle>(m_EBO));
        m_EBO = 0;
    }
    for (auto& lod : m_LODs) {
        if (lod.VBO) VK::DestroyBuffer(static_cast<VK::BufHandle>(lod.VBO));
        if (lod.EBO) VK::DestroyBuffer(static_cast<VK::BufHandle>(lod.EBO));
        lod.VBO = lod.EBO = 0;
    }
}

Mesh::~Mesh() {
    ReleaseGLResources();
}

// Getters
const UnsignedArray& Mesh::GetIndices() const { return m_Indices; }
unsigned int Mesh::GetVAO() const { return 0; }
unsigned int Mesh::GetVBO() const { return m_VBO; }
unsigned int Mesh::GetEBO() const { return m_EBO; }
unsigned int Mesh::GetIndexCount() const { return static_cast<unsigned int>(m_indexCount); }
}
