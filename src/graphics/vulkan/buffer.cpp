// src/graphics/vulkan/buffer.cpp
// 缓冲对象：主机可见一致性内存缓冲的创建（存储/统一/顶点/索引）、更新、回读、查询与销毁。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include <cstring>

namespace Cubewright::VK {

// 缓冲创建
namespace {
static BufHandle CreateBufInternal(VkBufferUsageFlags usage, const void* data, size_t bytes) {
    if (!g || g->device == VK_NULL_HANDLE) return 0;
    const size_t allocSize = bytes < 16 ? 16 : bytes;
    BufferObj obj;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = allocSize;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g->device, &bci, nullptr, &obj.buf) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateBuffer 失败" << std::endl;
        return 0;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g->device, obj.buf, &req);
    if (!AllocMem(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &obj.mem)) {
        vkDestroyBuffer(g->device, obj.buf, nullptr);
        return 0;
    }
    if (vkBindBufferMemory(g->device, obj.buf, obj.mem, 0) != VK_SUCCESS ||
        vkMapMemory(g->device, obj.mem, 0, VK_WHOLE_SIZE, 0, &obj.mapped) != VK_SUCCESS) {
        if (obj.mapped) vkUnmapMemory(g->device, obj.mem);
        vkDestroyBuffer(g->device, obj.buf, nullptr);
        vkFreeMemory(g->device, obj.mem, nullptr);
        return 0;
    }
    obj.size = bytes;
    obj.allocSize = allocSize;
    if (obj.mapped) {
        if (data && bytes) memcpy(obj.mapped, data, bytes);
        else memset(obj.mapped, 0, allocSize);
    }
    const BufHandle h = g->nextBuf++;
    g->buffers.emplace(h, obj);
    return h;
}
} // namespace

// 公共接口
BufHandle CreateStorageBuffer(const void* data, size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, data, bytes);
}
BufHandle CreateUniformBuffer(size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, nullptr, bytes);
}
BufHandle CreateVertexBuffer(const void* data, size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, data, bytes);
}
BufHandle CreateIndexBuffer(const void* data, size_t bytes) {
    return CreateBufInternal(VK_BUFFER_USAGE_INDEX_BUFFER_BIT, data, bytes);
}

void UpdateBuffer(BufHandle h, const void* data, size_t bytes) {
    BufferObj* b = FindBuf(h);
    if (!b || !b->mapped || !data) return;
    const size_t n = bytes < b->size ? bytes : b->size;
    memcpy(b->mapped, data, n);
}

bool ReadBuffer(BufHandle h, void* out, size_t bytes) {
    BufferObj* b = FindBuf(h);
    if (!b || !b->mapped || !out || bytes == 0) return false;
    const size_t n = bytes < b->size ? bytes : b->size;
    memcpy(out, b->mapped, n);
    return true;
}

void DestroyBuffer(BufHandle h) {
    BufferObj* b = FindBuf(h);
    if (!b) return;
    DestroyBufferObj(*b);
    g->buffers.erase(h);
}

VkBuffer GetBuffer(BufHandle h) {
    BufferObj* b = FindBuf(h);
    return b ? b->buf : VK_NULL_HANDLE;
}

size_t GetBufferSize(BufHandle h) {
    BufferObj* b = FindBuf(h);
    return b ? b->size : 0;
}

} // namespace Cubewright::VK
