<div align="center">

**English** | [简体中文](./README.md)

# Cubewright

**A 3D game (or 3D rendering engine) built from scratch with Vulkan 1.3 and Slang**

[![Vulkan](https://img.shields.io/badge/Vulkan-1.3-A41E22?style=flat-square&logo=vulkan&logoColor=white)](https://www.vulkan.org/)
[![C++](https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus&logoColor=white)](#)
[![Slang](https://img.shields.io/badge/Shaders-Slang-6366f1?style=flat-square)](#)
[![NRD](https://img.shields.io/badge/Denoise-NRD%20REBLUR-76B900?style=flat-square&logo=nvidia&logoColor=white)](#)
[![Platform](https://img.shields.io/badge/Platform-Windows-0078D6?style=flat-square&logo=windows&logoColor=white)](#)
[![Version](https://img.shields.io/badge/Version-1.2.0%20Beta-f97316?style=flat-square)](#-changelog)
[![License](https://img.shields.io/badge/License-MIT-22c55e?style=flat-square)](LICENSE)

Author: **FemboyYora** · Repository: [github.com/FemboyYora/Cubewright](https://github.com/FemboyYora/Cubewright)

</div>

> Cubewright is a learning-oriented, continuously evolving 3D game (or 3D rendering engine) project. It has gone through a complete rewrite from OpenGL to **Vulkan 1.3** and from GLSL to **Slang**, and now ships three render pipelines — **Rasterization**, **Ray Tracing Hybrid** and **Path Tracing**: a software TLAS/BLAS built on the CPU, compute-shader traversal, Next Event Estimation, Russian roulette, NVIDIA NRD denoising, auto exposure and tone mapping — all running in real time inside a window with an editor UI.

## 📸 Gallery

<p align="center">
  <img src="docs/images/preview_1_1.png" alt="Flat-Grassland — Daytime 1 (Path Tracing)" width="82%">
  <img src="docs/images/preview_1_2.png" alt="Flat-Grassland — Daytime 2 (Path Tracing)" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Flat-Grassland — Daytime (Path Tracing)</span></sub>
</p>

<p align="center">
  <img src="docs/images/preview_2_1.png" alt="Flat-Grassland — Night 1 (Path Tracing)" width="82%">
  <img src="docs/images/preview_2_2.png" alt="Flat-Grassland — Night 2 (Path Tracing)" width="82%">
  <img src="docs/images/preview_2_3.png" alt="Flat-Grassland — Night 3 (Path Tracing)" width="82%">
  <img src="docs/images/preview_2_4.png" alt="Flat-Grassland — Night 4 (Path Tracing)" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Flat-Grassland — Night (Path Tracing)</span></sub>
</p>

<p align="center">
  <img src="docs/images/preview_3.png" alt="Forest — Night (Path Tracing)" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Forest — Night (Path Tracing)</span></sub>
</p>

<p align="center">
  <img src="docs/images/preview_4.png" alt="Cornell Box (Path Tracing)" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Cornell Box (Path Tracing)</span></sub>
</p>

<p align="center">
  <img src="docs/images/preview_5.png" alt="Main Menu" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Main Menu</span></sub>
</p>

<p align="center">
  <img src="docs/images/preview_6.png" alt="Light Theme Style" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Light Theme Style</span></sub>
</p>

<p align="center">
  <img src="docs/images/preview_7.png" alt="Preset Library and Edit Panel" width="82%">
  <br>
  <sub><span style="color:#8a8a8a">Preset Library and Edit Panel</span></sub>
</p>

## ✨ Features

### Three render pipelines (Settings > Video > Render Pipeline)

| Mode | Name | Description |
| :---: | --- | --- |
| `0` | **Rasterization** | Classic forward Phong pipeline: directional / point / spot / ambient lights, attenuation, specular highlights and LOD switching |
| `1` | **Ray Tracing Hybrid (under development)** | Rasterized scene as the base; Vulkan compute shaders traverse a software acceleration structure to produce **ray traced shadows and ray traced AO**, composited onto the scene (AO sample count, radius, strength and shadow strength are adjustable) |
| `2` | **Path Tracing** | Iterative Monte Carlo path tracing with temporal accumulation, G-buffers and real-time NRD denoising for physically correct global illumination, soft shadows and color bleeding |

### Path tracing

- **Integrator**: iterative path loop with Monte Carlo integration and progressive accumulation (`1–16` spp per frame, max depth `1–12`), with manual accumulation reset at any time.
- **Direct light sampling (NEE)**: directional, point, spot and area lights; probabilistic light selection reduces variance, and shadow rays respect alpha cutout.
- **Russian roulette**: configurable start hit depth; survival is decided from throughput with unbiased throughput compensation.
- **Materials & textures**: texture-array sampling, UV mapping, alpha cutout, Lambert diffuse + Phong specular BSDF with adjustable specular scale.
- **Two-level TLAS / BLAS**: TinyBVH per-instance BLAS + instance AABB TLAS. When models are added/removed or transforms/meshes change, the structure is rebuilt **asynchronously on the IO thread** after a 100 ms debounce; the main thread uploads the SSBOs and automatically restarts accumulation.
- **Denoising**:
  - Default **NVIDIA NRD** `REBLUR_DIFFUSE_SPECULAR`, driven by a 4-channel G-buffer (normal / roughness / material ID, viewZ, 2.5D motion vectors, albedo) with probabilistic lobe splitting and albedo demodulation; rigid-transform motion vectors keep history while objects move. REBLUR parameters (anti-firefly, max accumulated frames, prepass blur radii, etc.) are live-adjustable in the panel;
  - **Guided à-trous** edge-preserving filter (guided by G-buffer normal / depth / albedo, adjustable passes and strength) as a fallback and comparison option;
  - Denoising can be disabled, and the blend strength between denoised output and the raw 1 spp result is adjustable.
- **Imaging & grading**: auto exposure (64×64 log-average luminance readback + temporal smoothing, target luminance and EV compensation) / manual exposure, ACES / Reinhard / Linear tone mapping, exact sRGB OETF output, plus saturation, contrast and specular scale look controls.
- **RT debugging**: a dedicated primary-ray debug view showing per-pixel traversal heat and statistics for average nodes, box tests, triangle tests and hit rate.

### Engine & editor

- **Vulkan 1.3 dynamic rendering**: no `VkRenderPass` / `VkFramebuffer`; single graphics queue with unified compute and graphics pipeline management; Dear ImGui is composited in the present pass.
- **Assets & loading**: Assimp models, `stb_image` textures, FreeType fonts; multithreaded async resource loading, async prefab preloading and incremental per-layer texture-array uploads.
- **LOD system**: three mesh levels generated at load via vertex clustering (LOD0 original / LOD1 / LOD2), switched with hysteresis based on screen-space coverage.
- **Editor**: main menu and scene selection, pause / settings panel, debug panel (F3), edit panel (E: Scene / Model / Prefab tabs, click to select), preset library (C: search, category filter, parameterized placement); per-scene editor state is persisted in each scene's `data/editor_state.json`, with a one-click Reset Scene action.
- **Personalization**: resolution, fullscreen, vsync, HUD scale, Chinese / English language, three UI themes, key rebinding, mouse sensitivity and invert-Y; stored in `settings.json`.
- **Runtime screenshots**: press `F2` (default, rebindable in key bindings) to save the final frame (including UI) as a PNG under `screenshots/` in the project root (created automatically), with an on-screen confirmation toast.

## 🎮 Controls

| Key | Action |
| :---: | --- |
| `W` `A` `S` `D` | Move forward / left / back / right |
| `Space` / `Shift` | Ascend / descend |
| Mouse | Look around |
| Mouse Wheel | Zoom FOV |
| Hold `Alt` | Show the cursor |
| `F11` | Toggle fullscreen |
| `ESC` | Open / close the pause & settings menu |
| `F3` | Open / close the debug info panel |
| `E` | Open / close the edit panel |
| `C` | Open / close the preset library panel |
| `F2` | Take a screenshot (PNG saved to `screenshots/`) |

## 🚀 Quick Start

### Running

After downloading or cloning, keep at least the following layout (`bin/` and `resources/` must be siblings):

```text
Cubewright/
├── bin/
│   ├── Cubewright.exe
│   ├── glfw3.dll
│   ├── libassimp-6.dll
│   └── ...（other runtime libraries）
└── resources/
    ├── shaders/          # Slang sources and precompiled spv/
    ├── scenes/           # Scenes, models, lights and per-scene state
    ├── textures/ fonts/ lang/ ...
```

Just run `bin/Cubewright.exe`. On first launch you can switch the render pipeline and quality settings under **Settings > Video**.

### Building from source

**Requirements**: Windows + MinGW-w64 (C++23) + CMake (≥ 3.15, using the `MinGW Makefiles` generator) + a Vulkan 1.3 capable GPU driver.

Third-party dependencies are provided through two environment variables:

- `PDT_I`: third-party include root (contains `imgui/`, `assimp/`, `stb/`, `tinybvh/`, `NRD/Include/`, etc.)
- `PDT_L`: third-party library directory (contains `glfw3`, `libassimp`, `libNRD.a`, `vulkan-1.dll`, etc.)

```bat
set PDT_I=<include path>
set PDT_L=<lib path>

cmake --preset release
cmake --build <build path>
```

Outputs go straight to `bin/Cubewright.exe` and `lib/`.

### Recompiling shaders

Shader sources live in `resources/shaders/**/*.slang`. They are not compiled as part of the C++ build; precompile them to SPIR-V and reflection tables separately:

```bat
python .tools/compile_shaders.py          :: compile all .slang -> resources/shaders/spv/*.spv + *.refl
python .tools/compile_shaders.py --check  :: validate only, write nothing
```

> If you edit a `.slang` file without rerunning the script, the program will keep loading the old SPIR-V.

## 🧱 Tech Stack

| Area | Solution |
| --- | --- |
| Graphics API | **Vulkan 1.3** (dynamic rendering + compute shaders, no RenderPass / Framebuffer) |
| Shaders | **Slang** (`resources/shaders/**/*.slang` → SPIR-V with reflection tables for automatic UBO binding) |
| Acceleration structures | **TinyBVH** (CPU-built per-instance BLAS and instance TLAS, uploaded as SSBOs for GPU traversal) |
| Denoising | **NVIDIA NRD** (`REBLUR_DIFFUSE_SPECULAR`) + guided à-trous filter |
| Window / input | GLFW |
| UI | Dear ImGui (Vulkan backend, dynamic fonts and localization) |
| Models / textures / fonts | Assimp, stb_image / stb_image_resize2, FreeType |
| Math / config | GLM, JSON |
| Language / build | C++23, CMake (`MinGW Makefiles`) |

## 🗺️ Roadmap

- [x] LOD system (vertex clustering multi-level meshes + screen-space coverage hysteresis switching)
- [x] Full migration to the Vulkan 1.3 and Slang shader pipeline
- [x] Path tracing: NEE, Russian roulette, dynamic TLAS/BLAS rebuild
- [x] Denoising: NVIDIA NRD (REBLUR) with guided à-trous fallback
- [x] Auto exposure, tone mapping and look grading
- [x] Ray traced shadow / AO hybrid mode and primary-ray debug view
- [ ] Screen-space post-processing: Bloom, volumetric light, SSR, depth of field / motion blur, lens effects
- [ ] Skeletal animation system
- [ ] Physics engine
- [ ] Instanced rendering, occlusion culling and further performance optimizations

## 📜 Changelog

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

## 📄 License

This project is released under the [MIT License](LICENSE), Copyright (c) 2025 FemboyYora.

Thanks to [Vulkan](https://www.vulkan.org/), [GLFW](https://www.glfw.org/), [Dear ImGui](https://github.com/ocornut/imgui), [Assimp](https://github.com/assimp/assimp), [TinyBVH](https://github.com/jbikker/tinybvh), [NVIDIA NRD](https://github.com/NVIDIA-RTX/NRD), [Slang](https://github.com/shader-slang/slang), [GLM](https://github.com/g-truc/glm), [stb](https://github.com/nothings/stb) and other open-source projects.
