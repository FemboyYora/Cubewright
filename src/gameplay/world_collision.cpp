// src/gameplay/world_collision.cpp
// 场景静态三角网格碰撞世界：BVH构建+胶囊体（双球）对三角形最近点推出。
#include "pch.h"
#include "gameplay/world_collision.h"
#include "resources/model.h"
#include "resources/mesh.h"

namespace Cubewright::Gameplay {

namespace {

constexpr int kLeafSize = 6;
constexpr float kSkin = 0.0008f;

inline glm::vec3 ClosestPointOnTriangle(const glm::vec3& p, const glm::vec3& a,
                                        const glm::vec3& b, const glm::vec3& c) {
    const glm::vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return a;

    const glm::vec3 bp = p - b;
    const float d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return b;

    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = d1 / (d1 - d3);
        return a + ab * v;
    }

    const glm::vec3 cp = p - c;
    const float d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return c;

    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = d2 / (d2 - d6);
        return a + ac * w;
    }

    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return b + (c - b) * w;
    }

    const float denom = 1.0f / (va + vb + vc);
    const float v = vb * denom;
    const float w = vc * denom;
    return a + ab * v + ac * w;
}

inline bool AabbOverlap(const glm::vec3& amin, const glm::vec3& amax,
                        const glm::vec3& bmin, const glm::vec3& bmax) {
    return amin.x <= bmax.x && amax.x >= bmin.x &&
           amin.y <= bmax.y && amax.y >= bmin.y &&
           amin.z <= bmax.z && amax.z >= bmin.z;
}

} // namespace

void WorldCollision::Clear() {
    m_tris.clear();
    m_order.clear();
    m_nodes.clear();
}

int WorldCollision::BuildNode(int start, int count) {
    Node node;
    glm::vec3 bmin(1e30f), bmax(-1e30f);
    glm::vec3 cbmin(1e30f), cbmax(-1e30f);
    for (int i = start; i < start + count; ++i) {
        const Tri& t = m_tris[static_cast<size_t>(m_order[static_cast<size_t>(i)])];
        const glm::vec3 tmin = glm::min(t.a, glm::min(t.b, t.c));
        const glm::vec3 tmax = glm::max(t.a, glm::max(t.b, t.c));
        bmin = glm::min(bmin, tmin);
        bmax = glm::max(bmax, tmax);
        const glm::vec3 cen = (t.a + t.b + t.c) / 3.0f;
        cbmin = glm::min(cbmin, cen);
        cbmax = glm::max(cbmax, cen);
    }
    node.bmin = bmin;
    node.bmax = bmax;
    const int id = static_cast<int>(m_nodes.size());
    m_nodes.push_back(node);

    if (count <= kLeafSize) {
        m_nodes[static_cast<size_t>(id)].start = start;
        m_nodes[static_cast<size_t>(id)].count = count;
        return id;
    }
    const glm::vec3 ext = cbmax - cbmin;
    int axis = 0;
    if (ext.y > ext.x && ext.y >= ext.z) axis = 1;
    else if (ext.z > ext.x && ext.z > ext.y) axis = 2;
    const int mid = start + count / 2;
    auto centroid = [&](int triIdx) -> float {
        const Tri& t = m_tris[static_cast<size_t>(triIdx)];
        if (axis == 0) return (t.a.x + t.b.x + t.c.x) / 3.0f;
        if (axis == 1) return (t.a.y + t.b.y + t.c.y) / 3.0f;
        return (t.a.z + t.b.z + t.c.z) / 3.0f;
    };
    std::nth_element(m_order.begin() + start, m_order.begin() + mid, m_order.begin() + start + count,
                     [&](int l, int r) { return centroid(l) < centroid(r); });
    const int left = BuildNode(start, mid - start);
    const int right = BuildNode(mid, start + count - mid);
    m_nodes[static_cast<size_t>(id)].left = left;
    m_nodes[static_cast<size_t>(id)].right = right;
    return id;
}

