// src/graphics/rt_frame.cpp
// 渲染帧上下文实现：相机矩阵构建、Halton(2,3)子像素抖动、上一帧快照与历史失效检测。
#include "pch.h"
#include "graphics/rt_frame.h"
#include "core/camera.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

constexpr float kCutTeleportDistance = 20.0f; // 单帧位移超过该值视为镜头切换（自由飞行速度4m/s）
constexpr float kCutAngleDegrees = 40.0f;     // 单帧朝向变化超过该角度视为镜头切换

// Halton低差异序列（index从1开始）
float Halton(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (index > 0u) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
        index /= base;
    }
    return r;
}

// 用与rt_path_trace.slang相同的射线生成公式验证矩阵：
// 四角NDC->方向射线->投影回NDC，并确认右手系前方viewZ为负、深度落在[0,1]
bool ValidateRayProjection(const RTFrameCamera& c, float& maxError) {
    maxError = 0.0f;
    const float probes[2] = {-1.0f, 1.0f};
    for (float nx : probes) {
        for (float ny : probes) {
            const vec3 rd = normalize(c.front + c.right * (nx * c.aspect * c.tanHalfFovY)
                                             + c.up * (ny * c.tanHalfFovY));
            const vec3 p = c.position + rd * 10.0f;
            const vec4 viewP = c.worldToView * vec4(p, 1.0f);
            if (!(viewP.z < 0.0f)) return false; // 右手系：相机前方viewZ为负
            const vec4 clipP = c.viewToClip * viewP;
            if (!(clipP.w > 1e-6f)) return false;
            const vec3 ndc = vec3(clipP) / clipP.w;
            if (!(ndc.z >= 0.0f && ndc.z <= 1.0f)) return false;
            const float err = std::max(std::fabs(ndc.x - nx), std::fabs(ndc.y - ny));
            maxError = std::max(maxError, err);
        }
    }
    return maxError < 1e-3f;
}

} // namespace

FrameContext& FrameContext::Get() {
    static FrameContext ctx;
    return ctx;
}

void FrameContext::NotifyCameraCut(const char* reason) {
    m_pendingCut = true;
    m_pendingCutReason = reason ? reason : "相机切换";
}

void FrameContext::Reset() {
    m_pendingCut = false;
    m_pendingCutReason.clear();
    m_current = RTFrameCamera{};
    m_previous = RTFrameCamera{};
    m_hasCurrent = false;
    m_hasPrevious = false;
    m_historyValid = false;
    m_lastCutReason.clear();
    m_jitter = vec2(0.0f);
    m_prevJitter = vec2(0.0f);
    m_jitterIndex = 0;
    m_frameIndex = 0;
    m_width = m_height = 0;
    m_prevWidth = m_prevHeight = 0;
    m_projectionChecked = false;
    m_projectionMaxError = 0.0f;
}

void FrameContext::Begin(const Camera& camera, int width, int height, bool forceCut) {
    const bool hadCurrent = m_hasCurrent;
    if (hadCurrent) {
        m_previous = m_current;
        m_prevJitter = m_jitter;
        m_prevWidth = m_width;
        m_prevHeight = m_height;
        m_hasPrevious = true;
    } else {
        m_hasPrevious = false;
    }

    // ----------1.当前帧相机快照（与着色器射线生成完全一致的矩阵）----------
    RTFrameCamera cam;
    cam.position = camera.Position;
    cam.right = camera.direction.right;
    cam.up = camera.direction.up;
    cam.front = camera.direction.front;
    const float aspect = (height > 0)
                             ? static_cast<float>(width) / static_cast<float>(height)
                             : 1.0f;
    const float fovRad = glm::radians(camera.attribute.zoom);
    cam.tanHalfFovY = std::tan(fovRad * 0.5f);
    cam.aspect = aspect;
    cam.nearZ = camera.frustumPlane.near_plane;
    cam.farZ = camera.frustumPlane.far_plane;
    cam.worldToView = glm::lookAt(cam.position, cam.position + cam.front, cam.up);
    cam.viewToClip = glm::perspective(fovRad, aspect, cam.nearZ, cam.farZ);
    cam.worldToClip = cam.viewToClip * cam.worldToView;
    cam.clipToWorld = glm::inverse(cam.worldToClip);
    m_current = cam;
    m_hasCurrent = true;
    m_width = width;
    m_height = height;

    // ----------2.帧级Halton(2,3)子像素抖动（像素单位，相对像素中心）----------
    // 基于帧号而非累积样本数：相机移动导致渐进累积每帧重置时，抖动仍逐帧变化，
    // 满足NRD在连续运动下的时域累积需求。
    m_jitterIndex = m_frameIndex + 1u;
    m_jitter = vec2(Halton(m_jitterIndex, 2u) - 0.5f, Halton(m_jitterIndex, 3u) - 0.5f);

    // ----------3.历史连续性判定（镜头切换/分辨率变化/渲染重置/大跳跃）----------
    bool cut = false;
    std::string reason;
    if (!hadCurrent) {
        cut = true;
        reason = "首帧";
    } else if (width != m_prevWidth || height != m_prevHeight) {
        cut = true;
        reason = "渲染分辨率变化";
    } else if (forceCut) {
        cut = true;
        reason = "渲染重置请求";
    }
    if (m_pendingCut) {
        cut = true;
        reason = m_pendingCutReason.empty() ? "相机切换" : m_pendingCutReason;
    }
    if (!cut && m_hasPrevious) {
        const float moveDist = glm::length(cam.position - m_previous.position);
        const float facing = glm::dot(cam.front, m_previous.front);
        const float angle = std::acos(std::clamp(facing, -1.0f, 1.0f));
        if (moveDist > kCutTeleportDistance) {
            cut = true;
            reason = "相机位置突变";
        } else if (angle > glm::radians(kCutAngleDegrees)) {
            cut = true;
            reason = "相机朝向突变";
        }
    }
    m_historyValid = !cut;
    m_lastCutReason = cut ? reason : std::string();
    m_pendingCut = false;
    m_pendingCutReason.clear();

    // ----------4.首次建帧校验矩阵与着色器射线约定一致性----------
    if (!m_projectionChecked) {
        m_projectionChecked = true;
        m_projectionMaxError = 0.0f;
        const bool ok = ValidateRayProjection(cam, m_projectionMaxError);
        if (!ok) {
            std::cerr << "[RT] 帧上下文: 相机矩阵与着色器射线约定校验失败，最大误差 "
                      << m_projectionMaxError << std::endl;
        } else if (Cubewright::DEBUG_INFO_LV > 0) {
            std::cout << "[RT] 帧上下文: 相机矩阵与着色器射线约定校验通过（最大误差 "
                      << m_projectionMaxError << "）" << std::endl;
        }
    }

    ++m_frameIndex;
}

} // namespace Cubewright::RT
