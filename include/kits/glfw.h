// include/kits/glfw.h
#pragma once

// GLFW窗口/输入平台层（Vulkan后端不创建图形上下文）
// 让 glfw3.h 一并提供 Vulkan 相关声明（glfwCreateWindowSurface / glfwGetRequiredInstanceExtensions）
#ifndef GLFW_INCLUDE_VULKAN
#define GLFW_INCLUDE_VULKAN
#endif
#include "GLFW/glfw3.h"
