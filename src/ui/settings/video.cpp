// src/ui/settings/video.cpp
#include "pch.h"
#include "ui/settings/video.h"
#include "core/settings.h"
#include "graphics/rt_backend.h"
#include "graphics/rt_path_tracer.h"
#include "graphics/rt_render.h"
#include "graphics/hybrid_renderer.h"

namespace Cubewright {
    extern bool RT_DEBUG;
    extern bool RT_PATH_TRACING;
}

namespace Cubewright::UI {

namespace {
    // 渲染管线值：0=光栅化(Raster) 1=光线追踪(空壳) 2=路径追踪(Path)
    // 唯一数据源是 Settings::Data().renderPipeline（持久化到 settings.json）。
    constexpr int PIPE_RASTER = 0, PIPE_RAY = 1, PIPE_PATH = 2;

    // RTX 可用性：OptiX 初始化是幂等的，首次探测后缓存结果（避免每帧 LoadLibrary/cwo_init）。
    // 设置面板渲染时 GL 上下文是当前，可安全初始化。
    static int s_RTXAvailable = -1; // -1=未探测 0=不可用 1=可用
    static bool ProbeRTX() {
        if (s_RTXAvailable < 0) {
            s_RTXAvailable = RT::PTBackends::OptiX().Initialize() ? 1 : 0;
        }
        return s_RTXAvailable != 0;
    }

