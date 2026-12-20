// include/graphics/rt_backend.h
// ---------------------------------------------------------------------------
// 路径追踪后端抽象：在原有 GL compute 后端与 OptiX RT Core 后端之间切换。
//
// 主工程侧只依赖此接口，不直接包含任何 CUDA/OptiX 头文件。OptiX 后端通过
// LoadLibraryA/GetProcAddress 动态加载 cubewright_optix.dll（纯 C ABI），
// 避免 MinGW 与 MSVC 的 C++ ABI / import lib 不兼容问题。
// ---------------------------------------------------------------------------
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "graphics/rt_scene.h"
#include "graphics/rt_path_tracer.h"

namespace Cubewright {
class Camera;
}

namespace Cubewright::RT {

class TLASBuffer;

// 后端类型
enum class PTBackendKind : int {
    GLCompute = 0,   // 现有 GLSL compute shader 软件遍历
    OptiX = 1,       // OptiX RT Core 硬件遍历
};

// 后端渲染输入（把 Render 的多个参数打包，便于两个后端共用）
struct PTBackendFrame {
    const TLASBuffer* tlas = nullptr;
    const StaticScene* scene = nullptr;
    const Camera* camera = nullptr;
    PathTracerEnv env;
    std::vector<RTLight> lights;
};

// 前向声明
class GLComputeBackend;
class OptiXBackend;

// 抽象后端接口
class IPTBackend {
public:
    virtual ~IPTBackend() = default;
    virtual PTBackendKind Kind() const = 0;
    virtual const char* Name() const = 0;
    virtual bool Initialize() = 0;
    virtual void Shutdown() = 0;
    virtual bool IsReady() const = 0;
    // 上传场景（几何/材质/纹理变化后调用）
    virtual bool UploadScene(const TLASBuffer& tlas, const StaticScene& scene) = 0;
    // 上传灯光（每帧可变）
    virtual bool UploadLights(const std::vector<RTLight>& lights) = 0;
    // 渲染一帧并绘制到当前 GL 帧缓冲
    virtual void RenderFrame(const PTBackendFrame& frame, int width, int height) = 0;
    virtual void RequestReset() = 0;
    virtual const PathTracerStats& Stats() const = 0;
};

// 后端管理器（单例）：全局切换点，PathTracer::Render 内部委托给当前后端。
class PTBackends {
public:
    PTBackends() = delete;
    static IPTBackend* Current();
    static void SetCurrent(IPTBackend* backend);  // 传 nullptr 回到默认 GL 后端
    static GLComputeBackend& GL();
    static OptiXBackend& OptiX();
    static void ShutdownAll();
};

// ---------------- 现有 GL compute 后端 ----------------
class GLComputeBackend final : public IPTBackend {
public:
    PTBackendKind Kind() const override { return PTBackendKind::GLCompute; }
    const char* Name() const override { return "GLSL compute (software BVH)"; }
    bool Initialize() override;
    void Shutdown() override;
    bool IsReady() const override;
    bool UploadScene(const TLASBuffer& tlas, const StaticScene& scene) override;
    bool UploadLights(const std::vector<RTLight>& lights) override;
    void RenderFrame(const PTBackendFrame& frame, int width, int height) override;
    void RequestReset() override;
    const PathTracerStats& Stats() const override;
};

// ---------------- OptiX RT Core 后端 ----------------
class OptiXBackend final : public IPTBackend {
public:
    OptiXBackend();
    ~OptiXBackend() override;
    PTBackendKind Kind() const override { return PTBackendKind::OptiX; }
    const char* Name() const override { return "OptiX RT Core"; }
    bool Initialize() override;
    void Shutdown() override;
    bool IsReady() const override;
    bool UploadScene(const TLASBuffer& tlas, const StaticScene& scene) override;
    bool UploadLights(const std::vector<RTLight>& lights) override;
    void RenderFrame(const PTBackendFrame& frame, int width, int height) override;
    void RequestReset() override;
    const PathTracerStats& Stats() const override;

    // 单次光线追踪 + 混合渲染：输出每像素遮蔽因子纹理（r=阴影可见度 g=AO b=命中标记）。
    // lights 为世界空间灯光列表；返回 GL 纹理 ID，失败返回 0。
    struct HybridParams {
        int aoSamples = 8;
        float aoRadius = 2.0f;
        float aoStrength = 0.0f;
        float shadowStrength = 0.35f;
    };
    GLuint RenderHybrid(const TLASBuffer& tlas, const StaticScene& scene,
                        const Camera* camera, const PathTracerEnv& env,
                        const std::vector<RTLight>& lights, int width, int height,
                        const HybridParams& params);

    // 动态加载状态查询
    std::string LastError() const;

private:
    struct Impl;
    Impl* m_impl;
};

} // namespace Cubewright::RT
