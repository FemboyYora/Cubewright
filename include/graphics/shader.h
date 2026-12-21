// include/graphics/shader.h
// Vulkan模型着色器封装：
//   -由Slang路径映射到预编译的SPIR-V（resources/shaders/spv/...）并创建模型图形管线；
//   -读取编译期生成的反射表（*.refl）按名字写入CPU侧常量阴影缓冲；
//   -绘制时由VK::RecordModelDraw把当前阴影缓冲快照写入每帧Arena（动态UBO）。
#pragma once

#include "graphics/vk.h"
#include <string>
#include <unordered_map>
#include <vector>

namespace Cubewright {
class Camera;

class Shader {
public:
    Shader(
        const string& vertex_path = "",
        const string& fragment_path = "",
        const string& geometry_path = "",
        const string& compute_path = ""
    );
    ~Shader();

    // 激活该着色器（后续网格绘制使用其管线与常量数据）
    void Use() const;

    bool IsValid() const { return m_Pipeline != VK_NULL_HANDLE; }
    VkPipeline GetPipeline() const { return m_Pipeline; }
    uint32_t GetUboSize() const { return m_UboSize; }
    const void* GetUboData() const { return m_UboShadow.empty() ? nullptr : m_UboShadow.data(); }

    // Setters（按反射名字写入常量阴影缓冲）
    void ApplyCamera(const Camera* camera, float aspect) const;
    void SetMat4(const string& name, const mat4& mat) const;
    void SetVec2(const string& name, const vec2& value) const;
    void SetVec3(const string& name, const vec3& value) const;
    void SetVec4(const string& name, const vec4& value) const;
    void SetFloat(const string& name, float value) const;
    void SetInt(const string& name, int value) const;
    void SetBool(const string& name, bool value) const;
    void SetViewPos(const vec3& pos) const;
    void SetLightSpaceMat(const mat4& matrix) const;

    VkPipeline GetID() const { return m_Pipeline; }

private:
    void Destroy();
    bool LoadReflection(const string& reflPath);
    void WriteMember(const string& name, const void* data, size_t bytes) const;

    VkPipeline m_Pipeline = VK_NULL_HANDLE;
    string m_PipelineCacheKey; // 管线缓存键（相同SPIR-V的多个Shader共享同一VkPipeline）
    uint32_t m_UboSize = 0;
    mutable std::vector<uint8_t> m_UboShadow;
    std::unordered_map<string, uint32_t> m_Offsets;
};
}
