// src/graphics/rt_render.cpp
// 光追主射线调试渲染器：调度 compute/rt_primary.glsl，并把结果绘制到屏幕。
#include "pch.h"
#include "graphics/rt_render.h"
#include "graphics/rt_bvh.h"
#include "graphics/shader.h"

#include <chrono>
#include <cmath>
#include <iomanip>

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kGroupSize = 8; // 与 rt_primary.glsl 的 local_size 一致
constexpr int kStatsBinding = 5;   // 统计 SSBO binding（TLAS/BLAS 0..4，统计 5，图像 6/7）
constexpr int kPrimaryImageBinding = 6;
constexpr int kStatsImageBinding = 7;

struct DebugRendererState {
    Shader* compute = nullptr;
    Shader* display = nullptr;

    GLuint primaryTex = 0; // rgba32f：法线 + 深度
    GLuint statsTex = 0;   // rgba32f：遍历统计 + 材质索引
    GLuint statsSSBO = 0;  // uint[4] 全局计数
    GLuint timerQuery = 0; // GL_TIME_ELAPSED
    GLuint quadVAO = 0;
    GLuint quadVBO = 0;

    int width = 0, height = 0;
    int logFrame = 0;
    bool initFailed = false; // 着色器创建失败后不再每帧重试，避免刷屏
    int glErrorReports = 0;
    DebugStats stats;
};

DebugRendererState g;

bool IsProgramLinked(const Shader* shader) {
    if (!shader) return false;
    GLint linked = GL_FALSE;
    glGetProgramiv(shader->GetID(), GL_LINK_STATUS, &linked);
    return linked == GL_TRUE;
}

// 创建程序并检查链接状态；失败时释放并返回 nullptr
Shader* CreateProgram(Shader* shader, const char* tag) {
    if (!IsProgramLinked(shader)) {
        std::cerr << "[RT] " << tag << " 程序链接失败，光追调试视图不可用" << std::endl;
        delete shader;
        return nullptr;
    }
    return shader;
}

void DestroyTextures() {
    if (g.primaryTex) {
        glDeleteTextures(1, &g.primaryTex);
        g.primaryTex = 0;
    }
    if (g.statsTex) {
        glDeleteTextures(1, &g.statsTex);
        g.statsTex = 0;
    }
    g.width = 0;
    g.height = 0;
}

void CreateImageTexture(GLuint& tex, int width, int height) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    // rgba32f：深度/遍历计数需要完整浮点精度，不压缩
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EnsureResources(int width, int height) {
    if (g.initFailed) return;
    if (!g.compute) {
        g.compute = CreateProgram(new Shader(CSH_PATH + string("rt_primary.glsl"), GL_COMPUTE_SHADER),
                                  "主射线计算着色器");
    }
    if (!g.display) {
        g.display = CreateProgram(new Shader(VSH_PATH + string("screen_quad.glsl"),
                                             FSH_PATH + string("rt_debug.glsl")),
                                  "光追调试显示着色器");
    }
    if (!g.compute || !g.display) {
        g.initFailed = true;
        return;
    }

    if (!g.statsSSBO) {
        glGenBuffers(1, &g.statsSSBO);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.statsSSBO);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(uint32_t) * 4, nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
    if (!g.timerQuery) glGenQueries(1, &g.timerQuery);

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

    if (width != g.width || height != g.height || !g.primaryTex || !g.statsTex) {
        DestroyTextures();
        CreateImageTexture(g.primaryTex, width, height);
        CreateImageTexture(g.statsTex, width, height);
        g.width = width;
        g.height = height;
    }
}

const char* ModeName(int mode) {
    switch (static_cast<DebugMode>(mode)) {
        case DebugMode::Normal: return "法线";
        case DebugMode::Depth: return "深度";
        case DebugMode::TraversalNodes: return "遍历节点数";
        case DebugMode::TriangleTests: return "三角形测试数";
        case DebugMode::MaterialId: return "材质ID";
        default: return "未知";
    }
}

} // namespace

DebugSettings& DebugRenderer::Settings() {
    static DebugSettings settings;
    return settings;
}

const DebugStats& DebugRenderer::Stats() {
    return g.stats;
}

bool DebugRenderer::IsReady() {
    return g.compute != nullptr && g.display != nullptr;
}

void DebugRenderer::Release() {
    // 着色器析构会 glDeleteProgram；须在 GL 上下文销毁前调用
    if (g.compute) { delete g.compute; g.compute = nullptr; }
    if (g.display) { delete g.display; g.display = nullptr; }
    DestroyTextures();
    if (g.statsSSBO) { glDeleteBuffers(1, &g.statsSSBO); g.statsSSBO = 0; }
    if (g.timerQuery) { glDeleteQueries(1, &g.timerQuery); g.timerQuery = 0; }
    if (g.quadVBO) { glDeleteBuffers(1, &g.quadVBO); g.quadVBO = 0; }
    if (g.quadVAO) { glDeleteVertexArrays(1, &g.quadVAO); g.quadVAO = 0; }
    g.stats = DebugStats{};
    g.logFrame = 0;
    g.initFailed = false;
    g.glErrorReports = 0;
}

