// include/graphics/hybrid_renderer.h
// 单次光线追踪 + 混合渲染：把光栅化画到场景 FBO，再用 OptiX 单次 RT 的
// 阴影/AO 遮蔽因子与其相乘合成到屏幕。
#pragma once
#include "graphics/rt_backend.h"

namespace Cubewright {
class Camera;
}

namespace Cubewright::RT {

class HybridRenderer {
public:
    HybridRenderer() = delete;

    // 每帧开始：绑定场景 FBO（光栅化画面将画到这里），返回是否可用
    static bool BeginScene(int width, int height);
    // 每帧结束：调用 DLL 单次 RT → 全屏合成到默认 framebuffer → 恢复状态
    static void Composite(const TLASBuffer& tlas, const StaticScene& scene,
                          const Camera* camera, const PathTracerEnv& env,
                          const std::vector<RTLight>& lights, int width, int height);

    static bool IsReady();
    static void Release();

    // 混合渲染参数（设置面板可调）
    struct Settings {
        int aoSamples = 8;
        float aoRadius = 2.0f;
        // AO 在当前单次 RT 实现里对带 alpha 贴图的复杂模型（发丝/裙摆）会误判自遮蔽，
        // 把模型压成黑轮廓。默认关闭 AO；如需可在设置面板调高（配合更大 AO 半径）。
        float aoStrength = 0.0f;
        float shadowStrength = 0.35f;
    };
    static Settings& Params();
};

} // namespace Cubewright::RT
