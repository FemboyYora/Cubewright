## Changelog (简体中文)

* **1.3.0 (2026.12.28)**
    - 编辑面板模型列表新增模型导入与卸载/重新加载。
    - 实装了主菜单-菜单栏-文件中的打开场景与导入场景功能（用`.cwscene`场景交换清单导入场景）。
    - 重构了场景文件格式。
    - 为预制体和光源添加了预览图。
    - 鼠标选取模型会显示高亮线框；调试面板新增“显示光源”选项，勾选后也会让光源显示高亮线框。
    - 支持视差纹理：统一材质挂载`map_Kd/map_Ks/map_Bump/map_d/map_Ka/map_refl/map_Pr/map_Ke`并共享到光栅/混合/路径追踪。
    - 扩展高级PBR材质：统一透射/折射率、清漆、绒面、各向异性与毛绒参数；模型加载器新增`Tf/Ni`及`CW_*`扩展键解析；共享PBR参数，补全Assimp金属度/粗糙度加载，统一sRGB解码、透明度与金属度高光语义。
    - 完善路径追踪BSDF：支持电介质反射/折射、清漆、各向异性、绒面/毛绒；统一lobe采样与NEE近似，兼容NRD/DLSS RR；光栅/混合端提供近似。
    - 新增参与介质体积散射：支持AABB体积雾，路径追踪积分透射并执行散射NEE。
    - 新增加权NEE灯光选择：按亮度加权采样，降低混合光源场景方差。
    - 统一色调链与Bloom：三渲染器输出RGBA16F HDR，共用Bloom→曝光→色调映射→sRGB→饱和度/对比度→抖动；新增1/4分辨率Bloom计算着色器与统一后处理设置区。
    - 新增完整后处理栈：景深、运动模糊、体积雾/屏幕空间体积光束、色散/眩光/暗角/胶片颗粒；新增`rt_postfx`计算着色器与64字节显示参数。

* **1.2.0 (2026.12.21)**
    - 渲染器迁移至**Vulkan 1.3**（compute+dynamic rendering），移除OpenGL/OptiX/CUDA后端及依赖。
    - Shader从GLSL迁移至**Slang**，`.slang`由`.tools/compile_shaders.py`预编译为 SPIR-V并生成反射表。
    - 新增**路径追踪管线**（光栅化/光追混合/路径追踪）：蒙特卡洛NEE、俄罗斯轮盘、纹理数组与alpha cutout；两级TLAS/BLAS异步重建（100ms防抖）；NRD降噪+G-buffer/运动矢量，保留à-trous/关闭回退；自动曝光、ACES/Reinhard/Linear tone mapping、sRGB、曝光与look控制；混合模式叠加光追阴影/AO，debug视图输出主射线统计。
    - 新增**Cornell-Box**场景。
    - 新增异步prefab预加载、帧边界延迟删除、纹理数组增量上传、逐帧预温，降低场景切换卡顿。
    - 新增**F2 截图**（可重绑定），保存最终帧（含UI）为`screenshots/`PNG并显示toast确认。

* **1.1.1 (2026.12.19)**
    - 从零实现预设库：带搜索与分类过滤的预设卡片，以及用于将预设放置到场景的参数编辑器。
    - 完善编辑面板：场景管理、模型列表与预制体列表标签页。
    - 新增场景状态保存与加载：模型与预制体的摆放通过各场景`data/`目录下的editor_state.json持久化，重启后仍保留。
    - 新增"重置场景"操作，可将场景恢复到初始状态。
    - 新增编辑视口点击选取：点击模型或预制体可直接跳转到其详情页。

* **1.1.0 (2026.12.18)**
    - 将项目名从'CubeDemo'改为'Cubewright'。
    - 新增语言切换（仅中文与英文）、按键重绑、主题风格切换以及HUD大小/分辨率调整。
    - 新增预设库、编辑模式与主菜单面板（部分功能已实现），并对这些UI应用响应式设计。
    - 新增异步多线程并行资源加载。
    - 新增场景管理系统。
    - 新增LOD系统（网格算法采用QEM边折叠）。

* **1.0.0 (2025.03.17)**
    - 花了一整个凌晨完成v1.0，并热修复了一批缺失的依赖库问题。


-------------------------------------------------------------------------------------
## Changelog (English)

