// src/loaders/model_initer.cpp
// 模型加载调度：分阶段异步/同步加载场景模型与贴图、收集结果、协调光追几何快照构建并加载场景光源。
#include "pch.h"
#include "loaders/model_initer.h"
#include "loaders/progress_tracker.h"
#include "loaders/model.h"
#include "loaders/resource.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "utils/defines.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "prefabs/light_loader.h"
#include "prefabs/preset_registry.h"
#include "ui/ui_system.h"
#include "ui/screens/loading.h"
#include <iomanip>

namespace Cubewright {
extern bool DEBUG_SYNC_MODE;

// 别名
using UMC = Utils::JsonConfig;

// 外部变量声明
extern bool DEBUG_SYNC_MODE;
extern unsigned int DEBUG_INFO_LV;

// 并行加载起始时间（供各模型完成耗时统计）
static timepoint_steady s_ParallelStart;

// 场景模型条目引用共享预制体时：读取resources/prefabs/<prefab>/config.json，
// 把模型路径/图标/描述以及config.json中的基础缩放/旋转调整叠加到模型配置上。
static void ApplyPrefabReference(const Projects::ArchiveModel& m, Utils::ModelConfig& config) {
    const fs::path prefabDir = fs::path(PREFAB_PATH) / m.prefab;
    std::error_code ec;
    if (!fs::is_directory(prefabDir, ec) || ec) return;

    fs::path cfgPath = prefabDir / "config.json";
    if (!fs::is_regular_file(cfgPath, ec)) {
        cfgPath.clear();
        const fs::path preferred = prefabDir / (m.prefab + ".json");
        if (fs::is_regular_file(preferred, ec)) cfgPath = preferred;
        else {
            for (const auto& f : fs::directory_iterator(prefabDir, ec)) {
                if (f.is_regular_file(ec) && f.path().extension() == ".json") { cfgPath = f.path(); break; }
            }
        }
    }
    if (cfgPath.empty()) return;
    std::ifstream ifs(cfgPath);
    if (!ifs.is_open()) return;
    nlohmann::json j;
    try { ifs >> j; } catch (...) { return; }
    if (!j.is_object()) return;

    auto readVec = [&](const char* key, const vec3& def) -> vec3 {
        if (!j.contains(key)) return def;
        const auto& v = j[key];
        if (v.is_number()) { const float s = v.get<float>(); return vec3(s); }
        if (v.is_array() && v.size() >= 3 && v[0].is_number() && v[1].is_number() && v[2].is_number())
            return vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
        return def;
    };

    const string rel = j.value("path", string());
    if (rel.empty()) return;
    config.baseDir = prefabDir.generic_string() + "/";
    config.path = rel;
    const string iconRel = j.value("icon_path", string());
    if (!iconRel.empty()) config.icon_path = iconRel;
    if (m.name.empty() || m.name == m.id) config.name = j.value("name", config.name);
    if (m.description.empty()) config.description = j.value("description", config.description);
    // config.json中的基础调整与场景模型变换叠加（rotation为角度，转为内部弧度）
    const vec3 adjustScale = readVec("scale", vec3(1.0f));
    const vec3 adjustRotation = readVec("rotation", vec3(0.0f));
    config.scale = m.scale * adjustScale;
    config.rotation = m.rotation + glm::radians(adjustRotation);
}

// 把场景存档models[]条目转换为运行时模型加载配置（baseDir为场景目录+ "/"）
static Utils::ModelConfig MakeConfigFromArchive(const Projects::ArchiveModel& m, const string& baseDir) {
    Utils::ModelConfig config;
    config.id = m.id;
    config.name = m.name;
    config.type = m.type;
    config.baseDir = baseDir;
    config.path = m.path;
    config.vsh_path = m.vertexShader;
    config.fsh_path = m.fragmentShader;
    config.icon_path = m.iconPath;
    config.description = m.description;
    config.position = m.position;
    config.rotation = m.rotation;
    config.scale = m.scale;
    config.lod_enabled = m.lodEnabled;
    config.lod_ratios = m.lodRatios;
    config.lod_thresholds = m.lodThresholds;
    if (!m.prefab.empty()) ApplyPrefabReference(m, config);
    return config;
}

// 光追几何+BVH后台构建任务：IO线程写入CPU结果，主线程在done==true后接管
struct Loaders::ModelRTBuildJob {
    RT::GeometrySnapshot geometry;
    RT::GeometryTLAS tlas;
    std::atomic<bool> done{false};
    bool ok = false;         // 构建成功（在done的release之前写入）
    bool cancelled = false;  // 因取消标志提前退出
    double geometryMs = 0.0; // 几何快照整理耗时
    double tlasMs = 0.0;     // TLAS/BLAS构建耗时
};

// LoadGuard析构：集中释放loader与未转移的model（此处Model为完整类型）
Loaders::ModelIniter::LoadGuard::~LoadGuard() {
    delete loader;
    loader = nullptr;
    if (model && !modelTransferred.load()) {
        delete model;
        model = nullptr;
    }
}

// 一次性阻塞加载：内部复用分步接口，供-testload等无UI阶段使用
void MIL::LoadPrefabModel(const string& objPath, const Utils::ModelConfig& config) {
    LoadSingleModel(objPath, config);
}

void MIL::InitModels() {
    BeginLoad();
    while (!TickLoad()) {}
    EndLoad();
}

// 准备阶段：收集任务、预注册进度、创建着色器（GL，主线程）、投递IO解码。立即返回。
bool MIL::BeginLoad() {
    if (s_LoadBegun) return true;

    // 检查场景库是否已加载并选中场景
    if (!Projects::Library().Current()) {
        throw std::runtime_error("项目未初始化");
    }
    Projects::Project* project = Projects::Library().Current();
    if (!project) {
        throw std::runtime_error("项目未初始化");
    }

    s_LoadStart = steady_clock::now();
    s_ParallelStart = s_LoadStart;
    s_CompletedTasks = 0;

    // 每轮加载重新开始：清除上一轮可能残留的取消标志
    s_CancelFlag.store(false);

    // 重置进度跟踪器
    ProgressTracker::Get().Reset();
    s_Tasks.clear();

    // 重置预加载预制体模型表（上一轮残留的在场景清理时已随模型统一释放）
    s_PreloadedPrefabs.clear();

    // 重置光追异步阶段状态
    s_ModelsCollected = false;
    s_RTStage = 0;
    s_RTJob.reset();
    s_ModelsDoneTime = {};
    s_RTDoneTime = {};

    const auto& info = project->GetProjectInfo();
    // 项目模型来自项目文件（.cwproj）的models[]
    if (const Projects::ProjectArchive* archive = info.archive.get()) {
        for (const auto& m : archive->models) {
            // 上次保存时处于“已卸载”状态的模型不参与加载：条目仍保留在模型列表，可手动重新加载
            if (!m.loaded) continue;
            // Archive路径相对场景根目录；ModelConfig约定fullPath = baseDir + path
            const Utils::ModelConfig config = MakeConfigFromArchive(m, info.resourcePath + "/");
            const string full_path = config.baseDir + config.path;
            ModelLoadTask task;
            task.path = full_path;
            task.config = config;
            task.guard = std::make_shared<LoadGuard>();
            s_Tasks.push_back(std::move(task));

            // 预注册资源（保证进度总数在加载开始前确定）
            ProgressTracker::Get().AddResource(ProgressTracker::MODEL_FILE, full_path);
            ProgressTracker::Get().AddResource(ProgressTracker::MODEL_GEOMETRY, full_path);
        }
    }

    // 场景存档里的自定义模型预制体也在加载阶段并行预加载：
    // 否则收尾恢复预制体实例时会在主线程同步加载（大模型+大贴图会导致进度条停在98%数秒）
    for (const auto& spec : Prefabs::CollectCustomPrefabLoads(info.resourcePath)) {
        if (spec.modelPath.empty()) continue;
        ModelLoadTask task;
        task.path = spec.modelPath;
        task.config = spec.config;
        task.preloadKey = spec.key;
        task.guard = std::make_shared<LoadGuard>();
        s_Tasks.push_back(std::move(task));
        ProgressTracker::Get().AddResource(ProgressTracker::MODEL_FILE, spec.modelPath);
        ProgressTracker::Get().AddResource(ProgressTracker::MODEL_GEOMETRY, spec.modelPath);
    }

    if (DEBUG_INFO_LV > 1) std::cout << "[INITER] 待加载模型数: " << s_Tasks.size()
        << " 模式: " << (DEBUG_SYNC_MODE ? "串行(1 IO线程)" : "并行") << std::endl;

    for (auto& task : s_Tasks) PrepareTask(task);
    for (auto& task : s_Tasks) StartLoad(task);

    s_LoadBegun = true;
    return !s_Tasks.empty();
}

// 逐帧推进：消费GL任务队列→收集模型→投递/轮询IO线程的BVH构建→主线程上传SSBO。
// 返回是否全部阶段完成（与旧版不同的是：除模型外还包含光追几何与静态BVH阶段）。
bool MIL::TickLoad() {
    if (!s_LoadBegun) return true;

    int processed = 0;
    TaskQueue::ProcTasks(processed); // 消费IO线程投递的GL创建/上传任务

    size_t completed = 0;
    for (const auto& task : s_Tasks) {
        if (task.guard && task.guard->done.load()) ++completed;
    }
    s_CompletedTasks = completed;

    CheckForTimeout(s_LoadStart);

    if (glfwWindowShouldClose(WINDOW::GetWindow())) {
        // 用户关闭窗口：置取消标志让IO任务收尾，避免退出时join卡死
        s_CancelFlag.store(true);
        Loaders::Resource::Shutdown();   // 回收IO线程，避免静态std::thread析构触发std::terminate
        glfwTerminate();
        exit(EXIT_SUCCESS);
    }

    // 阶段1：模型IO全部完成→主线程按配置顺序收集到模型注册表
    if (completed >= s_Tasks.size() && !s_ModelsCollected) {
        s_ModelsDoneTime = steady_clock::now();
        CollectResults(s_Tasks);
        s_ModelsCollected = true;
        std::cout << "[PERF]   模型阶段: "
                  << std::chrono::duration_cast<millisec>(s_ModelsDoneTime - s_LoadStart).count()
                  << " ms" << std::endl;

        // 阶段2：静态几何整理+TinyBVH静态BVH构建全部投递到IO线程（纯CPU，不阻塞主线程）
        StartRayTracingBuild();
    }

    // 阶段3：轮询IO构建结果；完成后在主线程接管CPU数据并上传节点/三角形SSBO
    const bool rtDone = PollRayTracingBuild();

    if (processed == 0 && !rtDone) std::this_thread::sleep_for(millisec(1));
    return s_ModelsCollected && s_RTStage == 2;
}

// 光追阶段（后台）：把已收集的模型整理成世界空间静态几何并交给TinyBVH构建静态BVH。
// 本函数只在主线程调用：仅拷贝模型指针列表并投递IO任务，立即返回。
void MIL::StartRayTracingBuild() {
    s_RTStage = 0;
    s_RTJob.reset();

    auto* project = Projects::Library().Current();
    if (!project) {
        s_RTStage = 2; // 无场景：跳过光追阶段
        s_RTDoneTime = steady_clock::now();
        return;
    }

    auto job = std::make_shared<Loaders::ModelRTBuildJob>();
    s_RTJob = job;
    s_RTStage = 1;

    // 只拷贝指针列表（数量很小），避免IO线程直接访问模型注册表；
    // 模型对象在整个光追构建期间保持只读且不会被释放（清理路径会先WaitPendingRT）。
    std::vector<::Cubewright::Model*> models = ModelRegistry::All();

    RL::EnqueueIOJob([job, models = std::move(models)]() {
        auto finish = [&job]() {
            job->done.store(true, std::memory_order_release);
        };
        try {
            if (MIL::s_CancelFlag.load()) {
                job->cancelled = true;
                finish();
                return;
            }

            // 1)世界空间光追几何快照（三角形+材质索引）
            auto t0 = steady_clock::now();
            job->geometry.Build(models);
            job->geometryMs = std::chrono::duration<double, std::milli>(steady_clock::now() - t0).count();

            if (MIL::s_CancelFlag.load()) {
                job->cancelled = true;
                finish();
                return;
            }

            // 2)两级加速结构：每实例TinyBVH BLAS+实例包围盒TLAS
            t0 = steady_clock::now();
            job->tlas.Build(job->geometry);
            job->tlasMs = std::chrono::duration<double, std::milli>(steady_clock::now() - t0).count();
            job->ok = job->tlas.IsReady();
        } catch (const std::exception& e) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[RT] 光追BVH后台构建异常: " << e.what() << std::endl;
            job->ok = false;
        } catch (...) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[RT] 光追BVH后台构建异常: 未知异常" << std::endl;
            job->ok = false;
        }
        finish();
    });
}

