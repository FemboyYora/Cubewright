// src/graphics/rt_path_tracer.cpp
// 渐进式路径追踪器：管理材质/灯光 SSBO、UV/纹理数组、TLAS/BLAS 绑定、HDR 累积与引导图纹理、
// À-Trous 降噪管线与 GPU 计时；逐帧追加蒙特卡洛样本（NEE + Russian Roulette）。
#include "pch.h"
#include "graphics/rt_path_tracer.h"
#include "graphics/rt_bvh.h"
#include "graphics/rt_scene.h"
#include "graphics/rt_backend.h"
#include "graphics/shader.h"
#include "resources/texture.h"

#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <iomanip>

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb/stb_image_resize2.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kGroupSize = 8;        // 与 rt_path_trace.glsl / rt_denoise.glsl 的 local_size 一致
constexpr int kMaterialBinding = 5;       // TLAS/BLAS 占 0..4；材质 5 / 灯光 6
constexpr int kLightBinding = 6;
constexpr int kAccumImageBinding = 0;     // 累积图像 / 引导图图像（独立于 SSBO 命名空间；图像单元上限通常为 8）
constexpr int kGuideNDImageBinding = 1;
constexpr int kGuideAlbImageBinding = 2;
constexpr int kMaxSamplesPerFrame = 32;
constexpr int kMaxDenoisePasses = 5;
constexpr int kTextureArrayMaxSize = 1024; // 纹理数组每层边长上限（超过 48 层时降到 512 节省显存）
constexpr int kTextureArrayHighLayerThreshold = 48;
constexpr int kTextureArrayLowSize = 512;

// 与着色器内 GpuMaterial 的 std430 布局一致（vec3 + float/uint 各占 16 字节槽位）
static_assert(sizeof(RTMaterial) == 48, "RTMaterial 大小必须与着色器 GpuMaterial (48 字节) 一致");
static_assert(sizeof(RTLight) == 112, "RTLight 大小必须与着色器 GpuLight (112 字节) 一致");
static_assert(sizeof(RTVec2) == 8, "RTVec2 大小必须与着色器 vec2 数组步长一致");
static_assert(sizeof(RTInstance) == 16, "RTInstance 必须与着色器 uvec4 实例记录 (16 字节) 一致");

struct PathTracerState {
    Shader* compute = nullptr;
    Shader* display = nullptr;
    Shader* denoise = nullptr;

    GLuint accumTex = 0;            // rgba32f HDR 累积纹理（rgb=辐射度总和, a=样本数）
    GLuint guideNormalDepthTex = 0; // rgba32f 引导图：世界法线 + 主命中距离
    GLuint guideAlbedoTex = 0;      // rgba32f 引导图：albedo + 命中标记
    GLuint denoiseTex[2] = {0, 0};  // À-Trous ping-pong 输出纹理（归一化辐射度）

    GLuint materialSSBO = 0; // RTMaterial 数组
    GLuint lightSSBO = 0;    // RTLight 数组
    GLuint texArray = 0;     // sampler2DArray 漫反射纹理数组（层 0 白色兜底）
    int texArraySize = 0;
    GLuint quadVAO = 0;
    GLuint quadVBO = 0;
    GLuint timerQueries[2] = {0, 0};
    bool timerPending[2] = {false, false};

    int width = 0, height = 0;
    uint32_t sampleCount = 0;
    uint64_t materialHash = 0;
    size_t materialCount = 0;
    uint64_t lightHash = 0;
    uint32_t lightCount = 0;
    uint64_t textureHash = 0;
    uint32_t textureLayers = 0;

    // 上次渲染的几何/相机/参数快照：任一变化即清空累积
    uint64_t lastTlasGeneration = 0;
    size_t lastInstanceCount = 0;
    size_t lastTriangleCount = 0;
    vec3 lastCamPos{0.0f};
    vec3 lastCamFront{0.0f};
    vec3 lastCamUp{0.0f};
    vec3 lastCamRight{0.0f};
    float lastZoom = 0.0f;
    float lastTMax = 0.0f;
    int lastMaxDepth = 0;
    bool lastDirectLighting = true;
    bool lastRussianRoulette = true;
    int lastRRStartDepth = 2;
    vec3 lastEnvSky{0.0f};
    vec3 lastEnvGround{0.0f};
    bool hasSnapshot = false;

