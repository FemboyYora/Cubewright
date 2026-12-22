# src/CMakeLists.txt

# 收集所有源文件（新增/删除源文件时由 CMake 自动重新配置）
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS
    "*.cpp"
    "*.c"
)

add_executable(${PROJECT_NAME} ${SOURCES} ${APP_ICON_SOURCE})

# Windows子系统：Debug配置保留控制台（查看日志），其余配置为GUI子系统。
# 使用生成器表达式以同时兼容单配置（Ninja/Makefiles）与多配置（VS/Xcode）生成器。
if(WIN32)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        WIN32_EXECUTABLE "$<NOT:$<CONFIG:Debug>>"
    )
    message(STATUS "[Cubewright] Windows 目标：Debug 保留控制台，其余配置隐藏控制台（GUI 子系统）")
endif()

# 判断当前目标架构是否支持x86 AVX2/FMA（ARM 等平台跳过）
set(_CUBEWRIGHT_X86 FALSE)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i[3-6]86)$")
    set(_CUBEWRIGHT_X86 TRUE)
endif()

# 光追几何快照与BVH模块单独开-O2：TinyBVH在-O0下会导致主线程明显停顿。
# TinyBVH的AVX2/FMA内核仅在x86架构启用。
set(_CUBEWRIGHT_RT_GEOMETRY_OPT "")
set(_CUBEWRIGHT_RT_BVH_OPT "")
if(MSVC)
    set(_CUBEWRIGHT_RT_GEOMETRY_OPT "/O2")
    if(_CUBEWRIGHT_X86)
        set(_CUBEWRIGHT_RT_BVH_OPT "/O2;/arch:AVX2")
    else()
        set(_CUBEWRIGHT_RT_BVH_OPT "/O2")
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_CUBEWRIGHT_RT_GEOMETRY_OPT "-O2")
    if(_CUBEWRIGHT_X86)
        set(_CUBEWRIGHT_RT_BVH_OPT "-O2;-mavx2;-mfma")
    else()
        set(_CUBEWRIGHT_RT_BVH_OPT "-O2")
    endif()
endif()

if(_CUBEWRIGHT_RT_GEOMETRY_OPT)
    set_source_files_properties(graphics/ray_tracing/geometry_snapshot.cpp PROPERTIES
        COMPILE_OPTIONS "${_CUBEWRIGHT_RT_GEOMETRY_OPT}"
        SKIP_PRECOMPILE_HEADERS ON
    )
    set_source_files_properties(graphics/ray_tracing/bvh.cpp PROPERTIES
        COMPILE_OPTIONS "${_CUBEWRIGHT_RT_BVH_OPT}"
        SKIP_PRECOMPILE_HEADERS ON
    )
endif()

# 预编译头
target_precompile_headers(${PROJECT_NAME} PRIVATE
    "${CMAKE_SOURCE_DIR}/include/pch.h"
)

# 抑制GCC的psABI变更警告
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE -Wno-psabi)
endif()
