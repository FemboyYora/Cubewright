// src/ui/operations/model_operations.cpp
// 模型耗时操作协调器实现：两阶段导入（IO复制/主线程提交）、异步加载、异步卸载，
// 分帧推进并同步等待光追几何/纹理数组更新，全程显示全屏进度遮罩。
#include "pch.h"
#include "ui/operations/model_operations.h"
#include "ui/overlays/task_overlay.h"
#include "ui/toast.h"
#include "ui/edit/model_table.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "loaders/model_initer.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/ray_tracing/geometry_updater.h"

namespace Cubewright {
extern bool RT_PATH_TRACING;
}

namespace Cubewright::UI::ModelOps {

namespace {

using Clock = std::chrono::steady_clock;

enum class Kind { None, Import, Load, Unload };
enum class Stage { None, ImportCopy, ImportLoad, ImportSync, LoadWait, LoadSync, UnloadWait };

struct State {
    Kind kind = Kind::None;
    Stage stage = Stage::None;
    Clock::time_point opStart{};
    Clock::time_point stageStart{};

    // 导入
    std::shared_ptr<Projects::ModelImportJob> importJob;
    string projectDir;
    string targetName; // 导入成功后要刷新的场景目录 / 选中的模型显示名

    // 异步模型加载
    uint64_t milJob = 0;
    bool loadDone = false;
    bool loadOk = false;

    // 卸载/加载完成回调
    std::function<void(bool)> onLoadDone;
    std::function<void()> onUnloadDone;

