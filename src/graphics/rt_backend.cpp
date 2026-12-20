// src/graphics/rt_backend.cpp
// 路径追踪后端抽象实现 + OptiX 动态加载包装。
// MinGW 侧通过 LoadLibraryA/GetProcAddress 调用 MSVC 编译的 cubewright_optix.dll。
#include "pch.h"
#include "graphics/rt_backend.h"
#include "graphics/rt_path_tracer.h"
#include "graphics/rt_bvh.h"
#include "graphics/shader.h"
#include "graphics/rt_render.h"   // vec/mat 别名
#include "resources/texture.h"
#include "core/window.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <iostream>

// stb 图像缩放：实现由 rt_path_tracer.cpp 提供，这里只 include 声明复用其符号。
#include "stb/stb_image_resize2.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {

namespace {

// 纹理数组层尺寸策略：与 GLSL 后端 rt_path_tracer.cpp 保持一致。
constexpr int kTexArrayMaxSize = 1024;
constexpr int kTexArrayLowSize = 512;
constexpr int kTexArrayHighLayerThreshold = 48;

// 从已有 GL 纹理读回 RGBA8 像素（逐级回退 RGB / RED），与 GLSL 后端同名逻辑一致。
bool ReadTextureRGBA(GLuint texId, int& width, int& height, std::vector<unsigned char>& rgba) {
    glBindTexture(GL_TEXTURE_2D, texId);
    GLint w = 0, h = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
    width = w; height = h;

    while (glGetError() != GL_NO_ERROR) {}
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    if (glGetError() == GL_NO_ERROR) return true;

    std::vector<unsigned char> rgb(static_cast<size_t>(w) * h * 3);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    if (glGetError() == GL_NO_ERROR) {
        const size_t n = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < n; ++i) {
            rgba[i*4+0] = rgb[i*3+0]; rgba[i*4+1] = rgb[i*3+1];
            rgba[i*4+2] = rgb[i*3+2]; rgba[i*4+3] = 255;
        }
        return true;
    }

    std::vector<unsigned char> red(static_cast<size_t>(w) * h);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE, red.data());
    if (glGetError() == GL_NO_ERROR) {
        const size_t n = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < n; ++i) {
            rgba[i*4+0] = rgba[i*4+1] = rgba[i*4+2] = red[i]; rgba[i*4+3] = 255;
        }
        return true;
    }
    while (glGetError() != GL_NO_ERROR) {}
    return false;
}

// 构建打包纹理数组：层 0 白色兜底，层 i+1 对应 textures[i]。
// RGB 做 sRGB->线性（gamma 2.2），alpha 原样保留用于裁剪；统一缩放到 size×size。
// 返回 false 表示没有可上传纹理。
bool PackTextureArray(const std::vector<TexturePtr>& textures,
                      int& outSize, uint32_t& outLayers,
                      std::vector<uint8_t>& outData) {
    const size_t layerCount = textures.size() + 1;
    const int size = (textures.size() > kTexArrayHighLayerThreshold)
                         ? kTexArrayLowSize : kTexArrayMaxSize;
    const size_t layerBytes = static_cast<size_t>(size) * size * 4;
    outSize = size;
    outLayers = static_cast<uint32_t>(layerCount);
    outData.assign(layerBytes * layerCount, 255); // 层 0（及所有兜底层）白色

    static unsigned char srgbToLinear[256];
    static bool tableBuilt = false;
    if (!tableBuilt) {
        for (int i = 0; i < 256; ++i) {
            const double lin = std::pow(static_cast<double>(i) / 255.0, 2.2) * 255.0;
            srgbToLinear[i] = static_cast<unsigned char>(std::lround(std::clamp(lin, 0.0, 255.0)));
        }
        tableBuilt = true;
    }

    std::vector<unsigned char> resized(layerBytes);
    size_t loaded = 0;
    for (size_t i = 0; i < textures.size(); ++i) {
        const TexturePtr& tex = textures[i];
        if (!tex || !tex->m_Valid.load() || tex->State.load() != Texture::LoadState::Ready) continue;
        const GLuint id = tex->ID.load();
        if (id == 0) continue;

        int srcW = 0, srcH = 0;
        std::vector<unsigned char> src;
        if (!ReadTextureRGBA(id, srcW, srcH, src)) continue;

        if (srcW == size && srcH == size) {
            resized = src;
        } else if (!stbir_resize_uint8_linear(src.data(), srcW, srcH, 0,
                                              resized.data(), size, size, 0, STBIR_RGBA)) {
            continue;
        }
        // 线性化 RGB，alpha 不动
        const size_t pixelCount = static_cast<size_t>(size) * size;
        for (size_t p = 0; p < pixelCount; ++p) {
            unsigned char* c = &resized[p * 4];
            c[0] = srgbToLinear[c[0]];
            c[1] = srgbToLinear[c[1]];
            c[2] = srgbToLinear[c[2]];
        }
        std::memcpy(outData.data() + (i + 1) * layerBytes, resized.data(), layerBytes);
        ++loaded;
    }

    if (DEBUG_INFO_LV > 0) {
        std::cout << "[OptiX] 纹理数组: 层 " << layerCount << " (已加载 " << loaded
                  << ", 白色兜底 " << (textures.size() - loaded) << "), 每层 "
                  << size << "x" << size << " RGBA8 (RGB 线性化)" << std::endl;
    }
    return loaded > 0;
}

} // namespace

