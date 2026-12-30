// include/gameplay/world_collision.h
// 玩家角色与场景静态模型网格的碰撞查询：把静态模型三角形构建为BVH，
// 支持垂直胶囊体（脚底中心+半径/高度）沿位移滑移、落地与顶到天花板检测。
#pragma once
#include <vector>
#include <glm/glm.hpp>

namespace Cubewright { class Model; }

namespace Cubewright::Gameplay {

class WorldCollision {
public:
    // 收集除exclude外的静态模型（无骨骼）世界空间三角形并构建BVH
    void Build(const std::vector<Model*>& models, const Model* exclude);
    void Clear();
    bool Empty() const { return m_tris.empty() || m_nodes.empty(); }

    // 胶囊体沿delta移动并与三角网格碰撞解算（推出+贴墙滑移）。
    // pos：脚底中心；radius/height：胶囊半径与总高；velocityY：竖直速度（落地/顶头时清零）；
    // grounded：本帧脚底接触到朝上表面时为true。返回本帧是否发生过碰撞。
    bool MoveCapsule(glm::vec3& pos, float radius, float height, const glm::vec3& delta,
                     float& velocityY, bool& grounded) const;

private:
    struct Tri { glm::vec3 a, b, c; };
    struct Node {
        glm::vec3 bmin{0.0f}, bmax{0.0f};
        int left = -1, right = -1;
        int start = 0, count = 0;
        bool IsLeaf() const { return left < 0; }
    };
    std::vector<Tri> m_tris;
    std::vector<int> m_order; // BVH叶节点引用的三角形索引（构建时按分区重排）
    std::vector<Node> m_nodes;

    int BuildNode(int start, int count);
};

} // namespace Cubewright::Gameplay
