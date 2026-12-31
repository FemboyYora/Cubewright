// include/loaders/model.h
#pragma once
#include "loaders/material.h"

using ModelLoadCallback = std::function<void()>;  // 模型加载回调

namespace Cubewright {

// Loader:Model类
class Loaders::Model : public Loaders::Material {
private:
    ::Cubewright::Model* m_owner;
    const string Rawpath;

    // 协作式取消标志：由ModelIniter持有，超时/退出时置位，让在途IO任务尽快收尾。
    // 裸指针，其生命周期由ModelIniter保证长于所有loader；nullptr表示不检查。
    std::atomic<bool>* m_CancelFlag = nullptr;

    bool IsCancelled() const {
        return m_CancelFlag && m_CancelFlag->load(std::memory_order_relaxed);
    }

    // 记录已打印的复用路径
    static std::unordered_set<string> m_PrintedPaths;
    static std::mutex m_PrintMutex;
    int CountNodes(aiNode* node);
    void ProcNode(aiNode* node, const aiScene* project, int& processedNodes, int totalNodes);
    Mesh ProcMesh(aiMesh* mesh, const aiScene* project);
    // 骨骼/动画解析（IO线程）：构建节点树与逆绑定矩阵、读取动画剪辑（无剪辑且含骨骼时合成程序化演示剪辑）
    std::unordered_map<string, int> m_nodeByName;
    std::unordered_map<string, std::vector<int>> m_meshNamesToIndices;
    void BuildSkeleton(const aiScene* project);
    void BuildAnimations(const aiScene* project);

public:
    Model(const string& path, ::Cubewright::Model* model);
    // 绑定外部取消标志（必须在投递IO任务之前调用）
    void SetCancelFlag(std::atomic<bool>* flag) { m_CancelFlag = flag; }
    void LoadAsync(ModelLoadCallback cb); // 模型加载回调
    // 仅执行IO解析与CPU侧构建（Assimp/材质/LOD），完成后在IO线程调用onIoDone；
    // 不投递主线程网格上传任务，由ModelIniter在主线程分帧上传GPU资源并报告进度。
    void LoadAsyncIO(std::function<void()> onIoDone);
    void LoadSync(ModelLoadCallback cb); // 同步加载模型
    void LoadModel(const string& path); // 加载模型（内部会检查取消标志）
};
}   // namespace Cubewright