// ---------------- C ABI 函数指针类型（与 cubewright_optix.h 一致） ----------------
extern "C" {
    struct CWO_Material { float diffuse[3]; float opacity; float specular[3]; float shininess; float emission[3]; uint32_t diffuseTexture; };
    struct CWO_Light { float positionType[4], direction[4], colorIntensity[4], attenuation[4], spot[4], areaRight[4], areaUp[4]; };
    struct CWO_Camera { float pos[3], right[3], up[3], front[3]; float tanHalfFovY, aspect, tMax; };
    struct CWO_Env { float sky[3], ground[3]; };
    struct CWO_Settings { int32_t maxDepth, samplesPerFrame; float exposure; int32_t directLighting, russianRoulette, rrStartDepth, denoise, denoisePasses; float denoiseStrength, neeProbability, denoiseBlend; };
    struct CWO_HybridSettings { int32_t aoSamples; float aoRadius, aoStrength, shadowStrength; };
}

using FnInit = int32_t(*)();
using FnShutdown = void(*)();
using FnGetVersion = int32_t(*)();
using FnIsReady = int32_t(*)();
using FnLastError = const char*(*)();
using FnUploadGeometry = int32_t(*)(const float*, uint32_t, const float*, uint32_t);
using FnUploadNormals = int32_t(*)(const float*, uint32_t);
using FnUploadMaterials = int32_t(*)(const CWO_Material*, uint32_t);
using FnUploadLights = int32_t(*)(const CWO_Light*, uint32_t);
using FnUploadTextures = int32_t(*)(const uint8_t*, uint32_t, uint32_t);
using FnRender = int32_t(*)(const CWO_Camera*, const CWO_Env*, const CWO_Settings*, uint32_t, uint32_t, int32_t);
using FnRenderHybrid = int32_t(*)(const CWO_Camera*, const CWO_Env*, const CWO_Light*, uint32_t, const CWO_HybridSettings*, uint32_t, uint32_t);
using FnGetHybrid = const float*(*)(uint32_t*, uint32_t*);
using FnGetAccum = const float*(*)(uint32_t*, uint32_t*);
using FnGetGuide = const float*(*)(uint32_t*, uint32_t*);
using FnGetStats = void(*)(void*);
using FnRegisterPBO = int32_t(*)(unsigned int, uint32_t);

// 与 DLL 的 CWO_Stats 布局一致（用于接收统计）
struct CWO_Stats_Mirror {
    int32_t valid, width, height;
    uint32_t sampleCount;
    double lastMs;
    uint32_t lightCount, textureLayers;
    int32_t denoiseEnabled, denoisePasses;
    char backend[64];
};