    bool initFailed = false;
    int logFrame = 0;
    int glErrorReports = 0;
    PathTracerStats stats;
};

PathTracerState g;

bool SameVec3(const vec3& a, const vec3& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool IsProgramLinked(const Shader* shader) {
    if (!shader) return false;
    GLint linked = GL_FALSE;
    glGetProgramiv(shader->GetID(), GL_LINK_STATUS, &linked);
    return linked == GL_TRUE;
}

Shader* CreateProgram(Shader* shader, const char* tag) {
    if (!IsProgramLinked(shader)) {
        std::cerr << "[RT] " << tag << " 程序链接失败，路径追踪视图不可用" << std::endl;
        delete shader;
        return nullptr;
    }
    return shader;
}

uint64_t HashBytes(uint64_t hash, const void* data, size_t byteCount) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < byteCount; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

uint64_t HashMaterials(const std::vector<RTMaterial>& materials) {
    uint64_t hash = 1469598103934665603ull; // FNV-1a 64-bit
    return HashBytes(hash, materials.data(), materials.size() * sizeof(RTMaterial));
}

uint64_t HashLights(const std::vector<RTLight>& lights) {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = lights.size();
    hash = HashBytes(hash, &count, sizeof(count));
    if (!lights.empty()) hash = HashBytes(hash, lights.data(), lights.size() * sizeof(RTLight));
    return hash;
}

// 材质/灯光纹理等变化检测：纹理 GL ID 或有效状态变化时触发重建（加载完成后的首次可用也会触发）
uint64_t HashTextures(const std::vector<TexturePtr>& textures) {
    uint64_t hash = 1469598103934665603ull;
    const size_t count = textures.size();
    hash = HashBytes(hash, &count, sizeof(count));
    for (const TexturePtr& tex : textures) {
        uint64_t id = tex ? static_cast<uint64_t>(tex->ID.load()) : 0;
        uint64_t valid = tex ? static_cast<uint64_t>(tex->m_Valid.load()) : 0;
        hash = HashBytes(hash, &id, sizeof(id));
        hash = HashBytes(hash, &valid, sizeof(valid));
    }
    return hash;
}

void UploadMaterials(const std::vector<RTMaterial>& materials) {
    if (materials.empty()) return;
    if (!g.materialSSBO) glGenBuffers(1, &g.materialSSBO);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.materialSSBO);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 static_cast<GLsizeiptr>(materials.size() * sizeof(RTMaterial)),
                 materials.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void UploadLights(const std::vector<RTLight>& lights) {
    if (!g.lightSSBO) glGenBuffers(1, &g.lightSSBO);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.lightSSBO);
    // 空灯光时仍需分配一个哑元，保证 glBindBufferBase 绑定有效缓冲
    alignas(16) unsigned char dummy[sizeof(RTLight)] = {};
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(
        (lights.empty() ? 1 : lights.size()) * sizeof(RTLight));
    glBufferData(GL_SHADER_STORAGE_BUFFER, bytes,
                 lights.empty() ? static_cast<const void*>(dummy) : lights.data(), GL_DYNAMIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    g.lightCount = static_cast<uint32_t>(lights.size());
}

void DestroyTextureArray() {
    if (g.texArray) {
        glDeleteTextures(1, &g.texArray);
        g.texArray = 0;
    }
    g.texArraySize = 0;
    g.textureLayers = 0;
    g.textureHash = 0;
}

// 从已有 GL 纹理读回 RGBA8 像素（源纹理内格式可能是 GL_RGB/GL_RGBA/GL_RED 等，逐级回退）
bool ReadTextureRGBA(GLuint texId, int& width, int& height, std::vector<unsigned char>& rgba) {
    glBindTexture(GL_TEXTURE_2D, texId);
    GLint w = 0, h = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
    width = w;
    height = h;

    while (glGetError() != GL_NO_ERROR) {}
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    if (glGetError() == GL_NO_ERROR) return true;

    // 回退 1：RGB（补 alpha=255）
    std::vector<unsigned char> rgb(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    if (glGetError() == GL_NO_ERROR) {
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        for (size_t i = 0; i < n; ++i) {
            rgba[i * 4 + 0] = rgb[i * 3 + 0];
            rgba[i * 4 + 1] = rgb[i * 3 + 1];
            rgba[i * 4 + 2] = rgb[i * 3 + 2];
            rgba[i * 4 + 3] = 255;
        }
        return true;
    }

    // 回退 2：单通道 RED（灰度展开）
    std::vector<unsigned char> red(static_cast<size_t>(w) * static_cast<size_t>(h));
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE, red.data());
    if (glGetError() == GL_NO_ERROR) {
        const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
        for (size_t i = 0; i < n; ++i) {
            const unsigned char v = red[i];
            rgba[i * 4 + 0] = v;
            rgba[i * 4 + 1] = v;
            rgba[i * 4 + 2] = v;
            rgba[i * 4 + 3] = 255;
        }
        return true;
    }
    while (glGetError() != GL_NO_ERROR) {}
    return false;
}

// 构建漫反射纹理数组：层 0 白色兜底，其余层按材质表 diffuseTexture 索引一一对应。
// RGB 做 sRGB->线性 解码（alpha 保留原始值用于裁剪），尺寸统一缩放到固定边长以支持 sampler2DArray。
void UploadTextureArray(const std::vector<TexturePtr>& textures) {
    DestroyTextureArray();

    const size_t layerCount = textures.size() + 1;
    const int size = (textures.size() > kTextureArrayHighLayerThreshold)
                         ? kTextureArrayLowSize : kTextureArrayMaxSize;

    glActiveTexture(GL_TEXTURE0);
    GLuint arr = 0;
    glGenTextures(1, &arr);
    glBindTexture(GL_TEXTURE_2D_ARRAY, arr);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, size, size,
                 static_cast<GLsizei>(layerCount), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    while (glGetError() != GL_NO_ERROR) {}

    // 层 0：白色兜底（贴图未就绪/失败的材质回退为白色 albedo）
    std::vector<unsigned char> white(static_cast<size_t>(size) * static_cast<size_t>(size) * 4, 255);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, size, size, 1,
                    GL_RGBA, GL_UNSIGNED_BYTE, white.data());

    // sRGB 字节 -> 线性字节查找表（gamma 2.2 近似）
    static unsigned char srgbToLinear[256];
    static bool tableBuilt = false;
    if (!tableBuilt) {
        for (int i = 0; i < 256; ++i) {
            const double lin = std::pow(static_cast<double>(i) / 255.0, 2.2) * 255.0;
            srgbToLinear[i] = static_cast<unsigned char>(std::lround(std::clamp(lin, 0.0, 255.0)));
        }
        tableBuilt = true;
    }

    std::vector<unsigned char> resized(static_cast<size_t>(size) * static_cast<size_t>(size) * 4);
    size_t loaded = 0, missing = 0;
    for (size_t i = 0; i < textures.size(); ++i) {
        const TexturePtr& tex = textures[i];
        if (!tex || !tex->m_Valid.load() || tex->State.load() != Texture::LoadState::Ready) {
            ++missing;
            continue;
        }
        const GLuint id = tex->ID.load();
        if (id == 0) { ++missing; continue; }

        int srcW = 0, srcH = 0;
        std::vector<unsigned char> src;
        if (!ReadTextureRGBA(id, srcW, srcH, src)) {
            ++missing;
            if (DEBUG_INFO_LV > 0) {
                std::cerr << "[RT] 纹理数组: 读取失败，层 " << (i + 1) << " 使用白色兜底: "
                          << tex->Path << std::endl;
            }
            continue;
        }

        if (srcW == size && srcH == size) {
            resized = src;
        } else {
            if (!stbir_resize_uint8_linear(src.data(), srcW, srcH, 0,
                                           resized.data(), size, size, 0, STBIR_RGBA)) {
                ++missing;
                continue;
            }
        }

        // 线性化 RGB（alpha 不动，供 alpha 裁剪）
        const size_t pixelCount = static_cast<size_t>(size) * static_cast<size_t>(size);
        for (size_t p = 0; p < pixelCount; ++p) {
            unsigned char* c = &resized[p * 4];
            c[0] = srgbToLinear[c[0]];
            c[1] = srgbToLinear[c[1]];
            c[2] = srgbToLinear[c[2]];
        }

        glBindTexture(GL_TEXTURE_2D_ARRAY, arr);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, static_cast<GLint>(i + 1),
                        size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, resized.data());
        ++loaded;
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);

    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        std::cerr << "[RT] 纹理数组上传出现 GL 错误: 0x" << std::hex << err << std::dec << std::endl;
    }

    g.texArray = arr;
    g.texArraySize = size;
    g.textureLayers = static_cast<uint32_t>(layerCount);

    if (DEBUG_INFO_LV > 0) {
        std::cout << "[RT] 纹理数组: 层 " << layerCount << " (已加载 " << loaded
                  << ", 白色兜底 " << (textures.size() - loaded) << ")"
                  << ", 每层 " << size << "x" << size << " RGBA8 (RGB 线性化)"
                  << std::endl;
    }
}