// 光追阶段（主线程）：轮询IO任务是否完成；完成则接管CPU数据并上传SSBO。返回阶段是否结束。
bool MIL::PollRayTracingBuild() {
    if (s_RTStage == 0) return false;
    if (s_RTStage == 2) return true;
    if (!s_RTJob || !s_RTJob->done.load(std::memory_order_acquire)) return false;

    auto* project = Projects::Library().Current();

    const bool ok = s_RTJob->ok;
    const bool cancelled = s_RTJob->cancelled;
    const double geometryMs = s_RTJob->geometryMs;
    const double tlasMs = s_RTJob->tlasMs;
    const RT::TLASStats tlasStats = s_RTJob->tlas.GetStats();
    const size_t triCount = tlasStats.blasTriangleCount;

    bool uploaded = false;
    double uploadMs = 0.0;
    if (project && ok && !cancelled && !s_CancelFlag.load()) {
        // 主线程接管IO线程构建好的CPU结果（不触碰GPU），随后创建/填充节点与三角形SSBO
        const auto uploadStart = steady_clock::now();
        project->GetGeometryUpdater().Install(std::move(s_RTJob->geometry), std::move(s_RTJob->tlas));
        uploaded = project->GetGeometryUpdater().Upload();
        uploadMs = std::chrono::duration<double, std::milli>(steady_clock::now() - uploadStart).count();
    }

    s_RTDoneTime = steady_clock::now();
    if (DEBUG_INFO_LV > 0) {
        if (uploaded) {
            const double totalMs = std::chrono::duration<double, std::milli>(s_RTDoneTime - s_ModelsDoneTime).count();
            std::cout << "[PERF]   光追TLAS/BLAS阶段: " << std::fixed << std::setprecision(1) << totalMs
                      << " ms (IO整理几何快照 " << geometryMs << " ms + IO构建TLAS/BLAS " << tlasMs
                      << " ms; 主线程上传 " << uploadMs << " ms; 实例 " << tlasStats.instanceCount
                      << ", TLAS 节点 " << tlasStats.tlasNodeCount
                      << ", BLAS 节点 " << tlasStats.blasNodeCount
                      << ", 三角形 " << triCount << ")" << std::endl;
        } else if (!ok && !cancelled) {
            std::cerr << "[RT] 光追阶段未生成有效BVH，已跳过上传" << std::endl;
        } else if (cancelled) {
            std::cout << "[RT] 光追BVH构建已取消" << std::endl;
        } else if (ok) {
            std::cout << "[RT] 光追BVH为空（场景无有效三角形），无SSBO需要上传" << std::endl;
        }
    }

    s_RTJob.reset();
    s_RTStage = 2;
    return true;
}

