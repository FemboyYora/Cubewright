// src/graphics/vulkan/descriptor.cpp
// 描述符集与计算调度：描述符写入辅助、持久描述符集分配/释放、计算管线绑定与调度、推送常量与全局计算屏障。
#include "pch.h"
#include "graphics/vulkan/internal.h"

namespace Cubewright::VK {

// 描述符写入与布局查找
namespace {
VkImageLayout ViewLayout(VkImageView view) {
    if (!g) return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    auto it = g->viewLayouts.find(view);
    return it != g->viewLayouts.end() ? it->second : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}
} // namespace

void WriteSampledImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler) {
    if (!g || set == VK_NULL_HANDLE || view == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo ii{};
    ii.sampler = sampler;
    ii.imageView = view;
    ii.imageLayout = ViewLayout(view);
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

void WriteStorageImage(VkDescriptorSet set, uint32_t binding, VkImageView view) {
    if (!g || set == VK_NULL_HANDLE || view == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo ii{};
    ii.imageView = view;
    ii.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w.pImageInfo = &ii;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

void WriteBufferDesc(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, BufHandle buf) {
    if (!g || set == VK_NULL_HANDLE) return;
    BufferObj* b = FindBuf(buf);
    if (!b) return;
    VkDescriptorBufferInfo bi{};
    bi.buffer = b->buf;
    bi.offset = 0;
    bi.range = b->allocSize;
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = type;
    w.pBufferInfo = &bi;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkUpdateDescriptorSets(g->device, 1, &w, 0, nullptr);
}

VkDescriptorSet AllocSetInternal(VkDescriptorSetLayout layout) {
    if (!g || g->device == VK_NULL_HANDLE || g->persistPool == VK_NULL_HANDLE || layout == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = g->persistPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkResult r = vkAllocateDescriptorSets(g->device, &ai, &set);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkAllocateDescriptorSets 失败: " << r;
        if (r == VK_ERROR_OUT_OF_POOL_MEMORY)
            std::cerr << " (描述符池中该描述符类型配额不足，请检查CreateDescriptorPoolAndSets的poolSize配置)";
        std::cerr << std::endl;
        return VK_NULL_HANDLE;
    }
    return set;
}

VkDescriptorSet GetOrCreateTextureSet(const ModelTextureSet& textures) {
    if (!g) return VK_NULL_HANDLE;
    const std::array<TexHandle, 8> key = {textures.diffuse, textures.specular, textures.normal,
                                          textures.opacity, textures.ambient, textures.reflection,
                                          textures.roughness, textures.emissive};
    auto it = g->texSetCache.find(key);
    if (it != g->texSetCache.end()) return it->second;
    VkDescriptorSet set = AllocSetInternal(g->modelTexLayout);
    if (set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    for (uint32_t b = 0; b < 8; ++b) {
        TextureObj* t = key[b] ? FindTex(key[b]) : nullptr;
        if (!t) t = FindTex(g->whiteTex);
        if (!t) continue;
        WriteSampledImage(set, b, t->view, g->samplerLinearRepeat);
    }
    g->texSetCache.emplace(key, set);
    return set;
}

VkDescriptorSetLayout LayoutByName(const char* name) {
    if (!g || !name) return VK_NULL_HANDLE;
    const std::string n(name);
    if (n == "pt") return g->ptLayout;
    if (n == "denoise") return g->denoiseLayout;
    if (n == "primary") return g->primaryLayout;
    if (n == "hybridocc") return g->hybridOccLayout;
    if (n == "nrdcomp") return g->nrdCompLayout;
    if (n == "exposure") return g->exposureLayout;
    if (n == "bloom") return g->bloomLayout;
    if (n == "postfx") return g->postFxLayout;
    return VK_NULL_HANDLE;
}

// 公共接口
VkDescriptorSet AllocSet(const char* layoutName, bool persistent) {
    (void)persistent;
    if (!g) return VK_NULL_HANDLE;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    return AllocSetInternal(LayoutByName(layoutName));
}

VkDescriptorSet AllocPersistentSetRaw(VkDescriptorSetLayout layout) {
    if (!g) return VK_NULL_HANDLE;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    return AllocSetInternal(layout);
}

void FreePersistentSet(VkDescriptorSet set) {
    if (!g || g->device == VK_NULL_HANDLE || g->persistPool == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    std::lock_guard<std::recursive_mutex> lk(g->descMutex);
    vkFreeDescriptorSets(g->device, g->persistPool, 1, &set);
}

void UpdateSampledImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler) {
    WriteSampledImage(set, binding, view, sampler);
}

void UpdateStorageImage(VkDescriptorSet set, uint32_t binding, VkImageView view) {
    WriteStorageImage(set, binding, view);
}

void UpdateStorageBuffer(VkDescriptorSet set, uint32_t binding, BufHandle buf) {
    WriteBufferDesc(set, binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, buf);
}

void UpdateUniformBuffer(VkDescriptorSet set, uint32_t binding, BufHandle buf) {
    WriteBufferDesc(set, binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, buf);
}

void BindCompute(const ComputePipeline& pipe, VkDescriptorSet set) {
    if (!g || !g->frameActive || pipe.pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    vkCmdBindPipeline(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
    vkCmdBindDescriptorSets(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, 0, 1, &set, 0, nullptr);
}

void DispatchCompute(const ComputePipeline& pipe, VkDescriptorSet set, uint32_t gx, uint32_t gy, uint32_t gz) {
    if (!g || !g->frameActive || pipe.pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    if (gx == 0 || gy == 0 || gz == 0) return;
    vkCmdBindPipeline(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
    vkCmdBindDescriptorSets(g->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(g->cmd, gx, gy, gz);
    // 调度后全局屏障：保证后续采样/调度看到写入结果
    FullBarrier(g->cmd);
}

void ComputeBarrier() {
    if (!g || !g->frameActive) return;
    FullBarrier(g->cmd);
}

void PushConstants(VkPipelineLayout layout, VkShaderStageFlags stages, const void* data, uint32_t size) {
    if (!g || !g->frameActive || layout == VK_NULL_HANDLE || !data || size == 0) return;
    vkCmdPushConstants(g->cmd, layout, stages, 0, size, data);
}

} // namespace Cubewright::VK