void CreateFloatTexture(GLuint& tex, int width, int height) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    // rgba32f：HDR 累积/引导图需要完整浮点精度，不压缩
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void DestroyResources() {
    auto delTex = [](GLuint& tex) {
        if (tex) {
            glDeleteTextures(1, &tex);
            tex = 0;
        }
    };
    delTex(g.accumTex);
    delTex(g.guideNormalDepthTex);
    delTex(g.guideAlbedoTex);
    delTex(g.denoiseTex[0]);
    delTex(g.denoiseTex[1]);
    g.width = 0;
    g.height = 0;
    g.sampleCount = 0;
    g.hasSnapshot = false;
}

void EnsureResources(int width, int height) {
    if (g.initFailed) return;

    if (!g.compute) {
        g.compute = CreateProgram(new Shader(CSH_PATH + string("rt_path_trace.glsl"), GL_COMPUTE_SHADER),
                                  "路径追踪计算着色器");
    }
    if (!g.display) {
        g.display = CreateProgram(new Shader(VSH_PATH + string("screen_quad.glsl"),
                                             FSH_PATH + string("rt_display.glsl")),
                                  "路径追踪显示着色器");
    }
    if (!g.denoise) {
        g.denoise = CreateProgram(new Shader(CSH_PATH + string("rt_denoise.glsl"), GL_COMPUTE_SHADER),
                                  "路径追踪降噪着色器");
    }
    if (!g.compute || !g.display || !g.denoise) {
        g.initFailed = true;
        return;
    }

    if (!g.timerQueries[0]) glGenQueries(2, g.timerQueries);

    if (!g.quadVAO) {
        const float quadVertices[] = {
            // 位置 x,y     纹理坐标 u,v
            -1.0f,  1.0f, 0.0f, 1.0f,
            -1.0f, -1.0f, 0.0f, 0.0f,
             1.0f, -1.0f, 1.0f, 0.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 1.0f
        };
        glGenVertexArrays(1, &g.quadVAO);
        glGenBuffers(1, &g.quadVBO);
        glBindVertexArray(g.quadVAO);
        glBindBuffer(GL_ARRAY_BUFFER, g.quadVBO);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), quadVertices, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }

    if (width != g.width || height != g.height || !g.accumTex ||
        !g.guideNormalDepthTex || !g.guideAlbedoTex ||
        !g.denoiseTex[0] || !g.denoiseTex[1]) {
        DestroyResources();
        CreateFloatTexture(g.accumTex, width, height);
        CreateFloatTexture(g.guideNormalDepthTex, width, height);
        CreateFloatTexture(g.guideAlbedoTex, width, height);
        CreateFloatTexture(g.denoiseTex[0], width, height);
        CreateFloatTexture(g.denoiseTex[1], width, height);
        g.width = width;
        g.height = height;
    }
}