// 清理/中止前调用：等待在途光追IO任务结束并丢弃其结果
void MIL::WaitPendingRT() {
    if (s_RTJob) {
        while (!s_RTJob->done.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(millisec(2));
        }
        s_RTJob.reset();
    }
    s_RTStage = 0;
}

// 收尾阶段：加载光源、刷新面板（主线程；模型收集与光追阶段已在TickLoad中完成）
void MIL::EndLoad() {
    if (!s_LoadBegun) return;

    // 兜底：若调用方没有走TickLoad的完整循环，则同步补齐模型收集与光追阶段
    if (!s_ModelsCollected) {
        CollectResults(s_Tasks);
        s_ModelsCollected = true;
        s_ModelsDoneTime = steady_clock::now();
        std::cout << "[PERF]   模型阶段: "
                  << std::chrono::duration_cast<millisec>(s_ModelsDoneTime - s_LoadStart).count()
                  << " ms" << std::endl;
    }

    auto* project = Projects::Library().Current();

    if (s_RTStage != 2) {
        if (project) project->GetGeometryUpdater().BuildBlocking();
        s_RTDoneTime = steady_clock::now();
        s_RTStage = 2;
    }

    if (project) {
        const auto& info = project->GetProjectInfo();
        // 项目灯光来自项目文件（.cwproj）的lights[]（解析时已转换为运行时加载器可读的扁平条目）
        if (const Projects::ProjectArchive* archive = info.archive.get()) {
            json lightsArr = json::array();
            for (const auto& l : archive->lights) lightsArr.push_back(l.loaderEntry);
            auto lightResult = Prefabs::LoadLightsFromJson(lightsArr);

            for (auto* light : lightResult.dirLights) project->AddDirLight(light);
            for (auto* light : lightResult.pointLights) project->AddPointLight(light);
            for (auto* light : lightResult.spotLights) project->AddSpotLight(light);
            for (auto* light : lightResult.skyLights) project->AddSkyLight(light);
            for (auto* light : lightResult.areaLights) project->AddAreaLight(light);
        }
    }
    const auto lightsDone = steady_clock::now();
    std::cout << "[PERF]   光源阶段: " << std::chrono::duration_cast<millisec>(lightsDone - s_RTDoneTime).count() << " ms" << std::endl;

    UI::PanelUpdate();
    const auto panelDone = steady_clock::now();
    std::cout << "[PERF]   面板阶段: " << std::chrono::duration_cast<millisec>(panelDone - lightsDone).count() << " ms" << std::endl;

    INPUTS::SetCursorMode(INPUTS::CursorMode::Captured);

    s_isInitPhase = false;
    const auto loadMs = std::chrono::duration_cast<millisec>(steady_clock::now() - s_LoadStart).count();
    std::cout << "[PERF] 场景资源加载总耗时: " << loadMs << " ms" << std::endl;
    if (DEBUG_INFO_LV > 1) std::cout << "---[INITER] 模型加载已完成" << std::endl;

    s_Tasks.clear();
    s_CompletedTasks = 0;
    s_LoadBegun = false;
    s_ModelsCollected = false;
    s_RTStage = 0;
    s_RTJob.reset();
}

