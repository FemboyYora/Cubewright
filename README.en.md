<div align="center">

**English** | [简体中文](./README.md)

# Cubewright

**A 3D game (or 3D rendering engine) built with Vulkan 1.3 and Slang**

[![Vulkan](https://img.shields.io/badge/Vulkan-1.3-A41E22?style=flat-square&logo=vulkan&logoColor=white)](https://www.vulkan.org/)
[![C++](https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus&logoColor=white)](#)
[![Slang](https://img.shields.io/badge/Shaders-Slang-6366f1?style=flat-square)](#)
[![NRD](https://img.shields.io/badge/Denoise-NRD%20REBLUR-76B900?style=flat-square&logo=nvidia&logoColor=white)](#)
[![Platform](https://img.shields.io/badge/Platform-Windows-0078D6?style=flat-square&logo=windows&logoColor=white)](#)
[![License](https://img.shields.io/badge/License-MIT-22c55e?style=flat-square)](LICENSE)

Author: **FemboyYora** · Repository: [github.com/FemboyYora/Cubewright](https://github.com/FemboyYora/Cubewright)

</div>

> Cubewright is a exploring computer graphics and engine development, continuously evolving 3D game (or 3D game engine) project. It has gone through a complete rewrite from OpenGL to **Vulkan 1.3** and from GLSL to **Slang**, and now ships three render pipelines — **Rasterization**, **Ray Tracing Hybrid** and **Path Tracing**: a software TLAS/BLAS built on the CPU, compute-shader traversal, Next Event Estimation, Russian roulette, NVIDIA NRD denoising, auto exposure and tone mapping — all running in real time inside a window with an editor UI.

## 📸 Gallery

  <img src="docs/images/flat_grassland_1.png" alt="Flat-Grassland — Scene 1 (Path Tracing)" style="height: 80px;"> <img src="docs/images/flat_grassland_2.png" alt="Flat-Grassland — Scene 2 (Path Tracing)" style="height: 80px;"> <img src="docs/images/flat_grassland_3.png" alt="Flat-Grassland — Scene 3 (Path Tracing)" style="height: 80px;"> <img src="docs/images/lumen_museum_2.png" alt="Lumen Museum — View 2 (Path Tracing)" style="height: 80px;"> <img src="docs/images/lumen_museum_3.png" alt="Lumen Museum — View 3 (Path Tracing)" style="height: 80px;"> <img src="docs/images/lumen_museum_4.png" alt="Lumen Museum — View 4 (Path Tracing)" style="height: 80px;"> <img src="docs/images/optics_atelier_1.png" alt="Optics Atelier — View 1 (Path Tracing)" style="height: 80px;"> <img src="docs/images/optics_atelier_2.png" alt="Optics Atelier — View 2 (Path Tracing)" style="height: 80px;"> <img src="docs/images/optics_atelier_3.png" alt="Optics Atelier — View 3 (Path Tracing)" style="height: 80px;"> <img src="docs/images/optics_atelier_4.png" alt="Optics Atelier — View 4 (Path Tracing)" style="height: 80px;"> <img src="docs/images/cornell_box.png" alt="Cornell Box (Path Tracing)" style="height: 80px;"> <img src="docs/images/main_menu.png" alt="Main Menu" style="height: 80px;"> <img src="docs/images/light_theme_style.png" alt="Light Theme Style" style="height: 80px;"> <img src="docs/images/preset_panel.png" alt="Preset Library and Edit Panel" style="height: 80px;">

## 🚀 Getting Started

### Running

After downloading or cloning, keep at least the following layout (`bin/` and `resources/` must be siblings):

```text
Cubewright/
├── bin/
│   ├── Cubewright.exe
│   ├── glfw3.dll
│   ├── libassimp-6.dll
│   └── ...（other runtime libraries）
├── src/
│   └── shaders/          # Slang shader sources (src/shaders/**/*.slang)
└── resources/
    ├── shaders/          # Precompiled SPIR-V and reflection tables (.spv/.refl under compute/ fragment/ vertex/)
    ├── scenes/           # Scenes, models, lights and per-scene state
    ├── textures/ fonts/ lang/ ...
```

Just run `bin/Cubewright.exe`. On first launch you can switch the render pipeline and quality settings under **Settings > Video**.

You can also jump straight into a scene and capture a screenshot from the command line (handy for batch renders and regression checks):

```bat
bin\Cubewright.exe -scene Optics-Atelier -cam 0 1.7 1.15 90 2 -frames 100 -shot out.png
```

| Option | Description |
| --- | --- |
| `-scene <ID>` | Enter the given scene right after startup (ID is the scene folder name under `resources/scenes/`, e.g. `Optics-Atelier`) |
| `-cam <x> <y> <z> <yaw> <pitch>` | Override camera position and orientation once the scene has loaded |
| `-frames <N>` | Wait `N` frames after loading before capturing (lets progressive accumulation converge, default 90) |
| `-shot <png path>` | Save the screenshot to the given path and exit |

### Building from source

**Requirements**: GCC with C++23 support (`gcc`/`g++` on PATH) + CMake (≥ 3.25) + the `Ninja` generator (`ninja` on PATH) + a Vulkan 1.3 capable GPU driver.

Third-party dependencies are provided through the following environment variables (or CMake cache variables with the same names). The expected directory layout is `<root>/include`, `<root>/lib`, `<root>/bin`:

- `CUBEWRIGHT_THIRD_PARTY_DIR` (recommended): third-party dependency root, e.g. `D:\PDT-C` (containing `include/`, `lib/`, `bin/`)
- `CUBEWRIGHT_THIRD_PARTY_INCLUDE_DIR` (optional): third-party include directory, defaults to `<root>/include`
- `CUBEWRIGHT_THIRD_PARTY_LIB_DIR` (optional): third-party library directory, defaults to `<root>/lib`

```bat
set CUBEWRIGHT_THIRD_PARTY_DIR=<deps root>

cmake --preset release
cmake --build --preset release
```

> For a debug build use `cmake --preset debug && cmake --build --preset debug`.

Outputs go straight to `bin/Cubewright.exe` and `lib/`.

### Recompiling shaders

Shader sources live in `src/shaders/**/*.slang`. They are not compiled as part of the C++ build; precompile them to SPIR-V and reflection tables separately (`resources/shaders` stores only compiled outputs):

```bat
python .tools/compile_shaders.py          :: compile src/shaders/**/*.slang -> resources/shaders/**/*.spv + *.refl
python .tools/compile_shaders.py --check  :: validate only, write nothing
```

> If you edit a `.slang` file without rerunning the script, the program will keep loading the old SPIR-V.

## 🎮 Controls

| Key | Action |
| :---: | --- |
| `W` `A` `S` `D` | Move forward / left / back / right |
| `Space` / `Shift` | Ascend / descend |
| Mouse | Look around |
| Hold `Alt` | Show the cursor |
| `F11` | Toggle fullscreen |
| `ESC` | Open / close the pause & settings menu |
| `F3` | Open / close the debug info panel |
| `E` | Open / close the edit panel |
| `C` | Open / close the preset library panel |
| `F2` | Take a screenshot (PNG saved to `screenshots/`) |

## ✨ Features

### Three render pipelines (Settings > Video > Render Pipeline)

| Mode | Name | Description |
| :---: | --- | --- |
| `0` | **Rasterization** | Classic forward Phong pipeline: directional / point / spot / ambient lights, attenuation, specular highlights and LOD switching |
| `1` | **Ray Tracing Hybrid (under development)** | Rasterized scene as the base; Vulkan compute shaders traverse a software acceleration structure to produce **ray traced shadows and ray traced AO**, composited onto the scene (AO sample count, radius, strength and shadow strength are adjustable) |
| `2` | **Path Tracing** | Iterative Monte Carlo path tracing with temporal accumulation, G-buffers and real-time NRD denoising for physically correct global illumination, soft shadows and color bleeding |

### Path tracing

- **Integrator**: iterative path loop with Monte Carlo integration and progressive accumulation (`1–16` spp per frame, max depth `1–12`), with manual accumulation reset at any time.
- **Direct light sampling (NEE)**: directional, point, spot and area lights; lights are picked with probability weighted by luminance (area lights also weighted by area) to cut variance, and shadow rays respect alpha cutout.
- **Volumetric scattering (Tyndall effect)**: scenes may declare homogeneous axis-aligned volume fog in the scene file's (`.cwscene`) `volumes[]` (extinction `sigma_t`, albedo, anisotropy `g`); the path tracer integrates transmittance along path segments and shadow rays, and samples in-scattered light inside volumes with stratified NEE.
- **Russian roulette**: configurable start hit depth; survival is decided from throughput with unbiased throughput compensation.
- **Unified materials & textures**: rasterization / hybrid / path tracing share one PBR material model (baseColor / metallic / roughness / specular / emission / opacity); base-color textures use consistent sRGB→linear decoding, untextured materials use the baseColor factor directly, and alpha/metalness semantics match across all pipelines.
- **Complete MTL texture mapping**: materials support `map_Kd` (base color), `map_Ks` (specular mask), `map_Bump` (tangent-space normal map or grayscale height bump), `map_d` (opacity mask / alpha cutout), `map_Ka` (ambient occlusion / grime), `map_refl` (reflection mask, loaded by the MTL parser fallback since Assimp ignores it), `map_Pr` (roughness) and `map_Ke` (emissive); raster/hybrid and path tracing share the same map semantics (normal maps use interpolated tangents and a TBN frame; data maps skip sRGB linearization), and six showcase boards are placed in the Material Lab.
- **Advanced PBR materials**: the unified material adds transmission / IOR, clearcoat, sheen, anisotropy and fur; path tracing implements dielectric Fresnel reflection/refraction (enter/exit detection, total internal reflection, roughness perturbation, colored transmission), clearcoat rough reflection, sheen grazing backscatter and anisotropic highlights with per-lobe sampling; raster/hybrid approximate them with Fresnel environment reflection, a second clearcoat highlight lobe, sharper anisotropic highlights and sheen/fur rim lighting from the same material fields (MTL `Pr/Pm/Ke` plus `# CW_Tf/Ni/Xc/Xcr/Xcc/Xccr/Xan/Xanr/Xfur` extension keys).
- **Unified post-processing stack**: all pipelines render linear HDR (RGBA16F) and share one chain: depth of field (depth-based CoC disc gather, auto/manual focus), motion blur (path-tracer G-buffer motion vectors / raster+hybrid camera reprojection), volumetric fog and screen-space light shafts, Bloom (quarter-resolution threshold prefilter + weighted disc blur), lens effects (chromatic aberration / lens flare ghosts / vignette / film grain) → exposure → ACES/Reinhard/Linear tone mapping → exact sRGB → saturation/contrast → dithering. Every effect can be toggled and tuned in the Video settings "Tone Mapping & Post-Processing" section for all pipelines.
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
- **Editor**: main menu and scene selection, pause / settings panel, debug panel (F3), edit panel (E: Scene / Model / Prefab tabs, click to select), preset library (C: search, category filter, parameterized placement); all per-scene data lives in each scene's `<folder>.cwscene` scene file (`cubewright.cwscene/1`); editor state is written back to `models[].transform` and `prefabs[]`, with a one-click Reset Scene action; the model list supports Import Model (pick an OBJ/FBX/glTF/GLB model file directly; materials and textures are auto-collected into `models/` and written to the `.cwscene` file) plus Unload / Load This Model / Move to Recycle Bin — scanning and copying run on IO threads while mesh GPU upload, geometry rebuild and texture-array updates are time-sliced across frames under a full-screen solid progress overlay matching the loading screen, so the UI stays responsive even for large models; creating/editing a scene validates duplicate names live (red input border, existing-name hint, disabled create/save button), and scene previews recommend a 1:1 image; the main-menu scene preview panel offers Edit Scene Info (name / author / description / preview image) and Move to Recycle Bin, shows a solid background with an image placeholder icon when a scene has no preview, and displays Unknown / No description for blank fields; the File menu can import a full scene from a `.cwscene` file (see `docs/cwscene_format.md`).
- **Personalization**: resolution, fullscreen, vsync, HUD scale, Chinese / English language, three UI themes, key rebinding, mouse sensitivity and invert-Y; stored in `settings.json`.

## 🧱 Tech Stack

| Area | Solution |
| --- | --- |
| Graphics API | **Vulkan 1.3** (dynamic rendering + compute shaders, no RenderPass / Framebuffer) |
| Shaders | **Slang** (`src/shaders/**/*.slang` → SPIR-V and reflection tables under `resources/shaders/` for automatic UBO binding) |
| Acceleration structures | **TinyBVH** (CPU-built per-instance BLAS and instance TLAS, uploaded as SSBOs for GPU traversal) |
| Denoising | **NVIDIA NRD** (`REBLUR_DIFFUSE_SPECULAR`) + guided à-trous filter |
| Window / input | GLFW |
| UI | Dear ImGui (Vulkan backend, dynamic fonts and localization) |
| Models / textures / fonts | Assimp, stb_image / stb_image_resize2, FreeType |
| Math / config | GLM, JSON |
| Language / build | C++23, CMake (`Ninja` generator) |

## 🗺️ Roadmap

- [x] LOD system (vertex clustering multi-level meshes + screen-space coverage hysteresis switching)
- [x] Full migration to the Vulkan 1.3 and Slang shader pipeline
- [x] Path tracing: NEE, Russian roulette, dynamic TLAS/BLAS rebuild
- [x] Denoising: NVIDIA NRD (REBLUR) with guided à-trous fallback
- [x] Auto exposure, tone mapping and look grading
- [x] Complete post-processing stack: Bloom, depth of field, motion blur, volumetric fog / light shafts, lens effects (chromatic aberration / lens flare / vignette / film grain), shared by raster / hybrid / path tracing
- [x] Advanced PBR materials: metals / glass transmission & refraction / cloth sheen / fur / anisotropy / clearcoat (physical BSDF in path tracing + raster approximation)
- [ ] Screen-space post-processing: SSR
- [ ] Skeletal animation system
- [ ] Physics engine
- [ ] Instanced rendering, occlusion culling and further performance optimizations

## 📄 License

This project is released under the [MIT License](LICENSE), Copyright (c) 2025 FemboyYora.

Thanks to AI Agent [DeepSeek](https://www.deepseek.com/), and open-source projects such as [Vulkan](https://www.vulkan.org/), [GLFW](https://www.glfw.org/), [Dear ImGui](https://github.com/ocornut/imgui), [Assimp](https://github.com/assimp/assimp), [TinyBVH](https://github.com/jbikker/tinybvh), [NVIDIA NRD](https://github.com/NVIDIA-RTX/NRD), [Slang](https://github.com/shader-slang/slang), [GLM](https://github.com/g-truc/glm), [stb](https://github.com/nothings/stb).
