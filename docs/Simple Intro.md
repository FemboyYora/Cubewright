# （一）项目介绍
项目名：Cubewright（方寸造物）
程序语言：C/C++ (标准库版本: C++23)
使用的图形 API：Vulkan 1.3（计算着色器+动态渲染）
开发依赖库：Vulkan, GLFW, GLM, JSON, DearImGui, Assimp, STB_image, TinyBVH, NRD, Slang

简介：Cubewright是一个以探索计算机图形学和引擎开发为目的、持续迭代的3D游戏（或者3D渲染引擎）项目。它经历了从OpenGL到Vulkan 1.3、从GLSL到Slang的整体重构，现在同时提供光栅化、光线追踪混合与路径追踪三档管线：软硬件无关的CPU构建TLAS/BLAS、计算着色器遍历、NEE直接光采样、俄罗斯轮盘赌、NVIDIA NRD降噪，以及自动曝光与色调映射，全部跑在一个带编辑器UI的实时窗口里。

基础操作说明：WASD移动, Space/Shift上升/下降, 按住ALT呼出鼠标, F11切换全屏模式（画面视野 FOV 可在“设置-图像”中调整）
面板说明：F3调试面板，E编辑模式面板，C预设库面板，ESC暂停菜单与设置面板

项目链接：https://github.com/FemboyYora/Cubewright

# （二）Cubewright进度
Cubewright目前处于开发阶段，功能尚不完整，但部分基本功能已实现。

## 已实现内容
1. 常用文件加载: 模型文件(如obj, fbx, gltf等, 使用Assimp库), 图像文件(如png, jpg, bmp等, 使用STB_image库), 字体文件(如ttf, otf等, 使用FreeType库).
2. 配置文件加载: 在resources中定义了各种配置文件的结构(json格式), 并实现了配置文件的加载与保存. 如: 场景信息、场景对象与模型属性、摄像机属性、光源属性、字体范围的配置文件. resources/scenes下可创建自定义文件夹并且放入结构正确的scene_info.json配置文件后, 即可在主菜单的场景列表中选择并加载.
3. UI渲染: 实现了基本的UI渲染(基于DearImGui库), 包括主界面菜单、编辑面板、暂停与设置面板、预设库面板、调试面板、控制面板. 并实现了部分UI的交互逻辑, 如: 场景、预制体和模型的创建、删除、编辑等.
4. 图形渲染: 实现了基本的光照模型(基于Phong模型), 点光, 聚光, 环境光, 灯光衰减, 反射等. 实现了 LOD 系统: 加载时按顶点聚类自动生成三级网格(LOD0 原始 / LOD1 / LOD2), 渲染时按模型的屏幕空间覆盖率滞回切换层级, 大幅降低远处模型三角形数.

   LOD 配置(可选, 写在 models.json 的单个模型条目中, 缺省时启用默认参数):
   ```json
   "lod": { "enabled": true, "ratios": [0.40, 0.15], "thresholds": [0.22, 0.07] }
   ```
   其中 ratios 为 LOD1/LOD2 相对原始顶点数的保留比例; thresholds 为屏幕空间覆盖率阈值(低于阈值切到更粗层级). 命令行 `-nolod` 可整体关闭 LOD 以便性能对比, `-debug2` 会输出各帧三角形分层统计.