void MIL::AbortLoad() {
    // 1)置取消标志：让仍在Assimp/LOD循环里的IO任务尽快收尾。
    s_CancelFlag.store(true);

    // 2)等待在途光追构建结束（它正在读取模型几何），再丢弃结果
    WaitPendingRT();

    s_Tasks.clear();
    s_CompletedTasks = 0;
    s_LoadBegun = false;
    s_isInitPhase = false;
    s_ModelsCollected = false;
    s_PreloadedPrefabs.clear();
}

float MIL::GetLoadProgress() {
    if (!s_LoadBegun) return 0.0f;

    // 光追阶段：模型已完成（0.95），BVH构建/上传占最后收尾前的进度
    if (s_RTStage == 1) return 0.96f;
    if (s_RTStage == 2) return 0.98f;

    const float tracker = ProgressTracker::Get().GetOverallProgress() * 0.95f;
    const float byModels = s_Tasks.empty()
        ? 0.0f
        : static_cast<float>(s_CompletedTasks) / static_cast<float>(s_Tasks.size()) * 0.95f;
    return std::clamp(std::max(tracker, byModels), 0.0f, 0.95f);
}

// 准备阶段（主线程）：创建Model、应用属性、创建着色器（含GL操作）
void MIL::PrepareTask(ModelLoadTask& task) {
    task.guard->model = new ::Cubewright::Model(task.path);
    task.guard->model->InitModelAttri(task.config);
    task.guard->model->CreateShader();
}

