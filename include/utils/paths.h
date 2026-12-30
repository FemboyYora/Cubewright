// include/utils/paths.h
// 跨平台路径解析工具。资源目录基于可执行文件位置定位，不再依赖“工作目录必须是bin/”。
#pragma once


namespace Cubewright::Paths {

// 可执行文件所在目录（绝对路径，统一使用'/'分隔，不含末尾斜杠；无法确定时返回空串）
std::string ExecutableDir();

// resources根目录（绝对路径，统一使用'/'分隔，不含末尾斜杠）
// 解析顺序：
//   1.环境变量CUBEWRIGHT_RESOURCE_DIR（若目录存在）
//   2.可执行文件目录：../resources（源码树bin/布局）、./resources（便携/安装布局）、
//      ../Resources（macOS .app的Contents/Resources）
//   3.当前工作目录：../resources、./resources（兼容旧启动方式）
//   4.编译期源码目录<source>/resources（兜底）
const std::string& ResourcesDir();

// 拼接resources下的相对路径（relativePath使用'/'或'\\'分隔；保留末尾斜杠）
std::string ResourcePath(const std::string& relativePath);

// 在系统文件管理器中打开指定目录（Windows: ShellExecuteW；macOS: open；Linux: xdg-open）。
// 目录不存在或启动失败返回false。
bool OpenDirectory(const std::string& dir);

// 把文件或文件夹移至系统回收站（Windows: SHFileOperationW + FOF_ALLOWUNDO）。
// 成功后原路径不再存在；失败返回false。
bool MoveToRecycleBin(const std::string& path);

// 在系统文件资源管理器中定位并选中指定文件（Windows: explorer /select）。
bool ShowInExplorer(const std::string& filePath);

// 用系统默认关联程序打开指定文件。
bool OpenFile(const std::string& filePath);

} // namespace Cubewright::Paths