5. 路径追踪: 基于Vulkan计算着色器的迭代式蒙特卡洛路径追踪(支持 NEE 直接光采样、俄罗斯轮盘赌、纹理数组采样与 alpha 裁剪); 两级 TLAS/BLAS 加速结构, 场景模型/变换/网格变化时在 IO 线程异步重建; 降噪支持 NVIDIA NRD (REBLUR_DIFFUSE_SPECULAR, 带 G-buffer 与刚体运动向量) 与引导图 À-Trous 滤波; 自动曝光、ACES/Reinhard/Linear 色调映射与精确 sRGB 输出. 支持硬件加速(设置 > 图像 > 光追视图勾选): 设备支持 VK_KHR_acceleration_structure + VK_KHR_ray_query 时由 GPU 构建 BLAS/TLAS, 光线由 RT Core / Ray Accelerator 遍历(RayQuery), 否则选项置灰回退软件 BVH. 降噪模式列表中的 AI 降噪(DLSS RR): 通过 NVIDIA NGX 光线重建(DLSS Ray Reconstruction)对带噪 HDR 辐射度 + G-buffer(法线/粗糙度、线性深度、运动向量、漫反射/镜面反照率、镜面命中距离)直接降噪, 运行时动态加载随程序 bin 目录部署的 nvngx.dll / _nvngx.dll / nvngx_dlssd.dll, 仅 RTX 20 系及以上显卡可用, 不可用时选项置灰并回退 NRD; AMD FSR RR 仅支持 DX12 且需 RX 9000 系, 本Vulkan后端未接入. 另有光追混合模式(光追阴影 + AO)与主射线遍历调试视图. 设置 > 图像中可切换管线与全部参数. 材质完整支持MTL贴图映射(map_Kd基础色/map_Ks镜面/map_Bump法线或高程凹凸/map_d透明裁剪/map_Ka环境遮蔽/map_refl反射/map_Pr粗糙度/map_Ke自发光; 光栅与路径追踪共享贴图语义). 光栅/混合/路径追踪共用统一PBR材质参数(baseColor/specular/emission/metallic/roughness/opacity)及高级材质参数(透射/折射率/清漆/绒面/各向异性/毛绒; 路径追踪采用菲涅尔反射折射/清漆反射/各向异性高光/绒面毛绒掠射瓣, 光栅端以环境反射/清漆高光/绒面边缘光近似)与统一线性HDR后处理栈: 景深(深度CoC/自动对焦/光圈/最大虚化半径) → 运动模糊(路径追踪G-buffer运动向量/光栅与混合相机重投影) → 体积雾与屏幕空间体积光束 → Bloom(1/4分辨率阈值提取+加权模糊) → 镜头效果(色散/眩光/暗角/胶片颗粒) → 曝光 → ACES/Reinhard/Linear色调映射 → 精确sRGB → 饱和度/对比度 → 抖动, 后处理参数在设置-图像的“色调映射与后处理”区域统一调整. 另新增大型室内演示场景“光迹博物馆”(Lumen-Museum): 中央大厅与六座主题展馆(反射/折射/织物/发光/清漆与各向异性/材质实验室), 由`.tools/build_museum_scene.py`程序化生成; 馆内建筑结构、展品、家具、灯具与贴图展板等已拆分为 154 个独立物品模型(各自带局部原点与缩略图), 可在模型列表中单独选中、移动、旋转、缩放、卸载或删除, 便于自定义布展; 墙面/地面抹灰、地毯、水磨石与木地板材质配有视差高度图(map_Bump + 视差遮挡映射POM, 光栅与路径追踪一致), 模型卸载状态随场景保存到.cwscene(loaded字段)且退出场景时提示保存, 场景预览图为引擎路径追踪实时渲染截图; 光学工坊同样拆分为 51 个独立模型与 10 盏独立灯光预制体; 几何体预制体(立方体/球体/三棱锥)支持金属/玻璃/毛绒/清漆等材质预设及反射/折射/透光/清漆/绒面/毛绒细节参数, 预设库与预制体列表统一显示几何体与各类光源预览图; F3面板新增“显示光源”勾选项, 开启后在各光源位置绘制高亮立方体线框, 鼠标选中的物体则显示高亮包围盒线框; 材质面板标签与滑条分列显示并增加“无”预设, 自定义模型在预设库/预制体列表中显示缩略图, 模型与预制体详情页展示描述与“打开文件夹”按钮; 详情预览复用统一材质/贴图映射, 光栅化金属保留基础色与环境反射不再发黑. 

## TODO
1. ~~实现全局光照(屏幕光遮蔽): 包括阴影, 全局光照衰减, 全局光照遮挡, 全局光照反射等~~ (已实现路径追踪、光追阴影/AO混合、完整后处理栈(景深/运动模糊/体积雾与光束/Bloom/镜头效果); SSR待续).
2. 骨骼与动画系统: 实现了骨骼系统(基于Assimp库), 包括骨骼重定向、绑定、关键帧、线性/非线性动画等.
3. 物理引擎: 实现基本的物理引擎(基于Bullet库), 包括刚体、碰撞体、触发体、摩擦力、重力、弹簧、滑动摩擦力、碰撞反馈、碰撞检测等.
4. 性能优化
    - ~~完善LOD系统~~ (已完成: 顶点聚类自动生成多级网格, 按屏幕空间占比滞回切换);
    - 异步资源加载与多线程管理;
    - 使用计算着色器优化性能;
    - 实现遮挡剔除算法;
    - 实现实例化渲染系统.

# （三）文件目录结构展示