// ---------------- OptiXBackend::Impl ----------------
struct OptiXBackend::Impl {
    HMODULE dll = nullptr;
    bool initialized = false;
    std::string lastError;
    mutable PathTracerStats stats{};

    FnInit fnInit = nullptr;
    FnShutdown fnShutdown = nullptr;
    FnGetVersion fnGetVersion = nullptr;
    FnIsReady fnIsReady = nullptr;
    FnLastError fnLastError = nullptr;
    FnUploadGeometry fnUploadGeometry = nullptr;
    FnUploadNormals fnUploadNormals = nullptr;
    FnUploadMaterials fnUploadMaterials = nullptr;
    FnUploadLights fnUploadLights = nullptr;
    FnUploadTextures fnUploadTextures = nullptr;
    FnRender fnRender = nullptr;
    FnRenderHybrid fnRenderHybrid = nullptr;
    FnGetHybrid fnGetHybrid = nullptr;
    FnGetAccum fnGetAccum = nullptr;
    FnGetGuide fnGetGuideND = nullptr;
    FnGetGuide fnGetGuideAlb = nullptr;
    FnGetStats fnGetStats = nullptr;

    // GL 显示资源
    GLuint accumTex = 0, guideNDTex = 0, guideAlbTex = 0;
    GLuint hybridTex = 0;         // 混合渲染遮蔽因子（阴影/AO）纹理
    GLuint denoiseTex[2] = {0, 0};
    Shader* display = nullptr;
    Shader* denoise = nullptr;
    GLuint quadVAO = 0, quadVBO = 0;
    int texW = 0, texH = 0;
    GLuint outputPBO = 0;        // CUDA-GL 零拷贝：OptiX 直接写此 PBO
    bool pboRegistered = false;
    FnRegisterPBO fnRegisterPBO = nullptr;

    template<typename T>
    T Bind(const char* name) {
        return reinterpret_cast<T>(GetProcAddress(dll, name));
    }
};

// ---------------- PTBackends 全局状态 ----------------
namespace {
    IPTBackend* g_current = nullptr;
    GLComputeBackend g_glBackend;
    OptiXBackend g_optixBackend;
}

IPTBackend* PTBackends::Current() { return g_current ? g_current : &g_glBackend; }
void PTBackends::SetCurrent(IPTBackend* b) { g_current = b; }
GLComputeBackend& PTBackends::GL() { return g_glBackend; }
OptiXBackend& PTBackends::OptiX() { return g_optixBackend; }
void PTBackends::ShutdownAll() {
    g_optixBackend.Shutdown();
    g_current = nullptr;
}

// ---------------- GLComputeBackend：转发到现有 PathTracer ----------------
// 说明：现有 PathTracer::Render 内部会检查当前后端，若为 GL 则执行原逻辑。
// 为避免递归，这里用一个标志位。
namespace {
    bool g_glForwarding = false;
}

bool GLComputeBackend::Initialize() { return true; }
void GLComputeBackend::Shutdown() {}
bool GLComputeBackend::IsReady() const { return true; }

bool GLComputeBackend::UploadScene(const TLASBuffer&, const StaticScene&) {
    // GL 后端在 Render 内部自行管理 SSBO 上传
    return true;
}
bool GLComputeBackend::UploadLights(const std::vector<RTLight>&) { return true; }

void GLComputeBackend::RenderFrame(const PTBackendFrame& frame, int width, int height) {
    (void)width; (void)height;
    // GL 后端：直接调用原始渲染路径（通过 PathTracer::RenderLegacy）
    PathTracer::RenderLegacy(*frame.tlas, *frame.scene, frame.camera, frame.env, frame.lights);
}
void GLComputeBackend::RequestReset() { PathTracer::RequestReset(); }
const PathTracerStats& GLComputeBackend::Stats() const { return PathTracer::Stats(); }

// ---------------- OptiXBackend ----------------
OptiXBackend::OptiXBackend() : m_impl(new Impl()) {}
OptiXBackend::~OptiXBackend() { Shutdown(); delete m_impl; }

