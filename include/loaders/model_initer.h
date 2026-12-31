// include/loaders/model_initer.h
#pragma once

namespace Cubewright {
class Model;
}

namespace Cubewright::Projects { struct ArchiveModel; }

namespace Cubewright::Loaders {
class Model;
using ML = ::Cubewright::Loaders::Model;

// 光追几何+BVH后台构建任务（定义于model_initer.cpp，可在IO线程完成纯CPU工作）
struct ModelRTBuildJob;

class ModelIniter {
public:
    inline static bool s_isInitPhase = false;

    // 一次性阻塞加载（保留给-testload/无UI的启动阶段使用）
    static void InitModels();

    /* ----------可分帧推进的加载接口（加载条用，全部在主线程调用）----------*/
    static bool BeginLoad();
    static bool TickLoad();
    static void EndLoad();
    static void AbortLoad();
    static float GetLoadProgress();
    // 置位全局取消标志（退出/强制中止在途IO任务时调用）
    static void CancelAll() { s_CancelFlag.store(true); }
    // 清理/中止前调用：等待在途的光追BVH后台构建结束并丢弃结果，
    // 避免模型被释放后IO线程仍在读取其几何数据。
    static void WaitPendingRT();
    // 按需加载单个预制体模型（同步阻塞，保留给加载收尾失败兜底/无UI路径）
    static void LoadPrefabModel(const string& objPath, const Utils::ModelConfig& config);
    // 异步加载自定义预制体模型（运行期点击“放置”用）：加载完成后在主线程轮询回调，
    // 避免在UI帧里阻塞Assimp/贴图解码造成卡顿
    static void LoadPrefabModelAsync(const string& objPath, const Utils::ModelConfig& config,
                                     std::function<void(::Cubewright::Model*)> onDone);
    // 主循环每帧调用：推进异步预制体加载完成回调（主线程）
    static void PollPrefabModelLoads();
    // 场景清理/退出前调用：等待在途异步预制体加载收尾并丢弃结果
    static void CancelPendingPrefabLoads();
    // 运行期按场景存档条目异步加载/重新加载单个场景模型（不标记为预制体实例，供模型列表
    // “加载该模型”与模型导入使用）；加载完成后在主线程回调：成功传已加入ModelRegistry的
    // Model*，失败传nullptr。返回任务id（可供QueryAsyncLoadProgress查询进度；失败/未启动返回0）。
    static uint64_t LoadArchiveModelAsync(const string& projectDir, const Projects::ArchiveModel& entry,
                                          std::function<void(::Cubewright::Model*)> onDone);
    // 运行期异步模型加载进度（IO解析+主线程分帧网格上传）
    struct AsyncLoadProgress {
        bool found = false;   // 任务仍在进行中
        bool ioDone = false;  // IO解析完成（开始GPU分帧上传）
        bool uploading = false;
        float io = 0.0f;      // IO解析进度0..1
        float upload = 0.0f;  // 网格GPU上传进度0..1
        float total = 0.0f;   // 综合进度0..1
    };
    static bool QueryAsyncLoadProgress(uint64_t jobId, AsyncLoadProgress& out);
    // 场景加载阶段预加载好的自定义预制体模型（按存档预制体键取用；取后从表移除）
    static ::Cubewright::Model* TakePreloadedPrefabModel(const string& key);

private:
    // 加载任务共享守卫：由主线程s_Tasks与在途回调/IO任务共同持有。
    // 这样即使超时后s_Tasks.clear()，仍在飞行的回调也持有shared_ptr，
    // 对象不会被提前销毁——消除悬空指针；最后一个持有者统一释放资源——消除泄漏。
    struct LoadGuard {
        ::Cubewright::Model* model = nullptr;   // 成功时转移给ModelRegistry
        ML* loader = nullptr;                 // 始终由guard析构释放
        std::atomic<bool> done{false};
        std::atomic<bool> failed{false};
        std::atomic<bool> modelTransferred{false}; // 成功转移后置位，避免重复delete

