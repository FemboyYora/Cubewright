// include/graphics/rt_frame.h
// 渲染帧上下文：每帧相机矩阵（非抖动）、Halton子像素抖动、上一帧相机快照与历史连续性判定。
// 为后续NRD（运动向量重投影、cameraJitter、历史无效/重启）与TAA/DLSS提供统一数据源。
#pragma once
#include <cstdint>
#include <string>
#include "kits/glm.h"

namespace Cubewright {
class Camera;
}

namespace Cubewright::RT {

// 单帧相机快照：右手系，相机前方为view空间-Z；投影输出Vulkan NDC（深度[0,1]）
struct RTFrameCamera {
    mat4 worldToView{1.0f};  // 世界->视图（cam.pos/front/up）
    mat4 viewToClip{1.0f};   // 视图->裁剪（非抖动透视投影，匹配着色器射线约定）
    mat4 worldToClip{1.0f};  // viewToClip * worldToView
    mat4 clipToWorld{1.0f};  // inverse(worldToClip)
    vec3 position{0.0f};
    vec3 right{1.0f, 0.0f, 0.0f};
    vec3 up{0.0f, 1.0f, 0.0f};
    vec3 front{0.0f, 0.0f, -1.0f};
    float tanHalfFovY = 0.41421356f; // tan(垂直FOV/2)
    float aspect = 1.0f;
    float nearZ = 0.1f;
    float farZ = 1000.0f;
};

// 逐帧更新的帧上下文（全局单例）。Begin每渲染帧调用一次。
class FrameContext {
public:
    static FrameContext& Get();

    // 显式标记镜头切换（场景加载/相机传送/瞬移等），下帧判定历史失效
    void NotifyCameraCut(const char* reason = nullptr);

    // 构建当前帧矩阵与抖动，保存上一帧快照并判定历史是否连续
    // forceCut=true表示渲染侧请求重置（切换管线/场景几何/参数重置等），历史从本帧断开
    void Begin(const Camera& camera, int width, int height, bool forceCut = false);

    // 清空全部帧历史（模块释放/退出时调用）
    void Reset();

    const RTFrameCamera& Current() const { return m_current; }
    const RTFrameCamera& Previous() const { return m_previous; }
    bool HasPrevious() const { return m_hasPrevious; }
    bool HistoryValid() const { return m_historyValid; }
    const std::string& LastCutReason() const { return m_lastCutReason; }

    // 帧级子像素抖动（单位：像素，相对像素中心，范围[-0.5,0.5]，Halton(2,3)）
    vec2 Jitter() const { return m_jitter; }
    vec2 PrevJitter() const { return m_prevJitter; }
    // 当前帧编号（从0开始，每次Begin递增，可直接作为NRD frameIndex）
    uint32_t FrameIndex() const { return m_frameIndex; }
    // 当前帧抖动对应的Halton序列下标（1基）
    uint32_t JitterIndex() const { return m_jitterIndex; }
    int Width() const { return m_width; }
    int Height() const { return m_height; }

    // 相机矩阵与着色器射线约定一致性校验结果
    bool ProjectionChecked() const { return m_projectionChecked; }
    float ProjectionMaxError() const { return m_projectionMaxError; }

private:
    FrameContext() = default;

    RTFrameCamera m_current{};
    RTFrameCamera m_previous{};
    bool m_hasCurrent = false;
    bool m_hasPrevious = false;

    bool m_pendingCut = false;
    std::string m_pendingCutReason;
    bool m_historyValid = false;
    std::string m_lastCutReason;

    vec2 m_jitter{0.0f};
    vec2 m_prevJitter{0.0f};
    uint32_t m_jitterIndex = 0;
    uint32_t m_frameIndex = 0;

    int m_width = 0, m_height = 0;
    int m_prevWidth = 0, m_prevHeight = 0;

    bool m_projectionChecked = false;
    float m_projectionMaxError = 0.0f;
};

} // namespace Cubewright::RT