void DebugRenderer::Render(const TLASBuffer& tlas, const Camera* camera) {
    if (!camera || !tlas.IsValid()) return;

    const int width = WINDOW::GetWidth();
    const int height = WINDOW::GetHeight();
    if (width <= 0 || height <= 0) return;

    EnsureResources(width, height);
    if (!g.compute || !g.display) return;

    const auto cpuStart = Clock::now();
    const DebugSettings& settings = Settings();

    // ---------- 1. 清零统计计数 ----------
    const uint32_t zeros[4] = {0u, 0u, 0u, 0u};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.statsSSBO);
    glClearBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_RGBA32UI, 0,
                         static_cast<GLsizeiptr>(sizeof(zeros)), GL_RGBA_INTEGER,
                         GL_UNSIGNED_INT, zeros);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

    // ---------- 2. 绑定 TLAS/BLAS SSBO 与输出图像 ----------
    tlas.Bind(0, 1, 2, 3, 4);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kStatsBinding, g.statsSSBO);
    glBindImageTexture(kPrimaryImageBinding, g.primaryTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(kStatsImageBinding, g.statsTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);

    // ---------- 3. 计算着色器 uniform ----------
    g.compute->Use();
    g.compute->SetVec3("uCamPos", camera->Position);
    g.compute->SetVec3("uCamRight", camera->direction.right);
    g.compute->SetVec3("uCamUp", camera->direction.up);
    g.compute->SetVec3("uCamFront", camera->direction.front);
    g.compute->SetFloat("uTanHalfFovY", std::tan(glm::radians(camera->attribute.zoom) * 0.5f));
    g.compute->SetFloat("uAspect", static_cast<float>(width) / static_cast<float>(height));
    g.compute->SetFloat("uTMax", camera->frustumPlane.far_plane);
    g.compute->SetVec2("uResolution", vec2(static_cast<float>(width), static_cast<float>(height)));

    // ---------- 4. 保存/切换 GL 状态并调度 ----------
    const GLboolean depthWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    const GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    glBeginQuery(GL_TIME_ELAPSED, g.timerQuery);
    const GLuint groupsX = static_cast<GLuint>((width + kGroupSize - 1) / kGroupSize);
    const GLuint groupsY = static_cast<GLuint>((height + kGroupSize - 1) / kGroupSize);
    glDispatchCompute(groupsX, groupsY, 1);
    glEndQuery(GL_TIME_ELAPSED);

    // 图像写入对后续纹理采样可见；SSBO 写入对回读可见
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);

    // ---------- 5. 回读全局统计（仅 16 字节；调试视图允许同步） ----------
    uint32_t counters[4] = {0u, 0u, 0u, 0u};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.statsSSBO);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(counters), counters);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

    // ---------- 6. 调试显示：全屏四边形 ----------
    glViewport(0, 0, width, height);
    g.display->Use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g.primaryTex);
    g.display->SetInt("uPrimary", 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, g.statsTex);
    g.display->SetInt("uStats", 1);
    g.display->SetInt("uMode", settings.mode);
    g.display->SetFloat("uDepthRange", settings.depthRange);
    g.display->SetFloat("uHeatGain", settings.heatGain);

    glBindVertexArray(g.quadVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);

    // 解绑纹理/程序
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);

    // 恢复进入前的状态
    if (depthWasEnabled) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (cullWasEnabled) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (blendWasEnabled) glEnable(GL_BLEND); else glDisable(GL_BLEND);

    // ---------- 7. GL 错误检查（仅报告前几次）与计时/统计缓存 ----------
    const GLenum glErr = glGetError();
    if (glErr != GL_NO_ERROR && g.glErrorReports < 3) {
        ++g.glErrorReports;
        std::cerr << "[RT] 主射线调试渲染出现 GL 错误: 0x" << std::hex << glErr << std::dec << std::endl;
    }

    GLuint64 elapsedNs = 0;
    glGetQueryObjectui64v(g.timerQuery, GL_QUERY_RESULT, &elapsedNs);

    const double pixelCount = static_cast<double>(width) * static_cast<double>(height);
    g.stats.valid = true;
    g.stats.width = width;
    g.stats.height = height;
    g.stats.avgNodes = static_cast<float>(counters[0] / pixelCount);
    g.stats.avgBoxTests = static_cast<float>(counters[1] / pixelCount);
    g.stats.avgTriTests = static_cast<float>(counters[2] / pixelCount);
    g.stats.hitRate = static_cast<float>(counters[3] / pixelCount);

    if (DEBUG_INFO_LV > 0 && (++g.logFrame == 1 || g.logFrame % 60 == 0)) {
        const double cpuMs = std::chrono::duration<double, std::milli>(Clock::now() - cpuStart).count();
        std::cout << "[RT] 主射线调试(" << ModeName(settings.mode) << ", " << width << "x" << height
                  << "): 平均节点 " << std::fixed << std::setprecision(2) << g.stats.avgNodes
                  << ", 盒测试 " << g.stats.avgBoxTests
                  << ", 三角测试 " << g.stats.avgTriTests
                  << ", 命中率 " << (g.stats.hitRate * 100.0f) << "%"
                  << ", 计算耗时 " << (static_cast<double>(elapsedNs) / 1e6) << " ms"
                  << ", 提交+回读 " << cpuMs << " ms" << std::endl;
    }
}

} // namespace Cubewright::RT
