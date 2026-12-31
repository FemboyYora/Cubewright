// src/ui/panels/debug.cpp
// 调试面板：实时显示FPS、GPU/CPU信息、相机位置、内存占用与路径追踪状态。
#include "pch.h"
#include "graphics/vk.h"
#include "ui/panels/debug.h"
#include "core/monitor.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "projects/project_library.h"
#include "projects/project.h"
#include "prefabs/lights.h"
#include "core/camera.h"
#include "ui/edit/model_table.h"
#include "ui/edit/preset_table.h"
#include "prefabs/preset_registry.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include <cmath>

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

// F3“显示光源”：将场景全部直接光源位置投影到屏幕，绘制高亮立方体线框（背景DrawList，位于场景之上/UI窗口之下）
void DebugPanel::RenderLightGizmos(Camera* camera) {
    if (!s_ShowLights || !camera) return;
    auto* project = Projects::Library().Current();
    if (!project) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp || vp->Size.x <= 1.0f || vp->Size.y <= 1.0f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    const float aspect = vp->Size.x / vp->Size.y;
    const mat4 viewProj = camera->GetProjectionMat(aspect) * camera->GetViewMat();

    auto highlightColor = [](const vec3& src) -> ImU32 {
        vec3 c = glm::max(src, vec3(0.0f));
        const float m = std::max({c.x, c.y, c.z});
        if (!(m > 1e-6f)) c = vec3(1.0f, 0.82f, 0.35f);
        else c /= m;
        c = glm::mix(c, vec3(1.0f), 0.35f); // 向白色提亮，保证任何灯色都清晰可见
        // 线性亮度->显示sRGB
        c = vec3(std::pow(glm::clamp(c.x, 0.05f, 1.0f), 1.0f / 2.2f),
                 std::pow(glm::clamp(c.y, 0.05f, 1.0f), 1.0f / 2.2f),
                 std::pow(glm::clamp(c.z, 0.05f, 1.0f), 1.0f / 2.2f));
        return IM_COL32(static_cast<int>(c.x * 255.0f), static_cast<int>(c.y * 255.0f),
                        static_cast<int>(c.z * 255.0f), 255);
    };

    auto drawCube = [&](const vec3& pos, const vec3& lightColor, float half) {
        vec3 corners[8];
        for (int i = 0; i < 8; ++i) {
            corners[i] = pos + vec3((i & 1) ? half : -half, (i & 2) ? half : -half, (i & 4) ? half : -half);
        }
        ImVec2 screen[8];
        for (int i = 0; i < 8; ++i) {
            const vec4 clip = viewProj * vec4(corners[i], 1.0f);
            if (clip.w <= 0.05f) return; // 顶点在相机后方/近平面内：跳过该光源框，避免异常长线
            const vec3 ndc = vec3(clip) / clip.w;
            if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y)) return;
            if (std::fabs(ndc.x) > 1.4f || std::fabs(ndc.y) > 1.4f) return; // 完全出屏/过近裁剪
            screen[i] = ImVec2(vp->Pos.x + (ndc.x * 0.5f + 0.5f) * vp->Size.x,
                               vp->Pos.y + (1.0f - (ndc.y * 0.5f + 0.5f)) * vp->Size.y);
        }
        const ImU32 col = highlightColor(lightColor);
        const ImU32 outline = IM_COL32(0, 0, 0, 190);
        // 12条棱：先画深色描边再画亮色线框，保证强光背景下仍可辨认
        for (int pass = 0; pass < 2; ++pass) {
            const ImU32 c = pass == 0 ? outline : col;
            const float thick = pass == 0 ? 4.5f : 2.2f;
            for (int i = 0; i < 8; ++i) {
                for (int b = 0; b < 3; ++b) {
                    if (i & (1 << b)) continue;
                    const int j = i | (1 << b);
                    dl->AddLine(screen[i], screen[j], c, thick);
                }
            }
        }
    };

    // 方向光（含环境微光）：在光源位置绘制；普通方向光可能位于高处/远处
    for (auto* L : project->GetDirLights()) {
        if (!L) continue;
        drawCube(L->position, L->diffuse, 0.16f);
    }
    for (auto* L : project->GetPointLights()) {
        if (!L) continue;
        const vec3 c = (glm::length(L->diffuse) > 1e-6f) ? L->diffuse : L->color;
        drawCube(L->position, c, 0.14f);
    }
    for (auto* L : project->GetSpotLights()) {
        if (!L) continue;
        const vec3 c = (glm::length(L->diffuse) > 1e-6f) ? L->diffuse : L->color;
        drawCube(L->position, c, 0.14f);
    }
    for (auto* L : project->GetAreaLights()) {
        if (!L) continue;
        const float hs = std::max(L->halfSize.x, L->halfSize.y);
        drawCube(L->position, L->color, glm::clamp(hs * 0.35f, 0.12f, 0.5f));
    }
}
// 鼠标选中对象的高亮线框：按模型局部AABB变换到世界空间，投影后绘制描边+亮色棱线。
void DebugPanel::RenderSelectionGizmo(Camera* camera) {
    if (!camera) return;
    auto* project = Projects::Library().Current();
    if (!project) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp || vp->Size.x <= 1.0f || vp->Size.y <= 1.0f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    const float aspect = vp->Size.x / vp->Size.y;
    const mat4 viewProj = camera->GetProjectionMat(aspect) * camera->GetViewMat();

    // 投影并绘制一个世界空间立方体线框（color为高亮色；深色描边提升在亮背景下的可见度）
    auto drawWorldBox = [&](const vec3 corners[8], ImU32 color) {
        ImVec2 screen[8];
        for (int i = 0; i < 8; ++i) {
            const vec4 clip = viewProj * vec4(corners[i], 1.0f);
            if (clip.w <= 0.02f) return; // 有顶点位于相机后方/近平面：跳过避免异常长线
            const vec3 ndc = vec3(clip) / clip.w;
            if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y)) return;
            if (std::fabs(ndc.x) > 30.0f || std::fabs(ndc.y) > 30.0f) return;
            screen[i] = ImVec2(vp->Pos.x + (ndc.x * 0.5f + 0.5f) * vp->Size.x,
                               vp->Pos.y + (1.0f - (ndc.y * 0.5f + 0.5f)) * vp->Size.y);
        }
        const ImU32 outline = IM_COL32(0, 0, 0, 200);
        for (int pass = 0; pass < 2; ++pass) {
            const ImU32 c = pass == 0 ? outline : color;
            const float thick = pass == 0 ? 5.0f : 2.6f;
            for (int i = 0; i < 8; ++i) {
                for (int b = 0; b < 3; ++b) {
                    if (i & (1 << b)) continue;
                    const int j = i | (1 << b);
                    dl->AddLine(screen[i], screen[j], c, thick);
                }
            }
        }
    };

    // 收集模型局部AABB（无顶点时回退包围球外接立方体）
    auto modelWorldBox = [&](Model* model, vec3 out[8]) -> bool {
        if (!model || !model->IsReady()) return false;
        vec3 mn(FLT_MAX), mx(-FLT_MAX);
        bool any = false;
        for (const auto& mesh : model->GetMeshes()) {
            for (const auto& v : mesh.Vertices) {
                any = true;
                mn = glm::min(mn, v.Position);
                mx = glm::max(mx, v.Position);
            }
        }
        if (!any) {
            const auto& bs = model->bounds;
            if (!(bs.Rad > 0.0f)) return false;
            mn = bs.Center - vec3(bs.Rad);
            mx = bs.Center + vec3(bs.Rad);
        }
        const mat4 m = model->GetModelMatrix();
        for (int i = 0; i < 8; ++i) {
            const vec3 p((i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z);
            out[i] = vec3(m * vec4(p, 1.0f));
        }
        return true;
    };

    const ImU32 selColor = IM_COL32(120, 232, 255, 255);
    vec3 corners[8];

    // 优先高亮预制体列表中选中的实例
    const int selInst = PresetTable::SelectedIndex();
    const auto& instances = Prefabs::GetInstances();
    if (selInst >= 0 && selInst < static_cast<int>(instances.size())) {
        const auto& inst = instances[static_cast<size_t>(selInst)];
        if ((inst.type == Prefabs::PresetType::Primitive || inst.type == Prefabs::PresetType::CustomModel) &&
            inst.handle.object) {
            if (modelWorldBox(static_cast<Model*>(inst.handle.object), corners)) {
                drawWorldBox(corners, selColor);
                return;
            }
        } else {
            // 光源实例：在光源位置绘制高亮小立方体
            const vec3 c = inst.params.position;
            const float half = 0.24f;
            for (int i = 0; i < 8; ++i) {
                corners[i] = c + vec3((i & 1) ? half : -half, (i & 2) ? half : -half, (i & 4) ? half : -half);
            }
            drawWorldBox(corners, selColor);
            return;
        }
    }

    // 其次高亮模型列表中选中的场景模型
    const string& selName = CMTP::GetSelectedModel();
    if (!selName.empty()) {
        for (auto* model : ModelRegistry::All()) {
            if (!model || model->IsPrefabInstance()) continue;
            if (model->GetName() != selName) continue;
            if (modelWorldBox(model, corners)) drawWorldBox(corners, selColor);
            break;
        }
    }
}

}