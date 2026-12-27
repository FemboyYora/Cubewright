// src/ui/settings/video.cpp
// 设置-视频页：分辨率/显示模式、渲染管线切换（光栅/混合/路径追踪）及各渲染器详细参数与统计。
#include "pch.h"
#include "ui/settings/video.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/ray_tracing/render.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/vk.h"

namespace Cubewright {
    extern bool RT_DEBUG;
    extern bool RT_PATH_TRACING;
}

namespace Cubewright::UI {

namespace {
    // 渲染管线值：0=光栅化(Raster)1=光线追踪(空壳)2=路径追踪(Path)
    // 唯一数据源是Settings::Data().renderPipeline（持久化到settings.json）。
    constexpr int PIPE_RASTER = 0, PIPE_RAY = 1, PIPE_PATH = 2;

    // 路径追踪参数区的滑块/下拉统一缩短：给右侧英文长标签留出足够宽度，避免被内容面板裁切
    constexpr float kParamSliderWidth = 360.0f;
    constexpr float kParamComboWidth = 280.0f;
    inline void NextParamSliderWidth() { ImGui::SetNextItemWidth(US::S(kParamSliderWidth)); }

    // 渲染管线下拉：全部基于Vulkan后端（光栅化/混合/路径追踪），无额外硬件门槛
    static void RenderPipelineCombo() {
        const char* labels[3] = {
            L("settings.video.pipeline_raster").c_str(),
            L("settings.video.pipeline_ray").c_str(),
            L("settings.video.pipeline_path").c_str()
        };
        auto& cfg = Settings::Data();
        const int current = std::clamp(cfg.renderPipeline, 0, 2);
        ImGui::Text(L("settings.video.pipeline").c_str());
        ImGui::SetNextItemWidth(US::S(200.0f));
        if (ImGui::BeginCombo("##RenderPipeline", labels[current])) {
            for (int i = 0; i < 3; ++i) {
                if (ImGui::Selectable(labels[i], current == i) && i != current) {
                    cfg.renderPipeline = i;
                    Settings::ApplyRenderPipeline();
                }
            }
            ImGui::EndCombo();
        }
    }

    static void RenderRayDebugParams(); // 前向声明（调试视图在路径追踪参数区顶部调用）

    // 统一呈现/后处理：曝光、色调映射、饱和度/对比度与Bloom（光栅/混合/路径追踪共用）
    static void RenderPostProcessParams() {
        auto& pt = RT::PathTracer::Settings();
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("panel.post_title").c_str());
        ImGui::Separator();

        NextParamSliderWidth();
        ImGui::SliderFloat(L("panel.pt_exposure").c_str(), &pt.exposure,
                           0.05f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        {
            const std::string t0 = L("panel.pt_tonemap_aces");
            const std::string t1 = L("panel.pt_tonemap_reinhard");
            const std::string t2 = L("panel.pt_tonemap_linear");
            const char* toneItems[3] = {t0.c_str(), t1.c_str(), t2.c_str()};
            ImGui::SetNextItemWidth(US::S(kParamComboWidth));
            ImGui::Combo(L("panel.pt_tonemap").c_str(), &pt.toneMapMode, toneItems, 3);
        }
        NextParamSliderWidth();
        ImGui::SliderFloat(L("panel.pt_saturation").c_str(), &pt.saturation, 0.5f, 2.0f, "%.2f");
        NextParamSliderWidth();
        ImGui::SliderFloat(L("panel.pt_contrast").c_str(), &pt.contrast, 0.7f, 1.4f, "%.2f");

        ImGui::Checkbox(L("panel.bloom").c_str(), &pt.bloomEnabled);
        if (pt.bloomEnabled) {
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.bloom_intensity").c_str(), &pt.bloomIntensity, 0.0f, 2.0f, "%.2f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.bloom_threshold").c_str(), &pt.bloomThreshold, 0.0f, 4.0f, "%.2f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.bloom_radius").c_str(), &pt.bloomRadius, 0.0f, 1.0f, "%.2f");
        }

        // 景深：自动对焦到画面中心或手动对焦距离，光圈/最大虚化半径控制强度
        ImGui::Spacing();
        ImGui::Checkbox(L("panel.dof").c_str(), &pt.dofEnabled);
        if (pt.dofEnabled) {
            ImGui::Checkbox(L("panel.dof_autofocus").c_str(), &pt.dofAutoFocus);
            if (!pt.dofAutoFocus) {
                NextParamSliderWidth();
                ImGui::SliderFloat(L("panel.dof_focus").c_str(), &pt.dofFocusDistance,
                                   0.5f, 100.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
            }
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.dof_aperture").c_str(), &pt.dofAperture, 0.0f, 1.0f, "%.2f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.dof_max_radius").c_str(), &pt.dofMaxRadiusPx, 0.0f, 32.0f, "%.0f");
        }

        // 运动模糊：路径追踪用G-buffer运动向量，光栅/混合用相机重投影
        ImGui::Checkbox(L("panel.motion_blur").c_str(), &pt.motionBlurEnabled);
        if (pt.motionBlurEnabled) {
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.motion_blur_strength").c_str(), &pt.motionBlurStrength,
                               0.0f, 1.5f, "%.2f");
        }

        // 体积雾/光束：距离雾与屏幕空间径向光束（朝向场景主方向光的太阳位置）
        ImGui::Checkbox(L("panel.fog").c_str(), &pt.fogEnabled);
        if (pt.fogEnabled) {
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.fog_density").c_str(), &pt.fogDensity,
                               0.0f, 0.05f, "%.4f", ImGuiSliderFlags_Logarithmic);
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.fog_max_opacity").c_str(), &pt.fogMaxOpacity, 0.0f, 1.0f, "%.2f");
            ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
            ImGui::ColorEdit3(L("panel.fog_color").c_str(), pt.fogColor);
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.light_shafts").c_str(), &pt.lightShaftIntensity, 0.0f, 2.0f, "%.2f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.light_shafts_decay").c_str(), &pt.lightShaftDecay, 0.70f, 0.99f, "%.2f");
        }

