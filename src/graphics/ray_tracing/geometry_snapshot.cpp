// src/graphics/ray_tracing/geometry_snapshot.cpp
// 光追几何快照构建：把模型网格（LOD0）烘焙成世界空间三角形、法线、UV、材质/纹理表与实例包围盒（纯CPU）。
#include "pch.h"
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "resources/model.h"
#include "resources/material.h"
#include "resources/texture.h"

#include <cstring>
#include <iomanip>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

// 世界空间两条边叉积长度的平方下限，用于剔除零面积/含NaN的三角形
constexpr float kDegenerateAreaEps2 = 1e-24f;

bool IsFinite(const vec4& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void ExpandBounds(RTBounds& bounds, const vec4& p) {
    const vec3 q(p.x, p.y, p.z);
    if (!bounds.valid) {
        bounds.min = bounds.max = q;
        bounds.valid = true;
        return;
    }
    bounds.min = glm::min(bounds.min, q);
    bounds.max = glm::max(bounds.max, q);
}

} // namespace

void GeometrySnapshot::Clear() {
    // 场景切换后旧场景对象仍驻留在ProjectLibrary中，swap释放大块CPU快照内存
    std::vector<RTVec4>().swap(m_triangleVertices);
    std::vector<RTVec4>().swap(m_triangleNormals);
    std::vector<RTVec4>().swap(m_triangleTangents);
    std::vector<RTVec4>().swap(m_trianglePrevPositions);
    std::vector<uint32_t>().swap(m_triangleMaterialIndices);
    std::vector<RTVec2>().swap(m_triangleUVs);
    std::vector<GeometryInstance>().swap(m_instances);
    std::vector<TexturePtr>().swap(m_textures);
    std::vector<RTMaterial>().swap(m_materials);
    m_bounds = RTBounds{};
    m_stats = GeometryStats{};
}