    // 进度平滑（单调递增，避免回退）
    float target = 0.0f;
    float shown = 0.0f;
    Clock::time_point lastTick{};
    int syncStableFrames = 0;
};

State s_Op;

float Crawl(float elapsedSec, float tauSec) {
    if (elapsedSec <= 0.0f) return 0.0f;
    return 1.0f - std::exp(-elapsedSec / std::max(tauSec, 0.05f));
}

float SinceSec(Clock::time_point t) {
    return std::chrono::duration<float>(Clock::now() - t).count();
}

// 当前场景是否已完成光追侧同步：几何快照已上传且路径追踪已用该TLAS完成一帧、
// 纹理数组分帧更新完成（未启用路径追踪时只要求几何同步）
bool IsGeometrySynced() {
    auto* project = Projects::Library().Current();
    if (!project) return true;
    auto& gu = project->GetGeometryUpdater();
    if (!gu.IsSyncedToGeometry()) return false;
    if (!RT_PATH_TRACING) return true;
    // 场景无几何（如卸载了最后一个模型）或光追尚未就绪：没有可等待的路径追踪帧
    if (!gu.IsReady() || gu.Geometry().IsEmpty() || !RT::PathTracer::IsReady()) return true;
    const uint64_t gen = gu.GpuBuffer().GetGeneration();
    if (gen == 0) return true;
    return RT::PathTracer::IsSyncedWithTlas(gen);
}

void ResetState() {
    s_Op = State{};
}

void FailOperation(const string& message) {
    ResetState();
    TaskOverlay::End();
    if (!message.empty()) UI::Toast::Show(message, true);
}

void UpdateOverlayProgress(float target, float dt) {
    target = std::clamp(target, 0.0f, 0.99f);
    if (target < s_Op.target) target = s_Op.target; // 进度只增不减
    s_Op.target = target;
    // 指数平滑追赶，避免每帧突变；保证不超过目标
    const float k = 1.0f - std::exp(-std::max(dt, 0.001f) * 10.0f);
    s_Op.shown += (target - s_Op.shown) * k;
    if (s_Op.shown > target) s_Op.shown = target;
    TaskOverlay::SetProgress(std::clamp(s_Op.shown, 0.0f, 1.0f));
}

// 启动异步模型加载并接入回调（导入/“加载该模型”共用）
void BeginAsyncModelLoad(const string& projectDir, const Projects::ArchiveModel& entry) {
    s_Op.loadDone = false;
    s_Op.loadOk = false;
    s_Op.milJob = MIL::LoadArchiveModelAsync(projectDir, entry, [](::Cubewright::Model* model) {
        s_Op.loadDone = true;
        s_Op.loadOk = (model != nullptr);
    });
}

// 计算异步加载阶段显示进度（真实进度0..1，用时间爬升兜底避免进度条长时间不动）
float AsyncLoadDisplayProgress(float elapsedSec) {
    float prog = 0.0f;
    if (s_Op.milJob != 0) {
        MIL::AsyncLoadProgress p;
        if (MIL::QueryAsyncLoadProgress(s_Op.milJob, p)) prog = p.total;
    }
    // IO解析（Assimp/LOD/贴图解码）没有细粒度反馈时，用渐近曲线保证前进感
    const float crawl = 0.15f + 0.80f * Crawl(elapsedSec, 4.0f);
    return std::clamp(std::max(prog, crawl * 0.95f), 0.0f, 1.0f);
}

bool FinishImportSync(bool success, const string& error = string()) {
    const string name = s_Op.targetName;
    if (!success) {
        const string msg = error.empty() ? L("import_model.err_load")
                                         : (L("import_model.err_import") + " " + error);
        FailOperation(msg);
        // 导入条目可能已写入场景文件（仅运行时加载失败）：刷新列表以显示未加载卡片
        CMTP::RebuildAvailableModelList();
        return true;
    }
    ResetState();
    TaskOverlay::SetProgress(1.0f);
    TaskOverlay::End();
    CMTP::RebuildAvailableModelList();
    CMTP::SelectModelByName(name);
    UI::Toast::Show(L("import_model.success"));
    return true;
}

void FinishLoadOp(bool ok) {
    auto cb = std::move(s_Op.onLoadDone);
    ResetState();
    TaskOverlay::SetProgress(1.0f);
    TaskOverlay::End();
    if (cb) cb(ok);
}

void FinishUnloadOp() {
    auto cb = std::move(s_Op.onUnloadDone);
    ResetState();
    TaskOverlay::SetProgress(1.0f);
    TaskOverlay::End();
    if (cb) cb();
}

} // namespace

bool IsBusy() { return s_Op.kind != Kind::None; }

bool StartImport(const string& projectDir, const Projects::ModelPackage& pkg,
                 const string& displayName, const string& description,
                 const vec3& worldPosition, string& error) {
    if (IsBusy()) {
        error = L("import_model.err_busy");
        return false;
    }
    auto job = Projects::StartImportModelPackage(projectDir, pkg, displayName, description, worldPosition, error);
    if (!job) return false;

    ResetState();
    s_Op.kind = Kind::Import;
    s_Op.stage = Stage::ImportCopy;
    s_Op.opStart = s_Op.stageStart = Clock::now();
    s_Op.lastTick = s_Op.opStart;
    s_Op.importJob = std::move(job);
    s_Op.projectDir = projectDir;

    TaskOverlay::Begin("task.importing_model");
    TaskOverlay::SetProgress(0.0f);
    return true;
}

bool StartLoadModel(const string& projectDir, const Projects::ArchiveModel& entry,
                    const string& displayName, std::function<void(bool)> onDone) {
    if (IsBusy()) return false;
    ResetState();
    s_Op.kind = Kind::Load;
    s_Op.stage = Stage::LoadWait;
    s_Op.opStart = s_Op.stageStart = Clock::now();
    s_Op.lastTick = s_Op.opStart;
    s_Op.projectDir = projectDir;
    s_Op.targetName = displayName.empty() ? entry.name : displayName;
    s_Op.onLoadDone = std::move(onDone);

    TaskOverlay::Begin("task.loading_model");
    TaskOverlay::SetProgress(0.0f);
    BeginAsyncModelLoad(projectDir, entry);
    return true;
}

bool StartUnloadModel(::Cubewright::Model* model, std::function<void()> onDone) {
    if (!model || IsBusy()) return false;
    ResetState();
    s_Op.kind = Kind::Unload;
    s_Op.stage = Stage::UnloadWait;
    s_Op.opStart = s_Op.stageStart = Clock::now();
    s_Op.lastTick = s_Op.opStart;
    s_Op.projectDir = Projects::Library().Current() ? Projects::Library().Current()->GetProjectInfo().resourcePath : string();
    s_Op.onUnloadDone = std::move(onDone);

    TaskOverlay::Begin("task.unloading_model");
    TaskOverlay::SetProgress(0.0f);
    // 立即从场景逻辑列表移除，真正的GPU/CPU释放由主循环延迟队列与分帧同步完成
    model->Unload();
    return true;
}

void Tick() {
    if (s_Op.kind == Kind::None) return;

    const auto now = Clock::now();
    const float dt = std::chrono::duration<float>(now - s_Op.lastTick).count();
    s_Op.lastTick = now;

    switch (s_Op.kind) {
    case Kind::Import: {
        if (s_Op.stage == Stage::ImportCopy) {
            const float p = s_Op.importJob ? Projects::GetImportJobProgress(*s_Op.importJob) : 0.0f;
            UpdateOverlayProgress(0.02f + 0.28f * p, dt);
            if (!s_Op.importJob || !Projects::IsImportJobDone(*s_Op.importJob)) break;
            bool success = false;
            string jobErr;
            Projects::GetImportJobResult(*s_Op.importJob, success, jobErr);
            if (!success) {
                FailOperation(L("import_model.err_import") + " " + jobErr);
                break;
            }
            Projects::ArchiveModel entry;
            string commitErr;
            if (!Projects::CommitImportModelPackage(s_Op.projectDir, s_Op.importJob, entry, commitErr)) {
                FailOperation(L("import_model.err_import") + " " + commitErr);
                break;
            }
            s_Op.importJob.reset();
            s_Op.targetName = entry.name;
            s_Op.stage = Stage::ImportLoad;
            s_Op.stageStart = now;
            UpdateOverlayProgress(0.30f, dt);
            BeginAsyncModelLoad(s_Op.projectDir, entry);
            break;
        }
        if (s_Op.stage == Stage::ImportLoad) {
            const float elapsed = SinceSec(s_Op.stageStart);
            const float sub = AsyncLoadDisplayProgress(elapsed);
            UpdateOverlayProgress(0.30f + 0.48f * sub, dt);
            if (s_Op.loadDone) {
                if (!s_Op.loadOk) {
                    FinishImportSync(false);
                } else {
                    s_Op.stage = Stage::ImportSync;
                    s_Op.stageStart = now;
                    s_Op.syncStableFrames = 0;
                    UpdateOverlayProgress(0.80f, dt);
                }
            }
            break;
        }
        if (s_Op.stage == Stage::ImportSync) {
            const float elapsed = SinceSec(s_Op.stageStart);
            float p;
            if (RT::PathTracer::IsTextureUpdatePending()) {
                p = 0.30f + 0.70f * RT::PathTracer::GetTextureUpdateProgress();
            } else {
                p = 0.12f + 0.85f * Crawl(elapsed, 1.8f);
            }
            UpdateOverlayProgress(0.80f + 0.20f * std::clamp(p, 0.0f, 1.0f), dt);
            if (IsGeometrySynced()) {
                ++s_Op.syncStableFrames;
            } else {
                s_Op.syncStableFrames = 0;
            }
            if (s_Op.syncStableFrames >= 2 || elapsed > 90.0f) {
                FinishImportSync(true);
            }
            break;
        }
        break;
    }
    case Kind::Load: {
        if (s_Op.stage == Stage::LoadWait) {
            const float elapsed = SinceSec(s_Op.stageStart);
            const float sub = AsyncLoadDisplayProgress(elapsed);
            UpdateOverlayProgress(0.02f + 0.68f * sub, dt);
            if (s_Op.loadDone) {
                if (!s_Op.loadOk) {
                    FinishLoadOp(false);
                } else {
                    s_Op.stage = Stage::LoadSync;
                    s_Op.stageStart = now;
                    s_Op.syncStableFrames = 0;
                    UpdateOverlayProgress(0.72f, dt);
                }
            }
            break;
        }
        if (s_Op.stage == Stage::LoadSync) {
            const float elapsed = SinceSec(s_Op.stageStart);
            float p;
            if (RT::PathTracer::IsTextureUpdatePending()) {
                p = 0.30f + 0.70f * RT::PathTracer::GetTextureUpdateProgress();
            } else {
                p = 0.12f + 0.85f * Crawl(elapsed, 1.8f);
            }
            UpdateOverlayProgress(0.70f + 0.30f * std::clamp(p, 0.0f, 1.0f), dt);
            if (IsGeometrySynced()) {
                ++s_Op.syncStableFrames;
            } else {
                s_Op.syncStableFrames = 0;
            }
            if (s_Op.syncStableFrames >= 2 || elapsed > 90.0f) {
                FinishLoadOp(true);
            }
            break;
        }
        break;
    }
    case Kind::Unload: {
        if (s_Op.stage == Stage::UnloadWait) {
            const bool pendingUnload = HasPendingModelUnloads();
            const bool synced = IsGeometrySynced();
            float target = 0.05f + 0.27f * Crawl(SinceSec(s_Op.opStart), 0.9f); // 等待延迟释放
            if (!pendingUnload) {
                float rtP;
                if (RT::PathTracer::IsTextureUpdatePending()) {
                    rtP = RT::PathTracer::GetTextureUpdateProgress();
                } else {
                    rtP = Crawl(SinceSec(s_Op.stageStart), 1.8f);
                }
                const float rtTarget = 0.34f + 0.62f * std::clamp(rtP, 0.0f, 1.0f);
                target = std::max(target, rtTarget);
            }
            UpdateOverlayProgress(target, dt);
            if (!pendingUnload && synced) {
                ++s_Op.syncStableFrames;
            } else {
                s_Op.syncStableFrames = 0;
            }
            if ((s_Op.syncStableFrames >= 2 && !pendingUnload) || SinceSec(s_Op.opStart) > 90.0f) {
                FinishUnloadOp();
            }
            break;
        }
        break;
    }
    case Kind::None:
        break;
    }
}

} // namespace Cubewright::UI::ModelOps
