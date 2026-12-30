// src/resources/animation.cpp
// 骨骼/动画采样：关键帧插值（平移/缩放线性、旋转球面插值）、姿势混合、蒙皮矩阵计算与程序化演示剪辑。
#include "pch.h"
#include "resources/animation.h"
#include <cmath>
#include <algorithm>

namespace Cubewright {
namespace {

float SampleScalarKeys(const std::vector<float>& times, const std::vector<vec4>& values,
                       int component, float time, float fallback) {
    if (times.empty() || values.empty()) return fallback;
    if (time <= times.front()) return values.front()[component];
    if (time >= times.back()) return values.back()[component];
    size_t lo = 0, hi = times.size() - 1;
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) / 2;
        if (times[mid] <= time) lo = mid; else hi = mid;
    }
    const float t0 = times[lo], t1 = times[hi];
    const float a = (t1 > t0) ? (time - t0) / (t1 - t0) : 0.0f;
    return values[lo][component] * (1.0f - a) + values[hi][component] * a;
}

glm::quat SampleQuatKeys(const std::vector<float>& times, const std::vector<vec4>& values,
                    float time, const glm::quat& fallback) {
    if (times.empty() || values.empty()) return fallback;
    if (time <= times.front()) {
        const vec4& v = values.front();
        return glm::normalize(glm::quat(v.w, v.x, v.y, v.z));
    }
    if (time >= times.back()) {
        const vec4& v = values.back();
        return glm::normalize(glm::quat(v.w, v.x, v.y, v.z));
    }
    size_t lo = 0, hi = times.size() - 1;
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) / 2;
        if (times[mid] <= time) lo = mid; else hi = mid;
    }
    const float t0 = times[lo], t1 = times[hi];
    const float a = (t1 > t0) ? (time - t0) / (t1 - t0) : 0.0f;
    const vec4& va = values[lo];
    const vec4& vb = values[hi];
    glm::quat qa = glm::normalize(glm::quat(va.w, va.x, va.y, va.z));
    glm::quat qb = glm::normalize(glm::quat(vb.w, vb.x, vb.y, vb.z));
    return glm::normalize(glm::slerp(qa, qb, a));
}

float SampleWeights(const std::vector<float>& times, const std::vector<float>& weights, float time) {
    if (times.empty() || weights.empty()) return 0.0f;
    if (time <= times.front()) return weights.front();
    if (time >= times.back()) return weights.back();
    size_t lo = 0, hi = times.size() - 1;
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) / 2;
        if (times[mid] <= time) lo = mid; else hi = mid;
    }
    const float t0 = times[lo], t1 = times[hi];
    const float a = (t1 > t0) ? (time - t0) / (t1 - t0) : 0.0f;
    return weights[lo] * (1.0f - a) + weights[hi] * a;
}

} // namespace

