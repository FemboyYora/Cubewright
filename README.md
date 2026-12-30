<div align="center">

**简体中文** | [English](./README.en.md)

# Cubewright · 方寸造物

**一个用Vulkan 1.3与Slang从零写起的3D游戏（或3D渲染引擎）项目**

[![Vulkan](https://img.shields.io/badge/Vulkan-1.3-A41E22?style=flat-square&logo=vulkan&logoColor=white)](https://www.vulkan.org/)
[![C++](https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus&logoColor=white)](#)
[![Slang](https://img.shields.io/badge/Shaders-Slang-6366f1?style=flat-square)](#)
[![NRD](https://img.shields.io/badge/Denoise-NRD%20REBLUR-76B900?style=flat-square&logo=nvidia&logoColor=white)](#)
[![Platform](https://img.shields.io/badge/Platform-Windows-0078D6?style=flat-square&logo=windows&logoColor=white)](#)
[![License](https://img.shields.io/badge/License-MIT-22c55e?style=flat-square)](LICENSE)

作者：**FemboyYora（男娘沫兮花落喵）** · 仓库：[github.com/FemboyYora/Cubewright](https://github.com/FemboyYora/Cubewright)

</div>

> Cubewright是一个以探索计算机图形学和引擎开发为目的、持续迭代的3D游戏（或者3D游戏引擎）项目。它经历了从OpenGL到**Vulkan 1.3**、从GLSL到**Slang**的整体重构，现在同时提供**光栅化**、**光线追踪混合**与**路径追踪**三档管线：软硬件无关的CPU构建TLAS/BLAS、计算着色器遍历、NEE直接光采样、俄罗斯轮盘赌、NVIDIA NRD降噪，以及自动曝光与色调映射，全部跑在一个带编辑器UI的实时窗口里。

## 📸画面预览

  <img src="docs/images/flat_grassland_1.png" alt="草坪地1（路径追踪）" style="height: 80px;"> <img src="docs/images/flat_grassland_2.png" alt="草坪地2（路径追踪）" style="height: 80px;"> <img src="docs/images/flat_grassland_3.png" alt="草坪地3（路径追踪）" style="height: 80px;"> <img src="docs/images/lumen_museum_2.png" alt="光迹博物馆2（路径追踪）" style="height: 80px;"> <img src="docs/images/lumen_museum_3.png" alt="光迹博物馆3（路径追踪）" style="height: 80px;"> <img src="docs/images/lumen_museum_4.png" alt="光迹博物馆4（路径追踪）" style="height: 80px;"> <img src="docs/images/optics_atelier_1.png" alt="光学工坊1（路径追踪）" style="height: 80px;"> <img src="docs/images/optics_atelier_2.png" alt="光学工坊2（路径追踪）" style="height: 80px;"> <img src="docs/images/optics_atelier_3.png" alt="光学工坊3（路径追踪）" style="height: 80px;"> <img src="docs/images/optics_atelier_4.png" alt="光学工坊4（路径追踪）" style="height: 80px;"> <img src="docs/images/cornell_box.png" alt="Cornell Box（路径追踪）" style="height: 80px;"> <img src="docs/images/main_menu.png" alt="主界面" style="height: 80px;"> <img src="docs/images/light_theme_style.png" alt="浅色主题风格" style="height: 80px;"> <img src="docs/images/preset_panel.png" alt="预设库面板与编辑面板" style="height: 80px;">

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
├── src/
│   └── shaders/          # Slang 着色器源码（src/shaders/**/*.slang）
└── resources/
    ├── shaders/          # 预编译的 SPIR-V 与反射表（compute/ fragment/ vertex/ 下的 .spv/.refl）
    ├── scenes/           # 场景、模型、灯光与场景状态
    ├── textures/ fonts/ lang/ ...
```

直接运行`bin/Cubewright.exe`即可。首次进入后可在**设置>视频**中切换渲染管线与画质参数。

也可用命令行参数直接进入场景并自动截图（便于批量渲染/回归验证）：

```bat
bin\Cubewright.exe -scene Optics-Atelier -cam 0 1.7 1.15 90 2 -frames 100 -shot out.png
```

| 参数 | 说明 |
| --- | --- |
| `-scene <ID>` | 启动后直接进入指定场景（ID 为 `resources/scenes/` 下的场景文件夹名，如 `Optics-Atelier`） |
| `-cam <x> <y> <z> <yaw> <pitch>` | 加载完成后覆盖相机位置与朝向 |
| `-frames <N>` | 加载完成后等待 `N` 帧再截图（让渐进累积收敛，默认 90） |
| `-shot <png路径>` | 截图保存到指定路径并退出程序 |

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

着色器源码位于`src/shaders/**/*.slang`，不参与C++编译，需单独预编译为SPIR-V与反射表；`resources/shaders`仅存放编译产物：

```bat
python .tools/compile_shaders.py          :: 编译 src/shaders/**/*.slang -> resources/shaders/**/*.spv + *.refl
python .tools/compile_shaders.py --check  :: 仅校验，不写出文件
```

> 修改`.slang`后若未重新运行脚本，程序加载的仍是旧的SPIR-V。

## 🎮操作说明

| 按键 | 功能 |
| :---: | --- |
| `W` `A` `S` `D` | 前后左右移动 |
| `Space`/`Shift` | 上升/下降 |
| 鼠标 | 转动视角 |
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
- **直接光采样（NEE）**：方向光、点光、聚光、面光；按亮度（面光并计入面积）加权选择灯光以消除高方差，阴影射线支持alpha裁剪。
- **体积散射（丁达尔效应）**：场景可通过场景文件（`.cwscene`）的`volumes[]`定义均匀轴对齐体积雾（消光系数`sigma_t`、albedo、各向异性`g`）；路径追踪沿路径段积分透射率、沿阴影射线计算介质透射，并在体积内分层采样做散射内点积（NEE）。
- **俄罗斯轮盘赌**：可设置起始命中深度，按吞吐量自适应决定路径是否终止并做无偏吞吐量补偿。
- **统一材质与纹理**：光栅化/混合/路径追踪共享同一份PBR材质参数（baseColor/metallic/roughness/specular/emission/opacity）；基础色贴图统一sRGB→线性解码，无贴图材质直接使用baseColor因子，透明度与金属度语义三端一致。
- **完整MTL贴图映射**：材质支持`map_Kd`（基础色）、`map_Ks`（镜面/强度遮罩）、`map_Bump`（切线空间法线图或灰度高程凹凸图）、`map_d`（透明度遮罩，alpha裁剪）、`map_Ka`（环境遮蔽/污渍）、`map_refl`（反射遮罩，Assimp忽略该指令时由MTL解析器兜底加载）、`map_Pr`（粗糙度）与`map_Ke`（自发光）；光栅/混合与路径追踪共享同一组贴图语义（法线贴图经由插值切线与切线空间TBN，数据贴图不做sRGB线性化），材质实验室后墙设有6块映射展板。
- **高级PBR材质**：统一材质新增透射/折射率、清漆层、绒面、各向异性与毛绒参数；路径追踪端实现电介质菲涅尔反射/折射（进入/离开判定、全内反射、粗糙度扰动、彩色透射）、清漆层粗糙反射、绒面掠射背散射与各向异性高光，并以按lobe采样取代手工混合pdf；光栅/混合端以菲涅尔环境反射、第二层清漆高光、各向异性增强高光、绒面/毛绒边缘光做近似，三端共享同一组材质字段（MTL支持`Pr/Pm/Ke`及`# CW_Tf/Ni/Xc/Xcr/Xcc/Xccr/Xan/Xanr/Xfur`扩展键）。
- **统一后处理栈**：光栅/混合/路径追踪统一输出线性HDR（RGBA16F），帧末依次执行景深（深度CoC圆盘gather，支持自动/手动对焦）、运动模糊（路径追踪G-buffer运动向量 / 光栅与混合相机重投影）、体积雾与屏幕空间体积光束、Bloom（1/4分辨率阈值提取+圆盘加权模糊）、镜头效果（色散/眩光鬼影/暗角/胶片颗粒）→曝光→ACES/Reinhard/Linear色调映射→精确sRGB→饱和度/对比度→抖动；全部效果及参数在设置-图像的“色调映射与后处理”区域统一开关与调节。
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
- **编辑器**：主菜单与场景选择、暂停/设置面板、调试面板（F3）、编辑面板（E：场景/模型/预制体标签页，点击选取）、预设库（C：搜索、分类、参数化放置）；场景数据统一存放在各场景目录的同名`.cwscene`场景文件（`cubewright.cwscene/1`），编辑状态回写到`models[].transform`与`prefabs[]`，并支持一键重置场景；模型列表支持“导入模型”（直接选择 OBJ/FBX/glTF/GLB 等模型文件，自动收集材质与贴图并复制到`models/`并写入`.cwscene`）与卸载 / 重新加载 / 移至回收站——文件扫描/复制在IO线程完成，模型网格上传、几何重建与纹理数组更新分帧推进，全过程显示与加载界面一致的全屏纯色进度条，大模型操作时界面保持响应；新建/编辑场景会实时检测重名（输入框红框提示已有同名场景并禁用创建/保存按钮），场景预览建议 1:1 图片；主菜单场景预览支持编辑场景信息（名称/作者/描述/预览图）与移至回收站，无预览图时显示纯色背景与图片占位图标，空白名称/作者/描述显示为“未知”/“暂无描述”；文件菜单支持通过`.cwscene`场景文件导入完整场景（格式见`docs/cwscene_format.md`）。
- **个性化设置**：分辨率、全屏、垂直同步、HUD缩放、中/英文切换、三套界面主题、按键重绑、鼠标灵敏度与Y轴反转；配置保存在`settings.json`。

## 🧱技术栈

| 领域 | 采用方案 |
| --- | --- |
| 图形API | **Vulkan 1.3**（动态渲染+计算着色器，无RenderPass/Framebuffer） |
| 着色器 | **Slang**（`src/shaders/**/*.slang`→`resources/shaders/`下的SPIR-V与反射表，供UBO自动绑定） |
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
- [x] 完整后处理栈：Bloom、景深、运动模糊、体积雾/光束、镜头效果（色散/眩光/暗角/颗粒），光栅/混合/路径追踪共用
- [x] 高级PBR材质：金属/玻璃透射折射/布料绒面/毛绒/各向异性/清漆（路径追踪物理BSDF + 光栅近似）
- [ ] 屏幕空间后处理：SSR
- [ ] 骨骼与动画系统
- [ ] 物理引擎
- [ ] 实例化渲染与遮挡剔除等进一步性能优化

## 📄许可证

本项目基于[MIT License](LICENSE)开源，Copyright (c) 2025 FemboyYora。

致谢AI Agent[DeepSeek](https://www.deepseek.com/)，以及[Vulkan](https://www.vulkan.org/)、[GLFW](https://www.glfw.org/)、[Dear ImGui](https://github.com/ocornut/imgui)、[Assimp](https://github.com/assimp/assimp)、[TinyBVH](https://github.com/jbikker/tinybvh)、[NVIDIA NRD](https://github.com/NVIDIA-RTX/NRD)、[Slang](https://github.com/shader-slang/slang)、[GLM](https://github.com/g-truc/glm)、[stb](https://github.com/nothings/stb)等开源项目。