        ~LoadGuard(); // 定义于model_initer.cpp（Model在此处为完整类型，delete才能调用析构）
    };
    using GuardPtr = std::shared_ptr<LoadGuard>;

    // 单个模型的加载任务（存放在s_Tasks中，可安全移动）
    struct ModelLoadTask {
        string path;
        Utils::ModelConfig config;
        GuardPtr guard;
        string preloadKey; // 非空：该任务是场景存档中自定义预制体模型的预加载（收集后登记到s_PreloadedPrefabs）
    };

    // 运行期异步加载的模型任务（预制体放置 / 场景模型重载与导入共用）
    struct PrefabAsyncJob {
        uint64_t id = 0;
        GuardPtr guard;
        string path;
        std::function<void(::Cubewright::Model*)> onDone;
        bool prefabInstance = true;       // true=自定义模型预制体实例；false=普通场景模型
        std::atomic<bool> discard{false}; // 场景已清理：加载完成后丢弃结果，不加入新场景
        std::atomic<bool> ioDone{false};  // IO线程解析完成（之后由主线程分帧上传网格GPU资源）
        // 以下进度/上传字段仅主线程访问
        bool uploadStarted = false;
        size_t uploadMeshIndex = 0;
        size_t uploadDoneBytes = 0;
        size_t uploadTotalBytes = 0;
        float ioProgress = 0.0f;          // IO解析进度（由ProgressTracker推算）
    };
    inline static std::unordered_map<string, ::Cubewright::Model*> s_PreloadedPrefabs;
    inline static std::vector<std::shared_ptr<PrefabAsyncJob>> s_PrefabAsyncJobs;
    inline static std::atomic<bool> s_PrefabCancel{false};
    inline static std::atomic<uint64_t> s_NextAsyncJobId{1};

    // 全局协作式取消标志：超时/中止/退出时置位，在途IO任务尽早收尾。
    // 静态存储期，生命周期长于所有loader的裸指针绑定。
    inline static std::atomic<bool> s_CancelFlag{false};

    static void PrepareTask(ModelLoadTask& task);
    static void StartLoad(ModelLoadTask& task);
    // 共享实现：投递单个模型的异步加载任务（prefabInstance决定完成后是否标记为预制体实例）
    static uint64_t StartAsyncModelLoad(const string& objPath, const Utils::ModelConfig& config,
                                        std::function<void(::Cubewright::Model*)> onDone, bool prefabInstance);
    static void WaitForAll(std::vector<ModelLoadTask>& tasks, const timepoint_steady& start_time);
    static void CollectResults(std::vector<ModelLoadTask>& tasks);
    static void CheckForTimeout(const timepoint_steady& start_time);
    static void ValidateModelData(::Cubewright::Model* model);
    static void LoadSingleModel(const string& model_path, const Utils::ModelConfig& config);
    // 旧的单模型加载接口（保留兼容）
    static void LoadModelData(std::atomic<bool>& model_loaded, ML* model_loader, bool async_mode);
    static void WaitForModelLoad(std::atomic<bool>& model_loaded);

    // 光追阶段：模型全部收集后投递IO线程整理几何+构建TinyBVH；主线程轮询并上传SSBO
    static void StartRayTracingBuild();
    static bool PollRayTracingBuild();

    inline static std::vector<ModelLoadTask> s_Tasks;
    inline static size_t s_CompletedTasks = 0;
    inline static timepoint_steady s_LoadStart{};
    inline static bool s_LoadBegun = false;
    inline static bool s_ModelsCollected = false;

    // 光追异步阶段状态：0=未开始，1=IO线程构建中，2=主线程已接管并上传完成
    inline static int s_RTStage = 0;
    inline static std::shared_ptr<ModelRTBuildJob> s_RTJob;
    inline static timepoint_steady s_ModelsDoneTime{};
    inline static timepoint_steady s_RTDoneTime{};
};
}   // namespace Cubewright

using MIL = Cubewright::Loaders::ModelIniter;
