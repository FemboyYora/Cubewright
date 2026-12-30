#项目根目录的CMakeLists.txt
#说明：这里只描述“项目本身”（目标、源码、标准、依赖关系），保持生成器无关；
#       生成器（Ninja / Unix Makefiles / Visual Studio / Xcode ...）和具体工具链
#       （GCC / Clang / MSVC）的选择交给CMakePresets.json或命令行参数。

cmake_minimum_required(VERSION 3.25)

set(PROJECT_NAME "Cubewright")

#只声明语言无关的C/CXX；资源脚本RC仅在Windows下启用
project(${PROJECT_NAME} LANGUAGES C CXX)

#语言标准：C23 / C++23
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

#单配置生成器（Ninja / Unix Makefiles）未指定构建类型时默认Release
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "构建类型：Debug / Release / RelWithDebInfo / MinSizeRel" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

#便于clangd / IDE读取编译数据库（生成器不支持时会被忽略）
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# MSVC下源码含UTF-8中文字符串，必须显式指定源/执行字符集
if(MSVC)
    add_compile_options(/utf-8)
endif()

#输出目录（默认沿用源码树bin/与lib/，程序运行时依赖../resources相对路径）
set(CUBEWRIGHT_RUNTIME_OUTPUT_DIR "${CMAKE_SOURCE_DIR}/bin" CACHE PATH "可执行文件输出目录")
set(CUBEWRIGHT_LIBRARY_OUTPUT_DIR "${CMAKE_SOURCE_DIR}/lib" CACHE PATH "静态库/导入库输出目录")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CUBEWRIGHT_RUNTIME_OUTPUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CUBEWRIGHT_LIBRARY_OUTPUT_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CUBEWRIGHT_LIBRARY_OUTPUT_DIR}")

#应用图标：仅Windows需要RC资源（windres / rc的工作目录不固定，使用绝对路径）
set(APP_ICON_SOURCE "")
if(WIN32)
    enable_language(RC)
    set(APP_ICON_RC "${CMAKE_BINARY_DIR}/app_icon.rc")
    file(WRITE "${APP_ICON_RC}" "1 ICON \"${CMAKE_SOURCE_DIR}/resources/images/icon/Cubewright.ico\"\n")
    set(APP_ICON_SOURCE "${APP_ICON_RC}")
endif()

# ---------------------------------------------------------------------------
#第三方依赖定位
# ---------------------------------------------------------------------------
#目录约定：<root>/include、<root>/lib、<root>/bin
#推荐通过环境变量或同名CMake缓存变量（优先级：-D显式指定>同名环境变量）提供：
#   CUBEWRIGHT_THIRD_PARTY_DIR依赖根目录（如D:/PDT-C；最常用）
#   CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR头文件目录（可选，默认<root>/include）
#   CUBEWRIGHT_THIRD_PARTY_LIB_DIR库目录（可选，默认<root>/lib）
#
#命名说明：采用“项目前缀_用途_DIR”的写法（参考NVIDIA的CUDA_PATH / VULKAN_SDK、
# vcpkg的VCPKG_ROOT、CMake的<Package>_DIR）；加CUBEWRIGHT_前缀可避免与其它工程或
#工具链的通用环境变量（如INCLUDE / LIB）冲突。
set(CUBEWRIGHT_THIRD_PARTY_DIR "" CACHE PATH "第三方依赖根目录（其下应有 include/、lib/、bin/）")
set(CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR "" CACHE PATH "第三方头文件目录；留空时由 CUBEWRIGHT_THIRD_PARTY_DIR 推导")
set(CUBEWRIGHT_THIRD_PARTY_LIB_DIR "" CACHE PATH "第三方库目录；留空时由 CUBEWRIGHT_THIRD_PARTY_DIR 推导")