// 启动加载：通过LoadAsync把Assimp解析投递到IO线程池，立即返回不阻塞
void MIL::StartLoad(ModelLoadTask& task) {
    const GuardPtr guard = task.guard; // 拷贝共享所有权，供在途回调持有
    guard->loader = new ML(task.path, guard->model);
    guard->loader->SetCancelFlag(&s_CancelFlag);
    guard->model->SetLoadingMarker() = true;

    const string path = task.path;
    guard->loader->LoadAsync([guard, path]() {
        const auto ms = std::chrono::duration_cast<millisec>(
            steady_clock::now() - s_ParallelStart).count();
        if (DEBUG_INFO_LV > 0) std::cout << "[PERF]   模型完成: " << path
            << " (" << ms << " ms)" << std::endl;
        guard->done.store(true);
    });
}

// 统一等待所有模型完成，主线程持续消费GL任务队列
void MIL::WaitForAll(std::vector<ModelLoadTask>& tasks, const timepoint_steady& start_time) {
    const size_t total = tasks.size();
    size_t completed = 0;

    while (completed < total) {
        int processed = 0;
        TaskQueue::ProcTasks(processed); // 消费所有模型投递的主线程GL任务

        // 统计已完成数量
        completed = 0;
        for (const auto& task : tasks) {
            if (task.guard && task.guard->done.load()) ++completed;
        }

        CheckForTimeout(start_time);

        if (glfwWindowShouldClose(WINDOW::GetWindow())) {
            s_CancelFlag.store(true);
            Loaders::Resource::Shutdown();
            glfwTerminate();
            exit(EXIT_SUCCESS);
        }
        if (processed == 0) std::this_thread::sleep_for(millisec(1));
    }
}

