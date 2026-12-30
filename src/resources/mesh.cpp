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
    UploadGeometry(LocalVertices(), m_Indices, m_VBO, m_EBO);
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
    for (auto& v : m_MorphedVertices) v.emitColor = color;
    const VertexArray& src = LocalVertices();
    if (m_VBO != 0) {
        VK::UpdateBuffer(static_cast<VK::BufHandle>(m_VBO), src.data(), src.size() * sizeof(Vertex));
    }
}

void Mesh::SetMorphTargets(std::vector<MorphTargetData> targets) {
    m_MorphTargets = std::move(targets);
}

const VertexArray& Mesh::LocalVertices() const {
    return m_MorphedVertices.empty() ? Vertices : m_MorphedVertices;
}

void Mesh::UpdateGPUVertices() {
    const VertexArray& src = LocalVertices();
    if (m_VBO != 0 && !src.empty()) {
        VK::UpdateBuffer(static_cast<VK::BufHandle>(m_VBO), src.data(), src.size() * sizeof(Vertex));
    }
}

bool Mesh::ApplyMorphWeights(const std::unordered_map<string, float>& weights) {
    if (m_MorphTargets.empty() || Vertices.empty()) return false;
    std::vector<std::pair<const MorphTargetData*, float>> active;
    active.reserve(m_MorphTargets.size());
    bool anyNonZero = false;
    for (const MorphTargetData& t : m_MorphTargets) {
        auto it = weights.find(t.name);
        const float w = (it != weights.end()) ? it->second : 0.0f;
        if (std::fabs(w) > 1e-6f) {
            active.emplace_back(&t, w);
            anyNonZero = true;
        }
    }
    if (!anyNonZero) {
        // 无激活目标：回到基础顶点（清空morphed缓存，播放器可继续用Vertices）
        const bool hadMorph = !m_MorphedVertices.empty();
        m_MorphedVertices.clear();
        if (hadMorph) UpdateGPUVertices();
        return hadMorph;
    }
    m_MorphedVertices = Vertices;
    const size_t n = m_MorphedVertices.size();
    for (auto& [target, w] : active) {
        const size_t cnt = std::min(n, target->positionDelta.size());
        for (size_t i = 0; i < cnt; ++i) {
            m_MorphedVertices[i].Position += target->positionDelta[i] * w;
            if (i < target->normalDelta.size()) m_MorphedVertices[i].Normal += target->normalDelta[i] * w;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        vec3& nn = m_MorphedVertices[i].Normal;
        const float l2 = glm::dot(nn, nn);
        if (l2 > 1e-12f) nn /= std::sqrt(l2);
    }
    UpdateGPUVertices();
    return true;
}

std::shared_ptr<const VertexArray> Mesh::GetFrameVertices() const {
    std::lock_guard<std::mutex> lk(m_FrameMutex);
    return m_FrameVertices;
}

void Mesh::BuildSkinnedFrame(const std::vector<mat4>& skinMatrices) {
    const VertexArray& src = LocalVertices();
    if (src.empty()) return;
    auto out = std::make_shared<VertexArray>(src);
    if (!m_HasSkinning || skinMatrices.empty()) {
        std::lock_guard<std::mutex> lk(m_FrameMutex);
        m_FrameVertices = std::move(out);
        return;
    }
    const size_t nb = skinMatrices.size();
    for (size_t i = 0; i < src.size(); ++i) {
        const Vertex& v = src[i];
        const vec4& w = v.weights;
        const float wsum = w.x + w.y + w.z + w.w;
        if (wsum <= 1e-6f) continue;
        vec3 posSum(0.0f), nrmSum(0.0f), tanSum(0.0f);
        float used = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float wk = w[k];
            if (wk <= 1e-6f) continue;
            const int bi = static_cast<int>(v.joints[k] + 0.5f);
            if (bi < 0 || bi >= static_cast<int>(nb)) continue;
            const mat4& M = skinMatrices[static_cast<size_t>(bi)];
            const glm::mat3 N = glm::transpose(glm::inverse(glm::mat3(M)));
            posSum += vec3(M * vec4(v.Position, 1.0f)) * wk;
            nrmSum += (N * v.Normal) * wk;
            tanSum += (N * v.Tangent) * wk;
            used += wk;
        }
        if (used <= 1e-6f) continue;
        const float inv = 1.0f / used;
        Vertex& o = (*out)[i];
        o.Position = posSum * inv;
        const float nl2 = glm::dot(nrmSum, nrmSum);
        o.Normal = (nl2 > 1e-12f) ? (nrmSum * glm::inversesqrt(nl2)) : v.Normal;
        const float tl2 = glm::dot(tanSum, tanSum);
        o.Tangent = (tl2 > 1e-12f) ? (tanSum * glm::inversesqrt(tl2)) : v.Tangent;
    }
    std::lock_guard<std::mutex> lk(m_FrameMutex);
    m_FrameVertices = std::move(out);
}

void Mesh::BuildMorphedFrame() {
    auto out = std::make_shared<VertexArray>(LocalVertices());
    std::lock_guard<std::mutex> lk(m_FrameMutex);
    m_FrameVertices = std::move(out);
}

// 渲染循环中网格绘制（默认LOD0）
void Mesh::Draw(Shader* shader) const {
    Draw(shader, 0, nullptr);
}

// 绘制指定LOD层级；纹理/材质共享，仅切换几何缓冲/索引数
void Mesh::Draw(Shader* shader, int lodLevel, const std::vector<vec4>* skinRows) const {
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
        // 有基础色贴图时，默认由贴图决定颜色；仅当材质显式处于“贴图乘色覆盖”（模型setColor）时才相乘
        const vec3 baseFactor = (!m_Material || (hasBaseColorTexture && !m_Material->baseColorOverride))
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
        shader->SetFloat("matNormalHeightInAlpha", (m_Material && m_Material->normalMapHasHeightAlpha) ? 1.0f : 0.0f);
    }

    VK::RecordModelDraw(shader,
                        static_cast<VK::BufHandle>(vbo),
                        static_cast<VK::BufHandle>(ebo),
                        indexCount,
                        texSet,
                        skinRows ? skinRows->data() : nullptr,
                        skinRows ? static_cast<uint32_t>(skinRows->size() / 8) : 0u);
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
      m_LODs(std::move(other.m_LODs)),
      m_MorphTargets(std::move(other.m_MorphTargets)),
      m_MorphedVertices(std::move(other.m_MorphedVertices)),
      m_HasSkinning(other.m_HasSkinning),
      m_FrameVertices(std::move(other.m_FrameVertices))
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
        m_MorphTargets = std::move(other.m_MorphTargets);
        m_MorphedVertices = std::move(other.m_MorphedVertices);
        m_HasSkinning = other.m_HasSkinning;
        m_FrameVertices = std::move(other.m_FrameVertices);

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
    m_MorphTargets = other.m_MorphTargets;
    m_MorphedVertices = other.m_MorphedVertices;
    m_HasSkinning = other.m_HasSkinning;

    // 重新生成Vulkan缓冲资源
    m_VBO = 0;
    m_EBO = 0;
    UploadGeometry(LocalVertices(), m_Indices, m_VBO, m_EBO);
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