├── src/ (源文件. 除main.cpp外其余源码后缀为cpp; shaders/下为slang着色器源码)
│   ├── main.cpp (程序入口：初始化 → 主循环 → 清理)
│   ├── main/ (主程序阶段模块)
│   │   ├── cleanup
│   │   ├── init
│   │   └── loop
│   ├── core/ (核心模块)
│   │   ├── camera
│   │   ├── inputs
│   │   ├── monitor
│   │   ├── screenshot
│   │   ├── settings
│   │   ├── task_queue
│   │   ├── time
│   │   └── window
│   ├── loaders/ (加载器模块)
│   │   ├── font
│   │   ├── image
│   │   ├── material
│   │   ├── model
│   │   ├── model_initer
│   │   ├── progress_tracker
│   │   ├── resource
│   │   └── texture
│   ├── resources/ (资源模块)
│   │   ├── lang
│   │   ├── material
│   │   ├── mesh
│   │   ├── model
│   │   ├── model_registry
│   │   ├── place_holder
│   │   └── texture
│   ├── graphics/ (图形模块)
│   │   ├── bound_sphere
│   │   ├── lod
│   │   ├── shader
│   │   ├── hybrid_renderer
│   │   ├── stb_image_resize_impl
│   │   ├── vulkan/ (Vulkan后端)
│   │   │   ├── buffer
│   │   │   ├── commands
│   │   │   ├── context
│   │   │   ├── descriptor
│   │   │   ├── memory
│   │   │   ├── pipeline
│   │   │   ├── raster
│   │   │   ├── raytracing (VK_KHR_acceleration_structure: GPU 构建 BLAS/TLAS + RayQuery 硬件光追支持)
│   │   │   ├── swapchain
│   │   │   └── texture
│   │   └── ray_tracing/ (光追模块)
│   │       ├── bvh
│   │       ├── bvh_buffer
│   │       ├── frame
│   │       ├── geometry_snapshot
│   │       ├── geometry_updater
│   │       ├── lights
│   │       ├── dlss_rr (NVIDIA DLSS Ray Reconstruction: NGX 动态加载与逐帧评估)
│   │       ├── nrd
│   │       ├── path_tracer
│   │       └── render
│   ├── utils/ (工具模块)
│   │   ├── UTF8_to_unicode
│   │   ├── json_config
│   │   ├── paths
│   │   └── string_conv
│   ├── prefabs/ (预制体模块)
│   │   ├── geometry
│   │   ├── light_loader
│   │   ├── lights
│   │   ├── prefab_factory
│   │   └── preset_registry
│   ├── scenes/ (场景模块)
│   │   ├── scene
│   │   ├── scene_info
│   │   └── scene_library
│   ├── ui/ (UI模块)
│       ├── about_window
│       ├── theme
│       ├── toast
│       ├── ui_system
│       ├── uiscale
│       ├── widgets
│       ├── panels/
│       │   ├── control
│       │   ├── debug
│       │   ├── pause
│       │   └── unsaved_dialog
│       ├── main_menu/ (主菜单)
│       │   ├── bottombar
│       │   ├── menubar
│       │   ├── panel
│       │   ├── preview_panel
│       │   ├── scene_selection
│       │   └── title_section
│       ├── settings/ (设置)
│       │   ├── about_section
│       │   ├── audio
│       │   ├── control
│       │   ├── generic
│       │   ├── panel
│       │   ├── video
│       │   └── window
│       ├── presetlib/ (预设库)
│       │   ├── panel
│       │   ├── paralist_area
│       │   └── presetlist_area
│       ├── edit/ (编辑模式)
│       │   ├── model_table
│       │   ├── panel
│       │   ├── picking
│       │   ├── preset_table
│       │   └── scene
│       └── screens/
│           └── loading
│   └── shaders/ (slang着色器源码)
│       ├── common/
│       ├── compute/
│       ├── fragment/
│       └── vertex/
│
├── include/ (头文件. 格式为.h后缀)
│   ├── 与src保持镜像结构. 与之不同的是可能会多出一些头文件专属文件(见下面).
│   ├── 向前声明文件(格式为<源文件名>_fwd.h)
│   ├── 头文件整合文件(格式为<源文件名>_inc.h / _all.h)
│   ├── 内联文件(格式为<源文件名>.inl)
│   ├── 基类文件(格式为<源文件名>_base.h)
│   ├── 宏定义文件(格式为<源文件名>_defines.h)
│   ├── kits/ (第三方库统一包含封装: imgui/glfw/glm/assimp/json/...)
│   └── pch.h (预编译头文件. 包含了常用的C++标准库、第三方库, 项目中部分高频+大体积+不常修改的头文件)
│
└── resources/ (资源文件)
    ├── config/ (应用配置文件)
    │   └── settings.json (分辨率/全屏/垂直同步/HUD/语言/主题/渲染管线/FOV/按键绑定/鼠标灵敏度/路径追踪硬件加速与降噪模式等)
    ├── fonts/ (字体文件)
    ├── images/ (图像文件)
    │   └── icon/ (应用图标 .png/.ico)
    ├── lang/ (多语言文本)
    ├── prefabs/ (预制体资源)
    ├── textures/ (纹理文件)
    ├── scenes/ (场景文件)
    │   └── (场景文件夹，如 Lumen-Museum、Cornell-Box、Flat-Grassland、Forest-Night等)
    │       ├── scene_info.json (场景配置文件)
    │       ├── preview.png (场景预览图)
    │       ├── data/
    │       │   ├── camera.json (相机默认视角配置；每次加载场景均以此为准)
    │       │   └── editor_state.json (场景编辑存档：仅保存模型/预制体摆放，不再覆盖相机视角)
    │       ├── models/
    │       │   ├── models.json (模型配置文件)
    │       │   └── (模型文件夹，内含obj、mtl、纹理等)
    │       └── lights/
    │           └── lights.json (光源配置文件)
    └── shaders/ (仅存slangc预编译产物.spv与UBO反射表.refl，子目录结构与src/shaders源码一致；不再包含.slang源码)
        ├── compute/
        ├── fragment/
        └── vertex/