    // 自定义"渲染管线"下拉：光追/路径追踪在无 RTX 时置灰不可选
    static void RenderPipelineCombo() {
        const char* labels[3] = {
            L("settings.video.pipeline_raster").c_str(),
            L("settings.video.pipeline_ray").c_str(),
            L("settings.video.pipeline_path").c_str()
        };
        const bool rtx = ProbeRTX();
        auto& cfg = Settings::Data();
        // 无 RTX 时强制显示光栅化（防御：启动时 ApplyRenderPipeline 已回退，这里再兜底）
        const int current = rtx ? std::clamp(cfg.renderPipeline, 0, 2) : PIPE_RASTER;
        if (!rtx && cfg.renderPipeline != PIPE_RASTER) cfg.renderPipeline = PIPE_RASTER;
        ImGui::Text(L("settings.video.pipeline").c_str());
        ImGui::SetNextItemWidth(US::S(200.0f));
        if (ImGui::BeginCombo("##RenderPipeline", labels[current])) {
            for (int i = 0; i < 3; ++i) {
                const bool disabled = (i != 0) && !rtx; // 光栅化始终可选
                if (disabled) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
                if (ImGui::Selectable(labels[i], current == i,
                                      disabled ? ImGuiSelectableFlags_Disabled : ImGuiSelectableFlags_None)) {
                    if (!disabled && i != current) {
                        cfg.renderPipeline = i;
                        Settings::ApplyRenderPipeline(); // 统一应用（含后端/全局开关/重置）
                    }
                }
                if (disabled) ImGui::PopStyleColor();
            }
            ImGui::EndCombo();
        }
        if (!rtx) {
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.4f, 1.0f), "%s",
                               L("settings.video.pipeline_no_rtx").c_str());
            if (!RT::PTBackends::OptiX().LastError().empty()) {
                ImGui::TextDisabled("%s", RT::PTBackends::OptiX().LastError().c_str());
            }
        }
    }

    // ---------------- 以下为原 F3 光追参数区（迁移而来） ----------------

    static void RenderRayDebugParams(); // 前向声明（调试视图在路径追踪参数区顶部调用）

    static void RenderPathTracingParams(bool rtx) {
        (void)rtx;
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

        // 路径追踪后端：仅 RTX 时可切换（GLSL compute / OptiX RT Core）
        {
            const string backendNames = L("panel.pt_backend");
            const size_t sep = backendNames.find('|');
            const string nameGL = sep == string::npos ? backendNames : backendNames.substr(0, sep);
            const string nameOptix = sep == string::npos ? string() : backendNames.substr(sep + 1);
            const char* kBackendNames[2] = { nameGL.c_str(), nameOptix.c_str() };
            int backend = RT::PTBackends::Current()->Kind() == RT::PTBackendKind::OptiX ? 1 : 0;
            if (ImGui::Combo(L("panel.pt_backend_label").c_str(), &backend, kBackendNames, 2)) {
                RT::PTBackends::SetCurrent(backend == 1
                    ? static_cast<RT::IPTBackend*>(&RT::PTBackends::OptiX())
                    : static_cast<RT::IPTBackend*>(&RT::PTBackends::GL()));
                RT::PathTracer::RequestReset();
            }
            if (backend == 1) {
                const string err = RT::PTBackends::OptiX().LastError();
                if (!err.empty()) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                                                     L("panel.pt_backend_err").c_str(), err.c_str());
            }
        }

        RT::PathTracerSettings& pt = RT::PathTracer::Settings();
        ImGui::SliderInt(L("panel.pt_depth").c_str(), &pt.maxDepth, 1, 12);
        ImGui::SliderFloat(L("panel.pt_exposure").c_str(), &pt.exposure,
                           0.05f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderInt(L("panel.pt_spp").c_str(), &pt.samplesPerFrame, 1, 16);
        ImGui::Checkbox(L("panel.pt_nee").c_str(), &pt.directLighting);
        ImGui::Checkbox(L("panel.pt_rr").c_str(), &pt.russianRoulette);
        ImGui::SliderInt(L("panel.pt_rr_depth").c_str(), &pt.rrStartDepth, 0, 8);

        // 降噪参数按后端区分：OptiX 的 AI 降噪是一次性 invoke，没有"遍数/强度"概念。
        const bool isOptix = RT::PTBackends::Current()->Kind() == RT::PTBackendKind::OptiX;
        if (isOptix) {
            ImGui::Checkbox(L("panel.pt_denoise_optix").c_str(), &pt.denoise);
            if (pt.denoise) {
                ImGui::SliderFloat(L("panel.pt_blend").c_str(), &pt.denoiseBlend,
                                   0.0f, 1.0f, "%.2f");
                ImGui::TextColored(ImVec4(0.65f, 0.75f, 0.85f, 1.0f), "%s",
                                   L("panel.pt_blend_hint").c_str());
            }
        } else {
            ImGui::Checkbox(L("panel.pt_denoise_glsl").c_str(), &pt.denoise);
            if (pt.denoise) {
                ImGui::SliderInt(L("panel.pt_denoise_passes").c_str(), &pt.denoisePasses, 1, 5);
                ImGui::SliderFloat(L("panel.pt_denoise_strength").c_str(), &pt.denoiseStrength,
                                   0.1f, 3.0f, "%.2f");
            }
        }
        if (ImGui::Button(L("panel.pt_reset").c_str())) {
            RT::PathTracer::RequestReset();
        }

        ImGui::SeparatorText(L("panel.pt_stats").c_str());
        const RT::PathTracerStats& ps = RT::PathTracer::Stats();
        if (!ps.valid) {
            ImGui::TextUnformatted(L("panel.pt_not_ready").c_str());
        } else {
            ImGui::Text(L("panel.pt_stats_fmt").c_str(),
                        static_cast<unsigned>(ps.sampleCount), ps.width, ps.height, ps.lastMs);
            ImGui::Text(L("panel.pt_stats_dn_fmt").c_str(),
                        ps.denoiseEnabled ? L("panel.pt_on").c_str() : L("panel.pt_off").c_str(),
                        ps.denoisePasses, ps.lightCount, ps.textureLayers);
        }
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
        if (ImGui::Combo(L("panel.rt_mode").c_str(), &mode, modeItems, kModeCount)) {
            rtSettings.mode = mode;
        }
        ImGui::SliderFloat(L("panel.rt_depth_range").c_str(), &rtSettings.depthRange,
                           1.0f, 500.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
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

    // ---------------- 渲染管线（原 F3 光追内容迁入） ----------------
    ImGui::Spacing();
    ImGui::Separator();
    RenderPipelineCombo();

    const int pipeline = ProbeRTX() ? std::clamp(cfg.renderPipeline, 0, 2) : PIPE_RASTER;
    if (pipeline == PIPE_RAY) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("settings.video.hybrid.title").c_str());
        ImGui::Separator();
        auto& hp = RT::HybridRenderer::Params();
        ImGui::SliderInt(L("settings.video.hybrid.ao_samples").c_str(), &hp.aoSamples, 1, 16);
        ImGui::SliderFloat(L("settings.video.hybrid.ao_radius").c_str(), &hp.aoRadius, 0.1f, 20.0f, "%.1f");
        ImGui::SliderFloat(L("settings.video.hybrid.ao_strength").c_str(), &hp.aoStrength, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat(L("settings.video.hybrid.shadow_strength").c_str(), &hp.shadowStrength, 0.0f, 1.0f, "%.2f");
        ImGui::TextColored(ImVec4(0.65f, 0.75f, 0.85f, 1.0f), "%s",
                           L("settings.video.hybrid.hint").c_str());
    } else if (pipeline == PIPE_PATH) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.26f, 0.59f, 0.98f, 1.0f), L("panel.rt_view_mode").c_str());
        ImGui::Separator();
        RenderPathTracingParams(ProbeRTX());
    }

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