// 按配置顺序收集到全局模型列表（保证UI顺序稳定）
void MIL::CollectResults(std::vector<ModelLoadTask>& tasks) {
    for (auto& task : tasks) {
        const GuardPtr& guard = task.guard;
        if (!guard) continue;
        // 成功：仅在未被取消且确实完成时才接收模型
        if (guard->done.load() && guard->model && !guard->failed.load()
            && !s_CancelFlag.load()) {
            if (!task.preloadKey.empty()) {
                guard->model->SetPrefabInstance(true); // 自定义模型预制体：归预制体列表管理
                s_PreloadedPrefabs[task.preloadKey] = guard->model;
            }
            ModelRegistry::Add(guard->model);
            guard->modelTransferred.store(true);
            ValidateModelData(guard->model);
            if (DEBUG_INFO_LV > 0) std::cout << "\n[INITER] 成功加载模型: " << task.path << std::endl;
        } else {
            if (DEBUG_INFO_LV > 0) std::cerr << "[INITER_ERROR] 模型加载失败或取消: " << task.path << std::endl;
        }
    }
}

::Cubewright::Model* MIL::TakePreloadedPrefabModel(const string& key) {
    auto it = s_PreloadedPrefabs.find(key);
    if (it == s_PreloadedPrefabs.end()) return nullptr;
    ::Cubewright::Model* model = it->second;
    s_PreloadedPrefabs.erase(it);
    return model;
}

void MIL::LoadPrefabModelAsync(const string& objPath, const Utils::ModelConfig& config,
                               std::function<void(::Cubewright::Model*)> onDone) {
    StartAsyncModelLoad(objPath, config, std::move(onDone), true);
}

uint64_t MIL::LoadArchiveModelAsync(const string& projectDir, const Projects::ArchiveModel& entry,
                                    std::function<void(::Cubewright::Model*)> onDone) {
    const Utils::ModelConfig config = MakeConfigFromArchive(entry, projectDir + "/");
    const string fullPath = config.baseDir + config.path;
    std::error_code ec;
    if (!fs::is_regular_file(fs::path(fullPath), ec) || ec) {
        std::cerr << "[INITER_ERROR] 模型文件不存在，无法加载: " << fullPath << std::endl;
        if (onDone) onDone(nullptr);
        return 0;
    }
    return StartAsyncModelLoad(fullPath, config, std::move(onDone), false);
}

uint64_t MIL::StartAsyncModelLoad(const string& objPath, const Utils::ModelConfig& config,
                                  std::function<void(::Cubewright::Model*)> onDone, bool prefabInstance) {
    auto guard = std::make_shared<LoadGuard>();
    auto* model = new ::Cubewright::Model(objPath);
    model->InitModelAttri(config);
    model->CreateShader();

    auto* loader = new ML(objPath, model);
    loader->SetCancelFlag(&s_PrefabCancel);
    model->SetLoadingMarker() = true;
    guard->model = model;
    guard->loader = loader;

    auto job = std::make_shared<PrefabAsyncJob>();
    job->id = s_NextAsyncJobId.fetch_add(1, std::memory_order_relaxed);
    job->guard = guard;
    job->path = objPath;
    job->onDone = std::move(onDone);
    job->prefabInstance = prefabInstance;
    s_PrefabAsyncJobs.push_back(job);

    // 登记进度追踪（让进度条能反映模型文件解析与几何/LOD处理进度）
    ProgressTracker::Get().AddResource(ProgressTracker::MODEL_FILE, objPath);
    ProgressTracker::Get().AddResource(ProgressTracker::MODEL_GEOMETRY, objPath);

    // 只在IO线程做解析/几何构建；网格GPU上传改由主线程PollPrefabModelLoads分帧推进，
    // 避免大模型一次性上传全部VBO/EBO造成界面长时间未响应。
    const uint64_t jobId = job->id;
    loader->LoadAsyncIO([job]() {
        job->ioDone.store(true, std::memory_order_release);
    });
    return jobId;
}

bool MIL::QueryAsyncLoadProgress(uint64_t jobId, AsyncLoadProgress& out) {
    out = AsyncLoadProgress{};
    if (jobId == 0) return false;
    for (const auto& job : s_PrefabAsyncJobs) {
        if (!job || job->id != jobId) continue;
        out.found = true;
        out.ioDone = job->ioDone.load(std::memory_order_acquire);
        out.io = job->ioProgress;
        if (out.ioDone && job->uploadStarted) {
            out.upload = job->uploadTotalBytes > 0
                ? std::clamp(static_cast<float>(job->uploadDoneBytes) / static_cast<float>(job->uploadTotalBytes), 0.0f, 1.0f)
                : 1.0f;
            out.uploading = job->uploadDoneBytes < job->uploadTotalBytes;
            out.total = 0.55f + 0.45f * out.upload;
        } else if (out.ioDone) {
            out.total = 0.55f;
        } else {
            out.total = 0.55f * out.io;
        }
        return true;
    }
    return false;
}