// 回收已完成的 GPU 计时查询结果（不阻塞等待），并返回一个可用的查询槽位（无可用返回 -1）
int AcquireTimerSlot() {
    for (int i = 0; i < 2; ++i) {
        if (!g.timerPending[i]) continue;
        GLint available = 0;
        glGetQueryObjectiv(g.timerQueries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available) {
            GLuint64 elapsedNs = 0;
            glGetQueryObjectui64v(g.timerQueries[i], GL_QUERY_RESULT, &elapsedNs);
            g.stats.lastMs = static_cast<double>(elapsedNs) / 1e6;
            g.timerPending[i] = false;
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (!g.timerPending[i]) return i;
    }
    return -1;
}

} // namespace

PathTracerSettings& PathTracer::Settings() {
    static PathTracerSettings settings;
    return settings;
}

const PathTracerStats& PathTracer::Stats() {
    return g.stats;
}

bool PathTracer::IsReady() {
    return g.compute != nullptr && g.display != nullptr && g.denoise != nullptr;
}

void PathTracer::RequestReset() {
    Settings().resetRequested = true;
}

void PathTracer::Release() {
    if (g.compute) { delete g.compute; g.compute = nullptr; }
    if (g.display) { delete g.display; g.display = nullptr; }
    if (g.denoise) { delete g.denoise; g.denoise = nullptr; }
    DestroyResources();
    if (g.texArray) { glDeleteTextures(1, &g.texArray); g.texArray = 0; }
    if (g.materialSSBO) { glDeleteBuffers(1, &g.materialSSBO); g.materialSSBO = 0; }
    if (g.lightSSBO) { glDeleteBuffers(1, &g.lightSSBO); g.lightSSBO = 0; }
    if (g.timerQueries[0]) {
        glDeleteQueries(2, g.timerQueries);
        g.timerQueries[0] = g.timerQueries[1] = 0;
    }
    if (g.quadVBO) { glDeleteBuffers(1, &g.quadVBO); g.quadVBO = 0; }
    if (g.quadVAO) { glDeleteVertexArrays(1, &g.quadVAO); g.quadVAO = 0; }
    g = PathTracerState{};
}

