// include/main/global_variables.h
#pragma once

// 注意:该头文件必须要在init_inc.h下面包含

namespace Cubewright {
// 全局变量(生命周期是到程序结束)
ModelPtrArray MODEL_POINTERS;

// 管理器
SceneMng* SCENE_MNG; LightMng* LIGHT_MNG; ModelMng* MODEL_MNG;

// 同步模式（debug安全模式）：默认关闭，即默认使用异步加载
bool DEBUG_SYNC_MODE = false, RAY_TRACING_ENABLED = false, RT_DEBUG = false, RT_PATH_TRACING = false;
// 单次光线追踪 + 混合渲染模式（渲染管线档位 1）
bool RT_HYBRID = false;
// 编辑面板正在拖动几何预制体变换控件：路径追踪据此跳过防抖，立即重建几何以实时跟手
bool RT_INTERACTIVE_EDIT = false;
// LOD系统总开关（默认开启；-nolod关闭以便性能对比）
bool DEBUG_LOD_ENABLED = true;
unsigned int DEBUG_INFO_LV = 0;
const char* APPLICATION_VERSION = "1.2.0(Beta261220)";
}