// 主循环每帧调用：分帧上传网格GPU资源、完成主线程回调并把成功加载的模型加入模型注册表
void MIL::PollPrefabModelLoads() {
    if (s_PrefabAsyncJobs.empty()) return;
    const auto frameStart = steady_clock::now();
    constexpr auto kUploadBudget = std::chrono::milliseconds(6); // 每帧网格上传时间预算
    bool frameBudgetUsed = false;
    for (auto it = s_PrefabAsyncJobs.begin(); it != s_PrefabAsyncJobs.end(); ) {
        auto job = *it;
        if (!job || !job->guard) { it = s_PrefabAsyncJobs.erase(it); continue; }

        // 阶段1：IO线程解析模型（Assimp +材质贴图+ LOD），完成后才开始上传GPU资源
        if (!job->ioDone.load(std::memory_order_acquire)) {
            const float fileP = ProgressTracker::Get().GetResourceProgress(ProgressTracker::MODEL_FILE, job->path);
            const float geoP = ProgressTracker::Get().GetResourceProgress(ProgressTracker::MODEL_GEOMETRY, job->path);
            job->ioProgress = std::clamp(0.35f * std::max(fileP, 0.0f) + 0.65f * std::max(geoP, 0.0f), 0.0f, 1.0f);
            ++it;
            continue;
        }

        // 阶段2：主线程分帧上传所有网格的VBO/EBO（每帧限时，大模型分多帧完成，界面保持响应）
        if (!job->guard->done.load(std::memory_order_acquire)) {
            const bool cancelled = s_PrefabCancel.load() || job->discard.load();
            ::Cubewright::Model* model = job->guard->model;
            if (model && !cancelled) {
                auto& meshes = model->GetMeshes();
                if (!job->uploadStarted) {
                    job->uploadStarted = true;
                    job->uploadMeshIndex = 0;
                    job->uploadDoneBytes = 0;
                    job->uploadTotalBytes = 0;
                    for (const auto& mesh : meshes) job->uploadTotalBytes += mesh.UploadByteSize();
                }
                bool didAny = false;
                while (job->uploadMeshIndex < meshes.size()) {
                    if (didAny && frameBudgetUsed) break; // 已有其他任务耗尽本帧预算：本任务至少推进一个网格
                    auto& mesh = meshes[job->uploadMeshIndex];
                    const size_t bytes = mesh.UploadByteSize();
                    mesh.UploadGL();
                    job->uploadDoneBytes += bytes;
                    ++job->uploadMeshIndex;
                    didAny = true;
                    if (steady_clock::now() - frameStart >= kUploadBudget) {
                        frameBudgetUsed = true;
                        break;
                    }
                }
                if (job->uploadMeshIndex >= meshes.size()) {
                    for (auto& mesh : meshes) mesh.UpdateTextures(mesh.m_textures);
                    model->SetMeshMarker().store(true, std::memory_order_release);
                    model->SetLoadingMarker() = false;
                    job->guard->done.store(true, std::memory_order_release);
                }
            } else {
                if (model) {
                    model->SetMeshMarker().store(true, std::memory_order_release);
                    model->SetLoadingMarker() = false;
                }
                job->guard->done.store(true, std::memory_order_release);
            }
        }

        // 阶段3：完成（加入注册表并回调）
        if (job->guard->done.load(std::memory_order_acquire)) {
            ::Cubewright::Model* model = job->guard->model;
            const bool ok = model && !job->guard->failed.load() && !s_PrefabCancel.load()
                            && !job->discard.load();
            if (ok) {
                job->guard->modelTransferred.store(true);
                if (job->prefabInstance) model->SetPrefabInstance(true); // 运行期放置的自定义模型预制体
                ModelRegistry::Add(model);
            }
            auto callback = job->onDone;
            it = s_PrefabAsyncJobs.erase(it);
            // 先移除任务（未转移的model与loader由guard析构释放），再通知放置逻辑
            if (callback) callback(ok ? model : nullptr);
        } else {
            ++it;
        }
    }
}

