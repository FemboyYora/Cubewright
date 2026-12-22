<div align="center">

**简体中文** | [English](./README.en.md)

# Cubewright · 方寸造物

**一个用Vulkan 1.3与Slang从零写起的3D游戏（或3D渲染引擎）项目**

[![Vulkan](https://img.shields.io/badge/Vulkan-1.3-A41E22?style=flat-square&logo=vulkan&logoColor=white)](https://www.vulkan.org/)
[![C++](https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus&logoColor=white)](#)
[![Slang](https://img.shields.io/badge/Shaders-Slang-6366f1?style=flat-square)](#)
[![NRD](https://img.shields.io/badge/Denoise-NRD%20REBLUR-76B900?style=flat-square&logo=nvidia&logoColor=white)](#)
[![Platform](https://img.shields.io/badge/Platform-Windows-0078D6?style=flat-square&logo=windows&logoColor=white)](#)
[![Version](https://img.shields.io/badge/Version-1.2.0%20Beta-f97316?style=flat-square)](#更新日志)
[![License](https://img.shields.io/badge/License-MIT-22c55e?style=flat-square)](LICENSE)

作者：**FemboyYora（男娘沫兮花落喵）** · 仓库：[github.com/FemboyYora/Cubewright](https://github.com/FemboyYora/Cubewright)

</div>

> Cubewright是一个以探索计算机图形学和引擎开发为目的、持续迭代的3D游戏（或者3D渲染引擎）项目。它经历了从OpenGL到**Vulkan 1.3**、从GLSL到**Slang**的整体重构，现在同时提供**光栅化**、**光线追踪混合**与**路径追踪**三档管线：软硬件无关的CPU构建TLAS/BLAS、计算着色器遍历、NEE直接光采样、俄罗斯轮盘赌、NVIDIA NRD降噪，以及自动曝光与色调映射，全部跑在一个带编辑器UI的实时窗口里。

## 📸画面预览

  <img src="docs/images/preview_1_1.png" alt="超平坦—白天1（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_1_2.png" alt="超平坦—白天2（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_2_1.png" alt="超平坦—夜晚1（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_2_2.png" alt="超平坦—夜晚2（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_2_3.png" alt="超平坦—夜晚3（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_2_4.png" alt="超平坦—夜晚3（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_3.png" alt="森林—夜晚（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_4.png" alt="Cornell Box（路径追踪）" style="height: 80px;"> <img src="docs/images/preview_5.png" alt="主界面" style="height: 80px;"> <img src="docs/images/preview_6.png" alt="浅色主题风格" style="height: 80px;"> <img src="docs/images/preview_7.png" alt="预设库面板与编辑面板" style="height: 80px;">

## 🚀快速开始

### 运行

下载或Clone后，请保持以下最小目录结构（`bin/`与`resources/`必须位于同级）：

```text
Cubewright/
├── bin/
│   ├── Cubewright.exe
│   ├── glfw3.dll
│   ├── libassimp-6.dll
│   └── ...（其余运行库）
└── resources/
    ├── shaders/          # Slang 源码与 spv/ 预编译产物
    ├── scenes/           # 场景、模型、灯光与场景状态
    ├── textures/ fonts/ lang/ ...
```

直接运行`bin/Cubewright.exe`即可。首次进入后可在**设置>视频**中切换渲染管线与画质参数。

### 从源码构建

**环境要求**：支持C++23的GCC（`gcc`/`g++`需在PATH中）+ CMake（≥3.25）+ Ninja生成器（`ninja`需在PATH中）+ 支持Vulkan 1.3的显卡驱动。

第三方依赖通过以下环境变量（或同名 CMake 缓存变量）提供，目录布局约定为 `<root>/include`、`<root>/lib`、`<root>/bin`：

- `CUBEWRIGHT_THIRD_PARTY_DIR`（推荐）：第三方依赖根目录，如 `D:\PDT-C`（其下包含 `include/`、`lib/`、`bin/`）
- `CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR`（可选）：第三方头文件目录，默认 `<root>/include`
- `CUBEWRIGHT_THIRD_PARTY_LIB_DIR`（可选）：第三方库目录，默认 `<root>/lib`

```bat
set CUBEWRIGHT_THIRD_PARTY_DIR=<deps root>

cmake --preset release
cmake --build --preset release
```

> Debug构建使用`cmake --preset debug && cmake --build --preset debug`。

产物直接输出到`bin/Cubewright.exe`与`lib/`。

### 修改着色器

着色器源码位于`resources/shaders/**/*.slang`，不参与C++编译，需单独预编译为SPIR-V与反射表：

```bat
python .tools/compile_shaders.py          :: 编译全部 .slang -> resources/shaders/spv/*.spv + *.refl
python .tools/compile_shaders.py --check  :: 仅校验，不写出文件
```

> 修改`.slang`后若未重新运行脚本，程序加载的仍是旧的SPIR-V。

## 🎮操作说明

| 按键 | 功能 |
| :---: | --- |
| `W` `A` `S` `D` | 前后左右移动 |
| `Space`/`Shift` | 上升/下降 |
| 鼠标 | 转动视角 |
| 鼠标滚轮 | 调整FOV缩放 |
| 按住`Alt` | 呼出鼠标光标 |
| `F11` | 切换全屏 |
| `ESC` | 打开/关闭暂停与设置菜单 |
| `F3` | 打开/关闭调试信息面板 |
| `E` | 打开/关闭编辑模式面板 |
| `C` | 打开/关闭预设库面板 |
| `F2` | 截图并保存为PNG到`screenshots/` |

## ✨核心特性

### 三档渲染管线（设置>视频>渲染管线）

| 档位 | 名称 | 说明 |
| :---: | --- | --- |
| `0` | **光栅化** | 经典前向Phong管线：方向光/点光/聚光/环境光、灯光衰减、镜面高光与LOD切换 |
| `1` | **光线追踪混合(开发中)** | 光栅化场景作为基础，Vulkan计算着色器遍历软件加速结构，输出**光追阴影与光线追踪AO**并与场景合成（AO采样数、半径、强度与阴影强度可调） |
| `2` | **路径追踪** | 迭代式蒙特卡洛路径追踪+时域累积，配合G-buffer与NRD实时降噪，物理正确的全局光照、软阴影与色溢 |

### 路径追踪

- **积分器**：迭代路径循环与蒙特卡洛积分，渐进累积（每帧`1–16`spp，最大深度`1–12`），支持随时手动重置累积。
- **直接光采样（NEE）**：方向光、点光、聚光、面光；结合概率性直接光选择消除高方差，阴影射线支持alpha裁剪。
- **俄罗斯轮盘赌**：可设置起始命中深度，按吞吐量自适应决定路径是否终止并做无偏吞吐量补偿。
- **材质与纹理**：纹理数组采样、UV映射、alpha裁剪透空、漫反射+Phong镜面混合BSDF、镜面强度可调。
- **两级加速结构TLAS/BLAS**：基于TinyBVH的每实例BLAS+实例包围盒TLAS；模型增删、变换或网格变化时，经100ms防抖在**IO线程异步重建**，主线程上传SSBO后自动重启累积。
- **降噪**：
  - 默认**NVIDIA NRD**`REBLUR_DIFFUSE_SPECULAR`：由4通道G-buffer（法线/粗糙度/材质ID、viewZ、2.5D运动向量、albedo）驱动，概率性lobe拆分与albedo解调；利用刚体变换运动向量在物体移动时保留历史帧。REBLUR参数（抗萤火虫、最大累积帧、预通过模糊半径等）可在面板实时调整；
  - **引导图À-Trous**边缘保留滤波（基于G-buffer法线/深度/albedo引导，可调遍数与强度）作为回退与对比选项；
  - 支持关闭降噪，以及降噪输出与原始1spp结果的混合强度调节。
- **成像与调色**：自动曝光（64×64log平均亮度回读+时间常数平滑，带目标亮度与EV补偿）/手动曝光，ACES/Reinhard/Linear色调映射，精确sRGB OETF输出，外加饱和度、对比度、镜面强度等外观调节。
- **光追调试**：独立的主射线调试视图，显示每像素遍历热力与平均节点数、包围盒测试、三角形测试、命中率统计。

### 引擎与编辑器

- **Vulkan 1.3动态渲染**：无`VkRenderPass`/`VkFramebuffer`，单图形队列、计算着色器与图形管线统一管理，呈现通道统一叠加DearImGui。
- **资源与加载**：Assimp模型加载、`stb_image`纹理加载、FreeType字体渲染；多线程异步资源加载、异步预制体预加载与按层增量上传的纹理数组。
- **LOD系统**：加载时按顶点聚类自动生成三级网格（LOD0原始/LOD1/LOD2），按屏幕空间覆盖率滞回切换。
- **编辑器**：主菜单与场景选择、暂停/设置面板、调试面板（F3）、编辑面板（E：场景/模型/预制体标签页，点击选取）、预设库（C：搜索、分类、参数化放置）；场景编辑状态通过各场景`data/editor_state.json`持久化，并支持一键重置场景。
- **个性化设置**：分辨率、全屏、垂直同步、HUD缩放、中/英文切换、三套界面主题、按键重绑、鼠标灵敏度与Y轴反转；配置保存在`settings.json`。

## 🧱技术栈

| 领域 | 采用方案 |
| --- | --- |
| 图形API | **Vulkan 1.3**（动态渲染+计算着色器，无RenderPass/Framebuffer） |
| 着色器 | **Slang**（`resources/shaders/**/*.slang`→SPIR-V，带反射表供UBO自动绑定） |
| 加速结构 | **TinyBVH**（CPU构建每实例BLAS与实例TLAS，SSBO上传GPU遍历） |
| 降噪 | **NVIDIA NRD**（`REBLUR_DIFFUSE_SPECULAR`）+引导图À-Trous滤波 |
| 窗口/输入 | GLFW |
| UI | DearImGui（Vulkan后端，动态字体与多语言） |
| 模型/纹理/字体 | Assimp、stb_image/stb_image_resize2、FreeType |
| 数学/配置 | GLM、JSON |
| 语言/构建 | C++23、CMake（Ninja 生成器） |

## 🗺️路线图

- [x] LOD系统（顶点聚类多级网格+屏幕覆盖率滞回切换）
- [x] 整体迁移至Vulkan 1.3与Slang着色器管线
- [x] 路径追踪：NEE、俄罗斯轮盘赌、TLAS/BLAS动态重建
- [x] 降噪：NVIDIA NRD（REBLUR）与引导图À-Trous回退
- [x] 自动曝光、色调映射与外观调色
- [x] 光追阴影/AO混合模式与主射线调试视图
- [ ] 屏幕空间后处理：Bloom、体积光、SSR、景深/运动模糊、镜头特效
- [ ] 骨骼与动画系统
- [ ] 物理引擎
- [ ] 实例化渲染与遮挡剔除等进一步性能优化

## 📄许可证

本项目基于[MIT License](LICENSE)开源，Copyright (c) 2025 FemboyYora。

致谢[Vulkan](https://www.vulkan.org/)、[GLFW](https://www.glfw.org/)、[Dear ImGui](https://github.com/ocornut/imgui)、[Assimp](https://github.com/assimp/assimp)、[TinyBVH](https://github.com/jbikker/tinybvh)、[NVIDIA NRD](https://github.com/NVIDIA-RTX/NRD)、[Slang](https://github.com/shader-slang/slang)、[GLM](https://github.com/g-truc/glm)、[stb](https://github.com/nothings/stb)等开源项目。
