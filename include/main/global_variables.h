// include/main/global_variables.h
#pragma once

// 注意:该头文件需在pch.h之后包含

namespace Cubewright {
// 全局运行时开关（生命周期到程序结束）

// 同步模式（debug安全模式）：默认关闭，即默认使用异步加载
bool DEBUG_SYNC_MODE = false, RAY_TRACING_ENABLED = false, RT_DEBUG = false, RT_PATH_TRACING = false;
// 单次光线追踪+混合渲染模式（渲染管线档位1）
bool RT_HYBRID = false;
// 编辑面板正在拖动几何预制体变换控件：路径追踪据此跳过防抖，立即重建几何以实时跟手
bool RT_INTERACTIVE_EDIT = false;
// LOD系统总开关（默认开启；-nolod关闭以便性能对比）
bool DEBUG_LOD_ENABLED = true;
unsigned int DEBUG_INFO_LV = 0;
// 自动化截图/启动命令行选项（-project/-cam/-shot/-frames）：空/默认表示不启用
string CLI_PROJECT_ID;          // 启动后自动进入的场景ID（-project <id>）
string CLI_OPEN_PROJECT_FILE;   // 双击关联.cwproj时传入的场景文件路径
bool CLI_HAS_CAM = false;     // 是否用-cam覆盖相机
vec3 CLI_CAM_POS{0.0f};       // -cam x y z yaw pitch
float CLI_CAM_YAW = 90.0f, CLI_CAM_PITCH = 0.0f;
string CLI_SHOT_PATH;         // -shot <png路径>：加载稳定后截图并退出
int CLI_SHOT_FRAMES = 90;     // -frames <N>：加载完成后等待的渲染帧数
const char* APPLICATION_VERSION = "1.4.0 (Beta261230)";
}