#缓存未显式指定（-D...）时，读取同名环境变量
if(NOT CUBEWRIGHT_THIRD_PARTY_DIR AND DEFINED ENV{CUBEWRIGHT_THIRD_PARTY_DIR} AND NOT "$ENV{CUBEWRIGHT_THIRD_PARTY_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{CUBEWRIGHT_THIRD_PARTY_DIR}" CUBEWRIGHT_THIRD_PARTY_DIR)
endif()
if(NOT CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR AND DEFINED ENV{CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR} AND NOT "$ENV{CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR}" CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR)
endif()
if(NOT CUBEWRIGHT_THIRD_PARTY_LIB_DIR AND DEFINED ENV{CUBEWRIGHT_THIRD_PARTY_LIB_DIR} AND NOT "$ENV{CUBEWRIGHT_THIRD_PARTY_LIB_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{CUBEWRIGHT_THIRD_PARTY_LIB_DIR}" CUBEWRIGHT_THIRD_PARTY_LIB_DIR)
endif()

#统一内部变量；只提供根目录时自动补全include/lib/bin
set(_CUBEWRIGHT_TP_INCLUDE_DIR "${CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR}")
set(_CUBEWRIGHT_TP_LIB_DIR "${CUBEWRIGHT_THIRD_PARTY_LIB_DIR}")
set(_CUBEWRIGHT_TP_BIN_DIR "")
if(NOT _CUBEWRIGHT_TP_INCLUDE_DIR AND CUBEWRIGHT_THIRD_PARTY_DIR)
    set(_CUBEWRIGHT_TP_INCLUDE_DIR "${CUBEWRIGHT_THIRD_PARTY_DIR}/include")
endif()
if(NOT _CUBEWRIGHT_TP_LIB_DIR AND CUBEWRIGHT_THIRD_PARTY_DIR)
    set(_CUBEWRIGHT_TP_LIB_DIR "${CUBEWRIGHT_THIRD_PARTY_DIR}/lib")
endif()
if(CUBEWRIGHT_THIRD_PARTY_DIR)
    set(_CUBEWRIGHT_TP_BIN_DIR "${CUBEWRIGHT_THIRD_PARTY_DIR}/bin")
elseif(_CUBEWRIGHT_TP_LIB_DIR)
    get_filename_component(_CUBEWRIGHT_TP_BIN_DIR "${_CUBEWRIGHT_TP_LIB_DIR}/../bin" ABSOLUTE)
endif()

if(NOT _CUBEWRIGHT_TP_INCLUDE_DIR OR NOT IS_DIRECTORY "${_CUBEWRIGHT_TP_INCLUDE_DIR}")
    message(FATAL_ERROR
        "未找到第三方依赖头文件目录。请设置环境变量或 CMake 缓存变量 CUBEWRIGHT_THIRD_PARTY_DIR（推荐），"
        "或分别设置 CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR（头文件目录）与 CUBEWRIGHT_THIRD_PARTY_LIB_DIR（库目录）。")
endif()
message(STATUS "[Cubewright] 第三方依赖目录: include=${_CUBEWRIGHT_TP_INCLUDE_DIR}, lib=${_CUBEWRIGHT_TP_LIB_DIR}, bin=${_CUBEWRIGHT_TP_BIN_DIR}")

#检查随项目第三方目录提供的源码/头文件
foreach(_required_dep
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/imgui.cpp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/tinybvh/tiny_bvh.h"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/stb/stb_image.h"
)
    if(NOT EXISTS "${_required_dep}")
        message(FATAL_ERROR "缺少第三方依赖文件：${_required_dep}\n请确认 CUBEWRIGHT_THIRD_PARTY_DIR 指向的依赖目录布局为 <root>/include、<root>/lib、<root>/bin。")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# ImGui（源码随依赖目录提供，编译为静态库）
# ---------------------------------------------------------------------------
add_library(cubewright_imgui STATIC
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/imgui.cpp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/imgui_draw.cpp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/imgui_tables.cpp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/imgui_widgets.cpp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/backends/imgui_impl_glfw.cpp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/backends/imgui_impl_vulkan.cpp"
)
add_library(Cubewright::imgui ALIAS cubewright_imgui)
target_include_directories(cubewright_imgui PUBLIC
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/imgui/backends"
)
if(WIN32)
    #仅Windows需要Win32原生窗口/表面相关声明
    target_compile_definitions(cubewright_imgui PUBLIC VK_USE_PLATFORM_WIN32_KHR)
endif()

