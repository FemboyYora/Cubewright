// src/loaders/model.cpp
// 模型加载器：用Assimp解析模型文件，生成网格、材质、贴图与节点层级数据。
#include "pch.h"
#include "loaders/model.h"
#include "loaders/resource.h"
#include "loaders/progress_tracker.h"
#include "resources/model.h"
#include "resources/animation.h"
#include "resources/mesh.h"
#include "resources/retarget.h"
#include <functional>
#include <array>

// 别名
using MaL = Cubewright::Loaders::Material;
using ML = Cubewright::Loaders::Model;

namespace Cubewright {
namespace {
mat4 FromAiMatrix(const aiMatrix4x4& m) {
    mat4 r;
    r[0] = vec4(m.a1, m.b1, m.c1, m.d1);
    r[1] = vec4(m.a2, m.b2, m.c2, m.d2);
    r[2] = vec4(m.a3, m.b3, m.c3, m.d3);
    r[3] = vec4(m.a4, m.b4, m.c4, m.d4);
    return r;
}
vec3 AiToVec3(const aiVector3D& v) { return vec3(v.x, v.y, v.z); }
} // namespace

// 外部变量声明
extern unsigned int DEBUG_INFO_LV; extern bool DEBUG_LOD_ENABLED;

// 静态成员初始化
std::unordered_set<string> ML::m_PrintedPaths;
std::mutex ML::m_PrintMutex; 

ML::Model(const string& path, ::Cubewright::Model* model)
    : Rawpath(path), m_owner(model)
{
    Directory = path.substr(0, path.find_last_of('/'));
}

void ML::LoadModel(const string& path) {

    // 更新进度：开始加载文件
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::MODEL_FILE, 
        path, 
        0.1f
    );

/* -------模型加载-------*/
    Assimp::Importer importer;
    const aiScene* project = importer.ReadFile(path, 
        aiProcess_Triangulate | 
        aiProcess_FlipUVs | 
        aiProcess_GenNormals |
        aiProcess_CalcTangentSpace // 生成切线数据
    );

    
    if (!project || project->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !project->mRootNode) {
        ProgressTracker::Get().FinishResource(ProgressTracker::MODEL_FILE, path);
        ProgressTracker::Get().FinishResource(ProgressTracker::MODEL_GEOMETRY, path);

        std::cerr << "[Assimp错误] " << importer.GetErrorString() << std::endl; return;
    }

    // 协作式取消：Assimp解析（最耗时部分）完成后立刻检查。
    // 取消时不追加任何网格，保持m_owner数据一致，避免与主线程回调竞争。
    if (IsCancelled()) return;

    // 更新文件加载进度
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::MODEL_FILE, 
        path, 
        0.5f  // 文件已加载
    );
    
    // 更新几何处理开始
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::MODEL_GEOMETRY, 
        path, 
        0.0f
    );

    Directory = path.substr(0, path.find_last_of('/'));

    // 读取OBJ所引用MTL中的扩展PBR注释键（绒面/清漆/各向异性/毛绒）
    MaL::LoadMtlExtensions(path);

    // 骨骼节点树/逆绑定矩阵需在网格处理前就绪（顶点权重映射到全局骨骼索引）
    BuildSkeleton(project);

    // 处理节点时更新进度
    const int totalNodes = CountNodes(project->mRootNode);
    int processedNodes = 0;
    ProcNode(project->mRootNode, project, processedNodes, totalNodes);

    // 解析动画剪辑（glTF/FBX节点TRS + morph权重）；无剪辑但有骨骼时合成程序化演示剪辑
    BuildAnimations(project);
    m_owner->InitializeAnimationData();


    if(DEBUG_INFO_LV > 1) std::cout << "\n=== 模型加载诊断 ===" << "\n    加载模型: " << path << "\n    节点数量: " << project->mRootNode->mNumChildren << ", 网格数量: " << project->mNumMeshes << ", 材质数量: " << project->mNumMaterials << std::endl;

    // 更新几何处理进度
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::MODEL_GEOMETRY,
        path,
        0.8f  // 几何处理中
    );

