// src/graphics/shader.cpp
#include "pch.h"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <mutex>
#include <unordered_map>

namespace Cubewright {

namespace {

// 模型图形管线缓存：相同(vertSpv,fragSpv)的Shader共享同一VkPipeline（引用计数）。
// 避免每次放置预制体/加载模型都重新创建着色器模块与图形管线（vkCreateGraphicsPipelines开销较高）。
struct ModelPipelineCacheEntry {
    VkPipeline pipeline = VK_NULL_HANDLE;
    int refs = 0;
};
std::mutex g_ModelPipelineMutex;
std::unordered_map<string, ModelPipelineCacheEntry> g_ModelPipelineCache;

// 把Slang路径（.../resources/shaders/<stage>/<name>.slang）映射为SPIR-V/反射表路径：
//   .../resources/shaders/spv/<stage>/<name>.<vert|frag>.<spv|refl>
string SpvPathFor(const string& slangPath, const char* stageExt, const char* suffix) {
    string out = slangPath;
    // 统一为'/'分隔
    for (char& c : out) if (c == '\\') c = '/';
    const string marker = "resources/shaders/";
    const size_t pos = out.find(marker);
    if (pos != string::npos)
        out = out.substr(0, pos + marker.size()) + "spv/" + out.substr(pos + marker.size());
    const size_t dot = out.find_last_of('.');
    const size_t slash = out.find_last_of('/');
    if (dot != string::npos && (slash == string::npos || dot > slash))
        out = out.substr(0, dot);
    out += stageExt;
    out += suffix;
    return out;
}

} // namespace

Shader::Shader(
    const string& vertex_path, const string& fragment_path,
    const string& geometry_path, const string& compute_path
) {
    (void)geometry_path;
    (void)compute_path;
    if (vertex_path.empty() || fragment_path.empty()) {
        if (!vertex_path.empty() || !fragment_path.empty() || !geometry_path.empty() || !compute_path.empty())
            std::cerr << "[ERROR_SHADER] 着色器路径不完整（Vulkan 模型管线需要顶点与片段着色器）" << std::endl;
        return;
    }
    if (!VK::IsReady()) {
        std::cerr << "[ERROR_SHADER] Vulkan 后端未初始化，无法创建着色器: " << vertex_path << std::endl;
        return;
    }
    const string vs = SpvPathFor(vertex_path, ".vert", ".spv");
    const string fs = SpvPathFor(fragment_path, ".frag", ".spv");
    const string cacheKey = vs + "|" + fs;
    {
        std::lock_guard<std::mutex> lock(g_ModelPipelineMutex);
        auto it = g_ModelPipelineCache.find(cacheKey);
        if (it != g_ModelPipelineCache.end() && it->second.pipeline != VK_NULL_HANDLE) {
            m_Pipeline = it->second.pipeline;
            ++it->second.refs;
            m_PipelineCacheKey = cacheKey;
        } else {
            VkPipeline created = VK_NULL_HANDLE;
            if (!VK::CreateModelPipeline(vs, fs, &created) || created == VK_NULL_HANDLE) return;
            ModelPipelineCacheEntry e;
            e.pipeline = created;
            e.refs = 1;
            g_ModelPipelineCache[cacheKey] = e;
            m_Pipeline = created;
            m_PipelineCacheKey = cacheKey;
        }
    }

    // 读取UBO反射表：顶点优先，顶点无UBO时用片段
    if (!LoadReflection(SpvPathFor(vertex_path, ".vert", ".refl"))) {
        if (!LoadReflection(SpvPathFor(fragment_path, ".frag", ".refl"))) {
            std::cerr << "[ERROR_SHADER] 未能读取反射表（无 UBO 成员）: " << vertex_path << std::endl;
        }
    }
    if (m_UboSize > 0) m_UboShadow.assign(m_UboSize, 0);
}

Shader::~Shader() {
    Destroy();
}

void Shader::Destroy() {
    if (m_Pipeline == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lock(g_ModelPipelineMutex);
    if (!m_PipelineCacheKey.empty()) {
        auto it = g_ModelPipelineCache.find(m_PipelineCacheKey);
        if (it != g_ModelPipelineCache.end() && it->second.pipeline == m_Pipeline) {
            if (--it->second.refs <= 0) {
                VkDevice dev = VK::Device();
                if (dev != VK_NULL_HANDLE) vkDestroyPipeline(dev, m_Pipeline, nullptr);
                g_ModelPipelineCache.erase(it);
            }
            m_Pipeline = VK_NULL_HANDLE;
            m_PipelineCacheKey.clear();
            return;
        }
    }
    // 未命中缓存（异常路径）：直接销毁
    VkDevice dev = VK::Device();
    if (dev != VK_NULL_HANDLE) vkDestroyPipeline(dev, m_Pipeline, nullptr);
    m_Pipeline = VK_NULL_HANDLE;
    m_PipelineCacheKey.clear();
}

bool Shader::LoadReflection(const string& reflPath) {
    std::ifstream f(reflPath);
    if (!f.is_open()) return false;
    uint32_t size = 0;
    std::unordered_map<string, uint32_t> offsets;
    string line;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        std::istringstream iss(line);
        string key;
        iss >> key;
        if (key == "@size") {
            iss >> size;
            continue;
        }
        uint32_t off = 0;
        string code;
        if (!(iss >> off >> code)) continue;
        offsets.emplace(key, off);
    }
    if (size == 0) return false;
    m_UboSize = size;
    m_Offsets = std::move(offsets);
    return true;
}

void Shader::WriteMember(const string& name, const void* data, size_t bytes) const {
    if (m_UboSize == 0 || m_UboShadow.empty() || !data) return;
    auto it = m_Offsets.find(name);
    if (it == m_Offsets.end()) return;
    const uint64_t off = it->second;
    if (off + bytes > m_UboSize) return;
    memcpy(m_UboShadow.data() + off, data, bytes);
}

void Shader::Use() const {
    VK::SetActiveShader(const_cast<Shader*>(this));
}

void Shader::ApplyCamera(const Camera* camera, float aspect) const {
    if (!camera) return;
    mat4 projection = glm::perspective(
        glm::radians(camera->attribute.zoom),
        aspect,
        camera->frustumPlane.near_plane,
        camera->frustumPlane.far_plane
    );
    SetMat4("projection", projection);
    SetMat4("view", camera->GetViewMat());
}

void Shader::SetViewPos(const vec3& pos) const { SetVec3("viewPos", pos); }
void Shader::SetLightSpaceMat(const mat4& matrix) const { SetMat4("lightSpaceMatrix", matrix); }

void Shader::SetMat4(const string& name, const mat4& mat) const {
    WriteMember(name, &mat[0][0], sizeof(float) * 16);
}
void Shader::SetVec2(const string& name, const vec2& value) const {
    WriteMember(name, &value[0], sizeof(float) * 2);
}
void Shader::SetVec3(const string& name, const vec3& value) const {
    WriteMember(name, &value[0], sizeof(float) * 3);
}
void Shader::SetVec4(const string& name, const vec4& value) const {
    WriteMember(name, &value[0], sizeof(float) * 4);
}
void Shader::SetFloat(const string& name, float value) const {
    WriteMember(name, &value, sizeof(float));
}
void Shader::SetInt(const string& name, int value) const {
    WriteMember(name, &value, sizeof(int));
}
void Shader::SetBool(const string& name, bool value) const {
    const int v = value ? 1 : 0;
    WriteMember(name, &v, sizeof(int));
}
}   // namespace Cubewright