* **1.3.0 (2026.12.28)**
    - Editor panel model list: added model import and unload/reload.
    - Implemented Open Scene and Import Scene under Main Menu > Menu Bar > File (importing scenes using the `.cwscene` scene interchange manifest).
    - Refactored the scene file format.
    - Added preview thumbnails for prefabs and light sources.
    - Mouse selection of a model now displays a highlighted wireframe; added a “Show Lights” option in the debug panel, which also displays light sources with highlighted wireframes when enabled.
    - Added parallax texture support: unified materials bind `map_Kd/map_Ks/map_Bump/map_d/map_Ka/map_refl/map_Pr/map_Ke` and share them across raster/blend/path tracing.
    - Extended advanced PBR materials: unified transmission/IOR, clearcoat, sheen, anisotropy, and fuzz parameters; the model loader now parses `Tf/Ni` and `CW_*` extension keys; shared PBR parameters; completed Assimp metallic/roughness loading; unified sRGB decoding, transparency, and metallic specular semantics.
    - Improved path-tracing BSDF: supports dielectric reflection/refraction, clearcoat, anisotropy, and sheen/fuzz; unified lobe sampling and NEE approximation; compatible with NRD/DLSS RR; approximations provided on the raster/blend side.
    - Added participating-media volumetric scattering: supports AABB volumetric fog; path tracing integrates transmittance and performs scattering NEE.
    - Added weighted NEE light selection: luminance-weighted sampling reduces variance in scenes with mixed light sources.
    - Unified tone chain and Bloom: all three renderers output RGBA16F HDR and share Bloom → exposure → tone mapping → sRGB → saturation/contrast → dithering; added a 1/4-resolution Bloom compute shader and a unified post-processing settings section.
    - Added a complete post-processing stack: depth of field, motion blur, volumetric fog/screen-space volumetric light shafts, chromatic aberration/glare/vignette/film grain; added the `rt_postfx` compute shader and 64-byte display parameters.

* **1.2.0 (2026.12.21)**
    - Migrated renderer to **Vulkan 1.3** (compute + dynamic rendering); removed OpenGL / OptiX / CUDA backends and dependencies.
    - Migrated shaders from GLSL to **Slang**; `.slang` sources are precompiled to SPIR-V with reflection tables via `.tools/compile_shaders.py`.
    - Added **path tracing pipeline** (Rasterization / Ray Tracing Hybrid / Path Tracing): Monte Carlo NEE, Russian roulette, texture-array sampling, alpha cutout; async two-level TLAS/BLAS rebuild with 100 ms debounce; NRD denoising with G-buffer/motion vectors plus à-trous/off fallbacks; auto exposure, ACES/Reinhard/Linear tone mapping, sRGB, exposure and look controls; hybrid mode adds RT shadows/AO, with debug primary-ray stats.
    - Added **Cornell-Box** scene.
    - Added async prefab preloading, frame-boundary deferred deletion, incremental texture-array uploads, and per-frame prewarm steps to reduce scene-switch hitches.
    - Added **F2 runtime screenshots** (rebindable), saving the final frame (including UI) as PNG under `screenshots/` with a confirmation toast.

* **1.1.1 (2026.12.19)**
    - Implemented the preset library from scratch: preset cards with search and category filtering, plus a parameter editor for placing presets into the scene.
    - Built out the edit panel with scene management, model list, and prefab list tabs.
    - Added scene state saving and loading: model and prefab placements persist across restarts via editor_state.json stored in each scene's `data/` directory.
    - Added a Reset Scene action that restores the scene to its initial state.
    - Added click-to-select in the edit viewport: clicking a model or prefab jumps directly to its detail page.

* **1.1.0 (2026.12.18)**
    - Rename the project name 'CubeDemo' to 'Cubewright'.
    - Added Language switching (Chinese and English only), Key rebinding, Theme style switching, and HUD size/resolution adjustment.
    - Added a preset library, edit mode, and main menu panel with some functionality implemented, and applied responsive design to all these UIs.
    - Added asynchronous, multithreaded parallel resource loading.
    - Added a scene management system.
    - Added an LOD system (the mesh algorithm uses QEM edge collapse).

* **1.0.0 (2025.03.17)**
    - Spent a whole early morning finishing v1.0. Hotfixed a batch of missing dependency library issues.