/* -------生成LOD简化几何（IO线程，纯CPU，不触碰GL）-------*/
    if (!IsCancelled() && DEBUG_LOD_ENABLED && m_owner->m_LODConfig.enabled) {
        for (auto& mesh : m_owner->GetMeshes()) {
            if (IsCancelled()) return; // 取消：丢弃半截结果，由上层统一清理
            // 蒙皮/morph网格强制LOD0：简化顶点会破坏骨骼索引/权重语义且morph基线会与简化结果不一致
            if (mesh.HasSkinning() || mesh.HasMorphTargets()) continue;
            mesh.BuildLODs(m_owner->m_LODConfig.ratios);
        }
    }

    if (IsCancelled()) return;

/* -------计算包围球-------*/
    m_owner->bounds.Calc(m_owner->GetMeshes());

    if(DEBUG_INFO_LV > 1) std::cout << ", 总网格数: " << m_owner->GetMeshes().size() << ", 包围球半径: " << m_owner->bounds.Rad << "\n=== 加载完成 ===\n" << std::endl;

    // 完成几何处理
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::MODEL_GEOMETRY, 
        path, 
        1.0f
    );
    
    // 完成文件加载
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::MODEL_FILE, 
        path, 
        1.0f
    );
    if(DEBUG_INFO_LV > 1) std::cout << "[模型加载器] LoadModel 完成: " << path << " 网格数=" << m_owner->GetMeshes().size() << std::endl;
}

// 计算节点总数
int ML::CountNodes(aiNode* node) {
    int count = 1; // 当前节点
    for (unsigned i = 0; i < node->mNumChildren; i++) {
        count += CountNodes(node->mChildren[i]);
    }
    return count;
}

void ML::ProcNode(aiNode* node, const aiScene* project, int& processedNodes, int totalNodes) {
    // 每个节点检查一次取消标志，让超大场景能在毫秒级响应用户取消/退出
    if (IsCancelled()) return;

    // 处理当前节点的所有网格
    for (unsigned i = 0; i < node->mNumMeshes; i++) {
        if (IsCancelled()) return;

        aiMesh* mesh = project->mMeshes[node->mMeshes[i]];

        // 生成原始网格
        Mesh original = ProcMesh(mesh, project);
        const int modelMeshIndex = static_cast<int>(m_owner->GetMeshes().size());
        auto recordName = [&](const char* rawName) {
            if (!rawName || !*rawName) return;
            auto& list = m_meshNamesToIndices[rawName];
            if (std::find(list.begin(), list.end(), modelMeshIndex) == list.end())
                list.push_back(modelMeshIndex);
        };
        recordName(node->mName.C_Str());
        recordName(mesh->mName.C_Str());

        // 移动语义转移所有权
        m_owner->GetMeshes().push_back(std::move(original));
    }

    processedNodes++;
    
    // 每处理10个节点更新一次进度
    if (processedNodes % 10 == 0) {
        float progress = 0.5f + 0.3f * (static_cast<float>(processedNodes) / totalNodes);
        ProgressTracker::Get().UpdateProgress(
            ProgressTracker::MODEL_GEOMETRY, 
            Rawpath, 
            progress
        );
    }

    // 递归处理子节点
    for (unsigned i = 0; i < node->mNumChildren; i++) {
        ProcNode(node->mChildren[i], project, processedNodes, totalNodes);
    }
}