# ---------------------------------------------------------------------------
# Vulkan
# ---------------------------------------------------------------------------
add_library(cubewright_vulkan INTERFACE)
if(WIN32 AND _CUBEWRIGHT_TP_BIN_DIR AND EXISTS "${_CUBEWRIGHT_TP_BIN_DIR}/vulkan-1.dll")
    #随依赖目录提供的Vulkan运行时导入库（Windows下可直接链接DLL）
    target_link_libraries(cubewright_vulkan INTERFACE "${_CUBEWRIGHT_TP_BIN_DIR}/vulkan-1.dll")
else()
    find_package(Vulkan REQUIRED)
    target_link_libraries(cubewright_vulkan INTERFACE Vulkan::Vulkan)
endif()

# ---------------------------------------------------------------------------
# GLFW
# ---------------------------------------------------------------------------
add_library(cubewright_glfw INTERFACE)
if(WIN32 AND _CUBEWRIGHT_TP_LIB_DIR AND EXISTS "${_CUBEWRIGHT_TP_LIB_DIR}/libglfw3.dll.a")
    target_link_libraries(cubewright_glfw INTERFACE "${_CUBEWRIGHT_TP_LIB_DIR}/libglfw3.dll.a")
elseif(WIN32 AND _CUBEWRIGHT_TP_LIB_DIR AND EXISTS "${_CUBEWRIGHT_TP_LIB_DIR}/libglfw3.a")
    target_link_libraries(cubewright_glfw INTERFACE "${_CUBEWRIGHT_TP_LIB_DIR}/libglfw3.a")
else()
    find_package(glfw3 3.3 CONFIG QUIET)
    if(TARGET glfw)
        target_link_libraries(cubewright_glfw INTERFACE glfw)
    elseif(TARGET glfw3::glfw)
        target_link_libraries(cubewright_glfw INTERFACE glfw3::glfw)
    else()
        find_package(PkgConfig QUIET)
        if(PKG_CONFIG_FOUND)
            pkg_check_modules(GLFW3 QUIET IMPORTED_TARGET glfw3)
        endif()
        if(TARGET PkgConfig::GLFW3)
            target_link_libraries(cubewright_glfw INTERFACE PkgConfig::GLFW3)
        else()
            message(FATAL_ERROR "未找到 GLFW。Windows 请将 libglfw3 放入依赖目录 lib/；其他平台请安装 glfw3（提供 CMake 包或 pkg-config）。")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Assimp
# ---------------------------------------------------------------------------
add_library(cubewright_assimp INTERFACE)
set(_CUBEWRIGHT_ASSIMP_FOUND FALSE)
if(WIN32 AND _CUBEWRIGHT_TP_LIB_DIR AND EXISTS "${_CUBEWRIGHT_TP_LIB_DIR}/libassimp.dll.a")
    target_link_libraries(cubewright_assimp INTERFACE "${_CUBEWRIGHT_TP_LIB_DIR}/libassimp.dll.a")
    set(_CUBEWRIGHT_ASSIMP_FOUND TRUE)
elseif(WIN32 AND _CUBEWRIGHT_TP_LIB_DIR AND EXISTS "${_CUBEWRIGHT_TP_LIB_DIR}/libassimp.a")
    target_link_libraries(cubewright_assimp INTERFACE "${_CUBEWRIGHT_TP_LIB_DIR}/libassimp.a")
    set(_CUBEWRIGHT_ASSIMP_FOUND TRUE)
else()
    find_package(assimp CONFIG QUIET)
    if(TARGET assimp::assimp)
        target_link_libraries(cubewright_assimp INTERFACE assimp::assimp)
        set(_CUBEWRIGHT_ASSIMP_FOUND TRUE)
    elseif(TARGET assimp)
        target_link_libraries(cubewright_assimp INTERFACE assimp)
        set(_CUBEWRIGHT_ASSIMP_FOUND TRUE)
    else()
        find_package(PkgConfig QUIET)
        if(PKG_CONFIG_FOUND)
            pkg_check_modules(ASSIMP QUIET IMPORTED_TARGET assimp)
        endif()
        if(TARGET PkgConfig::ASSIMP)
            target_link_libraries(cubewright_assimp INTERFACE PkgConfig::ASSIMP)
            set(_CUBEWRIGHT_ASSIMP_FOUND TRUE)
        endif()
    endif()
