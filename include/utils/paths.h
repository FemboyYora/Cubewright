// include/utils/paths.h
// 跨平台路径解析工具。资源目录基于可执行文件位置定位，不再依赖“工作目录必须是 bin/”。
#pragma once


namespace Cubewright::Paths {

// 可执行文件所在目录（绝对路径，统一使用 '/' 分隔，不含末尾斜杠；无法确定时返回空串）
std::string ExecutableDir();

// resources 根目录（绝对路径，统一使用 '/' 分隔，不含末尾斜杠）
// 解析顺序：
//   1. 环境变量 CUBEWRIGHT_RESOURCE_DIR（若目录存在）
//   2. 可执行文件目录：../resources（源码树 bin/ 布局）、./resources（便携/安装布局）、
//      ../Resources（macOS .app 的 Contents/Resources）
//   3. 当前工作目录：../resources、./resources（兼容旧启动方式）
//   4. 编译期源码目录 <source>/resources（兜底）
const std::string& ResourcesDir();

// 拼接 resources 下的相对路径（relativePath 使用 '/' 或 '\\' 分隔；保留末尾斜杠）
std::string ResourcePath(const std::string& relativePath);

} // namespace Cubewright::Paths
