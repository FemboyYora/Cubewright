// include/graphics/ray_tracing/render.h
// 光追主射线调试渲染器：Compute Shader求交（BVH遍历）+全屏四边形调试显示。
#pragma once

namespace Cubewright {
class Camera;
}

namespace Cubewright::RT {

class TLASBuffer;

// 调试显示模式（与fragment/rt_debug.slang的uMode对应）
enum class DebugMode : int {
    Normal = 0,         // 世界空间几何法线
    Depth = 1,          // 主射线命中距离热力图
    TraversalNodes = 2, // 每像素访问BVH内部节点数热力图
    TriangleTests = 3,  // 每像素三角形求交测试数热力图
    MaterialId = 4,     // 命中三角形的材质索引伪彩色
    Count
};

// 调试视图参数：控制面板直接修改，下一帧生效
struct DebugSettings {
    int mode = static_cast<int>(DebugMode::Normal);
    float depthRange = 50.0f; // 深度热力图满量程（世界单位）
    float heatGain = 1.0f;    // 遍历热力图增益（计数乘增益后取log2）
};

// 最近一帧的统计缓存（仅在调试视图渲染后有效）
struct DebugStats {
    bool valid = false;
    int width = 0, height = 0;
    float avgNodes = 0.0f;    // 平均每像素访问内部节点数
    float avgBoxTests = 0.0f; // 平均每像素子AABB测试数（每个内部节点2次）
    float avgTriTests = 0.0f; // 平均每像素三角形求交测试数
    float hitRate = 0.0f;     // 命中像素占比[0,1]
};

// 全局单例式调试渲染器（GL资源懒创建，跨场景共享）
class DebugRenderer {
public:
    DebugRenderer() = delete;

    // 主线程调用：绑定TLAS/BLAS的5个SSBO（binding0..4），调度计算着色器，
    // 再把两张rgba32f结果纹理按当前模式绘制为全屏画面。
    // 前置条件：当前GL上下文可用、视口为窗口尺寸；绘制后会恢复深度/剔除/混合状态。
    static void Render(const TLASBuffer& tlas, const Camera* camera);

    static DebugSettings& Settings();
    static const DebugStats& Stats();

    static bool IsReady();
    // 退出时释放全部GL资源（需GL上下文仍存活）
    static void Release();
};

} // namespace Cubewright::RT