int Skeleton::FindNode(const string& name) const {
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

void Skeleton::FinalizeBind() {
    const size_t n = nodes.size();
    globalBind.assign(n, mat4(1.0f));
    for (size_t i = 0; i < n; ++i) {
        const SkeletonNode& nd = nodes[i];
        const mat4 local = glm::translate(mat4(1.0f), nd.bindT)
                         * glm::mat4_cast(glm::normalize(nd.bindR))
                         * glm::scale(mat4(1.0f), nd.bindS);
        globalBind[i] = (nd.parent >= 0) ? globalBind[nd.parent] * local : local;
    }
    skinMatrices.assign(n, mat4(1.0f));
    skinRows.assign(n * 8, vec4(0.0f));
    bool anyBone = false;
    for (size_t i = 0; i < n; ++i) {
        // 绑定姿势下globalBind * inverseBind应为单位阵（局部蒙皮后仍保持原模型形状）
        if (nodes[i].hasInverseBind) {
            skinMatrices[i] = globalBind[i] * nodes[i].inverseBind;
            anyBone = true;
        }
        const mat4& M = skinMatrices[i];
        const glm::mat3 nm = glm::transpose(glm::inverse(glm::mat3(M)));
        vec4* r = &skinRows[i * 8];
        for (int k = 0; k < 3; ++k) {
            r[k] = vec4(M[0][k], M[1][k], M[2][k], M[3][k]);
            r[4 + k] = vec4(nm[0][k], nm[1][k], nm[2][k], 0.0f);
        }
        r[3] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
        r[7] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    valid = anyBone;
}

void Skeleton::ResetPose(SkeletonPose& pose) const {
    const size_t n = nodes.size();
    pose.translations.resize(n);
    pose.rotations.resize(n);
    pose.scales.resize(n);
    for (size_t i = 0; i < n; ++i) {
        pose.translations[i] = nodes[i].bindT;
        pose.rotations[i] = glm::normalize(nodes[i].bindR);
        pose.scales[i] = nodes[i].bindS;
    }
}

void Skeleton::BlendPose(const SkeletonPose& a, const SkeletonPose& b, float t, SkeletonPose& out) {
    const size_t n = std::min(a.translations.size(), b.translations.size());
    out.translations.resize(n);
    out.rotations.resize(n);
    out.scales.resize(n);
    t = std::clamp(t, 0.0f, 1.0f);
    for (size_t i = 0; i < n; ++i) {
        out.translations[i] = a.translations[i] * (1.0f - t) + b.translations[i] * t;
        out.rotations[i] = glm::normalize(glm::slerp(glm::normalize(a.rotations[i]), glm::normalize(b.rotations[i]), t));
        out.scales[i] = a.scales[i] * (1.0f - t) + b.scales[i] * t;
    }
}

void Skeleton::Evaluate(const SkeletonPose& pose) {
    const size_t n = nodes.size();
    if (globalBind.size() != n) globalBind.assign(n, mat4(1.0f));
    std::vector<mat4> global(n, mat4(1.0f));
    for (size_t i = 0; i < n; ++i) {
        const mat4 local = glm::translate(mat4(1.0f), pose.translations[i])
                         * glm::mat4_cast(glm::normalize(pose.rotations[i]))
                         * glm::scale(mat4(1.0f), pose.scales[i]);
        global[i] = (nodes[i].parent >= 0) ? global[nodes[i].parent] * local : local;
    }
    if (skinMatrices.size() != n) skinMatrices.assign(n, mat4(1.0f));
    if (skinRows.size() != n * 8) skinRows.assign(n * 8, vec4(0.0f));
    for (size_t i = 0; i < n; ++i) {
        skinMatrices[i] = nodes[i].hasInverseBind ? (global[i] * nodes[i].inverseBind) : mat4(1.0f);
        const mat4& M = skinMatrices[i];
        const glm::mat3 nm = glm::transpose(glm::inverse(glm::mat3(M)));
        vec4* r = &skinRows[i * 8];
        for (int k = 0; k < 3; ++k) {
            r[k] = vec4(M[0][k], M[1][k], M[2][k], M[3][k]);
            r[4 + k] = vec4(nm[0][k], nm[1][k], nm[2][k], 0.0f);
        }
        r[3] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
        r[7] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
    }
}

void SampleClipPose(const AnimationClip& clip, float time, const Skeleton& skeleton, SkeletonPose& outPose) {
    skeleton.ResetPose(outPose);
    for (const AnimChannel& ch : clip.channels) {
        if (ch.node < 0 || ch.node >= static_cast<int>(skeleton.nodes.size())) continue;
        switch (ch.path) {
            case 0:
                outPose.translations[ch.node] = vec3(
                    SampleScalarKeys(ch.times, ch.values, 0, time, skeleton.nodes[ch.node].bindT.x),
                    SampleScalarKeys(ch.times, ch.values, 1, time, skeleton.nodes[ch.node].bindT.y),
                    SampleScalarKeys(ch.times, ch.values, 2, time, skeleton.nodes[ch.node].bindT.z));
                break;
            case 1:
                outPose.rotations[ch.node] = SampleQuatKeys(ch.times, ch.values, time,
                                                           skeleton.nodes[ch.node].bindR);
                break;
            case 2:
                outPose.scales[ch.node] = vec3(
                    SampleScalarKeys(ch.times, ch.values, 0, time, skeleton.nodes[ch.node].bindS.x),
                    SampleScalarKeys(ch.times, ch.values, 1, time, skeleton.nodes[ch.node].bindS.y),
                    SampleScalarKeys(ch.times, ch.values, 2, time, skeleton.nodes[ch.node].bindS.z));
                break;
            default: break;
        }
    }
}

void SampleClipMorphs(const AnimationClip& clip, float time, std::unordered_map<string, float>& outWeights) {
    for (const AnimMorphChannel& ch : clip.morphChannels) {
        if (ch.targetName.empty()) continue;
        outWeights[ch.targetName] = std::max(0.0f, SampleWeights(ch.times, ch.weights, time));
    }
}

namespace {
// 程序化剪辑辅助：给节点追加一个旋转通道（worldAxis为绑定姿势下的世界空间旋转轴，
// 内部换算到该骨骼本地空间，避免不同绑定朝向下摆动轴失效）
void AddRotationChannel(AnimationClip& clip, const Skeleton& sk, int node, int fps, float duration,
                        const vec3& worldAxis, float amplitudeRad, float phase, float frequency) {
    if (node < 0 || amplitudeRad == 0.0f) return;
    AnimChannel ch;
    ch.node = node;
    ch.path = 1;
    const int samples = std::max(2, static_cast<int>(std::ceil(duration * fps)));
    ch.times.reserve(samples + 1);
    ch.values.reserve(samples + 1);
    // 计算“父全局旋转 * 本节点绑定旋转”的逆，把世界轴转换到本地旋转增量轴
    glm::quat parentGlobalQ(1.0f, 0.0f, 0.0f, 0.0f);
    const int parent = sk.nodes[node].parent;
    if (parent >= 0 && parent < static_cast<int>(sk.globalBind.size())) {
        parentGlobalQ = glm::normalize(glm::quat_cast(glm::mat3(sk.globalBind[parent])));
    }
    const glm::quat bindR = glm::normalize(sk.nodes[node].bindR);
    const glm::quat invBasis = glm::inverse(parentGlobalQ * bindR);
    const vec3 localAxis = glm::normalize(invBasis * worldAxis);
    for (int i = 0; i <= samples; ++i) {
        const float t = duration * static_cast<float>(i) / static_cast<float>(samples);
        const float ang = amplitudeRad * std::sin(2.0f * 3.14159265358979f * frequency * t + phase);
        const glm::quat q = bindR * glm::angleAxis(ang, localAxis);
        ch.times.push_back(t);
        ch.values.push_back(vec4(q.x, q.y, q.z, q.w));
    }
    clip.channels.push_back(std::move(ch));
}

int FindAnyNode(const Skeleton& sk, std::initializer_list<const char*> names) {
    for (const char* n : names) {
        const int idx = sk.FindNode(n);
        if (idx >= 0) return idx;
    }
    return -1;
}
} // namespace

void BuildProceduralClips(std::vector<AnimationClip>& outClips, const Skeleton& skeleton) {
    if (!skeleton.valid) return;
    // 识别人形/通用骨骼（兼容VRM/Blender英文命名与MMD日文命名）
    const int spine  = FindAnyNode(skeleton, {"Spine", "上半身", "上半身2"});
    const int chest  = FindAnyNode(skeleton, {"Chest", "上半身2", "上半身3"});
    const int neck   = FindAnyNode(skeleton, {"Neck", "首"});
    const int head   = FindAnyNode(skeleton, {"Head", "頭"});
    const int armR   = FindAnyNode(skeleton, {"Upper Arm.R", "UpperArm.R", "右腕"});
    const int foreR  = FindAnyNode(skeleton, {"Lower Arm.R", "LowerArm.R", "右ひじ"});
    const int handR  = FindAnyNode(skeleton, {"Hand.R", "右手首"});
    const int armL   = FindAnyNode(skeleton, {"Upper Arm.L", "UpperArm.L", "左腕"});
    const int foreL  = FindAnyNode(skeleton, {"Lower Arm.L", "LowerArm.L", "左ひじ"});
    const int tail1  = FindAnyNode(skeleton, {"Twintail_L", "Twintail_R", "Tail", "髪"});
    const int tail2  = FindAnyNode(skeleton, {"Twintail_R", "Tail.001", "后髪"});
    const int skirt  = FindAnyNode(skeleton, {"Skirt_front", "スカート", "前摆"});

    if (head < 0 && spine < 0 && armR < 0 && armL < 0) return;

    const int fps = 24;

    // Idle：轻微呼吸+头部/发梢摆动
    {
        AnimationClip clip;
        clip.name = "Idle";
        clip.duration = 2.6f;
        clip.loop = true;
        if (spine >= 0) AddRotationChannel(clip, skeleton, spine, fps, clip.duration, vec3(1, 0, 0), 0.022f, 0.0f, 0.3846f);
        if (chest >= 0) AddRotationChannel(clip, skeleton, chest, fps, clip.duration, vec3(1, 0, 0), 0.028f, 0.5f, 0.3846f);
        if (head >= 0) {
            AddRotationChannel(clip, skeleton, head, fps, clip.duration, vec3(0, 1, 0), 0.065f, 0.0f, 0.1923f);
            AddRotationChannel(clip, skeleton, head, fps, clip.duration, vec3(0, 0, 1), 0.030f, 1.1f, 0.1923f);
        }
        if (tail1 >= 0) AddRotationChannel(clip, skeleton, tail1, fps, clip.duration, vec3(0, 0, 1), 0.075f, 0.0f, 0.5769f);
        if (tail2 >= 0) AddRotationChannel(clip, skeleton, tail2, fps, clip.duration, vec3(0, 0, 1), 0.060f, 1.2f, 0.5769f);
        if (skirt >= 0) AddRotationChannel(clip, skeleton, skirt, fps, clip.duration, vec3(1, 0, 0), 0.020f, 0.8f, 0.3846f);
        outClips.push_back(std::move(clip));
    }
    // Wave：抬手挥手+身体微侧倾（用于验证骨骼动画交叉淡入淡出混合）
    {
        AnimationClip clip;
        clip.name = "Wave";
        clip.duration = 2.2f;
        clip.loop = true;
        if (spine >= 0) AddRotationChannel(clip, skeleton, spine, fps, clip.duration, vec3(0, 0, 1), 0.055f, 0.0f, 0.2273f);
        if (chest >= 0) AddRotationChannel(clip, skeleton, chest, fps, clip.duration, vec3(0, 0, 1), 0.035f, 0.4f, 0.2273f);
        if (head >= 0) AddRotationChannel(clip, skeleton, head, fps, clip.duration, vec3(0, 0, 1), 0.085f, 0.3f, 0.2273f);
        if (armR >= 0) {
            // 抬起右臂到侧上方（绕世界深度轴旋转），并叠加热烈左右挥动
            AddRotationChannel(clip, skeleton, armR, fps, clip.duration, vec3(0, 0, 1), -1.15f, 0.0f, 0.0f);
            AddRotationChannel(clip, skeleton, armR, fps, clip.duration, vec3(0, 1, 0), 0.30f, 0.0f, 1.1364f);
        }
        if (foreR >= 0) {
            AddRotationChannel(clip, skeleton, foreR, fps, clip.duration, vec3(0, 0, 1), -0.65f, 0.0f, 0.0f);
            AddRotationChannel(clip, skeleton, foreR, fps, clip.duration, vec3(0, 1, 0), 0.45f, 0.0f, 1.8182f);
        }
        if (handR >= 0) AddRotationChannel(clip, skeleton, handR, fps, clip.duration, vec3(0, 1, 0), 0.35f, 0.4f, 1.8182f);
        if (armL >= 0) AddRotationChannel(clip, skeleton, armL, fps, clip.duration, vec3(0, 0, 1), 0.10f, 0.0f, 0.0f);
        if (tail1 >= 0) AddRotationChannel(clip, skeleton, tail1, fps, clip.duration, vec3(0, 0, 1), 0.11f, 0.0f, 0.4545f);
        outClips.push_back(std::move(clip));
    }
}

} // namespace Cubewright
