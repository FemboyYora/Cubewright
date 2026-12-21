// src/graphics/stb_image_resize_impl.cpp
// stb_image_resize2实现单独编译并强制开启O2：
// 调试构建（-O0）下图像缩放是加载/放置预制体时的CPU热点（4K贴图缩放可达数百毫秒）。
#include "pch.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")
#endif
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb/stb_image_resize2.h"
