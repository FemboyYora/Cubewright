// src/ui/panels/debug.cpp
// 调试面板：实时显示FPS、GPU/CPU信息、相机位置、内存占用与路径追踪状态。
#include "pch.h"
#include "graphics/vk.h"
#include "ui/panels/debug.h"
#include "core/monitor.h"
#include "graphics/ray_tracing/path_tracer.h"

using MONITOR = Cubewright::System::MONITOR;

namespace Cubewright::UI {

float DebugPanel::LastBottomY() {
    return s_LastBottomY;
}

// 渲染调试面板
void DebugPanel::Render(Camera* camera) {
   const ImGuiWindowFlags window_flags = 
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoSavedSettings;
    
    ImGui::SetNextWindowPos(US::S(10.0f, 10.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.35f); // 半透明背景
    
    if (ImGui::Begin(L("panel.debug").c_str(), nullptr, window_flags)) {

        System::CPUInfo cpuInfo = MONITOR::GetCPUInfo();

        // FPS显示
        ImGui::Text("FPS: %d", TIME::FPS());
        // GPU信息显示
        ImGui::Text("GPU: %s", VK::DeviceName());

        // CPU信息显示
        ImGui::Text("CPU: %s, %.2f GHz", cpuInfo.brand.c_str(), cpuInfo.clockSpeed);

        // 摄像机坐标
        const auto& pos = camera->Position;
        ImGui::Text(L("panel.position").c_str(), pos.x, pos.y, pos.z);
        
        // 内存使用
        float memory_usage = MONITOR::GetMemoryUsageMB();
        if(memory_usage >= 0) {
            ImGui::Text(L("panel.memory").c_str(), memory_usage);
        }

        // 路径追踪状态：仅启用路径追踪管线时显示（从设置页迁入F3调试面板）
        if (Settings::Data().renderPipeline == 2) {
            ImGui::SeparatorText(L("panel.pt_stats").c_str());
            const RT::PathTracerStats& ps = RT::PathTracer::Stats();
            if (!ps.valid) {
                ImGui::TextUnformatted(L("panel.pt_not_ready").c_str());
            } else {
                ImGui::Text(L("panel.pt_stats_fmt").c_str(),
                            static_cast<unsigned>(ps.sampleCount), ps.width, ps.height, ps.lastMs);
                const char* dnMode = !ps.denoiseEnabled ? L("panel.pt_off").c_str()
                                   : ps.aiActive ? L("panel.pt_ai_mode").c_str()
                                   : ps.nrdActive ? L("panel.pt_nrd_mode").c_str()
                                                  : L("panel.pt_atrous_mode").c_str();
                if (ps.denoiseEnabled && !ps.nrdActive && !ps.aiActive) {
                    ImGui::Text(L("panel.pt_stats_dn_atrous_fmt").c_str(),
                                ps.denoiseEnabled ? L("panel.pt_on").c_str() : L("panel.pt_off").c_str(),
                                ps.denoisePasses, ps.lightCount, ps.textureLayers);
                } else {
                    ImGui::Text(L("panel.pt_stats_dn_fmt").c_str(),
                                dnMode, ps.lightCount, ps.textureLayers);
                }
                ImGui::Text(L("panel.pt_stats_exposure_fmt").c_str(),
                            ps.effectiveExposure, ps.avgLuminance);
            }
        }

        // 记录本面板内容底部（屏幕坐标），供控制面板紧贴其下方布局
        s_LastBottomY = ImGui::GetItemRectMax().y + ImGui::GetStyle().WindowPadding.y;
    }
    ImGui::End();
}
}
