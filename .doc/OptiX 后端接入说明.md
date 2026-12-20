# Cubewright OptiX RT Core 后端接入说明

## 概述

在不改动原有 MinGW 主工程与 GLSL compute 后端的前提下，新增了一条基于 **OptiX 9 + CUDA** 的硬件光追后端。两条后端通过 `IPTBackend` 抽象层切换，默认仍是原 GLSL 后端。

核心思路：**OptiX 只接管射线求交（RT Core 硬件 BVH 遍历），路径积分逻辑从 `rt_path_trace.glsl` 原样移植到 CUDA 设备代码**。渲染结果经 host 内存回传，再由主工程上传到 GL 纹理显示，从而完全规避跨 DLL 的 CUDA-GL interop 风险。

## 目录结构

```
optix_core/
  include/cubewright_optix.h   C ABI 接口（MinGW ↔ MSVC 唯一契约，POD 布局固定）
  shaders/pt_common.h          设备端公共结构与常量
  shaders/path_tracer.cu       路径追踪设备代码（raygen/closesthit/anyhit/miss）
  src/optix_core.cpp           OptiX host 实现（context/GAS/pipeline/SBT/C ABI）
  cmake/embed_ptx.py           PTX → C 头文件嵌入脚本
  build.bat                    一键构建脚本（MSVC + nvcc）
  build/                       构建产物（.ptx / .dll / .lib / 测试程序）
```

主工程新增：
- `include/graphics/rt_backend.h` — backend 抽象接口
- `src/graphics/rt_backend.cpp` — GL 后端包装 + OptiX 动态加载（LoadLibrary/GetProcAddress）
- `src/main/init.cpp` — 新增 `-ptbackend=optix|gl` 命令行参数
- `src/graphics/rt_path_tracer.cpp` — `Render()` 变为分派器，原逻辑改名为 `RenderLegacy()`

## 构建

```bat
cd D:\Worksapce\MyProject\Cubewright\optix_core
build.bat
```

脚本会：nvcc 编译 PTX → 嵌入头文件 → MSVC 编译 DLL → 复制到 `../bin/cubewright_optix.dll`。

依赖路径（在 build.bat 顶部可改）：
- MSVC: `D:\Visual Studio Community\IDE\VC\Tools\MSVC\14.43.34808`
- Scope SDK: `D:\Visual Studio Community\IDE\SDK\ScopeCppSDK\vc15\SDK`（本机缺完整 Windows SDK，用 VS 自带的这套）
- CUDA: `D:\CUDA_Toolkit`（12.9）
- OptiX: `D:\OptiX-SDK`（9.0，只需头文件；运行时库 `nvoptix.dll` 随 NVIDIA 驱动分发）

## 运行

```bat
cd D:\Worksapce\MyProject\Cubewright\bin
Cubewright.exe -testload=Flat-Grassland -rtpt -ptbackend=optix -ptsamples=4 -ptdepth=3
```

- `-ptbackend=optix` 启用 OptiX 后端；不传或 `-ptbackend=gl` 为原 GLSL 后端。
- 首帧渲染时懒加载 `cubewright_optix.dll`。

## 验证状态

- ✅ CUDA/OptiX 环境打通（optixInit 成功，PTX 编译成功）
- ✅ 独立测试（2 三角形）：路径积分输出正确 HDR 值
- ✅ 真实场景（Flat-Grassland，80997 三角形）：无错误渲染
- ✅ 主工程编译链接通过（MinGW 主程序 + MSVC DLL 双工具链）
- ✅ **真实纹理上传**：10 层（9 张真实 + 1 白兜底），1024×1024 RGBA8，RGB 线性化
- ✅ **OptiX AI Denoiser**：替换 GLSL À-Trous，AOV 模型 + 世界空间 albedo/normal guide，GPU 上一次前向传播完成降噪
- ✅ **概率化 NEE**：`-ptneep=P`（默认 0.5），阴影射线按概率采样、贡献按 1/p 补偿，保持无偏
- ✅ **CUDA-GL PBO 零拷贝**：OptiX 直接写 PBO，消除 D2H 回传；`out` 从 3.6ms 降到 0.1ms

## 性能实测（夜晚草坪，1920×1080，RTX 2080 SUPER）

| 配置 | GPU 耗时 | 输出 | 说明 |
|------|---------|------|------|
| 优化前 spp=4 + GLSL À-Trous | ~70ms + 15ms | 11ms D2H | ≈15 FPS |
| spp=1 + GLSL À-Trous | 27ms + 15ms | 11ms | ≈24 FPS |
| spp=1 + AI Denoiser | 28-32ms | 3.6ms | ≈30 FPS |
| spp=1 + AI Denoiser + PBO | 28-32ms | **0.1ms** | ≈30 FPS |
| **spp=1 无降噪 + PBO** | **4-6ms** | **0.1ms** | **理论 100+ FPS** |

结论：**AI Denoiser 是新的绝对瓶颈（~23ms）**，RT Core 路径追踪本身只要 4-6ms。若追求极限帧率可关闭降噪（`-ptdenoise=0`），画质靠时间累积；若追求画质则保留 AI 降噪。

