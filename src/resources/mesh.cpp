// src/resources/mesh.cpp
// 网格资源：保存CPU顶点/索引与材质贴图、生成LOD，并在主线程上传VBO/EBO及按LOD绘制。
#include "pch.h"
#include "resources/texture.h"
#include "resources/material.h"
#include "resources/place_holder.h"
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

size_t Mesh::UploadByteSize() const {
    size_t bytes = Vertices.size() * sizeof(Vertex) + m_Indices.size() * sizeof(unsigned);
    for (const auto& lod : m_LODs)
        bytes += lod.Vertices.size() * sizeof(Vertex) + lod.Indices.size() * sizeof(unsigned);
    return bytes;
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

    // 多贴图映射：优先取统一材质上挂载的map_Kd/map_Ks/map_Bump/map_d/map_Ka/map_refl/map_Pr；
    // 没有map_Kd时回退网格自带的texture_diffuse（兼容未经过材质加载器的手工材质/预制体）。
    auto mapHandle = [](const TexturePtr& tex) -> VK::TexHandle {
        return (tex && tex->m_Valid.load(std::memory_order_acquire)) ? static_cast<VK::TexHandle>(tex->ID.load()) : 0;
    };
    VK::ModelTextureSet texSet{};
    if (m_Material) {
        texSet.diffuse = mapHandle(m_Material->baseColorMap);
        texSet.specular = mapHandle(m_Material->specularMap);
        texSet.normal = mapHandle(m_Material->normalMap);
        texSet.opacity = mapHandle(m_Material->opacityMap);
        texSet.ambient = mapHandle(m_Material->ambientMap);
        texSet.reflection = mapHandle(m_Material->reflectionMap);
        texSet.roughness = mapHandle(m_Material->roughnessMap);
        texSet.emissive = mapHandle(m_Material->emissiveMap);
    }
    if (texSet.diffuse == 0) {
        for (const auto& tex : m_textures) {
            if (!tex || !tex->m_Valid.load(std::memory_order_acquire)) continue;
            if (tex->Type.rfind("texture_diffuse", 0) == 0) {
                texSet.diffuse = static_cast<VK::TexHandle>(tex->ID.load());
                break;
            }
        }
    }
    const bool hasBaseColorTexture = texSet.diffuse != 0;
    // 把统一材质参数写入当前模型的UBO阴影缓冲（RecordModelDraw按网格复制到动态UBO，
    // 使同一模型下不同材质的网格各自读取正确的材质参数）。
    if (shader) {
        const vec3 baseFactor = hasBaseColorTexture || !m_Material
                                    ? vec3(1.0f) : glm::clamp(m_Material->baseColor, vec3(0.0f), vec3(1.0f));
        const vec3 specular = m_Material ? m_Material->specular : vec3(0.5f);
        const vec3 emission = m_Material ? m_Material->emission : vec3(0.0f);
        const float roughness = m_Material ? std::clamp(m_Material->roughness, 0.04f, 1.0f) : 0.5f;
        const float metallic = m_Material ? std::clamp(m_Material->metallic, 0.0f, 1.0f) : 0.0f;
        const float opacity = m_Material ? std::clamp(m_Material->opacity, 0.0f, 1.0f) : 1.0f;
        shader->SetVec3("matBaseColor", baseFactor);
        shader->SetVec3("matSpecular", specular);
        shader->SetVec3("matEmission", emission);
        shader->SetFloat("matRoughness", roughness);
        shader->SetFloat("matMetallic", metallic);
        shader->SetFloat("matOpacity", opacity);
        const vec3 trans = m_Material ? glm::clamp(m_Material->transmission, vec3(0.0f), vec3(1.0f)) : vec3(0.0f);
        shader->SetVec3("matTransmission", trans);
        shader->SetFloat("matIor", m_Material ? std::clamp(m_Material->ior, 1.0f, 2.5f) : 1.5f);
        shader->SetFloat("matSheen", m_Material ? std::clamp(m_Material->sheen, 0.0f, 1.0f) : 0.0f);
        shader->SetFloat("matSheenRoughness", m_Material ? std::clamp(m_Material->sheenRoughness, 0.05f, 1.0f) : 0.5f);
        shader->SetFloat("matClearcoat", m_Material ? std::clamp(m_Material->clearcoat, 0.0f, 1.0f) : 0.0f);
        shader->SetFloat("matClearcoatRoughness", m_Material ? std::clamp(m_Material->clearcoatRoughness, 0.01f, 1.0f) : 0.04f);
        shader->SetFloat("matAnisotropy", m_Material ? std::clamp(m_Material->anisotropy, 0.0f, 1.0f) : 0.0f);
        shader->SetFloat("matFur", m_Material ? std::clamp(m_Material->fur, 0.0f, 1.0f) : 0.0f);
        // 贴图映射开关：缺省绑定的白色贴图无法区分"未启用"与"纹理本身为白色"，用显式flag门控
        shader->SetFloat("matHasSpecularMap", texSet.specular ? 1.0f : 0.0f);
        shader->SetFloat("matHasNormalMap", texSet.normal ? 1.0f : 0.0f);
        shader->SetFloat("matHasOpacityMap", texSet.opacity ? 1.0f : 0.0f);
        shader->SetFloat("matHasAmbientMap", texSet.ambient ? 1.0f : 0.0f);
        shader->SetFloat("matHasReflectionMap", texSet.reflection ? 1.0f : 0.0f);
        shader->SetFloat("matHasRoughnessMap", texSet.roughness ? 1.0f : 0.0f);
        shader->SetFloat("matNormalIsHeight", (m_Material && m_Material->normalMapIsHeight) ? 1.0f : 0.0f);
        shader->SetFloat("matHasEmissiveMap", texSet.emissive ? 1.0f : 0.0f);
    }

    VK::RecordModelDraw(shader,
                        static_cast<VK::BufHandle>(vbo),
                        static_cast<VK::BufHandle>(ebo),
                        indexCount,
                        texSet);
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
