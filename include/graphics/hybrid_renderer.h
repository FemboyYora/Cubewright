// include/graphics/hybrid_renderer.h
// 单次光线追踪+混合渲染（Vulkan）：光栅化到离屏场景通道，再用基于TLAS的
// Vulkan计算着色器生成阴影/AO遮蔽因子，在帧末呈现通道中相乘合成。
#pragma once
#include "graphics/ray_tracing/geometry_snapshot.h"
#include "graphics/ray_tracing/lights.h"

namespace Cubewright {
class Camera;
}
namespace Cubewright::VK {
struct PostProcessContext;
}

namespace Cubewright::RT {

class TLASBuffer;

class HybridRenderer {
public:
    HybridRenderer() = delete;

    // 每帧开始：开启离屏场景光栅化通道（光栅化画面将画到这里），返回是否可用
    static bool BeginProject(int width, int height);
    // 每帧结束：结束光栅通道→遮蔽计算→提交帧末混合呈现
    static void Composite(const TLASBuffer& tlas, const GeometrySnapshot& geometry,
                          const Camera* camera, const PathTracerEnv& env,
                          const std::vector<RTLight>& lights, int width, int height,
                          const VK::PostProcessContext& post);

    static bool IsReady();
    static void Release();

    // 混合渲染参数（设置面板可调）
    struct Settings {
        int aoSamples = 8;
        float aoRadius = 2.0f;
        // AO在当前单次RT实现里对带alpha贴图的复杂模型（发丝/裙摆）会误判自遮蔽，
        // 把模型压成黑轮廓。默认关闭AO；如需可在设置面板调高（配合更大AO半径）。
        float aoStrength = 0.0f;
        float shadowStrength = 0.35f;
    };
    static Settings& Params();
};

} // namespace Cubewright::RT
