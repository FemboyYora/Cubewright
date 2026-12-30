// include/resources/animation.h
// 骨骼与动画数据：Skeleton保存节点(骨骼)层级/绑定姿势/逆绑定矩阵与当前蒙皮矩阵；
// AnimationClip保存节点TRS关键帧与morph target权重关键帧；提供采样与姿势混合。
#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Cubewright {

// 单个骨骼/节点（来自glTF/FBX场景节点树；绑定姿势按TRS分解保存）
struct SkeletonNode {
    string name;
    int parent = -1;
    vec3 bindT{0.0f};
    glm::quat bindR{1.0f, 0.0f, 0.0f, 0.0f};
    vec3 bindS{1.0f};
    mat4 localBind{1.0f};
    mat4 inverseBind{1.0f};
    bool hasInverseBind = false;
};

// 骨骼姿势（本地TRS，每个节点一项）
struct SkeletonPose {
    std::vector<vec3> translations;
    std::vector<glm::quat> rotations;
    std::vector<vec3> scales;
};

// 节点动画通道：path 0=translation(vec4.xyz), 1=rotation(glm::quat xyzw), 2=scale(vec4.xyz)
struct AnimChannel {
    int node = -1;
    int path = 0;
    std::vector<float> times;
    std::vector<vec4> values;
};

// morph target权重动画通道（按目标名匹配，可跨同名的多个网格生效）
struct AnimMorphChannel {
    string targetName;
    std::vector<float> times;
    std::vector<float> weights;
};

struct AnimationClip {
    string name;
    float duration = 0.0f; // 秒
    bool loop = true;
    std::vector<AnimChannel> channels;
    std::vector<AnimMorphChannel> morphChannels;
};

class Skeleton {
public:
    std::vector<SkeletonNode> nodes;
    std::vector<mat4> globalBind;      // 绑定姿势节点全局矩阵
    std::vector<mat4> skinMatrices;    // 当前姿势：globalPose * inverseBind
    // 供顶点着色器使用的蒙皮行数据：每节点8个vec4（0..2 = 点变换矩阵3行，4..6 = 法线矩阵3行，其余填充0）
    std::vector<vec4> skinRows;
    bool valid = false;

    int FindNode(const string& name) const;
    // 计算绑定姿势全局矩阵，并初始化当前蒙皮矩阵/行数据为绑定姿势
    void FinalizeBind();

    void ResetPose(SkeletonPose& pose) const;
    static void BlendPose(const SkeletonPose& a, const SkeletonPose& b, float t, SkeletonPose& out);
    // 由本地姿势计算globalPose → skinMatrices → skinRows
    void Evaluate(const SkeletonPose& pose);
};

// 从动画剪辑采样节点姿势（先重置为绑定姿势，再叠加该剪辑的通道）
void SampleClipPose(const AnimationClip& clip, float time, const Skeleton& skeleton, SkeletonPose& outPose);
// 采样剪辑里的所有morph权重通道，写入outWeights（按目标名）
void SampleClipMorphs(const AnimationClip& clip, float time, std::unordered_map<string, float>& outWeights);
// 无内置动画剪辑时，根据骨骼命名合成 "Idle" 与 "Wave" 两个程序化循环剪辑（供蒙皮/混合演示）
void BuildProceduralClips(std::vector<AnimationClip>& outClips, const Skeleton& skeleton);

} // namespace Cubewright
