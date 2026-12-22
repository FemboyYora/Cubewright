// src/graphics/vulkan/memory.cpp
// Vulkan 低层资源辅助：内存类型分配、图像/视图创建、暂存缓冲与主机可见映射，以及资源表查找/销毁和延迟纹理释放。
#include "pch.h"
#include "graphics/vulkan/internal.h"

namespace Cubewright::VK {

// 内存类型查找
namespace {
uint32_t FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) {
    for (uint32_t i = 0; i < g->memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) &&
            (g->memProps.memoryTypes[i].propertyFlags & props) == props)
            return i;
    }
    return UINT32_MAX;
}
} // namespace

// 基础内存与图像
void FlushPendingTextureDeletes() {
    if (!g || g->pendingTexDeletes.empty()) return;
    std::vector<TexHandle> pending;
    pending.swap(g->pendingTexDeletes);
    for (TexHandle h : pending) DestroyTexture(h);
}

bool AllocMem(const VkMemoryRequirements& req, VkMemoryPropertyFlags props, VkDeviceMemory* out) {
    uint32_t idx = FindMemoryType(req.memoryTypeBits, props);
    if (idx == UINT32_MAX) {
        std::cerr << "[VK] 找不到匹配的内存类型" << std::endl;
        return false;
    }
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = idx;
    VkResult r = vkAllocateMemory(g->device, &ai, nullptr, out);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkAllocateMemory 失败: " << r << std::endl;
        return false;
    }
    return true;
}

bool CreateImage(uint32_t w, uint32_t h, uint32_t mips, uint32_t layers, VkFormat fmt,
                 VkImageUsageFlags usage, VkImage* outImg, VkDeviceMemory* outMem) {
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = mips;
    ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(g->device, &ci, nullptr, &img) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateImage 失败" << std::endl;
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(g->device, img, &req);
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!AllocMem(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mem)) {
        vkDestroyImage(g->device, img, nullptr);
        return false;
    }
    if (vkBindImageMemory(g->device, img, mem, 0) != VK_SUCCESS) {
        vkFreeMemory(g->device, mem, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        return false;
    }
    *outImg = img;
    *outMem = mem;
    return true;
}

VkImageView CreateImageView(VkImage img, VkFormat fmt, VkImageViewType type,
                            VkImageAspectFlags aspect, uint32_t mips, uint32_t layers) {
    VkImageViewCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ci.image = img;
    ci.viewType = type;
    ci.format = fmt;
    ci.subresourceRange.aspectMask = aspect;
    ci.subresourceRange.baseMipLevel = 0;
    ci.subresourceRange.levelCount = mips;
    ci.subresourceRange.baseArrayLayer = 0;
    ci.subresourceRange.layerCount = layers;
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(g->device, &ci, nullptr, &view) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateImageView 失败" << std::endl;
        return VK_NULL_HANDLE;
    }
    return view;
}

bool CreateStaging(size_t bytes, Staging& s) {
    if (bytes == 0) bytes = 16;
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g->device, &bci, nullptr, &s.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g->device, s.buf, &req);
    if (!AllocMem(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &s.mem)) {
        vkDestroyBuffer(g->device, s.buf, nullptr);
        s.buf = VK_NULL_HANDLE;
        return false;
    }
    if (vkBindBufferMemory(g->device, s.buf, s.mem, 0) != VK_SUCCESS) {
        vkFreeMemory(g->device, s.mem, nullptr);
        vkDestroyBuffer(g->device, s.buf, nullptr);
        s.mem = VK_NULL_HANDLE;
        s.buf = VK_NULL_HANDLE;
        return false;
    }
    if (vkMapMemory(g->device, s.mem, 0, VK_WHOLE_SIZE, 0, &s.mapped) != VK_SUCCESS) {
        vkFreeMemory(g->device, s.mem, nullptr);
        vkDestroyBuffer(g->device, s.buf, nullptr);
        s.mem = VK_NULL_HANDLE;
        s.buf = VK_NULL_HANDLE;
        s.mapped = nullptr;
        return false;
    }
    s.size = bytes;
    return true;
}

void DestroyStaging(Staging& s) {
    if (!g || g->device == VK_NULL_HANDLE) return;
    if (s.mapped) vkUnmapMemory(g->device, s.mem);
    if (s.buf) vkDestroyBuffer(g->device, s.buf, nullptr);
    if (s.mem) vkFreeMemory(g->device, s.mem, nullptr);
    s = Staging{};
}

BufferObj* FindBuf(BufHandle h) {
    if (!g) return nullptr;
    auto it = g->buffers.find(h);
    return it == g->buffers.end() ? nullptr : &it->second;
}

TextureObj* FindTex(TexHandle h) {
    if (!g) return nullptr;
    auto it = g->textures.find(h);
    return it == g->textures.end() ? nullptr : &it->second;
}

FloatObj* FindFloat(ImgHandle h) {
    if (!g) return nullptr;
    auto it = g->floats.find(h);
    return it == g->floats.end() ? nullptr : &it->second;
}

ArrayObj* FindArray(ArrHandle h) {
    if (!g) return nullptr;
    auto it = g->arrays.find(h);
    return it == g->arrays.end() ? nullptr : &it->second;
}

void DestroyBufferObj(BufferObj& b) {
    if (!g || g->device == VK_NULL_HANDLE) return;
    if (b.mapped && b.mem) vkUnmapMemory(g->device, b.mem);
    if (b.buf) vkDestroyBuffer(g->device, b.buf, nullptr);
    if (b.mem) vkFreeMemory(g->device, b.mem, nullptr);
    b = BufferObj{};
}

void DestroyTextureObj(TextureObj& t) {
    if (!g || g->device == VK_NULL_HANDLE) return;
    if (t.imguiSet != VK_NULL_HANDLE) {
        if (g->imguiReady) ImGui_ImplVulkan_RemoveTexture(t.imguiSet);
        t.imguiSet = VK_NULL_HANDLE;
    }
    if (t.view != VK_NULL_HANDLE) {
        g->viewLayouts.erase(t.view);
        vkDestroyImageView(g->device, t.view, nullptr);
        t.view = VK_NULL_HANDLE;
    }
    if (t.img != VK_NULL_HANDLE) {
        vkDestroyImage(g->device, t.img, nullptr);
        t.img = VK_NULL_HANDLE;
    }
    if (t.mem != VK_NULL_HANDLE) {
        vkFreeMemory(g->device, t.mem, nullptr);
        t.mem = VK_NULL_HANDLE;
    }
}

void DestroyTarget(RenderTarget& t) {
    if (!g || g->device == VK_NULL_HANDLE) { t = RenderTarget{}; return; }
    if (t.colorView) vkDestroyImageView(g->device, t.colorView, nullptr);
    if (t.color) vkDestroyImage(g->device, t.color, nullptr);
    if (t.colorMem) vkFreeMemory(g->device, t.colorMem, nullptr);
    if (t.depthView) vkDestroyImageView(g->device, t.depthView, nullptr);
    if (t.depth) vkDestroyImage(g->device, t.depth, nullptr);
    if (t.depthMem) vkFreeMemory(g->device, t.depthMem, nullptr);
    t = RenderTarget{};
}

} // namespace Cubewright::VK
