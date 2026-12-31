// src/resources/retarget.cpp
// 外部人形动画重定向与烘焙：读取resources/animations/ 下的映射表与动画集清单，
// 用Assimp采样源动画的逐帧世界姿势，再按人形槽位映射到目标骨架并烘焙为原生AnimationClip。
//
// 算法（针对源/目标绑定姿势不同的通用做法）：
//   源参考姿势 = 参考剪辑（Idle_relaxed）第0帧（源GLB的节点默认变换就是该剪辑首帧，不能当绑定姿势）
//   目标参考姿势 = 目标骨架绑定姿势，但把双臂按源参考姿势的手臂方向绕世界Z轴旋转到自然下垂
//   对每个映射骨骼：Δworld(t) = R_src(t) * R_srcRef^-1
//                   W_target(t) = Δworld(t) * R_targetRef
//                   本地旋转 = W_parent(t)^-1 * W_target(t)
//   骨盆位移：以目标/源髋高比例缩放源骨盆位移；in_place时去掉世界Z（前方）位移，只保留弹跳/左右摆
// 输出只含目标骨架已映射骨骼的旋转关键帧+骨盆平移关键帧；未映射骨骼（尾巴/猫耳/裙摆/双马尾等）
// 不写通道，采样时自动保持绑定姿势并跟随父骨骼运动。
#include "pch.h"
#include "resources/retarget.h"
#include "utils/paths.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <functional>
#include <numeric>
#include <sstream>
#include <unordered_set>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::Retarget {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

std::string JoinPath(const std::string& dir, const std::string& file) {
    if (dir.empty()) return file;
    const char last = dir.back();
    return (last == '/' || last == '\\') ? (dir + file) : (dir + "/" + file);
}

bool ReadTextFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size <= 0) return false;
    out.resize(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    f.read(out.data(), size);
    return static_cast<bool>(f) || f.eof();
}