void MIL::CancelPendingPrefabLoads() {
    if (s_PrefabAsyncJobs.empty()) return;
    s_PrefabCancel.store(true);
    // 等待在途IO加载收尾：期间持续消费主线程任务（贴图上传/完成回调都在主线程队列），
    // 并泵送事件避免窗口在切场景时被系统判定未响应。
    const auto deadline = steady_clock::now() + seconds(30);
    while (!s_PrefabAsyncJobs.empty() && steady_clock::now() < deadline) {
        int processed = 0;
        TaskQueue::ProcTasks(processed);
        bool removed = false;
        for (auto it = s_PrefabAsyncJobs.begin(); it != s_PrefabAsyncJobs.end(); ) {
            auto job = *it;
            // IO阶段结束后（或整体已完成）即可丢弃：此后主线程尚未上传的网格由guard析构统一释放
            if (!job || !job->guard ||
                !(job->ioDone.load(std::memory_order_acquire) || job->guard->done.load(std::memory_order_acquire))) {
                ++it;
                continue;
            }
            // 丢弃结果：不转移model，guard析构时统一delete loader与model
            it = s_PrefabAsyncJobs.erase(it);
            removed = true;
        }
        if (!removed) std::this_thread::sleep_for(millisec(1));
        if (glfwWindowShouldClose(WINDOW::GetWindow())) break;
    }
    // 兜底：若超时仍有残留（极端异常），标记丢弃并清空回调，由后续Poll在加载完成后释放模型
    for (auto& job : s_PrefabAsyncJobs) {
        if (!job) continue;
        job->discard.store(true);
        job->onDone = nullptr;
    }
    s_PrefabCancel.store(false);
}

void MIL::LoadSingleModel(const string& model_path, const Utils::ModelConfig& config) {

    try {
        // 创建模型实例
        ::Cubewright::Model* model = new ::Cubewright::Model(model_path);

        // 设置加载装填
        std::atomic<bool> model_loaded{false};

        // 创建模型加载器实例，并绑定当前函数创建的model指针
        ML model_loader(model_path, model);

        // 应用参数到模型数据上
        model->InitModelAttri(config);

        // 创建模型着色器
        model->CreateShader();

        LoadModelData(model_loaded, &model_loader, !DEBUG_SYNC_MODE);
        WaitForModelLoad(model_loaded);
        
        // 储存创建好的model指针
        ModelRegistry::Add(model);
        ValidateModelData(model);
        
        if(DEBUG_INFO_LV > 0) std::cout << "\n[INITER] 成功加载模型: " << model_path << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "[INITER_ERROR] 模型加载失败: " << model_path << " - " << e.what() << std::endl;
        
        throw; // 向上传递异常以终止初始化
    }
}

// 加载模型数据的核心逻辑
void MIL::LoadModelData(std::atomic<bool>& model_loaded, ML* model_loader, bool async_mode) {
    if (async_mode) model_loader->LoadAsync([&]{ model_loaded.store(true); });
    else model_loader->LoadSync([&]{ model_loaded.store(true); });
}

// 监控加载状态的等待循环
void MIL::WaitForModelLoad(std::atomic<bool>& model_loaded) {
    auto start_time = steady_clock::now();
    auto& tracker = Loaders::ProgressTracker::Get();
    
    while (!model_loaded.load()) {
        int processed = 0;
        TaskQueue::ProcTasks(processed);

        CheckForTimeout(start_time);

        // 检查窗口关闭
        if (glfwWindowShouldClose(WINDOW::GetWindow())) {
            Loaders::Resource::Shutdown();
            glfwTerminate();
            exit(EXIT_SUCCESS);
        }
        // 无任务时让出CPU
        if (processed == 0) std::this_thread::sleep_for(millisec(10));
    }
}

// 超时检测
void MIL::CheckForTimeout(const timepoint_steady& start_time) {

    constexpr auto timeout = seconds(120);
    if (steady_clock::now() > start_time + timeout) {
        // 置取消标志，让在途IO任务尽早收尾；随后抛异常由UI走AbortLoad清理。
        s_CancelFlag.store(true);
        throw std::runtime_error("[INITER_ERROR] 模型加载超时");
    }
}

// 模型数据验证
void MIL::ValidateModelData(::Cubewright::Model* model) {
    if (model->bounds.Rad < 0.01f) {
        std::cerr << "[INITER_ERROR] 模型包围球异常，可能未正确加载顶点数据" << std::endl;
        // 这里可以添加更多验证逻辑，比如检查顶点数量等
    }
}
} // namespace Cubewright