std::string OptiXBackend::LastError() const { return m_impl->lastError; }

bool OptiXBackend::Initialize() {
    if (m_impl->initialized) return true;

    // 加载 DLL（优先 exe 同目录）
    m_impl->dll = LoadLibraryA("cubewright_optix.dll");
    if (!m_impl->dll) {
        m_impl->lastError = "无法加载 cubewright_optix.dll (GetLastError=" +
                            std::to_string(GetLastError()) + ")";
        return false;
    }

    auto& I = *m_impl;
    I.fnInit = I.Bind<FnInit>("cwo_init");
    I.fnShutdown = I.Bind<FnShutdown>("cwo_shutdown");
    I.fnGetVersion = I.Bind<FnGetVersion>("cwo_get_api_version");
    I.fnIsReady = I.Bind<FnIsReady>("cwo_is_ready");
    I.fnLastError = I.Bind<FnLastError>("cwo_last_error");
    I.fnUploadGeometry = I.Bind<FnUploadGeometry>("cwo_upload_geometry");
    I.fnUploadNormals = I.Bind<FnUploadNormals>("cwo_upload_normals");
    I.fnUploadMaterials = I.Bind<FnUploadMaterials>("cwo_upload_materials");
    I.fnUploadLights = I.Bind<FnUploadLights>("cwo_upload_lights");
    I.fnUploadTextures = I.Bind<FnUploadTextures>("cwo_upload_textures");
    I.fnRender = I.Bind<FnRender>("cwo_render");
    I.fnRenderHybrid = I.Bind<FnRenderHybrid>("cwo_render_hybrid");
    I.fnGetHybrid = I.Bind<FnGetHybrid>("cwo_get_hybrid");
    I.fnGetAccum = I.Bind<FnGetAccum>("cwo_get_accum");
    I.fnGetGuideND = I.Bind<FnGetGuide>("cwo_get_guide_normal_depth");
    I.fnGetGuideAlb = I.Bind<FnGetGuide>("cwo_get_guide_albedo");
    I.fnGetStats = I.Bind<FnGetStats>("cwo_get_stats");
    I.fnRegisterPBO = I.Bind<FnRegisterPBO>("cwo_register_gl_buffer");

    if (!I.fnInit || !I.fnShutdown || !I.fnRender || !I.fnUploadGeometry ||
        !I.fnUploadMaterials || !I.fnUploadLights || !I.fnUploadTextures ||
        !I.fnGetAccum || !I.fnGetStats) {
        m_impl->lastError = "DLL 缺少必需的导出函数";
        FreeLibrary(m_impl->dll);
        m_impl->dll = nullptr;
        return false;
    }

    if (I.fnGetVersion && I.fnGetVersion() != 1) {
        m_impl->lastError = "DLL API 版本不匹配";
        FreeLibrary(m_impl->dll);
        m_impl->dll = nullptr;
        return false;
    }

    if (!I.fnInit()) {
        m_impl->lastError = std::string("cwo_init 失败: ") +
                            (I.fnLastError ? I.fnLastError() : "?");
        FreeLibrary(m_impl->dll);
        m_impl->dll = nullptr;
        return false;
    }

    // 创建显示着色器（复用现有 GLSL）
    if (!I.display) {
        I.display = new Shader(VSH_PATH + string("screen_quad.glsl"),
                               FSH_PATH + string("rt_display.glsl"));
    }
    // 降噪已由 DLL 侧 OptiX AI Denoiser 完成，无需 GLSL denoise shader。

    m_impl->initialized = true;
    std::cout << "[OptiX] 后端初始化成功: " << (I.fnLastError ? "" : "") << std::endl;
    return true;
}