void WorldCollision::Build(const std::vector<Model*>& models, const Model* exclude) {
    Clear();
    for (Model* m : models) {
        if (!m || m == exclude || !m->IsReady() || !m->IsVisible()) continue;
        // 静态场景模型参与碰撞；带骨骼角色（含玩家自身/可动角色）不参与
        if (m->HasSkeleton()) continue;
        const mat4 M = m->GetModelMatrix();
        for (const Mesh& mesh : m->GetMeshes()) {
            const VertexArray& verts = mesh.Vertices;
            if (verts.size() < 3) continue;
            const UnsignedArray& idx = mesh.GetIndices();
            const size_t triCount = idx.empty() ? (verts.size() / 3) : (idx.size() / 3);
            if (triCount == 0) continue;
            const size_t baseTri = m_tris.size();
            m_tris.reserve(baseTri + triCount);
            auto worldPos = [&](size_t vi) -> glm::vec3 {
                const Vertex& v = verts[vi];
                return glm::vec3(M * glm::vec4(v.Position, 1.0f));
            };
            for (size_t t = 0; t < triCount; ++t) {
                const unsigned i0 = idx.empty() ? static_cast<unsigned>(t * 3) : idx[t * 3];
                const unsigned i1 = idx.empty() ? static_cast<unsigned>(t * 3 + 1) : idx[t * 3 + 1];
                const unsigned i2 = idx.empty() ? static_cast<unsigned>(t * 3 + 2) : idx[t * 3 + 2];
                if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size()) continue;
                const glm::vec3 a = worldPos(i0), b = worldPos(i1), c = worldPos(i2);
                // 跳过退化三角形
                if (glm::length2(glm::cross(b - a, c - a)) < 1e-14f) continue;
                m_tris.push_back({a, b, c});
            }
        }
    }
    if (m_tris.empty()) return;
    m_order.resize(m_tris.size());
    for (size_t i = 0; i < m_order.size(); ++i) m_order[i] = static_cast<int>(i);
    m_nodes.reserve(m_tris.size() / 2);
    BuildNode(0, static_cast<int>(m_order.size()));
}

bool WorldCollision::MoveCapsule(glm::vec3& pos, float radius, float height,
                                 const glm::vec3& delta, float& velocityY, bool& grounded) const {
    grounded = false;
    if (Empty() || radius <= 1e-4f) return false;

    bool anyHit = false;
    const float topOffset = std::max(height - radius, radius);
    const float sphereOffsets[2] = {radius, topOffset};
    const int sphereCount = (topOffset - radius > radius * 0.5f) ? 2 : 1;
    const float moveLen = glm::length(delta);
    const int steps = std::clamp(static_cast<int>(std::ceil(moveLen / std::max(radius * 0.5f, 0.02f))), 1, 8);
    const glm::vec3 step = delta / static_cast<float>(steps);
    const float r2 = radius * radius;

    std::vector<int> stack;
    stack.reserve(64);

    for (int s = 0; s < steps; ++s) {
        pos += step;
        for (int iter = 0; iter < 4; ++iter) {
            bool found = false;
            glm::vec3 bestN(0.0f);
            float bestPen = 0.0f;

            for (int si = 0; si < sphereCount; ++si) {
                const glm::vec3 center(pos.x, pos.y + sphereOffsets[si], pos.z);
                const glm::vec3 qmin = center - radius;
                const glm::vec3 qmax = center + radius;
                stack.clear();
                stack.push_back(0);
                while (!stack.empty()) {
                    const int ni = stack.back();
                    stack.pop_back();
                    const Node& nd = m_nodes[static_cast<size_t>(ni)];
                    if (!AabbOverlap(qmin, qmax, nd.bmin, nd.bmax)) continue;
                    if (!nd.IsLeaf()) {
                        stack.push_back(nd.left);
                        stack.push_back(nd.right);
                        continue;
                    }
                    for (int k = 0; k < nd.count; ++k) {
                        const int ti = m_order[static_cast<size_t>(nd.start + k)];
                        const Tri& tr = m_tris[static_cast<size_t>(ti)];
                        const glm::vec3 closest = ClosestPointOnTriangle(center, tr.a, tr.b, tr.c);
                        const glm::vec3 diff = center - closest;
                        const float d2 = glm::length2(diff);
                        if (d2 >= r2) continue;
                        glm::vec3 n;
                        float pen;
                        if (d2 > 1e-12f) {
                            const float d = std::sqrt(d2);
                            n = diff / d;
                            pen = radius - d;
                        } else {
                            // 球心恰在三角形平面上：沿三角形法线朝球心侧推出
                            glm::vec3 fn = glm::cross(tr.b - tr.a, tr.c - tr.a);
                            const float fl = glm::length(fn);
                            if (fl < 1e-8f) continue;
                            fn /= fl;
                            if (glm::dot(center - tr.a, fn) < 0.0f) fn = -fn;
                            n = fn;
                            pen = radius;
                        }
                        if (pen > bestPen) {
                            bestPen = pen;
                            bestN = n;
                            found = true;
                        }
                    }
                }
            }
            if (!found) break;

            pos += bestN * (bestPen + kSkin);
            anyHit = true;
            if (bestN.y > 0.5f) {
                if (velocityY < 0.0f) {
                    velocityY = 0.0f;
                    grounded = true;
                }
            } else if (bestN.y < -0.5f) {
                if (velocityY > 0.0f) velocityY = 0.0f;
            }
        }
    }
    return anyHit;
}

} // namespace Cubewright::Gameplay