glm::quat NormalizeQuat(const glm::quat& q) {
    const float n = glm::dot(q, q);
    return n > 1e-12f ? q / std::sqrt(n) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

glm::quat QuatFromAi(const aiQuaternion& q) {
    return NormalizeQuat(glm::quat(q.w, q.x, q.y, q.z));
}

glm::vec3 MatrixPos(const glm::mat4& m) { return glm::vec3(m[3]); }

// ---------- 源动画（单个GLB/FBX内含源骨架+一个动画剪辑） ----------
struct SourceClipData {
    struct Node {
        std::string name;
        int parent = -1;
        glm::vec3 t{0.0f};
        glm::quat r{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 s{1.0f};
    };
    struct Channel {
        int node = -1;
        int path = -1; // 0=translation 1=rotation 2=scale
        std::vector<float> times;
        std::vector<glm::vec3> v;
        std::vector<glm::quat> q;
    };
    std::vector<Node> nodes;
    std::unordered_map<std::string, int> byName;
    std::vector<Channel> channels;
    float duration = 0.0f;

    bool Load(const std::string& path) {
        nodes.clear();
        byName.clear();
        channels.clear();
        duration = 0.0f;

        Assimp::Importer importer;
        const aiScene* project = importer.ReadFile(path, aiProcess_ValidateDataStructure);
        if (!project || !project->mRootNode || project->mNumAnimations == 0) return false;

        std::function<void(aiNode*, int)> addNode = [&](aiNode* node, int parent) {
            const int idx = static_cast<int>(nodes.size());
            Node n;
            n.name = node->mName.C_Str();
            n.parent = parent;
            aiVector3D scaling(1.0f, 1.0f, 1.0f), position(0.0f, 0.0f, 0.0f);
            aiQuaternion rotation;
            node->mTransformation.Decompose(scaling, rotation, position);
            n.t = glm::vec3(position.x, position.y, position.z);
            n.r = QuatFromAi(rotation);
            n.s = glm::vec3(scaling.x, scaling.y, scaling.z);
            nodes.push_back(n);
            if (byName.find(n.name) == byName.end()) byName.emplace(n.name, idx);
            for (unsigned i = 0; i < node->mNumChildren; ++i) addNode(node->mChildren[i], idx);
        };
        addNode(project->mRootNode, -1);

        const aiAnimation* anim = project->mAnimations[0];
        if (!anim) return false;
        const double ticks = (anim->mTicksPerSecond > 1e-6) ? anim->mTicksPerSecond : 30.0;
        duration = static_cast<float>(anim->mDuration / ticks);
        if (!(duration > 1e-4f) || !std::isfinite(duration)) return false;

        for (unsigned ci = 0; ci < anim->mNumChannels; ++ci) {
            const aiNodeAnim* na = anim->mChannels[ci];
            if (!na) continue;
            auto it = byName.find(na->mNodeName.C_Str());
            if (it == byName.end()) continue;
            const int node = it->second;

            if (na->mNumPositionKeys > 0) {
                Channel ch;
                ch.node = node;
                ch.path = 0;
                ch.times.reserve(na->mNumPositionKeys);
                ch.v.reserve(na->mNumPositionKeys);
                for (unsigned k = 0; k < na->mNumPositionKeys; ++k) {
                    const aiVectorKey& key = na->mPositionKeys[k];
                    ch.times.push_back(static_cast<float>(key.mTime / ticks));
                    ch.v.emplace_back(key.mValue.x, key.mValue.y, key.mValue.z);
                }
                channels.push_back(std::move(ch));
            }
            if (na->mNumRotationKeys > 0) {
                Channel ch;
                ch.node = node;
                ch.path = 1;
                ch.times.reserve(na->mNumRotationKeys);
                ch.q.reserve(na->mNumRotationKeys);
                for (unsigned k = 0; k < na->mNumRotationKeys; ++k) {
                    const aiQuatKey& key = na->mRotationKeys[k];
                    glm::quat q = QuatFromAi(key.mValue);
                    // 保证相邻关键帧在四元数同一半球，避免插值绕远路
                    if (!ch.q.empty() && glm::dot(q, ch.q.back()) < 0.0f) q = -q;
                    ch.times.push_back(static_cast<float>(key.mTime / ticks));
                    ch.q.push_back(q);
                }
                channels.push_back(std::move(ch));
            }
            if (na->mNumScalingKeys > 0) {
                Channel ch;
                ch.node = node;
                ch.path = 2;
                ch.times.reserve(na->mNumScalingKeys);
                ch.v.reserve(na->mNumScalingKeys);
                for (unsigned k = 0; k < na->mNumScalingKeys; ++k) {
                    const aiVectorKey& key = na->mScalingKeys[k];
                    ch.times.push_back(static_cast<float>(key.mTime / ticks));
                    ch.v.emplace_back(key.mValue.x, key.mValue.y, key.mValue.z);
                }
                channels.push_back(std::move(ch));
            }
        }
        return true;
    }

    // 计算t时刻所有源节点的世界矩阵与世界旋转四元数（节点按前序存放，父索引一定小于子索引）。
    // 旋转单独用本地四元数累乘得到，不经过矩阵分解：骨骼可能带非单位缩放（如VRoid的10倍骨长缩放），
    // 从缩放后的矩阵里quat_cast会得到错误的旋转。
    bool SampleWorld(float t, std::vector<glm::mat4>& world,
                     std::vector<glm::quat>* worldRot = nullptr) const {
        const size_t n = nodes.size();
        if (n == 0) return false;
        std::vector<glm::vec3> lt(n), ls(n);
        std::vector<glm::quat> lr(n);
        for (size_t i = 0; i < n; ++i) {
            lt[i] = nodes[i].t;
            lr[i] = nodes[i].r;
            ls[i] = nodes[i].s;
        }
        for (const Channel& ch : channels) {
            if (ch.node < 0 || ch.node >= static_cast<int>(n) || ch.times.empty()) continue;
            const auto& ts = ch.times;
            float a = 0.0f;
            size_t lo = 0, hi = 0;
            bool clamp = false;
            if (t <= ts.front()) {
                lo = hi = 0;
                clamp = true;
            } else if (t >= ts.back()) {
                lo = hi = ts.size() - 1;
                clamp = true;
            } else {
                const auto it = std::upper_bound(ts.begin(), ts.end(), t);
                hi = static_cast<size_t>(it - ts.begin());
                lo = hi - 1;
                const float span = ts[hi] - ts[lo];
                a = span > 1e-9f ? (t - ts[lo]) / span : 0.0f;
            }
            if (ch.path == 1) {
                const glm::quat q = clamp ? ch.q[lo]
                                          : glm::slerp(ch.q[lo], ch.q[hi], a);
                lr[ch.node] = NormalizeQuat(q);
            } else {
                const glm::vec3 v = clamp ? ch.v[lo] : (ch.v[lo] * (1.0f - a) + ch.v[hi] * a);
                if (ch.path == 0) lt[ch.node] = v;
                else ls[ch.node] = v;
            }
        }
        world.resize(n);
        if (worldRot) worldRot->resize(n);
        for (size_t i = 0; i < n; ++i) {
            const glm::mat4 local = glm::translate(glm::mat4(1.0f), lt[i]) *
                                    glm::mat4_cast(lr[i]) *
                                    glm::scale(glm::mat4(1.0f), ls[i]);
            const int p = nodes[i].parent;
            world[i] = (p >= 0) ? (world[p] * local) : local;
            if (worldRot) {
                const glm::quat parentR = (p >= 0) ? (*worldRot)[p] : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                (*worldRot)[i] = NormalizeQuat(parentR * NormalizeQuat(lr[i]));
            }
        }
        return true;
    }
};

struct SlotDef {
    std::string slot;
    std::string src;
    std::string tgt;
};

struct ClipEntry {
    std::string name;
    std::string file;
    bool loop = true;
};

float WrapPi(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

// ============================================================================
// 通用目标人形骨架识别（不依赖逐角色配置）
//   1) 名称规范化+常见引擎/软件命名约定别名表（Mixamo / VRoid / VRM / UE / Unity / Blender等）
//   2) 若名称缺失（自定义命名），按绑定姿势的层级与几何位置（髋-脊柱-四肢链、左右对称）推断
// 返回与slotNames等长的节点索引数组（未识别为 -1）。
// ============================================================================
struct ParsedBoneName {
    std::string base; // 去掉前缀与左右标记后的规范化名称
    int side = 0;     // +1=左, -1=右, 0=未知
};

ParsedBoneName ParseBoneName(const std::string& raw) {
    std::string norm;
    norm.reserve(raw.size() + 8);
    char prev = 0;
    for (char c : raw) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalpha(uc)) {
            // 驼峰拆分：LeftUpLeg -> left up leg
            if (std::isupper(uc) && std::islower(static_cast<unsigned char>(prev))) norm.push_back(' ');
            norm.push_back(static_cast<char>(std::tolower(uc)));
        } else if (std::isdigit(uc)) {
            norm.push_back(static_cast<char>(uc));
        } else {
            norm.push_back(' ');
        }
        prev = c;
    }
    std::istringstream iss(norm);
    std::vector<std::string> tokens;
    std::string t;
    while (iss >> t) tokens.push_back(std::move(t));

    static const std::unordered_set<std::string> kPrefixes = {
        "mixamorig", "armature", "rig", "bip", "bip01", "bip001",
        "j", "c", "def", "org", "mch", "d", "skel", "skeleton"
    };
    ParsedBoneName out;
    for (const std::string& tok : tokens) {
        if (tok == "left" || tok == "l" || tok == "lf" || tok == "左") { out.side = 1; continue; }
        if (tok == "right" || tok == "r" || tok == "rt" || tok == "右") { out.side = -1; continue; }
        if (kPrefixes.count(tok)) continue;
        out.base += tok;
    }
    // 规范化末尾编号：spine01 -> spine1，spine0 -> spine
    size_t digitStart = out.base.size();
    while (digitStart > 0 && std::isdigit(static_cast<unsigned char>(out.base[digitStart - 1]))) --digitStart;
    if (digitStart < out.base.size()) {
        const std::string digits = out.base.substr(digitStart);
        const size_t nz = digits.find_first_not_of('0');
        out.base.resize(digitStart);
        if (nz != std::string::npos) out.base += digits.substr(nz);
    }
    return out;
}

struct BoneAlias {
    const char* alias;
    const char* slotBase; // 对称槽位不带 .L/.R后缀
};

const BoneAlias* FindBoneAlias(const std::string& base) {
    static const BoneAlias kAliases[] = {
        {"hips", "Hips"}, {"hip", "Hips"}, {"pelvis", "Hips"},
        {"spine", "Spine"}, {"spine1", "Spine"}, {"waist", "Spine"}, {"abdomen", "Spine"}, {"lowerback", "Spine"},
        {"chest", "Chest"}, {"spine2", "Chest"}, {"spine3", "Chest"}, {"upperchest", "Chest"},
        {"torso", "Chest"}, {"ribcage", "Chest"},
        {"neck", "Neck"}, {"neck1", "Neck"},
        {"head", "Head"}, {"skull", "Head"},
        {"shoulder", "Shoulder"}, {"clavicle", "Shoulder"}, {"collarbone", "Shoulder"},
        {"upperarm", "UpperArm"}, {"arm", "UpperArm"}, {"uparm", "UpperArm"},
        {"lowerarm", "LowerArm"}, {"forearm", "LowerArm"}, {"loarm", "LowerArm"}, {"elbow", "LowerArm"},
        {"hand", "Hand"}, {"wrist", "Hand"}, {"palm", "Hand"},
        {"upperleg", "UpperLeg"}, {"thigh", "UpperLeg"}, {"upleg", "UpperLeg"}, {"legupper", "UpperLeg"},
        {"lowerleg", "LowerLeg"}, {"calf", "LowerLeg"}, {"shin", "LowerLeg"},
        {"leg", "LowerLeg"}, {"lowleg", "LowerLeg"}, {"knee", "LowerLeg"},
        {"foot", "Foot"}, {"ankle", "Foot"},
        {"toe", "Toe"}, {"toes", "Toe"}, {"toebase", "Toe"}, {"ball", "Toe"}, {"toeend", "Toe"},
    };
    for (const BoneAlias& a : kAliases) {
        if (base == a.alias) return &a;
    }
    return nullptr;
}

bool IsSymmetricSlotBase(const std::string& base) {
    static const char* kSymmetric[] = {
        "Shoulder", "UpperArm", "LowerArm", "Hand", "UpperLeg", "LowerLeg", "Foot", "Toe"
    };
    for (const char* s : kSymmetric) {
        if (base == s) return true;
    }
    return false;
}

// 若名称/层级推断无法给出全部基础槽位则返回false
bool AutoMapHumanoidTarget(const Skeleton& target,
                           const std::vector<std::string>& slotNames,
                           std::vector<int>& out) {
    const int n = static_cast<int>(target.nodes.size());
    const int S = static_cast<int>(slotNames.size());
    out.assign(S, -1);
    if (n == 0 || static_cast<int>(target.globalBind.size()) != n || S == 0) return false;

    auto slotIdx = [&](const std::string& name) -> int {
        for (int i = 0; i < S; ++i) if (slotNames[i] == name) return i;
        return -1;
    };
    std::vector<glm::vec3> pos(n);
    for (int i = 0; i < n; ++i) pos[i] = MatrixPos(target.globalBind[i]);

    // 节点匹配顺序：优先参与蒙皮的骨骼节点（避免同名网格节点抢占，如Mia的Head）
    std::vector<int> order;
    order.reserve(n);
    for (int i = 0; i < n; ++i) if (target.nodes[i].hasInverseBind) order.push_back(i);
    for (int i = 0; i < n; ++i) if (!target.nodes[i].hasInverseBind) order.push_back(i);

    // ---------- 阶段1：名称别名匹配 ----------
    struct PendingSide { int node; int slotL; };
    std::vector<PendingSide> pending;
    std::vector<int> namedSide(n, 0);
    for (int i : order) {
        const ParsedBoneName pn = ParseBoneName(target.nodes[i].name);
        if (pn.base.empty()) continue;
        const BoneAlias* al = FindBoneAlias(pn.base);
        if (!al) continue;
        const std::string base = al->slotBase;
        if (!IsSymmetricSlotBase(base)) {
            const int si = slotIdx(base);
            if (si >= 0 && out[si] < 0) out[si] = i;
        } else if (pn.side != 0) {
            const int si = slotIdx(base + (pn.side > 0 ? ".L" : ".R"));
            if (si >= 0 && out[si] < 0) { out[si] = i; namedSide[i] = pn.side; }
        } else {
            const int siL = slotIdx(base + ".L");
            const int siR = slotIdx(base + ".R");
            if (siL >= 0 && siR >= 0 && out[siL] < 0 && out[siR] < 0) pending.push_back({i, siL});
        }
    }

    // 以已命名的左右骨骼对校准角色左方向（兼容模型朝向旋转）
    glm::vec3 leftAccum(0.0f);
    int leftPairs = 0;
    for (int s = 0; s < S; ++s) {
        if (slotNames[s].size() < 3 || slotNames[s].compare(slotNames[s].size() - 2, 2, ".L") != 0) continue;
        const int sr = slotIdx(slotNames[s].substr(0, slotNames[s].size() - 2) + ".R");
        if (sr < 0) continue;
        const int nl = out[s], nr = out[sr];
        if (nl >= 0 && nr >= 0 && namedSide[nl] > 0 && namedSide[nr] < 0) {
            leftAccum += pos[nl] - pos[nr];
            ++leftPairs;
        }
    }
    glm::vec3 leftDir(1.0f, 0.0f, 0.0f);
    if (leftPairs > 0 && glm::length(leftAccum) > 1e-5f) leftDir = glm::normalize(leftAccum);

    // 没有左右标记的同名骨骼：按位于中线哪一侧判断左右
    if (!pending.empty()) {
        const int hipsIdx0 = slotIdx("Hips");
        const glm::vec3 center = (hipsIdx0 >= 0 && out[hipsIdx0] >= 0) ? pos[out[hipsIdx0]] : glm::vec3(0.0f);
        for (const PendingSide& p : pending) {
            const int siR = slotIdx(slotNames[p.slotL].substr(0, slotNames[p.slotL].size() - 2) + ".R");
            if (siR < 0 || out[p.slotL] >= 0 || out[siR] >= 0) continue;
            const float lat = glm::dot(pos[p.node] - center, leftDir);
            out[lat >= 0.0f ? p.slotL : siR] = p.node;
        }
    }

    static const char* kEssential[] = {
        "Hips", "Spine", "Chest", "Neck", "Head",
        "UpperArm.L", "UpperArm.R", "LowerArm.L", "LowerArm.R", "Hand.L", "Hand.R",
        "UpperLeg.L", "UpperLeg.R", "LowerLeg.L", "LowerLeg.R", "Foot.L", "Foot.R"
    };
    auto essentialsPresent = [&]() {
        for (const char* name : kEssential) {
            const int si = slotIdx(name);
            if (si < 0 || out[si] < 0) return false;
        }
        return true;
    };
    if (essentialsPresent()) return true;

    // ---------- 阶段2：层级+几何结构推断（补全名称无法识别的槽位） ----------
    int ibCount = 0;
    for (int i = 0; i < n; ++i) if (target.nodes[i].hasInverseBind) ++ibCount;
    std::vector<char> isCand(n, 0);
    for (int i = 0; i < n; ++i) isCand[i] = (ibCount >= 8) ? (target.nodes[i].hasInverseBind ? 1 : 0) : 1;

    std::vector<int> bparent(n, -1);
    std::vector<std::vector<int>> children(n);
    for (int i = 0; i < n; ++i) {
        if (!isCand[i]) continue;
        int p = target.nodes[i].parent;
        while (p >= 0 && !isCand[p]) p = target.nodes[p].parent;
        if (p >= 0) { bparent[i] = p; children[p].push_back(i); }
    }

    std::vector<int> subCount(n, 0);
    std::vector<float> subMinY(n, 0.0f), subMaxY(n, 0.0f), subMinLat(n, 0.0f), subMaxLat(n, 0.0f);
    auto dfs = [&](auto&& self, int u) -> void {
        subCount[u] = 1;
        subMinY[u] = subMaxY[u] = pos[u].y;
        const float lat = glm::dot(pos[u], leftDir);
        subMinLat[u] = subMaxLat[u] = lat;
        for (int v : children[u]) {
            self(self, v);
            subCount[u] += subCount[v];
            subMinY[u] = std::min(subMinY[u], subMinY[v]);
            subMaxY[u] = std::max(subMaxY[u], subMaxY[v]);
            subMinLat[u] = std::min(subMinLat[u], subMinLat[v]);
            subMaxLat[u] = std::max(subMaxLat[u], subMaxLat[v]);
        }
    };
    for (int i = 0; i < n; ++i) if (isCand[i] && bparent[i] < 0) dfs(dfs, i);

    auto isAncestor = [&](int anc, int node) -> bool {
        if (anc < 0 || node < 0) return false;
        int cur = node;
        for (int guard = 0; cur >= 0 && guard < n; ++guard, cur = target.nodes[cur].parent) {
            if (cur == anc) return true;
        }
        return false;
    };
    auto assignSlot = [&](const std::string& name, int node) {
        const int si = slotIdx(name);
        if (si >= 0 && out[si] < 0 && node >= 0) out[si] = node;
    };

    const int hipsIdx = slotIdx("Hips");
    int hipsNode = hipsIdx >= 0 ? out[hipsIdx] : -1;
    if (hipsNode < 0) {
        // 髋部 = 子树包含蒙皮骨骼最多的根节点
        int best = -1, bestCount = -1;
        float bestY = -1e30f;
        for (int i = 0; i < n; ++i) {
            if (!isCand[i] || bparent[i] >= 0) continue;
            if (subCount[i] > bestCount || (subCount[i] == bestCount && pos[i].y > bestY)) {
                best = i; bestCount = subCount[i]; bestY = pos[i].y;
            }
        }
        if (best < 0) {
            for (int i = 0; i < n; ++i) {
                if (isCand[i] && subCount[i] > bestCount) { best = i; bestCount = subCount[i]; }
            }
        }
        if (best < 0) return false;
        hipsNode = best;
        assignSlot("Hips", best);
    }
    if (hipsNode < 0 || children[hipsNode].empty()) return false;

    const int spineIdx = slotIdx("Spine"), chestIdx = slotIdx("Chest");
    const int neckIdx = slotIdx("Neck"), headIdx = slotIdx("Head");

    // 双腿：从髋部子节点中选择子树最低（脚部位置）且在左右两侧对称的两个分支
    const float bodyHeight = std::max(subMaxY[hipsNode] - subMinY[hipsNode], 1e-4f);
    struct LegPick { int child; float lat; float minY; };
    std::vector<LegPick> legPicks;
    for (int c : children[hipsNode]) {
        if (isAncestor(c, out[spineIdx]) || isAncestor(c, out[chestIdx]) ||
            isAncestor(c, out[neckIdx]) || isAncestor(c, out[headIdx])) continue;
        legPicks.push_back({c, glm::dot(pos[c] - pos[hipsNode], leftDir), subMinY[c]});
    }
    // 优先选择子树能到达身体底部18%高度的分支（腿/脚），否则按最低点排序
    std::vector<LegPick> lowPicks;
    for (const LegPick& p : legPicks) {
        if (p.minY <= subMinY[hipsNode] + 0.18f * bodyHeight) lowPicks.push_back(p);
    }
    std::vector<LegPick>& pool = lowPicks.size() >= 2 ? lowPicks : legPicks;
    std::sort(pool.begin(), pool.end(), [](const LegPick& a, const LegPick& b) {
        if (std::fabs(a.lat) != std::fabs(b.lat)) return std::fabs(a.lat) > std::fabs(b.lat);
        return a.minY < b.minY;
    });
    int legL = -1, legR = -1;
    for (const LegPick& p : pool) {
        if (p.lat >= 0.0f && legL < 0) legL = p.child;
        else if (p.lat < 0.0f && legR < 0) legR = p.child;
        if (legL >= 0 && legR >= 0) break;
    }
    if (legL < 0) { for (const LegPick& p : pool) if (p.child != legR) { legL = p.child; break; } }
    if (legR < 0) { for (const LegPick& p : pool) if (p.child != legL) { legR = p.child; break; } }

    auto followLowest = [&](int start) {
        std::vector<int> chain{start};
        int cur = start;
        for (int guard = 0; guard < 10; ++guard) {
            int next = -1;
            float bestMin = 1e30f;
            for (int v : children[cur]) {
                if (subMinY[v] < bestMin) { bestMin = subMinY[v]; next = v; }
            }
            if (next < 0) break;
            chain.push_back(next);
            cur = next;
        }
        return chain;
    };
    auto assignLeg = [&](int start, const char* suffix) {
        if (start < 0) return;
        const std::vector<int> chain = followLowest(start);
        static const char* kNames[] = {"UpperLeg", "LowerLeg", "Foot", "Toe"};
        const int count = std::min(static_cast<int>(chain.size()), 4);
        for (int k = 0; k < count; ++k) assignSlot(std::string(kNames[k]) + suffix, chain[k]);
    };
    assignLeg(legL, ".L");
    assignLeg(legR, ".R");

    // 脊柱链：髋部子节点中除双腿外最高分支；自下而上依次Spine/Chest/Neck/Head
    int spineStart = -1;
    float bestTop = -1e30f;
    for (int c : children[hipsNode]) {
        if (c == legL || c == legR) continue;
        if (isAncestor(c, legL) || isAncestor(c, legR)) continue;
        if (subMaxY[c] > bestTop) { bestTop = subMaxY[c]; spineStart = c; }
    }
    if (spineStart >= 0) {
        std::vector<int> chain{spineStart};
        int cur = spineStart;
        for (int guard = 0; guard < 10; ++guard) {
            // 取高度最高的分支继续向上；若最高与次高分支高度接近（例如到达头部后
            // 的双耳/发束等附属分支），说明已到躯干链末端，停止延伸
            int next = -1;
            float bestY = -1e30f, secondY = -1e30f;
            int count = 0;
            for (int v : children[cur]) {
                if (isAncestor(v, legL) || isAncestor(v, legR)) continue;
                ++count;
                const float y = subMaxY[v];
                if (y > bestY) { secondY = bestY; bestY = y; next = v; }
                else if (y > secondY) { secondY = y; }
            }
            if (next < 0) break;
            if (count > 1 && secondY > -1e29f && bestY - secondY < 0.08f * bodyHeight) break;
            chain.push_back(next);
            cur = next;
        }
        const int m = static_cast<int>(chain.size());
        assignSlot("Spine", chain[0]);
        assignSlot("Head", chain[m - 1]);
        if (m >= 3) assignSlot("Neck", chain[m - 2]);
        if (m >= 4) assignSlot("Chest", chain[m - 3]);
        else if (m == 3) assignSlot("Chest", chain[1]);
    }

    // 双臂：胸部子节点中除颈/头/脊柱外，横向伸展最远的左右两条链
    int chestNode = chestIdx >= 0 ? out[chestIdx] : -1;
    if (chestNode < 0 && spineIdx >= 0) chestNode = out[spineIdx];
    if (chestNode >= 0) {
        struct ArmPick { int child; float lat; float ext; };
        std::vector<ArmPick> armPicks;
        for (int c : children[chestNode]) {
            if (isAncestor(c, out[neckIdx]) || isAncestor(c, out[headIdx]) || isAncestor(c, out[spineIdx])) continue;
            const float lat = glm::dot(pos[c] - pos[chestNode], leftDir);
            const float centerLat = glm::dot(pos[chestNode], leftDir);
            const float ext = std::max(std::fabs(subMinLat[c] - centerLat), std::fabs(subMaxLat[c] - centerLat));
            armPicks.push_back({c, lat, ext});
        }
        std::sort(armPicks.begin(), armPicks.end(), [](const ArmPick& a, const ArmPick& b) { return a.ext > b.ext; });
        int armL = -1, armR = -1;
        for (const ArmPick& p : armPicks) {
            if (p.lat >= 0.0f && armL < 0) armL = p.child;
            else if (p.lat < 0.0f && armR < 0) armR = p.child;
            if (armL >= 0 && armR >= 0) break;
        }
        if (armL < 0 && armR < 0 && !armPicks.empty()) armL = armPicks[0].child;
        auto followArm = [&](int start) {
            std::vector<int> chain{start};
            int cur = start;
            const float centerLat = glm::dot(pos[chestNode], leftDir);
            auto extOf = [&](int v) {
                return std::max(std::fabs(subMinLat[v] - centerLat), std::fabs(subMaxLat[v] - centerLat));
            };
            const float span = std::max(extOf(start), 1e-4f);
            for (int guard = 0; guard < 10; ++guard) {
                // 取横向伸展最大的分支；若多个分支伸展接近（如手掌分出的手指），
                // 说明已到手臂链末端，不再继续
                int next = -1;
                float bestExt = -1e30f, secondExt = -1e30f;
                int count = 0;
                for (int v : children[cur]) {
                    ++count;
                    const float ext = extOf(v);
                    if (ext > bestExt) { secondExt = bestExt; bestExt = ext; next = v; }
                    else if (ext > secondExt) { secondExt = ext; }
                }
                if (next < 0) break;
                if (count > 1 && secondExt > -1e29f && bestExt - secondExt < 0.12f * span) break;
                chain.push_back(next);
                cur = next;
            }
            return chain;
        };
        auto assignArm = [&](int start, const char* suffix) {
            if (start < 0) return;
            const std::vector<int> chain = followArm(start);
            const int m = static_cast<int>(chain.size());
            if (m >= 1) assignSlot(std::string("Hand") + suffix, chain[m - 1]);
            if (m >= 2) assignSlot(std::string("LowerArm") + suffix, chain[m - 2]);
            if (m >= 3) assignSlot(std::string("UpperArm") + suffix, chain[m - 3]);
            if (m >= 4) assignSlot(std::string("Shoulder") + suffix, chain[m - 4]);
        };
        assignArm(armL, ".L");
        assignArm(armR, ".R");
    }

    return essentialsPresent();
}

} // namespace