void OptiXBackend::Shutdown() {
    auto& I = *m_impl;
    if (!I.initialized && !I.dll) return;
    if (I.fnShutdown) I.fnShutdown();
    if (I.display) { delete I.display; I.display = nullptr; }
    if (I.denoise) { delete I.denoise; I.denoise = nullptr; }
    if (I.outputPBO) { glDeleteBuffers(1, &I.outputPBO); I.outputPBO = 0; I.pboRegistered = false; }
    if (I.accumTex) glDeleteTextures(1, &I.accumTex);
    if (I.hybridTex) glDeleteTextures(1, &I.hybridTex);
    if (I.guideNDTex) glDeleteTextures(1, &I.guideNDTex);
    if (I.guideAlbTex) glDeleteTextures(1, &I.guideAlbTex);
    if (I.denoiseTex[0]) glDeleteTextures(1, &I.denoiseTex[0]);
    if (I.denoiseTex[1]) glDeleteTextures(1, &I.denoiseTex[1]);
    if (I.quadVAO) glDeleteVertexArrays(1, &I.quadVAO);
    if (I.quadVBO) glDeleteBuffers(1, &I.quadVBO);
    if (I.dll) { FreeLibrary(I.dll); I.dll = nullptr; }
    I.initialized = false;
}

bool OptiXBackend::IsReady() const {
    return m_impl->initialized && m_impl->fnIsReady && m_impl->fnIsReady();
}

bool OptiXBackend::UploadScene(const TLASBuffer& tlas, const StaticScene& scene) {
    auto& I = *m_impl;
    if (!I.initialized) return false;

    // StaticScene 存的是世界空间绝对顶点 (v0,v1,v2)；DLL 期望 (v0,e1,e2) 且 e1.w 存材质索引位模式
    const auto& srcVerts = scene.GetTriangleVertices();       // 每三角形 3 个 RTVec4
    const auto& srcUVs = scene.GetTriangleUVs();              // 每三角形 3 个 RTVec2
    const auto& matIndices = scene.GetTriangleMaterialIndices(); // 每三角形一个 uint32
    if (srcVerts.empty()) return false;

    const size_t triCount = srcVerts.size() / 3;
    std::vector<RTVec4> packedTris(srcVerts.size());
    for (size_t t = 0; t < triCount; ++t) {
        const RTVec4& v0 = srcVerts[t*3+0];
        const RTVec4& v1 = srcVerts[t*3+1];
        const RTVec4& v2 = srcVerts[t*3+2];
        packedTris[t*3+0] = v0;
        packedTris[t*3+1] = RTVec4(v1.x-v0.x, v1.y-v0.y, v1.z-v0.z, 0.0f);
        packedTris[t*3+2] = RTVec4(v2.x-v0.x, v2.y-v0.y, v2.z-v0.z, 0.0f);
        // e1.w 存材质索引（按位模式）
        uint32_t mi = (t < matIndices.size()) ? matIndices[t] : 0u;
        float miFloat;
        std::memcpy(&miFloat, &mi, sizeof(miFloat));
        packedTris[t*3+1].w = miFloat;
    }

    if (!I.fnUploadGeometry(reinterpret_cast<const float*>(packedTris.data()),
                            static_cast<uint32_t>(packedTris.size()),
                            reinterpret_cast<const float*>(srcUVs.data()),
                            static_cast<uint32_t>(srcUVs.size()))) {
        m_impl->lastError = std::string("upload_geometry: ") +
                            (I.fnLastError ? I.fnLastError() : "?");
        return false;
    }

    // 顶点平滑法线：供 OptiX closesthit 插值，消除平面着色的多边形网格感。
    // 法线是可选增强——旧版 DLL 没有该导出时跳过，后端退化为几何面法线。
    const auto& srcNormals = scene.GetTriangleNormals();
    if (I.fnUploadNormals) {
        I.fnUploadNormals(reinterpret_cast<const float*>(srcNormals.data()),
                          static_cast<uint32_t>(srcNormals.size()));
    }

    // 材质
    const auto& mats = scene.GetMaterials();
    if (!mats.empty() && !I.fnUploadMaterials(
            reinterpret_cast<const CWO_Material*>(mats.data()),
            static_cast<uint32_t>(mats.size()))) {
        m_impl->lastError = std::string("upload_materials: ") +
                            (I.fnLastError ? I.fnLastError() : "?");
        return false;
    }

    // 纹理：从已有 GL 纹理读回 RGBA，打包成连续 layer*size*size*4 上传。
    // 布局与 GLSL 后端一致：层 0 白色兜底，层 i+1 对应 scene.GetTextures()[i]，
    // 材质 diffuseTexture 索引（1 基）直接作为层索引。RGB 已线性化，alpha 保留用于裁剪。
    const auto& textures = scene.GetTextures();
    int layerSize = 0;
    uint32_t layerCount = 0;
    std::vector<uint8_t> texData;
    PackTextureArray(textures, layerSize, layerCount, texData);
    // 即使没有纹理也要上传（至少层 0 白色），保证 DLL 侧纹理对象有效。
    if (!I.fnUploadTextures(texData.empty() ? nullptr : texData.data(),
                            static_cast<uint32_t>(layerSize), layerCount)) {
        m_impl->lastError = std::string("upload_textures: ") +
                            (I.fnLastError ? I.fnLastError() : "?");
        return false;
    }

    return true;
}