void ML::BuildSkeleton(const aiScene* project) {
    auto& sk = m_owner->MutableSkeleton();
    sk.nodes.clear();
    sk.globalBind.clear();
    sk.skinMatrices.clear();
    sk.skinRows.clear();
    sk.valid = false;
    m_nodeByName.clear();
    if (!project || !project->mRootNode) return;

    // 将Assimp节点树完整记录为骨架节点（保留层级与绑定姿势本地变换）
    std::function<void(aiNode*, int)> addNode = [&](aiNode* node, int parent) {
        const int idx = static_cast<int>(sk.nodes.size());
        SkeletonNode sn;
        sn.name = node->mName.C_Str();
        sn.parent = parent;
        aiVector3D scaling(1.0f, 1.0f, 1.0f), position(0.0f, 0.0f, 0.0f);
        aiQuaternion rotation;
        node->mTransformation.Decompose(scaling, rotation, position);
        sn.bindT = AiToVec3(position);
        sn.bindS = AiToVec3(scaling);
        glm::quat q(rotation.w, rotation.x, rotation.y, rotation.z);
        const float ql = glm::dot(q, q);
        sn.bindR = (ql > 1e-12f) ? (q / std::sqrt(ql)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        sn.localBind = FromAiMatrix(node->mTransformation);
        sk.nodes.push_back(sn);
        // glTF/FBX常出现“网格节点名”与“骨骼节点名”重名（如Head/Tail）：
        // 骨骼查询应指向不含网格的骨架节点，避免逆绑定矩阵挂到同名网格节点上。
        auto itName = m_nodeByName.find(sn.name);
        if (itName == m_nodeByName.end()) {
            m_nodeByName[sn.name] = idx;
        } else if (node->mNumMeshes == 0) {
            const SkeletonNode& existing = sk.nodes[static_cast<size_t>(itName->second)];
            (void)existing;
            // 记录不含网格节点优先（遍历中骨架节点可能在网格节点之后）
            itName->second = idx;
        }
        for (unsigned i = 0; i < node->mNumChildren; ++i) addNode(node->mChildren[i], idx);
    };
    addNode(project->mRootNode, -1);

    // 从网格骨骼读取逆绑定矩阵（同名骨骼在不同网格中共享同一节点）
    bool anyBone = false;
    for (unsigned mi = 0; mi < project->mNumMeshes; ++mi) {
        const aiMesh* mesh = project->mMeshes[mi];
        for (unsigned bi = 0; bi < mesh->mNumBones; ++bi) {
            const aiBone* bone = mesh->mBones[bi];
            if (!bone) continue;
            auto it = m_nodeByName.find(bone->mName.C_Str());
            if (it == m_nodeByName.end()) continue;
            SkeletonNode& sn = sk.nodes[static_cast<size_t>(it->second)];
            sn.inverseBind = FromAiMatrix(bone->mOffsetMatrix);
            sn.hasInverseBind = true;
            anyBone = true;
        }
    }
    sk.valid = anyBone;
    if (anyBone) sk.FinalizeBind();
    if (DEBUG_INFO_LV > 1 && anyBone) {
        std::cout << "[模型加载器] 骨骼解析: 节点 " << sk.nodes.size() << std::endl;
    }
}

void ML::BuildAnimations(const aiScene* project) {
    std::vector<AnimationClip> clips;
    const Skeleton& sk = m_owner->GetSkeleton();
    if (project) {
        for (unsigned ai = 0; ai < project->mNumAnimations; ++ai) {
            const aiAnimation* a = project->mAnimations[ai];
            if (!a) continue;
            AnimationClip clip;
            clip.name = (a->mName.length > 0) ? a->mName.C_Str() : ("Animation" + std::to_string(ai));
            const double ticks = (a->mTicksPerSecond > 1e-6) ? a->mTicksPerSecond : 25.0;
            float maxTime = 0.0f;
            for (unsigned ci = 0; ci < a->mNumChannels; ++ci) {
                const aiNodeAnim* na = a->mChannels[ci];
                if (!na) continue;
                auto it = m_nodeByName.find(na->mNodeName.C_Str());
                if (it == m_nodeByName.end()) continue;
                const int nodeIdx = it->second;
                auto addChannel = [&](int path, unsigned count, auto&& fill) {
                    if (count == 0) return;
                    AnimChannel ch;
                    ch.node = nodeIdx;
                    ch.path = path;
                    ch.times.reserve(count);
                    ch.values.reserve(count);
                    for (unsigned k = 0; k < count; ++k) fill(k, ch);
                    if (!ch.times.empty()) maxTime = std::max(maxTime, ch.times.back());
                    clip.channels.push_back(std::move(ch));
                };
                addChannel(0, na->mNumPositionKeys, [&](unsigned k, AnimChannel& ch) {
                    const auto& key = na->mPositionKeys[k];
                    ch.times.push_back(static_cast<float>(key.mTime / ticks));
                    ch.values.push_back(vec4(key.mValue.x, key.mValue.y, key.mValue.z, 0.0f));
                });
                addChannel(1, na->mNumRotationKeys, [&](unsigned k, AnimChannel& ch) {
                    const auto& key = na->mRotationKeys[k];
                    ch.times.push_back(static_cast<float>(key.mTime / ticks));
                    ch.values.push_back(vec4(key.mValue.x, key.mValue.y, key.mValue.z, key.mValue.w));
                });
                addChannel(2, na->mNumScalingKeys, [&](unsigned k, AnimChannel& ch) {
                    const auto& key = na->mScalingKeys[k];
                    ch.times.push_back(static_cast<float>(key.mTime / ticks));
                    ch.values.push_back(vec4(key.mValue.x, key.mValue.y, key.mValue.z, 0.0f));
                });
            }
            // morph target权重动画（只按目标名记录一次，多个共享同名目标的基础网格会同时响应）
            std::unordered_map<string, std::pair<std::vector<float>, std::vector<float>>> morphMap;
            for (unsigned mci = 0; mci < a->mNumMorphMeshChannels; ++mci) {
                const aiMeshMorphAnim* mc = a->mMorphMeshChannels[mci];
                if (!mc) continue;
                auto it = m_meshNamesToIndices.find(mc->mName.C_Str());
                if (it == m_meshNamesToIndices.end()) continue;
                // 仅取第一个含morph的网格来提取目标名（同名目标在多个primitive上共享权重）
                for (int modelMeshIdx : it->second) {
                    const auto& meshes = m_owner->GetMeshes();
                    if (modelMeshIdx < 0 || modelMeshIdx >= static_cast<int>(meshes.size())) continue;
                    const auto& targets = meshes[static_cast<size_t>(modelMeshIdx)].GetMorphTargets();
                    if (targets.empty()) continue;
                    for (unsigned k = 0; k < mc->mNumKeys; ++k) {
                        const aiMeshMorphKey& key = mc->mKeys[k];
                        const float t = static_cast<float>(key.mTime / ticks);
                        maxTime = std::max(maxTime, t);
                        for (unsigned j = 0; j < key.mNumValuesAndWeights; ++j) {
                            const unsigned ti = key.mValues[j];
                            if (ti >= targets.size()) continue;
                            auto& entry = morphMap[targets[ti].name];
                            entry.first.push_back(t);
                            entry.second.push_back(static_cast<float>(key.mWeights[j]));
                        }
                    }
                    break;
                }
            }
            for (auto& [name, data] : morphMap) {
                AnimMorphChannel ch;
                ch.targetName = name;
                ch.times = std::move(data.first);
                ch.weights = std::move(data.second);
                clip.morphChannels.push_back(std::move(ch));
            }
            clip.duration = maxTime > 1e-5f ? maxTime : static_cast<float>(std::max(1.0, a->mDuration / ticks));
            if (clip.duration <= 1e-4f) clip.duration = 1.0f;
            clips.push_back(std::move(clip));
        }
    }
    if (clips.empty() && sk.valid) {
        // 优先尝试把外部人形动画（resources/animations/，KinemIQ CC0）重定向烘焙到该骨架；
        // 骨架不匹配或资源缺失时回退到原有程序化演示剪辑。
        if (!Retarget::TryBuildLocomotionClips(sk, clips)) {
            BuildProceduralClips(clips, sk);
        }
    }
    if (DEBUG_INFO_LV > 1 && !clips.empty()) {
        std::cout << "[模型加载器] 动画剪辑: " << clips.size()
                  << " (morph通道剪辑 " << std::count_if(clips.begin(), clips.end(),
                          [](const AnimationClip& c){ return !c.morphChannels.empty(); }) << ")" << std::endl;
    }
    m_owner->SetAnimations(std::move(clips));
}

Mesh ML::ProcMesh(aiMesh* mesh, const aiScene* project) {
    VertexArray vertices;
    UnsignedArray indices;
    TexPtrArray textures;

    // 处理顶点数据。粗粒度检查取消标志：超大网格（百万顶点）也必须能及时中断。
    for (unsigned i = 0; i < mesh->mNumVertices; i++) {
        if ((i & 0xFFF) == 0 && IsCancelled()) return Mesh();
        Vertex vertex;
        // 显式初始化可选顶点属性，避免未初始化的自发光/切线导致画面异常
        vertex.emitColor = vec3(0.0f);
        vertex.Tangent = vec3(0.0f);
        // 位置
        vertex.Position = vec3(
            mesh->mVertices[i].x,
            mesh->mVertices[i].y,
            mesh->mVertices[i].z
        );
        // 法线
        if (mesh->mNormals)
            vertex.Normal = vec3(
                mesh->mNormals[i].x,
                mesh->mNormals[i].y,
                mesh->mNormals[i].z
            );
        // 切线（Assimp通过aiProcess_CalcTangentSpace生成）
        if (mesh->mTangents)
            vertex.Tangent = vec3(
                mesh->mTangents[i].x,
                mesh->mTangents[i].y,
                mesh->mTangents[i].z
            );
        // 纹理坐标（仅处理第一组）
        if (mesh->mTextureCoords[0]) {
            vertex.TexCoords = vec2(
                mesh->mTextureCoords[0][i].x,
                mesh->mTextureCoords[0][i].y
            );
        }
        vertices.push_back(vertex);
    }
    // 处理索引数据
    for (unsigned i = 0; i < mesh->mNumFaces; i++) {
        aiFace face = mesh->mFaces[i];
        for (unsigned j = 0; j < face.mNumIndices; j++)
            indices.push_back(face.mIndices[j]);
    }

    // ---- 蒙皮权重/骨骼索引（最多4个影响；按Assimp骨骼顺序映射到骨架节点索引）----
    bool anySkin = false;
    if (mesh->mNumBones > 0 && !vertices.empty()) {
        struct Influence { int idx[4] = {-1, -1, -1, -1}; float w[4] = {0, 0, 0, 0}; };
        std::vector<Influence> infl(vertices.size());
        for (unsigned bi = 0; bi < mesh->mNumBones; ++bi) {
            const aiBone* bone = mesh->mBones[bi];
            if (!bone) continue;
            auto it = m_nodeByName.find(bone->mName.C_Str());
            if (it == m_nodeByName.end()) continue;
            const int nodeIdx = it->second;
            for (unsigned wi = 0; wi < bone->mNumWeights; ++wi) {
                const aiVertexWeight& vw = bone->mWeights[wi];
                if (vw.mVertexId >= vertices.size() || vw.mWeight <= 1e-6f) continue;
                Influence& in = infl[vw.mVertexId];
                int slot = -1;
                for (int k = 0; k < 4; ++k) {
                    if (in.w[k] <= 0.0f) { slot = k; break; }
                }
                if (slot < 0) {
                    // 已满4个影响：替换最小权重槽（若新权重更大）
                    slot = 0;
                    for (int k = 1; k < 4; ++k) if (in.w[k] < in.w[slot]) slot = k;
                    if (vw.mWeight <= in.w[slot]) continue;
                }
                in.idx[slot] = nodeIdx;
                in.w[slot] = vw.mWeight;
            }
        }
        for (size_t vi = 0; vi < vertices.size(); ++vi) {
            Influence& in = infl[vi];
            float sum = in.w[0] + in.w[1] + in.w[2] + in.w[3];
            if (sum <= 1e-6f) continue;
            anySkin = true;
            const float inv = 1.0f / sum;
            vertices[vi].joints = vec4(
                static_cast<float>(std::max(0, in.idx[0])), static_cast<float>(std::max(0, in.idx[1])),
                static_cast<float>(std::max(0, in.idx[2])), static_cast<float>(std::max(0, in.idx[3])));
            vertices[vi].weights = vec4(in.w[0] * inv, in.w[1] * inv, in.w[2] * inv, in.w[3] * inv);
        }
    }

    // ---- Morph targets：Assimp的aiAnimMesh顶点为形变后的绝对位置/法线，转为相对基础网格的增量 ----
    std::vector<MorphTargetData> morphTargets;
    if (mesh->mNumAnimMeshes > 0 && !vertices.empty()) {
        morphTargets.reserve(mesh->mNumAnimMeshes);
        for (unsigned ti = 0; ti < mesh->mNumAnimMeshes; ++ti) {
            const aiAnimMesh* am = mesh->mAnimMeshes[ti];
            if (!am || am->mNumVertices != mesh->mNumVertices) continue;
            MorphTargetData target;
            target.name = am->mName.C_Str();
            if (target.name.empty()) target.name = "morph_" + std::to_string(ti);
            target.positionDelta.resize(vertices.size());
            target.normalDelta.resize(vertices.size());
            for (unsigned vi = 0; vi < vertices.size(); ++vi) {
                const aiVector3D& baseP = mesh->mVertices[vi];
                target.positionDelta[vi] = vec3(am->mVertices[vi].x - baseP.x,
                                                am->mVertices[vi].y - baseP.y,
                                                am->mVertices[vi].z - baseP.z);
                if (am->mNormals && mesh->mNormals) {
                    const aiVector3D& baseN = mesh->mNormals[vi];
                    target.normalDelta[vi] = vec3(am->mNormals[vi].x - baseN.x,
                                                  am->mNormals[vi].y - baseN.y,
                                                  am->mNormals[vi].z - baseN.z);
                } else {
                    target.normalDelta[vi] = vec3(0.0f);
                }
            }
            morphTargets.push_back(std::move(target));
        }
    }

    // 处理材质
    if (mesh->mMaterialIndex >= 0) {
        MaL::ProcMaterial(&mesh, &project, textures, true);
        // 去重处理
        std::unordered_map<string, TexturePtr> unique_tex;
        for (auto& tex : textures) {
            auto it = unique_tex.find(tex->Path);
            if (it != unique_tex.end()) {
                if (DEBUG_INFO_LV > 1) std::cout << "[模型加载器] 网格内去重纹理: " << tex->Path << std::endl;
            } else {
                unique_tex[tex->Path] = tex;
            }
        }
        textures.clear();
        for (auto& [path, tex] : unique_tex) textures.push_back(tex);
    } else {
        std::cerr << "无效材质索引: " << mesh->mMaterialIndex << "/" << project->mNumMaterials << std::endl;
    }

    // 处理材质
    MaterialPtr material = nullptr;
    if (mesh->mMaterialIndex >= 0) {
        aiMaterial* aiMat = project->mMaterials[mesh->mMaterialIndex];
        material = MaL::CreateMaterial(aiMat, &textures);
    }

    Mesh result(vertices, indices, textures, material);
    result.SetSkinning(anySkin);
    if (!morphTargets.empty()) result.SetMorphTargets(std::move(morphTargets));
    return result;
}

// 异步加载模型
void ML::LoadAsync(ModelLoadCallback cb) {
    m_owner->SetMeshMarker() = true;
    RL::EnqueueIOJob([this, cb]{

        if(DEBUG_INFO_LV > 1) std::cout << "\n---[模型加载器] 使用异步加载模式加载模型..." << std::endl;
        this->LoadModel(Rawpath);

        // 仅投递轻量回调通知等待方，让主线程等待循环能正常退出并走清理流程。
        if (IsCancelled()) {
            TaskQueue::AddTasks([this, cb]{
                m_owner->SetLoadingMarker() = false;
                cb();
            }, true);
            return;
        }
        
        TaskQueue::AddTasks([this, cb]{
            if(DEBUG_INFO_LV > 1) std::cout << "[模型加载器] 主线程回调开始，网格数=" << m_owner->GetMeshes().size() << std::endl;
            // 通知所有网格更新纹理引用
            m_owner->SetMeshMarker().store(true, std::memory_order_release);

            for(auto& mesh : m_owner->GetMeshes()) {
                mesh.UploadGL();                       // 主线程创建VAO/VBO（异步加载时网格在IO线程构造，无GL上下文）
                mesh.UpdateTextures(mesh.m_textures);
            }
            if(DEBUG_INFO_LV > 1) std::cout << "[模型加载器] 网格 GL 资源上传完成" << std::endl;

            m_owner->SetLoadingMarker() = false; cb();
            if(DEBUG_INFO_LV > 1) std::cout << "[模型加载器] 主线程回调结束" << std::endl;
        }, true);
    });
}

// 仅IO阶段异步加载：解析模型与CPU几何构建后回调（主线程根据状态分帧上传网格GPU缓冲）
void ML::LoadAsyncIO(std::function<void()> onIoDone) {
    RL::EnqueueIOJob([this, onIoDone = std::move(onIoDone)]() mutable {
        if (DEBUG_INFO_LV > 1) std::cout << "\n---[模型加载器] 使用异步IO模式加载模型..." << std::endl;
        this->LoadModel(Rawpath);
        if (onIoDone) onIoDone();
    });
}

// 同步加载模型
void ML::LoadSync(ModelLoadCallback cb) {
    m_owner->SetLoadingMarker() = true;
    if(DEBUG_INFO_LV > 1) std::cout << "\n---[模型加载器] 使用同步加载模式加载模型..." << std::endl;

    this->LoadModel(Rawpath);
    
    TaskQueue::AddTasks([this, cb]{
        // 通知所有网格更新纹理引用（同步模式回调同样在主线程执行）
        m_owner->SetMeshMarker().store(true, std::memory_order_release);
        for(auto& mesh : m_owner->GetMeshes()) mesh.UploadGL();
        m_owner->SetLoadingMarker() = false; cb();
    }, true);

    if(DEBUG_INFO_LV > 1) std::cout << "---[模型加载器] 加载模型结束\n" << std::endl;
}
} // namespace Cubewright