bool BuildClipsFromManifest(const Skeleton& target, const std::string& manifestPath,
                            std::vector<AnimationClip>& outClips) {
    // 清单所在目录作为剪辑/参考剪辑的相对根；映射表优先用清单目录或上级目录的
    // humanoid_map.json（便于场景局部动画自包含映射），否则回退全局资源目录。
    const std::string clipDir = std::filesystem::path(manifestPath).parent_path().generic_string();
    const std::string animRoot = Paths::ResourcePath("animations/");
    std::string mapPath;

    // ---------- 1. 读取动画集清单 ----------
    std::string manifestText;
    if (!ReadTextFile(manifestPath, manifestText)) return false; // 没有配置：静默回退程序化剪辑
    std::string sourceRig, targetRig, refFile;
    int fps = 30;
    bool inPlace = true;
    std::vector<ClipEntry> entries;
    try {
        const json j = json::parse(manifestText);
        sourceRig = j.value("source", "");
        targetRig = j.value("target", "vroid");
        refFile = j.value("reference_clip", "");
        fps = std::clamp(j.value("fps", 30), 1, 120);
        inPlace = j.value("in_place", true);
        if (j.contains("clips") && j["clips"].is_array()) {
            for (const auto& c : j["clips"]) {
                ClipEntry e;
                e.name = c.value("name", "");
                e.file = c.value("file", "");
                e.loop = c.value("loop", true);
                if (!e.name.empty() && !e.file.empty()) entries.push_back(std::move(e));
            }
        }
        if (j.contains("map") && j["map"].is_string()) {
            const std::string m = j["map"].get<std::string>();
            const std::string cand = JoinPath(clipDir, m);
            if (std::filesystem::exists(std::filesystem::path(cand))) mapPath = cand;
        }
    } catch (...) {
        return false;
    }
    if (sourceRig.empty() || targetRig.empty() || refFile.empty() || entries.empty()) return false;

    if (mapPath.empty()) {
        const std::string parentDir = std::filesystem::path(clipDir).parent_path().generic_string();
        const std::string candidates[] = {
            JoinPath(clipDir, "humanoid_map.json"),
            JoinPath(parentDir, "humanoid_map.json"),
            JoinPath(animRoot, "humanoid_map.json"),
        };
        for (const std::string& cand : candidates) {
            std::error_code ec;
            if (!cand.empty() && std::filesystem::exists(std::filesystem::path(cand), ec)) {
                mapPath = cand;
                break;
            }
        }
    }
    if (mapPath.empty()) return false;

    // ---------- 2. 读取人形槽位映射表（只登记源动画骨架；目标骨架使用通用自动识别） ----------
    std::string mapText;
    if (!ReadTextFile(mapPath, mapText)) return false;
    json mapJson;
    try {
        mapJson = json::parse(mapText);
    } catch (...) {
        return false;
    }
    if (!mapJson.contains("slots") || !mapJson["slots"].is_array()) return false;
    const json& slotItems = mapJson["slots"];

    std::vector<SlotDef> slots;
    for (const auto& item : slotItems) {
        SlotDef s;
        s.slot = item.value("slot", "");
        s.src = item.value(sourceRig, "");
        if (!s.slot.empty() && !s.src.empty()) slots.push_back(std::move(s));
    }
    if (slots.empty()) return false;
    if (target.nodes.empty() || target.globalBind.size() != target.nodes.size()) return false;

    // 目标骨架槽位 -> 节点索引（通用人形识别：常见命名约定别名+层级/几何推断，
    // 不再需要为每个角色模型在映射表里增加一列）
    std::vector<std::string> slotNames(slots.size());
    for (size_t s = 0; s < slots.size(); ++s) slotNames[s] = slots[s].slot;
    std::vector<int> autoNodes;
    if (!AutoMapHumanoidTarget(target, slotNames, autoNodes)) return false;
    if (DEBUG_INFO_LV > 1) {
        std::cout << "[重定向] 目标骨架槽位匹配:";
        for (size_t s = 0; s < slots.size(); ++s) {
            std::cout << " " << slots[s].slot << "=";
            if (s < autoNodes.size() && autoNodes[s] >= 0)
                std::cout << target.nodes[static_cast<size_t>(autoNodes[s])].name;
            else
                std::cout << "-";
        }
        std::cout << std::endl;
    }

    // 仅保留已识别到目标节点的槽位（Shoulder/Toe等可选槽位缺失时跳过对应通道）
    std::vector<SlotDef> matchedSlots;
    std::vector<int> tgtNode;
    for (size_t s = 0; s < slots.size(); ++s) {
        if (s >= autoNodes.size() || autoNodes[s] < 0) continue;
        matchedSlots.push_back(slots[s]);
        tgtNode.push_back(autoNodes[s]);
    }
    slots = std::move(matchedSlots);
    if (slots.size() < 17) return false; // 至少需要完整基础槽位
    targetRig = "auto";

    auto slotIdx = [&](const char* name) -> int {
        for (size_t i = 0; i < slots.size(); ++i)
            if (slots[i].slot == name) return static_cast<int>(i);
        return -1;
    };

    std::unordered_map<int, int> slotOfTgtNode;
    for (size_t s = 0; s < slots.size(); ++s) {
        slotOfTgtNode[tgtNode[s]] = static_cast<int>(s);
    }

    // 剪辑文件解析：优先 <动画名>/glb/<文件>.glb，兼容旧结构 <动画名>/<文件>.glb
    auto resolveClipPath = [&](const std::string& file) -> std::string {
        const std::string glbPath = JoinPath(JoinPath(clipDir, "glb"), file);
        std::error_code ec;
        if (std::filesystem::is_regular_file(std::filesystem::path(glbPath), ec) && !ec) return glbPath;
        const std::string legacyPath = JoinPath(clipDir, file);
        if (std::filesystem::is_regular_file(std::filesystem::path(legacyPath), ec) && !ec) return legacyPath;
        return glbPath;
    };

    // ---------- 3. 源参考剪辑（参考姿势） ----------
    SourceClipData refClip;
    const std::string refPath = resolveClipPath(refFile);
    if (!refClip.Load(refPath)) {
        if (DEBUG_INFO_LV > 0) std::cerr << "[重定向] 参考动画加载失败: " << refPath << std::endl;
        return false;
    }
    std::vector<int> srcNode(slots.size(), -1);
    for (size_t s = 0; s < slots.size(); ++s) {
        const auto it = refClip.byName.find(slots[s].src);
        if (it == refClip.byName.end()) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[重定向] 源骨架缺少骨骼: " << slots[s].src << std::endl;
            return false;
        }
        srcNode[s] = it->second;
    }
    std::vector<glm::mat4> refWorld;
    std::vector<glm::quat> refWorldRot;
    if (!refClip.SampleWorld(0.0f, refWorld, &refWorldRot)) return false;

    // 目标骨架绑定姿势的世界旋转：由各节点绑定本地四元数逐级累乘得到（不处理矩阵缩放）
    std::vector<glm::quat> tgtBindWorldRot(target.nodes.size());
    for (size_t i = 0; i < target.nodes.size(); ++i) {
        const glm::quat lr = NormalizeQuat(target.nodes[i].bindR);
        const int p = target.nodes[i].parent;
        tgtBindWorldRot[i] = (p >= 0) ? NormalizeQuat(tgtBindWorldRot[p] * lr) : lr;
    }
    auto bindWorldRotOfNode = [&](int node) -> glm::quat {
        if (node < 0 || node >= static_cast<int>(target.nodes.size()))
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        return tgtBindWorldRot[node];
    };

    std::vector<glm::quat> srcRefRot(slots.size());
    std::vector<glm::quat> tgtBindSlotRot(slots.size());
    std::vector<glm::vec3> tgtBindSlotPos(slots.size());
    for (size_t s = 0; s < slots.size(); ++s) {
        srcRefRot[s] = refWorldRot[srcNode[s]];
        tgtBindSlotRot[s] = tgtBindWorldRot[tgtNode[s]];
        tgtBindSlotPos[s] = MatrixPos(target.globalBind[tgtNode[s]]);
    }

    // ---------- 4. 目标参考姿势：绑定姿势+四肢按源参考姿势方向对齐 ----------
    // 源参考姿势(Idle首帧)里手臂是自然下垂的、双腿略外八/前后错开，而目标(VRoid)绑定姿势是
    // A-pose+双腿笔直并拢。若直接拿绑定姿势当参考，Δ=源(t)*源参考^-1会把“参考姿势差异”
    // 也叠加到目标上：手臂外张、腿部内收（Walk时左右腿交叉）。这里对每条肢体链按段把
    // 目标绑定方向最短弧旋转到源参考方向，构造与源参考姿态一致的目标参考旋转。
    std::vector<glm::quat> tgtRefRot = tgtBindSlotRot;
    auto alignVec = [](const glm::vec3& from, const glm::vec3& to) -> glm::quat {
        const float fl = glm::length(from), tl = glm::length(to);
        if (fl < 1e-6f || tl < 1e-6f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::vec3 a = from / fl, b = to / tl;
        const float d = glm::clamp(glm::dot(a, b), -1.0f, 1.0f);
        if (d > 0.99999f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        if (d < -0.99999f) {
            glm::vec3 axis = glm::cross(a, std::abs(a.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f)
                                                                : glm::vec3(1.0f, 0.0f, 0.0f));
            if (glm::length(axis) < 1e-5f) axis = glm::vec3(1.0f, 0.0f, 0.0f);
            return glm::angleAxis(kPi, glm::normalize(axis));
        }
        const glm::vec3 c = glm::cross(a, b);
        return NormalizeQuat(glm::quat(1.0f + d, c.x, c.y, c.z));
    };
    auto srcRefPos = [&](int slot) -> glm::vec3 { return MatrixPos(refWorld[srcNode[slot]]); };
    auto tgtBindPos = [&](int slot) -> glm::vec3 { return tgtBindSlotPos[slot]; };
    struct LimbChain { const char* upper; const char* mid; const char* end; bool useToe; };
    static const LimbChain kLimbs[] = {
        {"UpperArm.L", "LowerArm.L", "Hand.L", false},
        {"UpperArm.R", "LowerArm.R", "Hand.R", false},
        {"UpperLeg.L", "LowerLeg.L", "Foot.L", true},
        {"UpperLeg.R", "LowerLeg.R", "Foot.R", true},
    };
    for (const LimbChain& limb : kLimbs) {
        const int su = slotIdx(limb.upper);
        const int sm = slotIdx(limb.mid);
        const int se = slotIdx(limb.end);
        if (su < 0 || sm < 0 || se < 0) continue;
        // 上段：upper -> mid
        const glm::quat alignU = alignVec(tgtBindPos(sm) - tgtBindPos(su),
                                          srcRefPos(sm) - srcRefPos(su));
        tgtRefRot[su] = NormalizeQuat(alignU * tgtBindSlotRot[su]);
        // 中段：mid -> end
        const glm::quat alignM = alignVec(tgtBindPos(se) - tgtBindPos(sm),
                                          srcRefPos(se) - srcRefPos(sm));
        tgtRefRot[sm] = NormalizeQuat(alignM * tgtBindSlotRot[sm]);
        // 末段：手保持相对前臂的绑定关系；脚掌按foot -> toe再对齐
        glm::quat alignE = alignM;
        if (limb.useToe) {
            const int st = slotIdx(su == slotIdx("UpperLeg.L") ? "Toe.L" : "Toe.R");
            if (st >= 0) {
                const glm::vec3 bd = tgtBindPos(st) - tgtBindPos(se);
                const glm::vec3 sd = srcRefPos(st) - srcRefPos(se);
                if (glm::length(bd) > 1e-5f && glm::length(sd) > 1e-5f) alignE = alignVec(bd, sd);
            }
        }
        tgtRefRot[se] = NormalizeQuat(alignE * tgtBindSlotRot[se]);
    }

    // ---------- 5. 骨盆参考与位移缩放 ----------
    const int hipsSlot = slotIdx("Hips");
    const int tgtHipsNode = tgtNode[hipsSlot];
    const int tgtHipsParent = target.nodes[tgtHipsNode].parent;
    const glm::mat4 tgtHipsParentInv =
        (tgtHipsParent >= 0) ? glm::inverse(target.globalBind[tgtHipsParent]) : glm::mat4(1.0f);
    const glm::vec3 srcHipsRef = MatrixPos(refWorld[srcNode[hipsSlot]]);
    const glm::vec3 tgtHipsRef = tgtBindSlotPos[hipsSlot];
    float hipScale = (std::fabs(srcHipsRef.y) > 1e-4f) ? (tgtHipsRef.y / srcHipsRef.y) : 1.0f;
    if (!(hipScale > 0.01f) || !std::isfinite(hipScale)) hipScale = 1.0f;

    // 目标骨骼按父先子后处理
    std::vector<int> slotOrder(slots.size());
    std::iota(slotOrder.begin(), slotOrder.end(), 0);
    std::sort(slotOrder.begin(), slotOrder.end(),
              [&](int a, int b) { return tgtNode[a] < tgtNode[b]; });

    // ---------- 6. 逐剪辑烘焙 ----------
    std::vector<AnimationClip> baked;
    baked.reserve(entries.size());
    struct BakeInfo { std::string name; float duration = 0.0f; };
    std::vector<BakeInfo> infos;

    for (const ClipEntry& entry : entries) {
        SourceClipData clip;
        const std::string clipPath = resolveClipPath(entry.file);
        if (!clip.Load(clipPath)) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[重定向] 动画加载失败: " << clipPath << std::endl;
            return false;
        }
        std::vector<int> clipSrc(slots.size(), -1);
        for (size_t s = 0; s < slots.size(); ++s) {
            const auto it = clip.byName.find(slots[s].src);
            if (it == clip.byName.end()) {
                if (DEBUG_INFO_LV > 0)
                    std::cerr << "[重定向] 剪辑 " << entry.file << " 缺少骨骼: " << slots[s].src << std::endl;
                return false;
            }
            clipSrc[s] = it->second;
        }

        const float duration = clip.duration;
        const int frames = std::max(2, static_cast<int>(std::lround(duration * fps)) + 1);
        std::vector<float> times(frames);
        for (int f = 0; f < frames; ++f)
            times[f] = duration * static_cast<float>(f) / static_cast<float>(frames - 1);

        std::vector<std::vector<glm::quat>> rotVals(slots.size());
        for (auto& v : rotVals) v.reserve(frames);
        std::vector<vec4> hipsT;
        hipsT.reserve(frames);
        std::vector<glm::quat> prevQ(slots.size());
        std::vector<uint8_t> hasPrev(slots.size(), 0);
        std::vector<glm::mat4> world;
        std::vector<glm::quat> worldRot;

        for (int f = 0; f < frames; ++f) {
            if (!clip.SampleWorld(times[f], world, &worldRot)) return false;

            // 6.1每个映射槽位的目标世界旋转
            std::vector<glm::quat> wantWorld(slots.size());
            for (size_t s = 0; s < slots.size(); ++s) {
                const glm::quat srcRot = worldRot[clipSrc[s]];
                const glm::quat delta = NormalizeQuat(srcRot * glm::inverse(srcRefRot[s]));
                wantWorld[s] = NormalizeQuat(delta * tgtRefRot[s]);
            }
            // 6.2世界旋转 -> 目标本地旋转
            for (int s : slotOrder) {
                const int tn = tgtNode[s];
                const int parent = target.nodes[tn].parent;
                glm::quat parentWorld(1.0f, 0.0f, 0.0f, 0.0f);
                if (parent >= 0) {
                    // 向上找最近的已映射祖先（兼容中间存在未映射的辅助骨骼，如多段脊柱）
                    int anc = parent;
                    for (int guard = 0; anc >= 0 && guard < 64; ++guard) {
                        const auto it = slotOfTgtNode.find(anc);
                        if (it != slotOfTgtNode.end()) {
                            const glm::quat rel = NormalizeQuat(glm::inverse(tgtBindWorldRot[anc]) * tgtBindWorldRot[parent]);
                            parentWorld = NormalizeQuat(wantWorld[it->second] * rel);
                            break;
                        }
                        anc = target.nodes[anc].parent;
                    }
                    if (anc < 0) parentWorld = bindWorldRotOfNode(parent);
                }
                glm::quat local = NormalizeQuat(glm::inverse(parentWorld) * wantWorld[s]);
                if (hasPrev[s] && glm::dot(local, prevQ[s]) < 0.0f) local = -local;
                prevQ[s] = local;
                hasPrev[s] = 1;
                rotVals[s].push_back(local);
            }

            // 6.3骨盆平移：按髋高比例缩放；原地化时去掉前方(世界Z)位移
            glm::vec3 deltaPos = MatrixPos(world[clipSrc[hipsSlot]]) - srcHipsRef;
            if (inPlace) deltaPos.z = 0.0f;
            const glm::vec3 wantWorldPos = tgtHipsRef + deltaPos * hipScale;
            const glm::vec4 localPos = tgtHipsParentInv * glm::vec4(wantWorldPos, 1.0f);
            hipsT.emplace_back(localPos.x, localPos.y, localPos.z, 0.0f);
        }

        AnimationClip out;
        out.name = entry.name;
        out.duration = duration;
        out.loop = entry.loop;
        {
            AnimChannel ch;
            ch.node = tgtHipsNode;
            ch.path = 0;
            ch.times = times;
            ch.values = std::move(hipsT);
            out.channels.push_back(std::move(ch));
        }
        for (int s : slotOrder) {
            AnimChannel ch;
            ch.node = tgtNode[s];
            ch.path = 1;
            ch.times = times;
            ch.values.reserve(static_cast<size_t>(frames));
            for (const glm::quat& q : rotVals[s])
                ch.values.emplace_back(q.x, q.y, q.z, q.w);
            out.channels.push_back(std::move(ch));
        }
        infos.push_back({out.name, out.duration});
        baked.push_back(std::move(out));
    }

    if (DEBUG_INFO_LV > 0) {
        std::cout << "[重定向] " << sourceRig << " -> " << targetRig << " 烘焙 " << baked.size()
                  << " 个剪辑:";
        for (const auto& info : infos)
            std::cout << " " << info.name << "(" << std::fixed << std::setprecision(2)
                      << info.duration << "s)";
        std::cout << ", 映射 " << slots.size() << " 骨骼, 髋高缩放 " << std::setprecision(2)
                  << hipScale << (inPlace ? ", 原地" : ", 带根位移") << std::endl;
    }

    outClips.insert(outClips.end(),
                    std::make_move_iterator(baked.begin()),
                    std::make_move_iterator(baked.end()));
    return true;
}

bool TryBuildLocomotionClips(const Skeleton& target, std::vector<AnimationClip>& outClips) {
    const std::string manifestPath = JoinPath(Paths::ResourcePath("animations/"), "kinemiq/locomotion.json");
    return BuildClipsFromManifest(target, manifestPath, outClips);
}

} // namespace Cubewright::Retarget
