// src/graphics/ray_tracing/geometry_snapshot.cpp
// 光追几何快照构建：把模型网格（LOD0）烘焙成世界空间三角形、法线、UV、材质/纹理表与实例包围盒（纯 CPU）。
#include "pch.h"
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "resources/model.h"
#include "resources/material.h"
#include "resources/texture.h"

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
    // 场景切换后旧场景对象仍驻留在SceneLibrary中，swap释放大块CPU快照内存
    std::vector<RTVec4>().swap(m_triangleVertices);
    std::vector<RTVec4>().swap(m_triangleNormals);
    std::vector<uint32_t>().swap(m_triangleMaterialIndices);
    std::vector<RTVec2>().swap(m_triangleUVs);
    std::vector<GeometryInstance>().swap(m_instances);
    std::vector<TexturePtr>().swap(m_textures);
    std::vector<RTMaterial>().swap(m_materials);
    m_bounds = RTBounds{};
    m_stats = GeometryStats{};
}

void GeometrySnapshot::Build(const std::vector<::Cubewright::Model*>& models) {
    Clear();
    const auto buildStart = steady_clock::now();

    // 预估容量，避免逐三角形push_back带来的多次扩容与拷贝
    size_t estimatedTriangles = 0;
    size_t estimatedMeshes = 0;
    for (auto* model : models) {
        if (!model) continue;
        for (const auto& mesh : model->GetMeshes()) {
            if (mesh.Vertices.empty() || mesh.GetIndices().empty()) continue;
            estimatedTriangles += mesh.GetIndices().size() / 3;
            ++estimatedMeshes;
        }
    }
    m_triangleVertices.reserve(estimatedTriangles * 3);
    m_triangleNormals.reserve(estimatedTriangles * 3);
    m_triangleMaterialIndices.reserve(estimatedTriangles);
    m_triangleUVs.reserve(estimatedTriangles * 3);
    m_instances.reserve(estimatedMeshes);
    m_materials.reserve(estimatedMeshes + 1);

    // 索引0固定为默认材质，网格没有材质时三角形落到这里
    m_materials.push_back(RTMaterial{});

    // 以源Material对象地址去重，保证同一材质实例下的所有网格共享同一个索引
    std::unordered_map<const ::Cubewright::Material*, uint32_t> materialMap;
    materialMap.reserve(estimatedMeshes);
    // 漫反射贴图按Texture对象地址去重：纯色预制体贴图Path均为"procedural_solid"，
    // 若按路径去重会把不同颜色的预制体错误合并到同一纹理层；层索引=下标+1（层0保留给白色兜底）
    std::unordered_map<const ::Cubewright::Texture*, uint32_t> textureMap;
    textureMap.reserve(estimatedMeshes);

    for (auto* model : models) {
        if (!model) continue;
        const mat4& modelMatrix = model->GetModelMatrix();
        // 法线变换矩阵：inverse-transpose的上3x3，保证非均匀缩放下法线仍正确。
        // 模型矩阵在加载时写入，这里对可能为零的奇异矩阵做兜底（退化为单位阵）。
        glm::mat3 normalMatrix = glm::mat3(modelMatrix);
        normalMatrix = glm::transpose(glm::inverse(normalMatrix));
        bool modelHasTriangles = false;
        const size_t modelFirstTriangle = m_triangleMaterialIndices.size();
        RTBounds modelBounds;

        for (const Mesh& mesh : model->GetMeshes()) {
            const VertexArray& vertices = mesh.Vertices;
            const UnsignedArray& indices = mesh.GetIndices();
            const size_t triangleCount = indices.size() / 3;
            m_stats.sourceTriangles += triangleCount;

            if (vertices.empty() || triangleCount == 0) continue;

            // 查找网格的漫反射贴图（普通模型为texture_diffuse；预制体纯色纹理为texture_diffuse1）
            uint32_t diffuseTextureLayer = 0;
            for (const TexturePtr& tex : mesh.m_textures) {
                if (!tex) continue;
                if (tex->Type != "texture_diffuse" && tex->Type != "texture_diffuse1") continue;
                auto texIt = textureMap.find(tex.get());
                if (texIt == textureMap.end()) {
                    diffuseTextureLayer = static_cast<uint32_t>(m_textures.size()) + 1u;
                    textureMap.emplace(tex.get(), diffuseTextureLayer);
                    m_textures.push_back(tex);
                } else {
                    diffuseTextureLayer = texIt->second;
                }
                break;
            }

            uint32_t materialIndex = 0;
            if (const MaterialPtr& material = mesh.GetMaterial()) {
                const ::Cubewright::Material* key = material.get();
                auto it = materialMap.find(key);
                if (it == materialMap.end()) {
                    RTMaterial rtMat;
                    rtMat.diffuse = material->diffuse;
                    rtMat.opacity = material->opacity;
                    rtMat.specular = material->specular;
                    rtMat.shininess = material->shininess;
                    rtMat.emission = material->emission;
                    rtMat.diffuseTexture = diffuseTextureLayer;
                    if (diffuseTextureLayer != 0) ++m_stats.texturedMaterialCount;

                    materialIndex = static_cast<uint32_t>(m_materials.size());
                    materialMap.emplace(key, materialIndex);
                    m_materials.push_back(rtMat);
                } else {
                    materialIndex = it->second;
                }
            }

            const size_t trianglesBefore = m_triangleMaterialIndices.size();
            for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                const uint32_t i0 = indices[i];
                const uint32_t i1 = indices[i + 1];
                const uint32_t i2 = indices[i + 2];
                if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) {
                    ++m_stats.skippedTriangles;
                    continue;
                }

                // 模型矩阵在加载前已由配置写入，这里做与光栅渲染一致的局部→世界变换
                const vec4 p0 = modelMatrix * vec4(vertices[i0].Position, 1.0f);
                const vec4 p1 = modelMatrix * vec4(vertices[i1].Position, 1.0f);
                const vec4 p2 = modelMatrix * vec4(vertices[i2].Position, 1.0f);
                if (!IsFinite(p0) || !IsFinite(p1) || !IsFinite(p2)) {
                    ++m_stats.skippedTriangles;
                    continue;
                }

                // 零面积三角形没有几何法线，后续光追着色会产生NaN，直接剔除
                const vec3 normal = glm::cross(vec3(p1 - p0), vec3(p2 - p0));
                if (!(glm::dot(normal, normal) > kDegenerateAreaEps2)) {
                    ++m_stats.skippedTriangles;
                    continue;
                }

                m_triangleVertices.emplace_back(p0.x, p0.y, p0.z, 0.0f);
                m_triangleVertices.emplace_back(p1.x, p1.y, p1.z, 0.0f);
                m_triangleVertices.emplace_back(p2.x, p2.y, p2.z, 0.0f);

                // 顶点平滑法线（世界空间）：光照用插值法线消除多边形网格感。
                // 若顶点法线无效（零向量/非有限），退化为上面算出的几何法线。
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
                m_triangleNormals.emplace_back(n0.x, n0.y, n0.z, 0.0f);
                m_triangleNormals.emplace_back(n1.x, n1.y, n1.z, 0.0f);
                m_triangleNormals.emplace_back(n2.x, n2.y, n2.z, 0.0f);

                m_triangleMaterialIndices.push_back(materialIndex);
                // 角点UV与三角形一一对应，供影子/主射线纹理采样与alpha裁剪
                const vec2& uv0 = vertices[i0].TexCoords;
                const vec2& uv1 = vertices[i1].TexCoords;
                const vec2& uv2 = vertices[i2].TexCoords;
                m_triangleUVs.emplace_back(uv0.x, uv0.y);
                m_triangleUVs.emplace_back(uv1.x, uv1.y);
                m_triangleUVs.emplace_back(uv2.x, uv2.y);

                ExpandBounds(m_bounds, p0);
                ExpandBounds(m_bounds, p1);
                ExpandBounds(m_bounds, p2);
                ExpandBounds(modelBounds, p0);
                ExpandBounds(modelBounds, p1);
                ExpandBounds(modelBounds, p2);
            }

            if (m_triangleMaterialIndices.size() > trianglesBefore) {
                ++m_stats.meshCount;
                modelHasTriangles = true;
            }
        }

        if (modelHasTriangles) {
            ++m_stats.modelCount;
            GeometryInstance inst;
            inst.firstTriangle = modelFirstTriangle;
            inst.triangleCount = m_triangleMaterialIndices.size() - modelFirstTriangle;
            inst.bounds = modelBounds;
            inst.modelKey = static_cast<const void*>(model);
            inst.modelMatrix = modelMatrix;
            m_instances.push_back(inst);
        }
    }

    m_stats.instanceCount = m_instances.size();
    m_stats.triangleCount = m_triangleMaterialIndices.size();
    m_stats.materialCount = m_materials.size();
    m_stats.textureCount = m_textures.size();
    m_stats.buildMs = std::chrono::duration<double, std::milli>(
        steady_clock::now() - buildStart).count();

    if (DEBUG_INFO_LV > 0) {
        std::cout << "[RT] 几何快照: 模型/实例 " << m_stats.modelCount
                  << ", 网格 " << m_stats.meshCount
                  << ", 世界空间三角形 " << m_stats.triangleCount
                  << ", 材质 " << m_stats.materialCount << " (含默认, 带贴图 "
                  << m_stats.texturedMaterialCount << ")"
                  << ", 漫反射纹理 " << m_stats.textureCount
                  << ", 跳过退化/无效 " << m_stats.skippedTriangles
                  << ", 构建 " << std::fixed << std::setprecision(1) << m_stats.buildMs << " ms"
                  << std::endl;
        if (DEBUG_INFO_LV > 1 && m_bounds.valid) {
            std::cout << "[RT] 几何快照包围盒: min=(" << m_bounds.min.x << ", " << m_bounds.min.y
                      << ", " << m_bounds.min.z << ") max=(" << m_bounds.max.x << ", "
                      << m_bounds.max.y << ", " << m_bounds.max.z << ")" << std::endl;
        }
        if (DEBUG_INFO_LV > 1) {
            for (size_t i = 0; i < m_materials.size(); ++i) {
                const RTMaterial& m = m_materials[i];
                std::cout << "[RT] 材质[" << i << "] diffuse=(" << m.diffuse.x << ", " << m.diffuse.y
                          << ", " << m.diffuse.z << ") specular=(" << m.specular.x << ", "
                          << m.specular.y << ", " << m.specular.z << ") shininess=" << m.shininess
                          << " emission=(" << m.emission.x << ", " << m.emission.y << ", "
                          << m.emission.z << ") opacity=" << m.opacity
                          << " texLayer=" << m.diffuseTexture << std::endl;
            }
        }
    }
}

} // namespace Cubewright::RT