bool OptiXBackend::UploadLights(const std::vector<RTLight>& lights) {
    auto& I = *m_impl;
    if (!I.initialized) return false;
    return I.fnUploadLights(reinterpret_cast<const CWO_Light*>(lights.data()),
                            static_cast<uint32_t>(lights.size())) != 0;
}

void OptiXBackend::RenderFrame(const PTBackendFrame& frame, int width, int height) {
    auto& I = *m_impl;
    if (!I.initialized || !frame.camera) return;

    const PathTracerSettings& s = PathTracer::Settings();

    // 组装 C ABI 相机
    CWO_Camera cam{};
    cam.pos[0]=frame.camera->Position.x; cam.pos[1]=frame.camera->Position.y; cam.pos[2]=frame.camera->Position.z;
    cam.right[0]=frame.camera->direction.right.x; cam.right[1]=frame.camera->direction.right.y; cam.right[2]=frame.camera->direction.right.z;
    cam.up[0]=frame.camera->direction.up.x; cam.up[1]=frame.camera->direction.up.y; cam.up[2]=frame.camera->direction.up.z;
    cam.front[0]=frame.camera->direction.front.x; cam.front[1]=frame.camera->direction.front.y; cam.front[2]=frame.camera->direction.front.z;
    cam.tanHalfFovY = std::tan(glm::radians(frame.camera->attribute.zoom) * 0.5f);
    cam.aspect = float(width) / float(height);
    cam.tMax = frame.camera->frustumPlane.far_plane;

    CWO_Env env{};
    env.sky[0]=frame.env.sky.x; env.sky[1]=frame.env.sky.y; env.sky[2]=frame.env.sky.z;
    env.ground[0]=frame.env.ground.x; env.ground[1]=frame.env.ground.y; env.ground[2]=frame.env.ground.z;

    CWO_Settings st{};
    st.maxDepth = s.maxDepth;
    st.samplesPerFrame = s.samplesPerFrame;
    st.exposure = s.exposure;
    st.directLighting = s.directLighting ? 1 : 0;
    st.russianRoulette = s.russianRoulette ? 1 : 0;
    st.rrStartDepth = s.rrStartDepth;
    st.denoise = s.denoise ? 1 : 0;
    st.denoisePasses = s.denoisePasses;
    st.denoiseStrength = s.denoiseStrength;
    st.neeProbability = s.neeProbability;
    st.denoiseBlend = s.denoiseBlend;

    // CUDA-GL 零拷贝：创建/重建 PBO 并注册到 DLL（必须在 fnRender 前）。
    if (I.fnRegisterPBO) {
        const size_t pboBytes = sizeof(float) * 4 * size_t(width) * height;
        if (I.pboRegistered && (I.texW != width || I.texH != height)) {
            I.fnRegisterPBO(0, 0);
            glDeleteBuffers(1, &I.outputPBO);
            I.outputPBO = 0;
            I.pboRegistered = false;
        }
        if (!I.outputPBO) {
            glGenBuffers(1, &I.outputPBO);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, I.outputPBO);
            glBufferData(GL_PIXEL_UNPACK_BUFFER, pboBytes, nullptr, GL_STREAM_DRAW);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        if (!I.pboRegistered) {
            if (I.fnRegisterPBO(I.outputPBO, static_cast<uint32_t>(pboBytes))) {
                I.pboRegistered = true;
            } else {
                glDeleteBuffers(1, &I.outputPBO);
                I.outputPBO = 0;
                I.pboRegistered = false;
            }
        }
    }

    const int32_t reset = s.resetRequested ? 1 : 0;
    if (!I.fnRender(&cam, &env, &st, width, height, reset)) {
        m_impl->lastError = std::string("render: ") +
                            (I.fnLastError ? I.fnLastError() : "?");
        std::cerr << "[OptiX] 渲染失败: " << m_impl->lastError << std::endl;
        return;
    }
    // 清.reset 由 PathTracer::Render 外层处理

    // 取回结果（单块归一化 HDR，降噪已在 DLL 侧完成）并上传到 GL 纹理
    uint32_t w = 0, h = 0;
    const float* accum = I.fnGetAccum(&w, &h);

    // 创建/重建 GL 纹理（用 RenderFrame 的 width/height，避免首次 w/h=0）
    auto ensureTex = [](GLuint& tex, int tw, int th) {
        if (!tex && tw > 0 && th > 0) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, tw, th, 0, GL_RGBA, GL_FLOAT, nullptr);
        }
    };
    if (width != uint32_t(I.texW) || height != uint32_t(I.texH)) {
        if (I.accumTex) glDeleteTextures(1, &I.accumTex);
        I.accumTex = 0;
        I.texW = int(width); I.texH = int(height);
    }
    ensureTex(I.accumTex, I.texW, I.texH);

    if (accum) {
        glBindTexture(GL_TEXTURE_2D, I.accumTex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, I.texW, I.texH, GL_RGBA, GL_FLOAT, accum);
    } else if (I.outputPBO) {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, I.outputPBO);
        glBindTexture(GL_TEXTURE_2D, I.accumTex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, I.texW, I.texH, GL_RGBA, GL_FLOAT, nullptr);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }

    // 统计
    if (I.fnGetStats) {
        CWO_Stats_Mirror sm{};
        I.fnGetStats(&sm);
        I.stats.valid = sm.valid != 0;
        I.stats.width = sm.width; I.stats.height = sm.height;
        I.stats.sampleCount = sm.sampleCount;
        I.stats.lastMs = sm.lastMs;
        I.stats.lightCount = sm.lightCount;
        I.stats.textureLayers = sm.textureLayers;
        I.stats.denoiseEnabled = s.denoise;
        I.stats.denoisePasses = s.denoise ? s.denoisePasses : 0;
    }

    // 降噪已由 DLL 侧 OptiX AI Denoiser 完成；cwo_get_accum 返回的是归一化 HDR
    // （降噪开=AI 降噪结果，降噪关=归一化原始），直接显示即可，无需主工程再滤波。
    GLuint finalTex = I.accumTex;

    if (!I.quadVAO) {
        const float quad[] = {
            -1,1,0,1, -1,-1,0,0, 1,-1,1,0,
            -1,1,0,1, 1,-1,1,0, 1,1,1,1
        };
        glGenVertexArrays(1, &I.quadVAO);
        glGenBuffers(1, &I.quadVBO);
        glBindVertexArray(I.quadVAO);
        glBindBuffer(GL_ARRAY_BUFFER, I.quadVBO);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4*sizeof(float), (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4*sizeof(float), (void*)(2*sizeof(float)));
        glBindVertexArray(0);
    }

    const bool depthWas = glIsEnabled(GL_DEPTH_TEST);
    const bool blendWas = glIsEnabled(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    I.display->Use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, finalTex);
    I.display->SetInt("uAccum", 0);
    I.display->SetFloat("uExposure", s.exposure);
    I.display->SetInt("uUseAccum", 0);  // DLL 返回的已是归一化 HDR（降噪开/关均是）
    glBindVertexArray(I.quadVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);

    if (depthWas) glEnable(GL_DEPTH_TEST);
    if (blendWas) glEnable(GL_BLEND);
}

