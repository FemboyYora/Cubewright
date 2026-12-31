// include/utils/defines.h
#pragma once

#include "utils/paths.h"

// 资源路径宏：运行时基于可执行文件位置解析resources根目录（不再依赖“工作目录必须是bin/”）

// 预设库路径（预留，当前仅存放原始模型资源，暂未实装预设库功能）
#define PREFAB_PATH (Cubewright::Paths::ResourcePath("prefabs/"))

// 纹理路径
#define TEX_PATH (Cubewright::Paths::ResourcePath("textures/"))

// 图标路径
#define ICON_PATH (Cubewright::Paths::ResourcePath("textures/icon/"))

// 字体路径
#define FONT_PATH (Cubewright::Paths::ResourcePath("fonts/"))

// 着色器路径
// 着色器运行时路径：resources/shaders下仅存放预编译的 .spv/.refl（Slang源码位于src/shaders）。
// 模型/场景中仍以 .slang作为标识名，由Shader映射到同目录下的 .vert.spv/.frag.spv等产物。
#define VSH_PATH (Cubewright::Paths::ResourcePath("shaders/vertex/"))
#define FSH_PATH (Cubewright::Paths::ResourcePath("shaders/fragment/"))
#define GSH_PATH (Cubewright::Paths::ResourcePath("shaders/geometry/"))
#define CSH_PATH (Cubewright::Paths::ResourcePath("shaders/compute/"))
#define PTX_PATH (Cubewright::Paths::ResourcePath("shaders/ptx/"))

// 项目根目录（默认位于用户文档目录，可在设置中修改；项目为独立的.cwproj内容包）
#define PROJECT_DIR (Cubewright::Paths::ProjectsDir())
#define PROJECT_FILE_EXT ".cwproj"
#define PROJECT_SCHEMA "cubewright.cwproj/1"

// π单精度
#define FLOAT_PI 3.1415926535f
// π双精度
#define DOUBLE_PI 3.14159265358979323846