void PathTracer::Render(const TLASBuffer& tlas, const StaticScene& scene, const Camera* camera,
                        const PathTracerEnv& env, const std::vector<RTLight>& lights) {
    IPTBackend* backend = PTBackends::Current();
    if (backend && backend->Kind() == PTBackendKind::OptiX) {
        // 场景上传：通过 generation 变化检测（简单起见每帧上传灯光，几何在 RenderFrame 前按需上传）。
        OptiXBackend& ox = PTBackends::OptiX();
        if (!ox.IsReady()) {
            if (!ox.Initialize()) return;
        }
        // 几何/材质/纹理：用静态记录检测 TLAS generation 变化
        static uint64_t lastGen = 0;
        static const StaticScene* lastScene = nullptr;
        if (tlas.GetGeneration() != lastGen || &scene != lastScene) {
            ox.UploadScene(tlas, scene);
            lastGen = tlas.GetGeneration();
            lastScene = &scene;
        }
        // 灯光：只在数据真正变化时上传。cwo_upload_lights 内部会重置累积样本，
        // 若每帧上传会使 spp 恒为 0（每帧只渲 1spp），GPU 空转且画面无法收敛。
        static uint64_t lastOptixLightHash = 0;
        const uint64_t optixLightHash = HashLights(lights);
        if (optixLightHash != lastOptixLightHash) {
            ox.UploadLights(lights);
            lastOptixLightHash = optixLightHash;
        }

        // 相机/环境/积分参数变化时重置累积（避免拖影），与 GLSL 后端行为一致。
        // 用静态快照记录上一帧状态，仅真正变化时请求一次重置。
        {
            static vec3 lastCamPos(0.0f), lastCamFront(0.0f), lastCamUp(0.0f), lastCamRight(0.0f);
            static vec3 lastEnvSky(0.0f), lastEnvGround(0.0f);
            static int lastMaxD = -1, lastSpp = -1, lastRR = -1, lastRRStart = -1, lastNEE = -1;
            static bool inited = false;
            const auto& ps = Settings();
            const bool changed = !inited ||
                !SameVec3(camera->Position, lastCamPos) ||
                !SameVec3(camera->direction.front, lastCamFront) ||
                !SameVec3(camera->direction.up, lastCamUp) ||
                !SameVec3(camera->direction.right, lastCamRight) ||
                !SameVec3(env.sky, lastEnvSky) || !SameVec3(env.ground, lastEnvGround) ||
                ps.maxDepth != lastMaxD || ps.samplesPerFrame != lastSpp ||
                ps.russianRoulette != lastRR || ps.rrStartDepth != lastRRStart ||
                ps.directLighting != lastNEE;
            if (changed) RequestReset();
            inited = true;
            lastCamPos = camera->Position; lastCamFront = camera->direction.front;
            lastCamUp = camera->direction.up; lastCamRight = camera->direction.right;
            lastEnvSky = env.sky; lastEnvGround = env.ground;
            lastMaxD = ps.maxDepth; lastSpp = ps.samplesPerFrame;
            lastRR = ps.russianRoulette; lastRRStart = ps.rrStartDepth; lastNEE = ps.directLighting;
        }

        PTBackendFrame frame;
        frame.tlas = &tlas; frame.scene = &scene; frame.camera = camera;
        frame.env = env; frame.lights = lights;
        ox.RenderFrame(frame, WINDOW::GetWidth(), WINDOW::GetHeight());
        if (Settings().resetRequested) Settings().resetRequested = false;
        return;
    }
    // 默认：原 GLSL compute 路径
    RenderLegacy(tlas, scene, camera, env, lights);
}

