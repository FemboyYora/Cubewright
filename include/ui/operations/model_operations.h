// include/ui/operations/model_operations.h
// 模型耗时操作协调器（导入 / 加载 / 卸载）：
//  - 文件复制在IO线程执行；模型网格GPU上传与路径追踪纹理数组/几何快照更新分帧推进；
//  - 整个过程显示全屏进度遮罩（UI::TaskOverlay），主线程保持响应（不再“未响应”）。
#pragma once
#include "projects/model_importer.h"

namespace Cubewright {
class Model;
}

namespace Cubewright::Projects {
struct ArchiveModel;
}

namespace Cubewright::UI::ModelOps {

// 是否有进行中的模型操作（进度遮罩显示中）
bool IsBusy();

// 主循环每帧调用（在模型异步加载轮询之后）：推进当前操作状态机与进度
void Tick();

// 启动模型导入：参数校验与任务创建在主线程完成（失败返回false并写error）；
// 成功后立即进入全屏进度遮罩，后台复制→写入场景文件→异步加载→等待光追同步→刷新模型列表并选中。
bool StartImport(const string& projectDir, const Projects::ModelPackage& pkg,
                 const string& displayName, const string& description,
                 const vec3& worldPosition, string& error);

// 加载场景存档中已有的模型（模型列表“加载该模型”）；完成时在主线程调用onDone(成功)
bool StartLoadModel(const string& projectDir, const Projects::ArchiveModel& entry,
                    const string& displayName, std::function<void(bool)> onDone);

// 卸载运行时模型（模型列表“卸载模型”）：异步等待延迟释放与光追同步，完成后在主线程调用onDone
bool StartUnloadModel(::Cubewright::Model* model, std::function<void()> onDone = nullptr);

} // namespace Cubewright::UI::ModelOps