        // 镜头效果：色散/眩光在HDR采样与曝光前合成，暗角/颗粒在色调映射后作用
        ImGui::Checkbox(L("panel.lens").c_str(), &pt.lensEffectsEnabled);
        if (pt.lensEffectsEnabled) {
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.vignette").c_str(), &pt.vignette, 0.0f, 1.0f, "%.2f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.chromatic_aberration").c_str(), &pt.chromaticAberration, 0.0f, 1.0f, "%.2f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.film_grain").c_str(), &pt.filmGrain, 0.0f, 0.1f, "%.3f");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.lens_flare").c_str(), &pt.lensFlareIntensity, 0.0f, 1.0f, "%.2f");
        }
    }

    static void RenderPathTracingParams() {
        // 主射线调试视图：替代渐进路径追踪，显示法线/深度等调试信息
        if (ImGui::Checkbox(L("settings.video.ray_debug").c_str(), &RT_DEBUG)) {
            RT_PATH_TRACING = !RT_DEBUG;
            RT::PathTracer::RequestReset();
        }
        if (RT_DEBUG) {
            ImGui::Spacing();
            RenderRayDebugParams();
            return;
        }

        RT::PathTracerSettings& pt = RT::PathTracer::Settings();
        // 硬件加速：以设备是否支持Vulkan光线追踪（VK_KHR_acceleration_structure + VK_KHR_ray_query）决定可选性。
        // 勾选项只保留简短名称，详细机制说明统一放在紧随其后的(?)悬停提示框中。
        {
            const bool hwSupported = VK::SupportsRayTracing();
            bool hw = pt.hardwareAcceleration && hwSupported;
            ImGui::BeginDisabled(!hwSupported);
            if (ImGui::Checkbox(L("panel.pt_hw_accel").c_str(), &hw)) {
                pt.hardwareAcceleration = hw;
                Settings::Data().hardwareAcceleration = hw; // 同步到持久化设置（应用设置时写入settings.json）
                RT::PathTracer::RequestReset();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
                ImGui::TextUnformatted(L("panel.pt_hw_accel_hint").c_str());
                if (!hwSupported) {
                    ImGui::Spacing();
                    ImGui::TextDisabled("%s", L("panel.pt_hw_accel_na").c_str());
                }
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        NextParamSliderWidth();
        ImGui::SliderInt(L("panel.pt_depth").c_str(), &pt.maxDepth, 1, 12);
        // 路径追踪专属：自动曝光（对数平均亮度适应+EV补偿）；手动曝光/色调映射/色彩/Bloom在下方统一后处理区
        ImGui::Checkbox(L("panel.pt_auto_exposure").c_str(), &pt.autoExposure);
        if (pt.autoExposure) {
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.pt_exposure_comp").c_str(), &pt.exposureCompensation,
                               -4.0f, 4.0f, "%+.2f EV");
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.pt_exposure_target").c_str(), &pt.exposureTarget,
                               0.02f, 0.8f, "%.2f", ImGuiSliderFlags_Logarithmic);
        }
        // 路径追踪镜面高光缩放（压油亮高光）
        if (ImGui::CollapsingHeader(L("panel.pt_look").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            NextParamSliderWidth();
            ImGui::SliderFloat(L("panel.pt_specular_scale").c_str(), &pt.specularScale, 0.0f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
                ImGui::TextUnformatted(L("panel.pt_look_hint").c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        NextParamSliderWidth();
        ImGui::SliderInt(L("panel.pt_spp").c_str(), &pt.samplesPerFrame, 1, 16);
        ImGui::Checkbox(L("panel.pt_nee").c_str(), &pt.directLighting);
        ImGui::Checkbox(L("panel.pt_rr").c_str(), &pt.russianRoulette);
        NextParamSliderWidth();
        ImGui::SliderInt(L("panel.pt_rr_depth").c_str(), &pt.rrStartDepth, 0, 8);

        // 降噪：下拉选择降噪器（NRD REBLUR / AI降噪/引导图À-Trous /无降噪）+通用强度与详细参数
        // AI降噪依赖厂商运行库（DLSS RR / FSR RR）：不可用时该项置灰并给出提示，不可选择
        {
            const std::string m0 = L("panel.pt_denoise_nrd");
            const std::string m1 = L("panel.pt_denoise_ai");
            const std::string m2 = L("panel.pt_denoise_atrous");
            const std::string m3 = L("panel.pt_denoise_off");
            const char* labels[4] = {m0.c_str(), m1.c_str(), m2.c_str(), m3.c_str()};
            const int values[4] = {0, 3, 1, 2}; // 下拉顺序-> denoiseMode值
            const bool aiAvailable = RT::PathTracer::AiDenoiseAvailable();
            int cur = 0;
            for (int i = 0; i < 4; ++i) if (values[i] == pt.denoiseMode) { cur = i; break; }
            ImGui::Text("%s", L("panel.pt_denoise").c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
                ImGui::TextUnformatted(L("panel.pt_denoise_ai_hint").c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            ImGui::SetNextItemWidth(US::S(kParamComboWidth));
            if (ImGui::BeginCombo("##DenoiseMode", labels[cur])) {
                for (int i = 0; i < 4; ++i) {
                    const bool isAi = values[i] == 3;
                    if (isAi && !aiAvailable) {
                        ImGui::BeginDisabled();
                        ImGui::Selectable(labels[i], false);
                        const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
                        ImGui::EndDisabled();
                        if (hov) {
                            const char* detail = RT::PathTracer::AiDenoiseStatus();
                            const std::string tip = std::string(L("panel.pt_denoise_ai_na")) +
                                                    ((detail && detail[0]) ? (std::string("\n") + detail) : std::string());
                            ImGui::SetTooltip("%s", tip.c_str());
                        }
                    } else if (ImGui::Selectable(labels[i], i == cur)) {
                        pt.denoiseMode = values[i];
                        Settings::Data().denoiseMode = values[i]; // 同步到持久化设置（应用设置时写入settings.json）
                        RT::PathTracer::RequestReset();
                    }
                }
                ImGui::EndCombo();
            }
            if (pt.denoiseMode == 0 || pt.denoiseMode == 1) {
                // 通用降噪强度：仅NRD REBLUR与引导图 À-Trous生效（AI/DLSS RR自行降噪，不使用此参数）
                NextParamSliderWidth();
                ImGui::SliderFloat(L("panel.pt_denoise_mix").c_str(), &pt.denoiseStrength, 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemHovered()) {
                    ImGui::BeginTooltip();
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
                    ImGui::TextUnformatted(L("panel.pt_denoise_mix_hint").c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }
                if (pt.denoiseMode == 0) {
                    if (ImGui::CollapsingHeader(L("panel.pt_nrd_params").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::Checkbox(L("panel.pt_nrd_antifirefly").c_str(), &pt.nrdAntiFirefly);
                        NextParamSliderWidth();
                        ImGui::SliderInt(L("panel.pt_nrd_max_accum").c_str(), &pt.nrdMaxAccumFrames, 1, 63);
                        if (pt.nrdMaxFastAccumFrames > pt.nrdMaxAccumFrames)
                            pt.nrdMaxFastAccumFrames = pt.nrdMaxAccumFrames;
                        NextParamSliderWidth();
                        ImGui::SliderInt(L("panel.pt_nrd_max_fast_accum").c_str(), &pt.nrdMaxFastAccumFrames,
                                         0, pt.nrdMaxAccumFrames);
                        NextParamSliderWidth();
                        ImGui::SliderFloat(L("panel.pt_nrd_diffuse_blur").c_str(), &pt.nrdDiffusePrepassBlur,
                                           0.0f, 60.0f, "%.0f");
                        NextParamSliderWidth();
                        ImGui::SliderFloat(L("panel.pt_nrd_specular_blur").c_str(), &pt.nrdSpecularPrepassBlur,
                                           0.0f, 60.0f, "%.0f");
                    }
                } else {
                    NextParamSliderWidth();
                    ImGui::SliderInt(L("panel.pt_denoise_passes").c_str(), &pt.denoisePasses, 1, 5);
                    NextParamSliderWidth();
                    ImGui::SliderFloat(L("panel.pt_denoise_strength").c_str(), &pt.atrousEdgeTolerance,
                                       0.1f, 3.0f, "%.2f");
                }
            } else if (pt.denoiseMode == 3) {
                // AI模式生效时不显示任何说明；仅在DLSS RR未生效/回退时给出提示
                const RT::PathTracerStats& aiStats = RT::PathTracer::Stats();
                if (aiStats.valid && !aiStats.aiActive) {
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36.0f);
                    ImGui::TextColored(ImVec4(1.00f, 0.72f, 0.35f, 1.0f), "%s",
                                       L("panel.pt_ai_status_fallback").c_str());
                    ImGui::PopTextWrapPos();
                }
            }
        }
        if (ImGui::Button(L("panel.pt_reset").c_str())) {
            RT::PathTracer::RequestReset();
        }
        // 路径追踪状态已移至F3调试面板（DebugPanel）
    }

    static void RenderRayDebugParams() {
        RT::DebugSettings& rtSettings = RT::DebugRenderer::Settings();
        constexpr int kModeCount = static_cast<int>(RT::DebugMode::Count);
        static const char* kModeKeys[kModeCount] = {
            "panel.rt_mode.normal", "panel.rt_mode.depth", "panel.rt_mode.nodes",
            "panel.rt_mode.tris", "panel.rt_mode.material"
        };
        const char* modeItems[kModeCount];
        for (int i = 0; i < kModeCount; ++i) modeItems[i] = L(kModeKeys[i]).c_str();
        int mode = rtSettings.mode;
        ImGui::SetNextItemWidth(US::S(kParamComboWidth));
        if (ImGui::Combo(L("panel.rt_mode").c_str(), &mode, modeItems, kModeCount)) {
            rtSettings.mode = mode;
        }
        ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
        ImGui::SliderFloat(L("panel.rt_depth_range").c_str(), &rtSettings.depthRange,
                           1.0f, 500.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
        ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
        ImGui::SliderFloat(L("panel.rt_heat_gain").c_str(), &rtSettings.heatGain,
                           0.05f, 16.0f, "%.2f", ImGuiSliderFlags_Logarithmic);

        ImGui::SeparatorText(L("panel.rt_stats").c_str());
        const RT::DebugStats& st = RT::DebugRenderer::Stats();
        if (!st.valid) {
            ImGui::TextUnformatted(L("panel.rt_not_ready").c_str());
        } else {
            ImGui::Text(L("panel.rt_stats_avg").c_str(),
                        st.avgNodes, st.avgBoxTests, st.avgTriTests, st.hitRate * 100.0f);
            ImGui::Text(L("panel.rt_stats_size").c_str(), st.width, st.height);
        }
    }
} // namespace

void VideoSettings::Render() {
    auto& cfg = Settings::Data();
    bool changed = false;

    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.video.title").c_str());
    ImGui::Separator();

    // 分辨率（选项文本与索引由Settings统一管理）
    ImGui::Text(L("settings.video.resolution").c_str());
    ImGui::SetNextItemWidth(US::S(200.0f));
    static const char* resolutionLabels[] = {
        Settings::ResolutionLabel(0), Settings::ResolutionLabel(1),
        Settings::ResolutionLabel(2), Settings::ResolutionLabel(3)
    };
    if (ImGui::Combo("##Resolution", &cfg.resolution, resolutionLabels, IM_ARRAYSIZE(resolutionLabels))) {
        changed = true;
    }

    // 全屏模式
    ImGui::Text(L("settings.video.fullscreen").c_str());
    ImGui::SameLine();
    if (ImGui::Checkbox("##Fullscreen", &cfg.fullscreen)) changed = true;

    // 垂直同步
    ImGui::Text(L("settings.video.vsync").c_str());
    ImGui::SameLine();
    if (ImGui::Checkbox("##VSync", &cfg.vsync)) changed = true;

    // HUD大小：任一档位被点击都立即应用
    int hudBefore = cfg.hudSize;
    ImGui::Text(L("settings.video.hud_size").c_str());
    ImGui::RadioButton("x1", &cfg.hudSize, 1); ImGui::SameLine();
    ImGui::RadioButton("x2", &cfg.hudSize, 2); ImGui::SameLine();
    ImGui::RadioButton("x3", &cfg.hudSize, 3); ImGui::SameLine();
    ImGui::RadioButton("x4", &cfg.hudSize, 4);
    if (cfg.hudSize != hudBefore) changed = true;

    // 视野（FOV）：原鼠标滚轮缩放改为设置项，拖动即时应用到相机并随设置持久化
    ImGui::Text(L("settings.video.fov").c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(US::S(240.0f));
    if (ImGui::SliderFloat("##Fov", &cfg.fov, 20.0f, 120.0f, "%.0f°")) {
        cfg.fov = std::clamp(cfg.fov, 20.0f, 120.0f);
        Settings::ApplyControl(); // 即时生效（相机attribute.zoom）
    }

    // ----------------渲染管线----------------
    ImGui::Spacing();
    ImGui::Separator();
    RenderPipelineCombo();

    const int pipeline = std::clamp(cfg.renderPipeline, 0, 2);
    if (pipeline == PIPE_RAY) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.video.hybrid.title").c_str());
        ImGui::Separator();
        auto& hp = RT::HybridRenderer::Params();
        ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
        ImGui::SliderInt(L("settings.video.hybrid.ao_samples").c_str(), &hp.aoSamples, 1, 16);
        ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
        ImGui::SliderFloat(L("settings.video.hybrid.ao_radius").c_str(), &hp.aoRadius, 0.1f, 20.0f, "%.1f");
        ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
        ImGui::SliderFloat(L("settings.video.hybrid.ao_strength").c_str(), &hp.aoStrength, 0.0f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(US::S(kParamSliderWidth));
        ImGui::SliderFloat(L("settings.video.hybrid.shadow_strength").c_str(), &hp.shadowStrength, 0.0f, 1.0f, "%.2f");
        ImGui::TextColored(ImVec4(0.65f, 0.75f, 0.85f, 1.0f), "%s",
                           L("settings.video.hybrid.hint").c_str());
    } else if (pipeline == PIPE_PATH) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("panel.rt_view_mode").c_str());
        ImGui::Separator();
        RenderPathTracingParams();
    }

    // 统一后期/显示设置：所有渲染管线共用同一套曝光/色调映射/调色/Bloom
    RenderPostProcessParams();

    // 有任何改动立即应用
    if (changed) Settings::ApplyVideo();

    ImGui::Dummy(US::S(0.0f, 20.0f));
    ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.video.advanced").c_str());
    ImGui::Separator();

    // 异步加载资源：直接写入设置数据源，切换后下次加载场景即时生效
    ImGui::Text(L("settings.video.async_load").c_str());
    ImGui::SameLine();
    if (ImGui::Checkbox("##AsyncLoading", &cfg.asyncLoading)) {
        Settings::ApplyLoading();
    }
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.0f, 1.0f), L("settings.video.next_launch").c_str());

    // 画质预设（占位）
    static int qualityPreset = 2;
    ImGui::Text(L("settings.video.quality").c_str());
    ImGui::SetNextItemWidth(US::S(200.0f));
    const char* qualityOptions[] = {
        L("settings.video.quality_0").c_str(), L("settings.video.quality_1").c_str(),
        L("settings.video.quality_2").c_str(), L("settings.video.quality_3").c_str(),
        L("settings.video.quality_4").c_str()
    };
    ImGui::Combo("##QualityPreset", &qualityPreset, qualityOptions, IM_ARRAYSIZE(qualityOptions));
}
} // namespace Cubewright::UI