void OptiXBackend::RequestReset() {
    // reset 通过 settings.resetRequested 在 RenderFrame 传递
}

GLuint OptiXBackend::RenderHybrid(const TLASBuffer& tlas, const StaticScene& scene,
                                  const Camera* camera, const PathTracerEnv& env,
                                  const std::vector<RTLight>& lights, int width, int height,
                                  const HybridParams& params) {
    auto& I = *m_impl;
    // 混合渲染不走 PathTracer::Render，需在此自行上传场景（generation 变化检测）
    {
        static uint64_t lastGen = 0;
        static const StaticScene* lastScene = nullptr;
        if (tlas.GetGeneration() != lastGen || &scene != lastScene) {
            UploadScene(tlas, scene);
            lastGen = tlas.GetGeneration();
            lastScene = &scene;
        }
    }
    if (!I.initialized || !I.fnRenderHybrid || !I.fnGetHybrid || !camera) {
        std::cerr << "[Hybrid] 后端未就绪 init=" << I.initialized
                  << " fnRH=" << (I.fnRenderHybrid != nullptr) << std::endl;
        return 0;
    }
    if (width <= 0 || height <= 0) return 0;

    // 相机（与 cwo_render 相同的组装方式）
    CWO_Camera cam{};
    cam.pos[0]=camera->Position.x; cam.pos[1]=camera->Position.y; cam.pos[2]=camera->Position.z;
    cam.right[0]=camera->direction.right.x; cam.right[1]=camera->direction.right.y; cam.right[2]=camera->direction.right.z;
    cam.up[0]=camera->direction.up.x; cam.up[1]=camera->direction.up.y; cam.up[2]=camera->direction.up.z;
    cam.front[0]=camera->direction.front.x; cam.front[1]=camera->direction.front.y; cam.front[2]=camera->direction.front.z;
    cam.tanHalfFovY = std::tan(glm::radians(camera->attribute.zoom) * 0.5f);
    cam.aspect = float(width) / float(height);
    cam.tMax = camera->frustumPlane.far_plane;

    CWO_Env ce{};
    ce.sky[0]=env.sky.x; ce.sky[1]=env.sky.y; ce.sky[2]=env.sky.z;
    ce.ground[0]=env.ground.x; ce.ground[1]=env.ground.y; ce.ground[2]=env.ground.z;

    CWO_HybridSettings hs{};
    hs.aoSamples = params.aoSamples;
    hs.aoRadius = params.aoRadius;
    hs.aoStrength = params.aoStrength;
    hs.shadowStrength = params.shadowStrength;

    if (!I.fnRenderHybrid(&cam, &ce,
                          reinterpret_cast<const CWO_Light*>(lights.data()),
                          static_cast<uint32_t>(lights.size()), &hs,
                          static_cast<uint32_t>(width), static_cast<uint32_t>(height))) {
        I.lastError = std::string("hybrid render: ") +
                      (I.fnLastError ? I.fnLastError() : "?");
        std::cerr << "[Hybrid] DLL 返回失败: " << I.lastError << std::endl;
        return 0;
    }

    // 上传遮蔽因子到纹理
    uint32_t w = 0, h = 0;
    const float* data = I.fnGetHybrid(&w, &h);
    if (!data) return 0; // PBO 路径暂不支持，本实现固定 host 回传
    if (I.hybridTex && (I.texW != width || I.texH != height)) {
        glDeleteTextures(1, &I.hybridTex);
        I.hybridTex = 0;
    }
    if (!I.hybridTex) {
        glGenTextures(1, &I.hybridTex);
        glBindTexture(GL_TEXTURE_2D, I.hybridTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
        I.texW = width; I.texH = height;
    }
    glBindTexture(GL_TEXTURE_2D, I.hybridTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_FLOAT, data);
    glBindTexture(GL_TEXTURE_2D, 0);
    return I.hybridTex;
}

const PathTracerStats& OptiXBackend::Stats() const { return m_impl->stats; }

} // namespace Cubewright::RT
