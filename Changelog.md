## Changelog(简体中文)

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
## Changelog(English)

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