void GeometrySnapshot::Build(const std::vector<::Cubewright::Model*>& models,
                             const std::vector<RTVec4>* prevTriangleVertices,
                             const std::vector<GeometryInstance>* prevInstances,
                             const GeometrySnapshotCache* cache,
                             std::shared_ptr<const GeometrySnapshotCache>* outCache) {
    Clear();
    const auto buildStart = steady_clock::now();

    // 预估容量，避免逐三角形push_back带来的多次扩容与拷贝
    size_t estimatedTriangles = 0;
    size_t estimatedMeshes = 0;
    for (auto* model : models) {
        if (!model || !model->IsVisible()) continue;
        for (const auto& mesh : model->GetMeshes()) {
            if (mesh.Vertices.empty() || mesh.GetIndices().empty()) continue;
            estimatedTriangles += mesh.GetIndices().size() / 3;
            ++estimatedMeshes;
        }
    }
    m_triangleVertices.reserve(estimatedTriangles * 3);
    m_triangleNormals.reserve(estimatedTriangles * 3);
    m_triangleTangents.reserve(estimatedTriangles * 3);
    m_trianglePrevPositions.reserve(estimatedTriangles * 3);
    m_triangleMaterialIndices.reserve(estimatedTriangles);
    m_triangleUVs.reserve(estimatedTriangles * 3);
    m_instances.reserve(estimatedMeshes);
    m_materials.reserve(estimatedMeshes + 1);

    auto hashBytes = [](uint64_t& h, const void* data, size_t bytes) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < bytes; ++i) {
            h ^= static_cast<uint64_t>(p[i]);
            h *= 1099511628211ull;
        }
    };

    // 索引0固定为默认材质，网格没有材质时三角形落到这里
    m_materials.push_back(RTMaterial{});

    // 以源Material对象地址去重，保证同一材质实例下的所有网格共享同一个索引
    std::unordered_map<const ::Cubewright::Material*, uint32_t> materialMap;
    materialMap.reserve(estimatedMeshes);
    // 漫反射贴图按Texture对象地址去重：纯色预制体贴图Path均为"procedural_solid"，
    // 若按路径去重会把不同颜色的预制体错误合并到同一纹理层；层索引=下标+1（层0保留给白色兜底）
    std::unordered_map<const ::Cubewright::Texture*, uint32_t> textureMap;
    textureMap.reserve(estimatedMeshes * 2);
    // 把材质映射贴图解析为纹理数组层索引（同一Texture对象跨材质/类型复用同一层）
    auto resolveTextureLayer = [&](const TexturePtr& tex) -> uint32_t {
        if (!tex) return 0;
        auto it = textureMap.find(tex.get());
        if (it != textureMap.end()) return it->second;
        const uint32_t layer = static_cast<uint32_t>(m_textures.size()) + 1u;
        textureMap.emplace(tex.get(), layer);
        m_textures.push_back(tex);
        return layer;
    };

    const size_t modelCount = models.size();
    std::vector<uint64_t> topologyHashes(modelCount, 0);
    std::vector<std::vector<uint32_t>> meshMaterialIndices(modelCount);

    // ----------1.逐模型拓扑识别+材质/纹理表登记（轻量，逐帧执行以保持表索引一致）----------
    // 拓扑哈希覆盖与几何/材质表索引相关的一切结构信息（不含动画版本与模型矩阵）：
    // 模型身份/顺序、网格数量、各网格顶点/索引数据地址与规模、材质绑定。
    // 任一模型结构变化 -> 整份快照退回全量重建，避免材质索引错位。
    for (size_t mi = 0; mi < modelCount; ++mi) {
        ::Cubewright::Model* model = models[mi];
        const void* modelKey = static_cast<const void*>(model);
        uint64_t th = 1469598103934665603ull;
        hashBytes(th, &modelKey, sizeof(modelKey));
        if (!model) {
            topologyHashes[mi] = th;
            continue;
        }
        const bool visible = model->IsVisible();
        hashBytes(th, &visible, sizeof(visible));
        const auto& meshes = model->GetMeshes();
        const size_t meshCount = meshes.size();
        hashBytes(th, &meshCount, sizeof(meshCount));
        meshMaterialIndices[mi].assign(meshCount, 0);
        // 隐藏模型不参与光追快照（拓扑哈希含可见性，显隐切换自动失效缓存并重建）
        if (!visible) {
            topologyHashes[mi] = th;
            continue;
        }

        for (size_t meshIdx = 0; meshIdx < meshCount; ++meshIdx) {
            const Mesh& mesh = meshes[meshIdx];
            const VertexArray& rawVerts = mesh.Vertices;
            const UnsignedArray& indices = mesh.GetIndices();
            const void* vdata = rawVerts.empty() ? nullptr : static_cast<const void*>(rawVerts.data());
            const size_t vcount = rawVerts.size();
            const void* idata = indices.empty() ? nullptr : static_cast<const void*>(indices.data());
            const size_t icount = indices.size();
            hashBytes(th, &vdata, sizeof(vdata));
            hashBytes(th, &vcount, sizeof(vcount));
            hashBytes(th, &idata, sizeof(idata));
            hashBytes(th, &icount, sizeof(icount));
            const void* matPtr = mesh.GetMaterial().get();
            hashBytes(th, &matPtr, sizeof(matPtr));

            // 与原先一致：使用蒙皮/morph帧顶点（若存在）判断网格是否参与快照
            const std::shared_ptr<const VertexArray> frameVertices = mesh.GetFrameVertices();
            const VertexArray& vertices = frameVertices ? *frameVertices : mesh.Vertices;
            const size_t triangleCount = indices.size() / 3;
            m_stats.sourceTriangles += triangleCount;
            if (vertices.empty() || triangleCount == 0) continue;

            uint32_t diffuseTextureLayer = 0;
            for (const TexturePtr& tex : mesh.m_textures) {
                if (!tex) continue;
                if (tex->Type != "texture_diffuse" && tex->Type != "texture_diffuse1") continue;
                diffuseTextureLayer = resolveTextureLayer(tex);
                break;
            }

            uint32_t materialIndex = 0;
            if (const MaterialPtr& material = mesh.GetMaterial()) {
                const ::Cubewright::Material* key = material.get();
                auto it = materialMap.find(key);
                if (it == materialMap.end()) {
                    RTMaterial rtMat{}; // 零初始化（含填充字段），保证材质哈希逐帧稳定
                    rtMat.baseColor = material->baseColor;
                    rtMat.opacity = material->opacity;
                    rtMat.specular = material->specular;
                    rtMat.roughness = material->roughness;
                    rtMat.emission = material->emission;
                    rtMat.metallic = material->metallic;
                    rtMat.transmission = material->transmission;
                    rtMat.ior = material->ior;
                    rtMat.sheen = material->sheen;
                    rtMat.sheenRoughness = material->sheenRoughness;
                    rtMat.clearcoat = material->clearcoat;
                    rtMat.clearcoatRoughness = material->clearcoatRoughness;
                    rtMat.anisotropy = material->anisotropy;
                    rtMat.anisotropyRotation = material->anisotropyRotation;
                    rtMat.fur = material->fur;
                    rtMat.flags = material->baseColorOverride ? 1u : 0u;
                    if (material->baseColorMap) diffuseTextureLayer = resolveTextureLayer(material->baseColorMap);
                    rtMat.diffuseTexture = diffuseTextureLayer;
                    rtMat.specularTexture = resolveTextureLayer(material->specularMap);
                    uint32_t nrmLayer = resolveTextureLayer(material->normalMap);
                    if (nrmLayer != 0) {
                        if (material->normalMapIsHeight) nrmLayer |= kRTNormalHeightFlag;
                        else if (material->normalMapHasHeightAlpha) nrmLayer |= kRTNormalHeightAlphaFlag;
                    }
                    rtMat.normalTexture = nrmLayer;
                    rtMat.opacityTexture = resolveTextureLayer(material->opacityMap);
                    rtMat.ambientTexture = resolveTextureLayer(material->ambientMap);
                    rtMat.reflectionTexture = resolveTextureLayer(material->reflectionMap);
                    rtMat.roughnessTexture = resolveTextureLayer(material->roughnessMap);
                    rtMat.emissiveTexture = resolveTextureLayer(material->emissiveMap);
                    if (diffuseTextureLayer != 0 || rtMat.specularTexture || rtMat.normalTexture || rtMat.opacityTexture ||
                        rtMat.ambientTexture || rtMat.reflectionTexture || rtMat.roughnessTexture || rtMat.emissiveTexture)
                        ++m_stats.texturedMaterialCount;

                    materialIndex = static_cast<uint32_t>(m_materials.size());
                    materialMap.emplace(key, materialIndex);
                    m_materials.push_back(rtMat);
                } else {
                    materialIndex = it->second;
                }
            }
            meshMaterialIndices[mi][meshIdx] = materialIndex;
        }
        topologyHashes[mi] = th;
    }

    // 缓存可用性：模型数量/顺序/身份与拓扑哈希全部一致时才允许复用缓存块
    bool cacheValid = cache && cache->topologyHashes.size() == modelCount &&
                      cache->blocks.size() == modelCount && cache->modelKeys.size() == modelCount;
    if (cacheValid) {
        for (size_t i = 0; i < modelCount; ++i) {
            if (cache->topologyHashes[i] != topologyHashes[i] ||
                cache->modelKeys[i] != static_cast<const void*>(models[i])) {
                cacheValid = false;
                break;
            }
        }
    }

    // 烘焙单个模型（结构未变但动画/矩阵变化时执行；只处理该模型的三角形）
    auto buildModelBlock = [&](size_t mi, uint64_t topologyHash) -> std::shared_ptr<const GeometryModelCacheBlock> {
        ::Cubewright::Model* model = models[mi];
        if (!model) return nullptr;
        const mat4& modelMatrix = model->GetModelMatrix();
        glm::mat3 normalMatrix = glm::transpose(glm::inverse(glm::mat3(modelMatrix)));

        auto block = std::make_shared<GeometryModelCacheBlock>();
        block->modelKey = static_cast<const void*>(model);
        block->modelMatrix = modelMatrix;
        block->animVersion = model->GetAnimationVersion();
        block->topologyHash = topologyHash;
        // 隐藏模型：返回空缓存块（不贡献三角形/材质/实例）
        if (!model->IsVisible()) return block;

        size_t estTris = 0;
        for (const auto& mesh : model->GetMeshes()) estTris += mesh.GetIndices().size() / 3;
        block->vertices.reserve(estTris * 3);
        block->normals.reserve(estTris * 3);
        block->tangents.reserve(estTris * 3);
        block->uvs.reserve(estTris * 3);
        block->materials.reserve(estTris);
        block->packedTris.reserve(estTris * 3);
        block->hwVerts.reserve(estTris * 9);

        const auto& meshes = model->GetMeshes();
        for (size_t meshIdx = 0; meshIdx < meshes.size(); ++meshIdx) {
            const Mesh& mesh = meshes[meshIdx];
            // 蒙皮/morph网格使用CPU评估后的当前帧局部顶点（蒙皮/形变结果）；普通网格用Vertices
            const std::shared_ptr<const VertexArray> frameVertices = mesh.GetFrameVertices();
            const VertexArray& vertices = frameVertices ? *frameVertices : mesh.Vertices;
            const UnsignedArray& indices = mesh.GetIndices();
            const size_t triangleCount = indices.size() / 3;
            if (vertices.empty() || triangleCount == 0) continue;
            const uint32_t materialIndex = meshMaterialIndices[mi][meshIdx];

            const size_t trianglesBefore = block->materials.size();
            for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                const uint32_t i0 = indices[i];
                const uint32_t i1 = indices[i + 1];
                const uint32_t i2 = indices[i + 2];
                if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) {
                    ++block->skippedTriangles;
                    continue;
                }

                // 模型矩阵在加载前已由配置写入，这里做与光栅渲染一致的局部→世界变换
                const vec4 p0 = modelMatrix * vec4(vertices[i0].Position, 1.0f);
                const vec4 p1 = modelMatrix * vec4(vertices[i1].Position, 1.0f);
                const vec4 p2 = modelMatrix * vec4(vertices[i2].Position, 1.0f);
                if (!IsFinite(p0) || !IsFinite(p1) || !IsFinite(p2)) {
                    ++block->skippedTriangles;
                    continue;
                }

                // 零面积三角形没有几何法线，后续光追着色会产生NaN，直接剔除
                const vec3 normal = glm::cross(vec3(p1 - p0), vec3(p2 - p0));
                if (!(glm::dot(normal, normal) > kDegenerateAreaEps2)) {
                    ++block->skippedTriangles;
                    continue;
                }

                block->vertices.emplace_back(p0.x, p0.y, p0.z, 0.0f);
                block->vertices.emplace_back(p1.x, p1.y, p1.z, 0.0f);
                block->vertices.emplace_back(p2.x, p2.y, p2.z, 0.0f);

                // 顶点平滑法线（世界空间）：光照用插值法线消除多边形网格感。
                const vec3 geoNormalN = glm::normalize(normal);
                auto bakeNormal = [&](const vec3& src) {
                    vec3 n = normalMatrix * src;
                    if (!std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z) ||
                        glm::dot(n, n) < kDegenerateAreaEps2)
                        return geoNormalN;
                    return glm::normalize(n);
                };
                const vec3 n0 = bakeNormal(vertices[i0].Normal);
                const vec3 n1 = bakeNormal(vertices[i1].Normal);
                const vec3 n2 = bakeNormal(vertices[i2].Normal);
                block->normals.emplace_back(n0.x, n0.y, n0.z, 0.0f);
                block->normals.emplace_back(n1.x, n1.y, n1.z, 0.0f);
                block->normals.emplace_back(n2.x, n2.y, n2.z, 0.0f);

                // 角点切线（世界空间）：法线贴图TBN用；无效切线退化为与法线正交的任意轴
                const glm::mat3 modelLinear(modelMatrix);
                auto bakeTangent = [&](const vec3& src, const vec3& n) {
                    vec3 t = modelLinear * src;
                    if (!std::isfinite(t.x) || !std::isfinite(t.y) || !std::isfinite(t.z) || glm::dot(t, t) < kDegenerateAreaEps2) {
                        const vec3 up = std::abs(n.y) < 0.99f ? vec3(0.0f, 1.0f, 0.0f) : vec3(1.0f, 0.0f, 0.0f);
                        t = glm::cross(up, n);
                    }
                    t = t - n * glm::dot(n, t);
                    if (glm::dot(t, t) < kDegenerateAreaEps2) {
                        const vec3 up = std::abs(n.y) < 0.99f ? vec3(0.0f, 1.0f, 0.0f) : vec3(1.0f, 0.0f, 0.0f);
                        t = glm::cross(up, n);
                    }
                    return glm::normalize(t);
                };
                const vec3 t0 = bakeTangent(vertices[i0].Tangent, n0);
                const vec3 t1 = bakeTangent(vertices[i1].Tangent, n1);
                const vec3 t2 = bakeTangent(vertices[i2].Tangent, n2);
                block->tangents.emplace_back(t0.x, t0.y, t0.z, 0.0f);
                block->tangents.emplace_back(t1.x, t1.y, t1.z, 0.0f);
                block->tangents.emplace_back(t2.x, t2.y, t2.z, 0.0f);

                const size_t triIdx = block->materials.size();
                block->materials.push_back(materialIndex);
                const vec2& uv0 = vertices[i0].TexCoords;
                const vec2& uv1 = vertices[i1].TexCoords;
                const vec2& uv2 = vertices[i2].TexCoords;
                block->uvs.emplace_back(uv0.x, uv0.y);
                block->uvs.emplace_back(uv1.x, uv1.y);
                block->uvs.emplace_back(uv2.x, uv2.y);

                // 同步生成硬件光追TLAS所需的打包三角形/展开顶点（避免二次遍历）
                {
                    const uint32_t origBits = static_cast<uint32_t>(triIdx);
                    float origIdxF = 0.0f;
                    std::memcpy(&origIdxF, &origBits, sizeof(origIdxF));
                    float matF = 0.0f;
                    std::memcpy(&matF, &materialIndex, sizeof(matF));
                    block->packedTris.emplace_back(p0.x, p0.y, p0.z, origIdxF);
                    block->packedTris.emplace_back(p1.x - p0.x, p1.y - p0.y, p1.z - p0.z, matF);
                    block->packedTris.emplace_back(p2.x - p0.x, p2.y - p0.y, p2.z - p0.z, 0.0f);
                    const size_t hwOff = block->hwVerts.size();
                    block->hwVerts.resize(hwOff + 9);
                    float* hv = block->hwVerts.data() + hwOff;
                    hv[0] = p0.x; hv[1] = p0.y; hv[2] = p0.z;
                    hv[3] = p1.x; hv[4] = p1.y; hv[5] = p1.z;
                    hv[6] = p2.x; hv[7] = p2.y; hv[8] = p2.z;
                }

                ExpandBounds(block->bounds, p0);
                ExpandBounds(block->bounds, p1);
                ExpandBounds(block->bounds, p2);
            }

            if (block->materials.size() > trianglesBefore) {
                ++block->meshCount;
            }
        }

        return block;
    };

    // ----------2.组装全局三角形表（未变化模型复用缓存块，仅复制内存；变化模型重新烘焙）----------
    auto newCache = std::make_shared<GeometrySnapshotCache>();
    newCache->topologyHashes = topologyHashes;
    newCache->modelKeys.resize(modelCount, nullptr);
    newCache->blocks.resize(modelCount);

    auto appendRTVec4 = [](std::vector<RTVec4>& dst, const std::vector<RTVec4>& src, size_t count) {
        if (count) dst.insert(dst.end(), src.begin(), src.begin() + static_cast<std::ptrdiff_t>(count));
    };
    auto appendRTVec2 = [](std::vector<RTVec2>& dst, const std::vector<RTVec2>& src, size_t count) {
        if (count) dst.insert(dst.end(), src.begin(), src.begin() + static_cast<std::ptrdiff_t>(count));
    };
    auto appendU32 = [](std::vector<uint32_t>& dst, const std::vector<uint32_t>& src, size_t count) {
        if (count) dst.insert(dst.end(), src.begin(), src.begin() + static_cast<std::ptrdiff_t>(count));
    };
    auto mergeBounds = [](RTBounds& dst, const RTBounds& src) {
        if (!src.valid) return;
        if (!dst.valid) { dst = src; return; }
        dst.min = glm::min(dst.min, src.min);
        dst.max = glm::max(dst.max, src.max);
    };

    for (size_t mi = 0; mi < modelCount; ++mi) {
        ::Cubewright::Model* model = models[mi];
        newCache->modelKeys[mi] = static_cast<const void*>(model);
        if (!model) continue;

        std::shared_ptr<const GeometryModelCacheBlock> block;
        bool reused = false;
        if (cacheValid && cache->blocks[mi]) {
            const GeometryModelCacheBlock& cb = *cache->blocks[mi];
            if (cb.topologyHash == topologyHashes[mi] && cb.animVersion == model->GetAnimationVersion() &&
                cb.modelMatrix == model->GetModelMatrix()) {
                block = cache->blocks[mi];
                reused = true;
            }
        }
        if (!block) block = buildModelBlock(mi, topologyHashes[mi]);
        newCache->blocks[mi] = block;
        if (!block) continue;

        m_stats.skippedTriangles += block->skippedTriangles;
        m_stats.meshCount += block->meshCount;
        if (block->materials.empty()) continue;

        const size_t firstTri = m_triangleMaterialIndices.size();
        const size_t triCount = block->materials.size();
        appendRTVec4(m_triangleVertices, block->vertices, triCount * 3);
        appendRTVec4(m_triangleNormals, block->normals, triCount * 3);
        appendRTVec4(m_triangleTangents, block->tangents, triCount * 3);
        appendRTVec2(m_triangleUVs, block->uvs, triCount * 3);
        appendU32(m_triangleMaterialIndices, block->materials, triCount);

        // 逐顶点上一帧世界坐标：
        //  - 复用缓存块的静态实例：当前几何与上一帧完全一致 => 上一帧位置即当前顶点（运动向量为0）
        //  - 重新烘焙的实例：若上一快照同实例身份/区间一致则沿用上一帧角点坐标，否则退化为当前坐标
        const size_t cornerStart = firstTri * 3;
        const size_t cornerCount = triCount * 3;
        bool copiedPrev = false;
        // 重新烘焙的动画/移动模型：上一帧世界坐标直接取自上帧同模型的缓存块（局部区间从0开始），
        // 无需主线程再额外保留一份全场景上一帧顶点拷贝。
        if (!reused && cacheValid && mi < cache->blocks.size() && cache->blocks[mi] &&
            cache->blocks[mi]->modelKey == static_cast<const void*>(model) &&
            cache->blocks[mi]->vertices.size() == cornerCount) {
            m_trianglePrevPositions.insert(m_trianglePrevPositions.end(),
                                           cache->blocks[mi]->vertices.begin(),
                                           cache->blocks[mi]->vertices.end());
            copiedPrev = true;
        }
        if (!copiedPrev && !reused && prevTriangleVertices && prevInstances && m_instances.size() < prevInstances->size()) {
            const GeometryInstance& prev = (*prevInstances)[m_instances.size()];
            if (prev.modelKey == static_cast<const void*>(model) && prev.firstTriangle == firstTri &&
                prev.triangleCount == triCount &&
                prevTriangleVertices->size() >= cornerStart + cornerCount &&
                m_triangleVertices.size() >= cornerStart + cornerCount) {
                m_trianglePrevPositions.insert(m_trianglePrevPositions.end(),
                                               prevTriangleVertices->begin() + static_cast<std::ptrdiff_t>(cornerStart),
                                               prevTriangleVertices->begin() + static_cast<std::ptrdiff_t>(cornerStart + cornerCount));
                copiedPrev = true;
            }
        }
        if (!copiedPrev) {
            m_trianglePrevPositions.insert(m_trianglePrevPositions.end(),
                                           m_triangleVertices.begin() + static_cast<std::ptrdiff_t>(cornerStart),
                                           m_triangleVertices.begin() + static_cast<std::ptrdiff_t>(cornerStart + cornerCount));
        }

        GeometryInstance inst;
        inst.firstTriangle = firstTri;
        inst.triangleCount = triCount;
        inst.bounds = block->bounds;
        inst.modelKey = static_cast<const void*>(model);
        inst.modelMatrix = block->modelMatrix;
        inst.cacheBlock = block;
        m_instances.push_back(inst);

        ++m_stats.modelCount;
        mergeBounds(m_bounds, block->bounds);
    }

    if (DEBUG_INFO_LV > 1) {
        for (size_t i = 0; i < m_materials.size(); ++i) {
            const RTMaterial& m = m_materials[i];
            if (!m.specularTexture && !m.normalTexture && !m.opacityTexture && !m.ambientTexture &&
                !m.reflectionTexture && !m.roughnessTexture && !m.emissiveTexture) continue;
            std::cout << "[RT-MAPS] mat=" << i << " diff=" << m.diffuseTexture << " spec=" << m.specularTexture
                      << " nrm=" << (m.normalTexture & ~(kRTNormalHeightFlag | kRTNormalHeightAlphaFlag))
                      << (m.normalTexture & kRTNormalHeightFlag ? "H" : (m.normalTexture & kRTNormalHeightAlphaFlag ? "A" : ""))
                      << " opa=" << m.opacityTexture << " amb=" << m.ambientTexture << " refl=" << m.reflectionTexture
                      << " rough=" << m.roughnessTexture << " emit=" << m.emissiveTexture << std::endl;
        }
    }
    m_stats.instanceCount = m_instances.size();
    m_stats.triangleCount = m_triangleMaterialIndices.size();
    m_stats.materialCount = m_materials.size();
    m_stats.textureCount = m_textures.size();
    m_stats.buildMs = std::chrono::duration<double, std::milli>(
        steady_clock::now() - buildStart).count();

    if (outCache) *outCache = newCache;

    if (DEBUG_INFO_LV > 0) {
        std::cout << "[RT] 几何快照: 模型/实例 " << m_stats.modelCount
                  << ", 网格 " << m_stats.meshCount
                  << ", 世界空间三角形 " << m_stats.triangleCount
                  << ", 材质 " << m_stats.materialCount << " (含默认, 带贴图 "
                  << m_stats.texturedMaterialCount << ")"
                  << ", 漫反射纹理 " << m_stats.textureCount
                  << ", 跳过退化/无效 " << m_stats.skippedTriangles
                  << ", 构建 " << std::fixed << std::setprecision(1) << m_stats.buildMs << " ms"
                  << (cacheValid ? " (增量缓存)" : " (全量)")
                  << std::endl;
        if (DEBUG_INFO_LV > 1 && m_bounds.valid) {
            std::cout << "[RT] 几何快照包围盒: min=(" << m_bounds.min.x << ", " << m_bounds.min.y
                      << ", " << m_bounds.min.z << ") max=(" << m_bounds.max.x << ", "
                      << m_bounds.max.y << ", " << m_bounds.max.z << ")" << std::endl;
        }
        if (DEBUG_INFO_LV > 1) {
            for (size_t i = 0; i < m_materials.size(); ++i) {
                const RTMaterial& m = m_materials[i];
                std::cout << "[RT] 材质[" << i << "] baseColor=(" << m.baseColor.x << ", " << m.baseColor.y
                          << ", " << m.baseColor.z << ") metallic=" << m.metallic
                          << " roughness=" << m.roughness << " specular=(" << m.specular.x << ", "
                          << m.specular.y << ", " << m.specular.z << ") emission=(" << m.emission.x << ", "
                          << m.emission.y << ", " << m.emission.z << ") opacity=" << m.opacity
                          << " texLayer=" << m.diffuseTexture
                          << " trans=(" << m.transmission.x << "," << m.transmission.y << "," << m.transmission.z << ") ior=" << m.ior
                          << " sheen=" << m.sheen << " cc=" << m.clearcoat << " aniso=" << m.anisotropy << " fur=" << m.fur << std::endl;
            }
        }
    }
}

} // namespace Cubewright::RT