## 已知限制 / 待增强

1. **AI Denoiser 占 ~23ms**：这是当前帧率上限的主因。可考虑半分辨率渲染 + 2x 上采样降噪（`OPTIX_DENOISER_MODEL_KIND_UPSCALE2X`）进一步提速。
2. **无降噪时样本数不增长**：测试场景中每帧相机/场景快照变化导致累积被重置，`spp` 停在 0；静态相机下应正常累积。
3. **GPU 算力**：`build.bat` 固定 `compute_75`（RTX 2080 SUPER）。换卡时修改 `-arch=compute_XX`。PTX 是前向兼容的，通常无需改。
4. **纹理上传时机**：`UploadScene` 在场景几何/纹理变化时调用；纹理异步加载完成较晚时可能首帧是白模，之后随几何快照重建刷新。

## 关键实现要点（踩坑记录）

- **场景切换时的输出缓冲生命周期**：`cwo_upload_geometry` 重建几何时只能释放场景缓冲（几何/材质/灯光/GAS），**绝不能释放输出缓冲** `dAccum/dGuideND/dGuideAlb`。若释放了却保留 `outWidth/outHeight`，下一帧会误判尺寸未变而跳过重建，用悬空指针触发 `CUDA_ERROR_ILLEGAL_ADDRESS`（表现为切换场景后黑屏 + 控制台刷屏）。现已拆分为 `FreeGeometryBuffers()`（场景切换）与 `FreeOutputBuffers()`（尺寸变化/shutdown）。
- **最大化窗口黑屏（`copy launch params: CUDA_ERROR_ILLEGAL_ADDRESS` 刷屏）**：CUDA context 错误是 sticky 的——一次越界后所有后续 API 都报同一错，所以报错点（`cuMemcpyHtoD(dParams)`）并非真正的越界点。根因是最大化时尺寸跳变：①输出缓冲/PBO 重建时旧 buffer 仍被上一帧异步 GPU 工作占用就 `cuMemFree`；②PBO 映射后未校验实际容量，容量落后于新尺寸时 raygen/denoiser 越界写 PBO。修复：帧首 `cudaGetLastError()` 清 context 级 sticky error（runtime 与 driver 共享同一 context 错误状态，这正是让 `cuMemcpyHtoD` 不再连锁报错的关键——本机 CUDA 头文件不导出 `cuCtxGetLastError`，勿用）使单帧异常可自愈；尺寸变化释放前 `cuStreamSynchronize` 等 GPU 用完旧 buffer；PBO map 后用 `mappedBytes`/`mappedPBOBytes` 与 `width*height*16` 比对，不足则本帧安全回退 host 路径（`lastFrameUsedPBO` 保证 `cwo_get_accum` 取回路径一致）；`cwo_register_gl_buffer` 注销前同步 stream 并解 map。
- **OptiX 9 的 `optixTrace` 在 `rayFlags` 前有 `visibilityMask` 参数**。漏传会导致 payload 与 missIndex 错位，触发 `MISS_SBT_OUT_OF_BOUNDS` 和 `CUDA_ERROR_ILLEGAL_ADDRESS`。这是本次调试的核心 bug。
- **LaunchParams 必须声明为 `__constant__`**，由 `optixLaunch` 的 params 参数自动填充；host 侧参数需先拷到**设备内存**再传指针。
- **每层纹理用独立 texture object**，不能把层索引当 `tex2DLod` 的 LOD 参数。
- **GAS 构建后必须 `cuStreamSynchronize`** 再释放临时缓冲。
- **OptiX 运行时库是 `nvoptix.dll`**（随驱动分发），不需要 SDK 的 optix.lib/optix64_9.dll；`optix_stubs.h` 的 `optixInit()` 会自动从 System32 或注册表定位。
- **MSVC 单字符串字面量有长度限制**：PTX 嵌入头按行拆成字符串数组拼接。
- **平滑着色（消除多边形网格感）**：模型自带顶点法线，但 PT 不能用几何面法线（`cross3(v1-v0,v2-v0)`），否则每个三角面一个法线 → flat shading + 网格感。修复是把顶点法线从 `StaticScene::Build` 烘焙成 `m_triangleNormals`（inverse-transpose 模型矩阵变换到世界空间），经 `cwo_upload_normals` 传到 DLL，shader 的 closesthit 用重心坐标 (w,u,v) 插值三个角点法线并归一化。法线是可选增强：未上传时回退几何法线。host/device 的 `LaunchParams` 都加了 `normals` 字段（紧跟 triangles），两处 lp 填充点（渐进 PT + hybrid）都要赋值。
- **待修的既有字段错位**：`HostLaunchParams` 与 device `LaunchParams` 的 `enableRR/rrStartDepth/neeProbability` 顺序不一致（host: enableRR,rrStartDepth,neeProbability；device: neeProbability,enableRR,rrStartDepth）。改动前就存在，会令这三个参数错位。因涉及 NEE/RR 行为，未在当前任务中改动；后续若调这三项须先对齐。