endif()
if(NOT _CUBEWRIGHT_ASSIMP_FOUND)
    message(FATAL_ERROR "未找到 Assimp。Windows 请将 libassimp 放入依赖目录 lib/；其他平台请安装 assimp（提供 CMake 包或 pkg-config）。")
endif()

# ---------------------------------------------------------------------------
# NVIDIA NRD（降噪库，当前源码为必需依赖）
# ---------------------------------------------------------------------------
find_path(CUBEWRIGHT_NRD_INCLUDE_DIR
    NAMES NRD.h
    HINTS "${_CUBEWRIGHT_TP_INCLUDE_DIR}/NRD/Include" "${_CUBEWRIGHT_TP_INCLUDE_DIR}"
)
find_library(CUBEWRIGHT_NRD_LIBRARY
    NAMES NRD
    HINTS "${_CUBEWRIGHT_TP_LIB_DIR}"
)
if(NOT CUBEWRIGHT_NRD_INCLUDE_DIR OR NOT CUBEWRIGHT_NRD_LIBRARY)
    message(FATAL_ERROR "未找到 NVIDIA NRD（需要 NRD.h 与 NRD 库）。请将 NRD 头文件/库放入依赖目录，或通过 CMAKE_PREFIX_PATH 提供。")
endif()
add_library(cubewright_nrd INTERFACE)
target_include_directories(cubewright_nrd INTERFACE "${CUBEWRIGHT_NRD_INCLUDE_DIR}")
target_link_libraries(cubewright_nrd INTERFACE "${CUBEWRIGHT_NRD_LIBRARY}")

# Lua 5.4（脚本系统）：优先使用依赖目录内的静态库include/lua + lib/liblua54.a
add_library(cubewright_lua INTERFACE)
if(EXISTS "${_CUBEWRIGHT_TP_INCLUDE_DIR}/lua/lua.h")
    target_include_directories(cubewright_lua INTERFACE "${_CUBEWRIGHT_TP_INCLUDE_DIR}/lua")
endif()
if(WIN32 AND EXISTS "${_CUBEWRIGHT_TP_LIB_DIR}/liblua54.a")
    target_link_libraries(cubewright_lua INTERFACE "${_CUBEWRIGHT_TP_LIB_DIR}/liblua54.a")
elseif(EXISTS "${_CUBEWRIGHT_TP_LIB_DIR}/liblua54.a")
    target_link_libraries(cubewright_lua INTERFACE "${_CUBEWRIGHT_TP_LIB_DIR}/liblua54.a")
else()
    find_package(Lua 5.4 QUIET)
    if(LUA_LIBRARIES)
        target_include_directories(cubewright_lua INTERFACE ${LUA_INCLUDE_DIR})
        target_link_libraries(cubewright_lua INTERFACE ${LUA_LIBRARIES})
    else()
        message(FATAL_ERROR "未找到 Lua 5.4：请在依赖目录提供 include/lua/lua.h 与 lib/liblua54.a")
    endif()
endif()

#线程库（Linux下需要-pthread，Windows下为空操作）
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
#项目主体
# ---------------------------------------------------------------------------
add_subdirectory(src)

set_target_properties(${PROJECT_NAME} PROPERTIES
    LINKER_LANGUAGE CXX
)

target_include_directories(${PROJECT_NAME} PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/assimp"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/stb"
    "${_CUBEWRIGHT_TP_INCLUDE_DIR}/NGX"
)

#资源目录兜底路径：可执行文件不在源码树bin/下时仍能定位resources/（可用环境变量CUBEWRIGHT_RESOURCE_DIR覆盖）
target_compile_definitions(${PROJECT_NAME} PRIVATE
    CUBEWRIGHT_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    CUBEWRIGHT_PDT_BIN_DIR="${_CUBEWRIGHT_TP_BIN_DIR}"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    Cubewright::imgui
    cubewright_glfw
    cubewright_assimp
    cubewright_nrd
    cubewright_lua
    cubewright_vulkan
    Threads::Threads
)

if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE setupapi shell32 comdlg32 winmm)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VK_USE_PLATFORM_WIN32_KHR)
endif()
