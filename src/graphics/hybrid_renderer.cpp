// src/graphics/hybrid_renderer.cpp
#include "pch.h"
#include "graphics/hybrid_renderer.h"
#include "graphics/shader.h"
#include "graphics/rt_backend.h"

namespace Cubewright::RT {
namespace {

struct HybridState {
    GLuint fbo = 0;
    GLuint sceneColor = 0;
    GLuint sceneDepth = 0;
    Shader* composite = nullptr;
    GLuint quadVAO = 0, quadVBO = 0;
    int width = 0, height = 0;
    bool initFailed = false;
};

HybridState g;
HybridRenderer::Settings gParams;

void EnsureResources(int width, int height) {
    if (g.initFailed) return;
    if (!g.composite) {
        g.composite = new Shader(VSH_PATH + string("screen_quad.glsl"),
                                 FSH_PATH + string("hybrid_composite.glsl"));
        GLint linked = GL_FALSE;
        glGetProgramiv(g.composite->GetID(), GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE) {
            std::cerr << "[Hybrid] 合成着色器链接失败" << std::endl;
            delete g.composite; g.composite = nullptr; g.initFailed = true;
            return;
        }
    }
    if (g.quadVAO == 0) {
        const float quad[] = {
            -1.f, 1.f, 0.f, 1.f,
            -1.f,-1.f, 0.f, 0.f,
             1.f,-1.f, 1.f, 0.f,
            -1.f, 1.f, 0.f, 1.f,
             1.f,-1.f, 1.f, 0.f,
             1.f, 1.f, 1.f, 1.f
        };
        glGenVertexArrays(1, &g.quadVAO);
        glGenBuffers(1, &g.quadVBO);
        glBindVertexArray(g.quadVAO);
        glBindBuffer(GL_ARRAY_BUFFER, g.quadVBO);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
        glBindVertexArray(0);
    }
    if (g.fbo && g.width == width && g.height == height) return;
    if (g.fbo) {
        glDeleteFramebuffers(1, &g.fbo);
        glDeleteTextures(1, &g.sceneColor);
        glDeleteRenderbuffers(1, &g.sceneDepth);
    }
    g.width = width; g.height = height;
    glGenFramebuffers(1, &g.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glGenTextures(1, &g.sceneColor);
    glBindTexture(GL_TEXTURE_2D, g.sceneColor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.sceneColor, 0);
    glGenRenderbuffers(1, &g.sceneDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, g.sceneDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g.sceneDepth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "[Hybrid] 场景 FBO 不完整" << std::endl;
        g.initFailed = true;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

} // namespace

HybridRenderer::Settings& HybridRenderer::Params() { return gParams; }

bool HybridRenderer::BeginScene(int width, int height) {
    if (g.initFailed || width <= 0 || height <= 0) return false;
    EnsureResources(width, height);
    if (g.initFailed || !g.composite) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, width, height);
    // 光栅化画到 FBO 时必须开启深度测试（上一帧合成 pass 可能关闭过），
    // 否则模型内部面无视深度互相覆盖，出现"内部纹理透出/黑线框"。
    glEnable(GL_DEPTH_TEST);
    // 必须清空 FBO：Renderer::BeginFrame 的 glClear 发生在绑定本 FBO 之前，
    // 清的是默认 framebuffer。不清会导致光栅化画面逐帧累积（重影/残影）。
    glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    return true;
}

void HybridRenderer::Composite(const TLASBuffer& tlas, const StaticScene& scene,
                               const Camera* camera, const PathTracerEnv& env,
                               const std::vector<RTLight>& lights, int width, int height) {
    if (!g.composite) return;

    // 保存 GL 状态：合成 pass 会临时关闭 depth/cull/blend，结束后必须恢复，
    // 否则下一帧光栅化画到 FBO 时深度测试仍是关闭的，导致模型内部纹理乱透出、
    // 与地面绘制顺序错乱（表现为"朝天空露内部贴图 / 朝地面黑线框"）。
    const GLboolean depthWas = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean cullWas  = glIsEnabled(GL_CULL_FACE);
    const GLboolean blendWas = glIsEnabled(GL_BLEND);

    // 调用 OptiX 单次 RT 得到遮蔽因子纹理
    OptiXBackend::HybridParams hp;
    hp.aoSamples = gParams.aoSamples;
    hp.aoRadius = gParams.aoRadius;
    hp.aoStrength = gParams.aoStrength;
    hp.shadowStrength = gParams.shadowStrength;
    GLuint occTex = PTBackends::OptiX().RenderHybrid(tlas, scene, camera, env, lights, width, height, hp);

    // 回到默认 framebuffer
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    // DLL 失败：直接把光栅化画面 blit 到屏幕，不做混合（避免错误遮蔽导致黑屏）
    if (!occTex) {
        g.composite->Use();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g.sceneColor);
        g.composite->SetInt("uScene", 0);
        // uShadowStrength=0 且 uAOStrength=0 ⇒ 遮蔽因子恒为 1，原样输出
        g.composite->SetFloat("uShadowStrength", 0.0f);
        g.composite->SetFloat("uAOStrength", 0.0f);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, g.sceneColor);
        g.composite->SetInt("uOcclusion", 1);
        glBindVertexArray(g.quadVAO);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glBindVertexArray(0);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
        // 恢复光栅化所需的 GL 状态
        if (depthWas) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (cullWas)  glEnable(GL_CULL_FACE);  else glDisable(GL_CULL_FACE);
        if (blendWas) glEnable(GL_BLEND);      else glDisable(GL_BLEND);
        return;
    }

    g.composite->Use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g.sceneColor);
    g.composite->SetInt("uScene", 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, occTex ? occTex : g.sceneColor);
    g.composite->SetInt("uOcclusion", 1);
    g.composite->SetFloat("uShadowStrength", gParams.shadowStrength);
    g.composite->SetFloat("uAOStrength", gParams.aoStrength);

    glBindVertexArray(g.quadVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);

    // 恢复光栅化所需的 GL 状态（关键：否则下一帧 FBO 里深度测试仍关闭）
    if (depthWas) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (cullWas)  glEnable(GL_CULL_FACE);  else glDisable(GL_CULL_FACE);
    if (blendWas) glEnable(GL_BLEND);      else glDisable(GL_BLEND);
}

bool HybridRenderer::IsReady() { return g.composite != nullptr && !g.initFailed; }

void HybridRenderer::Release() {
    if (g.fbo) glDeleteFramebuffers(1, &g.fbo);
    if (g.sceneColor) glDeleteTextures(1, &g.sceneColor);
    if (g.sceneDepth) glDeleteRenderbuffers(1, &g.sceneDepth);
    if (g.quadVAO) glDeleteVertexArrays(1, &g.quadVAO);
    if (g.quadVBO) glDeleteBuffers(1, &g.quadVBO);
    if (g.composite) delete g.composite;
    g = HybridState{};
}

} // namespace Cubewright::RT