void PathTracer::RenderLegacy(const TLASBuffer& tlas, const StaticScene& scene, const Camera* camera,
                        const PathTracerEnv& env, const std::vector<RTLight>& lights) {
    if (!camera || !tlas.IsValid() || scene.IsEmpty()) return;

    const int width = WINDOW::GetWidth();
    const int height = WINDOW::GetHeight();
    if (width <= 0 || height <= 0) return;

    EnsureResources(width, height);
    if (!g.compute || !g.display || !g.denoise) return;

    const auto cpuStart = Clock::now();
    PathTracerSettings& settings = Settings();
    const int spp = std::clamp(settings.samplesPerFrame, 1, kMaxSamplesPerFrame);
    const int maxDepth = std::clamp(settings.maxDepth, 1, 64);
    const bool directLighting = settings.directLighting;
    const bool enableRR = settings.russianRoulette;
    const int rrStartDepth = std::clamp(settings.rrStartDepth, 0, 63);
    const bool denoiseEnabled = settings.denoise;
    const int denoisePasses = std::clamp(settings.denoisePasses, 1, kMaxDenoisePasses);
    const float denoiseStrength = std::clamp(settings.denoiseStrength, 0.05f, 10.0f);

    // ---------- 1. 材质 SSBO：材质变化时重新上传（并重置累积） ----------
    const std::vector<RTMaterial>& materials = scene.GetMaterials();
    if (materials.empty()) return;
    const uint64_t materialHash = HashMaterials(materials);
    const bool materialChanged =
        (materialHash != g.materialHash) || (materials.size() != g.materialCount);
    if (materialChanged) {
        UploadMaterials(materials);
        g.materialHash = materialHash;
        g.materialCount = materials.size();
    }

    // ---------- 2. 漫反射纹理数组：场景纹理集合或上传状态变化时重建 ----------
    const std::vector<TexturePtr>& textures = scene.GetTextures();
    const uint64_t textureHash = HashTextures(textures);
    const bool texturesChanged = (textureHash != g.textureHash) || (g.texArray == 0);
    if (texturesChanged) {
        UploadTextureArray(textures);
        g.textureHash = textureHash;
    }

    // ---------- 3. 灯光 SSBO：灯光列表变化时上传（并重置累积） ----------
    const uint64_t lightHash = HashLights(lights);
    const bool lightsChanged = (lightHash != g.lightHash) || (lights.size() != g.lightCount);
    if (lightsChanged) {
        UploadLights(lights);
        g.lightHash = lightHash;
    }

    // ---------- 4. 判断是否需要清空累积（场景/几何/相机/参数/显式请求） ----------
    bool reset = settings.resetRequested || materialChanged || texturesChanged || lightsChanged || !g.hasSnapshot;
    settings.resetRequested = false;

    if (tlas.GetGeneration() != g.lastTlasGeneration ||
        tlas.InstanceCount() != g.lastInstanceCount ||
        tlas.TriangleCount() != g.lastTriangleCount) {
        reset = true;
    }
    if (!SameVec3(camera->Position, g.lastCamPos) ||
        !SameVec3(camera->direction.front, g.lastCamFront) ||
        !SameVec3(camera->direction.up, g.lastCamUp) ||
        !SameVec3(camera->direction.right, g.lastCamRight) ||
        camera->attribute.zoom != g.lastZoom ||
        camera->frustumPlane.far_plane != g.lastTMax) {
        reset = true;
    }
    if (maxDepth != g.lastMaxDepth || directLighting != g.lastDirectLighting ||
        enableRR != g.lastRussianRoulette || rrStartDepth != g.lastRRStartDepth) {
        reset = true;
    }
    if (!SameVec3(env.sky, g.lastEnvSky) || !SameVec3(env.ground, g.lastEnvGround)) reset = true;

    if (reset) {
        g.sampleCount = 0;
    }

    // 记录本次快照（材质/几何/相机/环境/积分参数），供下一帧检测变化
    g.lastTlasGeneration = tlas.GetGeneration();
    g.lastInstanceCount = tlas.InstanceCount();
    g.lastTriangleCount = tlas.TriangleCount();
    g.lastCamPos = camera->Position;
    g.lastCamFront = camera->direction.front;
    g.lastCamUp = camera->direction.up;
    g.lastCamRight = camera->direction.right;
    g.lastZoom = camera->attribute.zoom;
    g.lastTMax = camera->frustumPlane.far_plane;
    g.lastMaxDepth = maxDepth;
    g.lastDirectLighting = directLighting;
    g.lastRussianRoulette = enableRR;
    g.lastRRStartDepth = rrStartDepth;
    g.lastEnvSky = env.sky;
    g.lastEnvGround = env.ground;
    g.hasSnapshot = true;

    // ---------- 5. 保存 GL 状态并调度路径追踪计算 ----------
    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    const GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    // 上一帧显示阶段对本纹理的采样完成后，才允许本帧计算着色器继续读写累积/引导图像
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

    tlas.Bind(0, 1, 2, 3, 4);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kMaterialBinding, g.materialSSBO);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kLightBinding, g.lightSSBO);
    glBindImageTexture(kAccumImageBinding, g.accumTex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glBindImageTexture(kGuideNDImageBinding, g.guideNormalDepthTex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glBindImageTexture(kGuideAlbImageBinding, g.guideAlbedoTex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, g.texArray);

    g.compute->Use();
    g.compute->SetVec3("uCamPos", camera->Position);
    g.compute->SetVec3("uCamRight", camera->direction.right);
    g.compute->SetVec3("uCamUp", camera->direction.up);
    g.compute->SetVec3("uCamFront", camera->direction.front);
    g.compute->SetFloat("uTanHalfFovY", std::tan(glm::radians(camera->attribute.zoom) * 0.5f));
    g.compute->SetFloat("uAspect", static_cast<float>(width) / static_cast<float>(height));
    g.compute->SetFloat("uTMax", camera->frustumPlane.far_plane);
    g.compute->SetVec2("uResolution", vec2(static_cast<float>(width), static_cast<float>(height)));
    g.compute->SetInt("uSampleIndex", static_cast<int>(g.sampleCount));
    g.compute->SetInt("uSamplesPerFrame", spp);
    g.compute->SetInt("uMaxDepth", maxDepth);
    g.compute->SetInt("uMaterialCount", static_cast<int>(materials.size()));
    g.compute->SetInt("uLightCount", static_cast<int>(g.lightCount));
    g.compute->SetInt("uEnableDirectLighting", directLighting ? 1 : 0);
    g.compute->SetInt("uEnableRR", enableRR ? 1 : 0);
    g.compute->SetInt("uRRStartDepth", rrStartDepth);
    g.compute->SetVec3("uEnvSky", env.sky);
    g.compute->SetVec3("uEnvGround", env.ground);
    g.compute->SetInt("uTextures", 0);

    const GLuint groupsX = static_cast<GLuint>((width + kGroupSize - 1) / kGroupSize);
    const GLuint groupsY = static_cast<GLuint>((height + kGroupSize - 1) / kGroupSize);

    const int timerSlot = AcquireTimerSlot();
    if (timerSlot >= 0) glBeginQuery(GL_TIME_ELAPSED, g.timerQueries[timerSlot]);

    glDispatchCompute(groupsX, groupsY, 1);

    g.sampleCount += static_cast<uint32_t>(spp);

    // 累积/引导图像写入对后续纹理采样（降噪/显示）可见
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_SHADER_STORAGE_BARRIER_BIT);

    // ---------- 6. 可选：引导图 À-Trous 边缘保留降噪（多遍 ping-pong） ----------
    GLuint finalTex = g.accumTex;
    int finalUseAccum = 1;
    if (denoiseEnabled) {
        GLuint inputTex = g.accumTex;
        for (int pass = 0; pass < denoisePasses; ++pass) {
            const GLuint outputTex = g.denoiseTex[pass & 1];
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, inputTex);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, g.guideNormalDepthTex);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, g.guideAlbedoTex);

            glBindImageTexture(0, outputTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);

            g.denoise->Use();
            g.denoise->SetInt("uInput", 0);
            g.denoise->SetInt("uGuideNormalDepth", 1);
            g.denoise->SetInt("uGuideAlbedo", 2);
            g.denoise->SetVec2("uResolution", vec2(static_cast<float>(width), static_cast<float>(height)));
            g.denoise->SetFloat("uSampleCount", static_cast<float>(g.sampleCount));
            g.denoise->SetInt("uFirstPass", (pass == 0) ? 1 : 0);
            g.denoise->SetInt("uStepSize", 1 << pass);
            g.denoise->SetFloat("uStrength", denoiseStrength);

            glDispatchCompute(groupsX, groupsY, 1);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            inputTex = outputTex;
        }
        finalTex = inputTex;
        finalUseAccum = 0;
    }

    if (timerSlot >= 0) {
        glEndQuery(GL_TIME_ELAPSED);
        g.timerPending[timerSlot] = true;
    }

    g.stats.sampleCount = g.sampleCount;
    g.stats.lightCount = g.lightCount;
    g.stats.textureLayers = g.textureLayers;
    g.stats.denoiseEnabled = denoiseEnabled;
    g.stats.denoisePasses = denoiseEnabled ? denoisePasses : 0;

    // ---------- 7. 显示：HDR 累积/降噪结果 → 曝光 → 色调映射 → gamma ----------
    glViewport(0, 0, width, height);
    g.display->Use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, finalTex);
    g.display->SetInt("uAccum", 0);
    g.display->SetFloat("uExposure", settings.exposure);
    g.display->SetInt("uUseAccum", finalUseAccum);

    glBindVertexArray(g.quadVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);

    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, 0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glUseProgram(0);

    // 恢复进入前的状态
    if (depthWasEnabled) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (cullWasEnabled) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (blendWasEnabled) glEnable(GL_BLEND); else glDisable(GL_BLEND);

    // ---------- 8. 错误检查与统计缓存 ----------
    const GLenum glErr = glGetError();
    if (glErr != GL_NO_ERROR && g.glErrorReports < 3) {
        ++g.glErrorReports;
        std::cerr << "[RT] 路径追踪渲染出现 GL 错误: 0x" << std::hex << glErr << std::dec << std::endl;
    }

    g.stats.valid = true;
    g.stats.width = width;
    g.stats.height = height;

    if (DEBUG_INFO_LV > 0 && (++g.logFrame == 1 || g.logFrame % 60 == 0)) {
        const double cpuMs = std::chrono::duration<double, std::milli>(Clock::now() - cpuStart).count();
        std::cout << "[RT] 路径追踪: 累积 " << g.sampleCount << " spp"
                  << " (每帧 +" << spp << "), 最大深度 " << maxDepth
                  << ", " << width << "x" << height
                  << ", 灯光 " << g.lightCount << " (直接光采样 " << (directLighting ? "开" : "关") << ")"
                  << ", 轮盘赌 " << (enableRR ? ("开(起始命中 " + std::to_string(rrStartDepth) + ")") : "关")
                  << ", 降噪 " << (denoiseEnabled ? ("开(" + std::to_string(denoisePasses) + "遍)") : "关")
                  << ", TLAS 实例 " << tlas.InstanceCount() << " / 三角形 " << tlas.TriangleCount()
                  << ", 纹理层 " << g.textureLayers
                  << ", GPU " << std::fixed << std::setprecision(2) << g.stats.lastMs << " ms"
                  << ", 提交 " << cpuMs << " ms" << std::endl;
    }
}

} // namespace Cubewright::RT
