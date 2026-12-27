// src/graphics/vulkan/texture.cpp
// 纹理与图像资源：2D RGBA纹理（含mipmap）创建/更新/回读/懒删除，纹理数组与存储/浮点图像的创建、清屏与销毁。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include <cstring>

namespace Cubewright::VK {

// 纹理上传辅助
namespace {
void UploadTextureImage(VkImage img, VkBuffer staging, int w, int h, uint32_t mips, VkImageLayout oldLayout) {
    SubmitImmediate([&](VkCommandBuffer cmd) {
        if (oldLayout != VK_IMAGE_LAYOUT_GENERAL)
            BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1, oldLayout, VK_IMAGE_LAYOUT_GENERAL);
        VkBufferImageCopy reg{};
        reg.bufferOffset = 0;
        reg.bufferRowLength = 0;
        reg.bufferImageHeight = 0;
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.mipLevel = 0;
        reg.imageSubresource.baseArrayLayer = 0;
        reg.imageSubresource.layerCount = 1;
        reg.imageOffset = {0, 0, 0};
        reg.imageExtent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        vkCmdCopyBufferToImage(cmd, staging, img, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        for (uint32_t i = 1; i < mips; ++i) {
            BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            VkImageBlit blit{};
            blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.srcSubresource.mipLevel = i - 1;
            blit.srcSubresource.baseArrayLayer = 0;
            blit.srcSubresource.layerCount = 1;
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {static_cast<int32_t>(std::max(1, w >> static_cast<int>(i - 1))),
                                  static_cast<int32_t>(std::max(1, h >> static_cast<int>(i - 1))), 1};
            blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.dstSubresource.mipLevel = i;
            blit.dstSubresource.baseArrayLayer = 0;
            blit.dstSubresource.layerCount = 1;
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {static_cast<int32_t>(std::max(1, w >> static_cast<int>(i))),
                                  static_cast<int32_t>(std::max(1, h >> static_cast<int>(i))), 1};
            vkCmdBlitImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, img, VK_IMAGE_LAYOUT_GENERAL,
                           1, &blit, VK_FILTER_LINEAR);
        }
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
}

bool BuildTextureObject(TextureObj& t, const uint8_t* rgba, int width, int height, bool mipmaps) {
    uint32_t mips = 1;
    if (mipmaps) {
        int m = std::max(width, height);
        while (m > 1) { m >>= 1; ++mips; }
    }
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), mips, 1,
                     VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     &img, &mem))
        return false;
    VkImageView view = CreateImageView(img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D,
                                       VK_IMAGE_ASPECT_COLOR_BIT, mips, 1);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return false;
    }
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(bytes, st)) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return false;
    }
    memcpy(st.mapped, rgba, bytes);
    UploadTextureImage(img, st.buf, width, height, mips, VK_IMAGE_LAYOUT_UNDEFINED);
    DestroyStaging(st);

    g->viewLayouts[view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    t.img = img;
    t.mem = mem;
    t.view = view;
    t.w = width;
    t.h = height;
    t.mips = mips;
    t.mipmaps = mipmaps;
    t.imguiSet = VK_NULL_HANDLE;
    t.cpu.assign(rgba, rgba + bytes);
    return true;
}
} // namespace

// 2D纹理
TexHandle CreateTextureRGBA(const uint8_t* rgba, int width, int height, bool mipmaps) {
    if (!g || g->device == VK_NULL_HANDLE || !rgba || width <= 0 || height <= 0) return 0;
    TextureObj t;
    if (!BuildTextureObject(t, rgba, width, height, mipmaps)) return 0;
    const TexHandle h = g->nextTex++;
    g->textures.emplace(h, std::move(t));
    return h;
}

void UpdateTextureRGBA(TexHandle h, const uint8_t* rgba, int width, int height) {
    TextureObj* t = FindTex(h);
    if (!t || !rgba || width <= 0 || height <= 0) return;
    if (t->w != width || t->h != height) {
        const bool mipmaps = t->mipmaps;
        DestroyTextureObj(*t);
        // 多贴图集缓存：凡包含该纹理句柄的描述符集都需失效（描述符绑定的是旧VkImageView）
        for (auto it = g->texSetCache.begin(); it != g->texSetCache.end();) {
            if (std::find(it->first.begin(), it->first.end(), h) != it->first.end()) {
                FreePersistentSet(it->second);
                it = g->texSetCache.erase(it);
            } else ++it;
        }
        TextureObj fresh;
        if (!BuildTextureObject(fresh, rgba, width, height, mipmaps)) {
            // 重建失败：尽量恢复旧数据
            *t = std::move(fresh);
            return;
        }
        *t = std::move(fresh);
        return;
    }
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(bytes, st)) return;
    memcpy(st.mapped, rgba, bytes);
    UploadTextureImage(t->img, st.buf, width, height, t->mips, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    DestroyStaging(st);
    t->cpu.assign(rgba, rgba + bytes);
}

void DestroyTexture(TexHandle h) {
    if (!g) return;
    auto it = g->textures.find(h);
    if (it == g->textures.end()) return;
    for (auto ct = g->texSetCache.begin(); ct != g->texSetCache.end();) {
        if (std::find(ct->first.begin(), ct->first.end(), h) != ct->first.end()) {
            FreePersistentSet(ct->second);
            ct = g->texSetCache.erase(ct);
        } else ++ct;
    }
    DestroyTextureObj(it->second);
    g->textures.erase(it);
}

bool GetTextureCPU(TexHandle h, int& width, int& height, std::vector<uint8_t>& rgba) {
    TextureObj* t = FindTex(h);
    if (!t || t->cpu.empty()) return false;
    width = t->w;
    height = t->h;
    rgba = t->cpu;
    return true;
}

bool GetTextureCPUPtr(TexHandle h, const uint8_t** data, int& width, int& height, size_t& bytes) {
    TextureObj* t = FindTex(h);
    if (!t || t->cpu.empty() || !data) return false;
    width = t->w;
    height = t->h;
    bytes = t->cpu.size();
    *data = t->cpu.data();
    return true;
}

void DestroyTextureDeferred(TexHandle h) {
    if (!g || h == 0) return;
    g->pendingTexDeletes.push_back(h);
}

uint64_t GetImGuiTextureId(TexHandle h) {
    if (!g || !g->imguiReady) return 0;
    TextureObj* t = FindTex(h);
    if (!t) return 0;
    if (t->imguiSet == VK_NULL_HANDLE) {
        t->imguiSet = ImGui_ImplVulkan_AddTexture(g->samplerLinearClamp, t->view,
                                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(t->imguiSet));
}

TexHandle WhiteTexture() { return g ? g->whiteTex : 0; }

// 纹理数组
ArrHandle CreateTextureArrayRGBA(const uint8_t* rgba, int width, int height, uint32_t layers) {
    if (!g || g->device == VK_NULL_HANDLE || !rgba || width <= 0 || height <= 0 || layers == 0) return 0;
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, layers,
                     VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &img, &mem))
        return 0;
    VkImageView view = CreateImageView(img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                       VK_IMAGE_ASPECT_COLOR_BIT, 1, layers);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    const size_t layerBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(layerBytes * layers, st)) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    memcpy(st.mapped, rgba, layerBytes * layers);
    SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkBufferImageCopy> regs(layers);
        for (uint32_t i = 0; i < layers; ++i) {
            regs[i] = VkBufferImageCopy{};
            regs[i].bufferOffset = layerBytes * i;
            regs[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            regs[i].imageSubresource.mipLevel = 0;
            regs[i].imageSubresource.baseArrayLayer = i;
            regs[i].imageSubresource.layerCount = 1;
            regs[i].imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        }
        vkCmdCopyBufferToImage(cmd, st.buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, layers, regs.data());
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    DestroyStaging(st);

    ArrayObj a;
    a.img = img;
    a.mem = mem;
    a.view = view;
    a.w = width;
    a.h = height;
    a.layers = layers;
    g->viewLayouts[view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const ArrHandle h = g->nextArr++;
    g->arrays.emplace(h, a);
    return h;
}

ArrHandle CreateTextureArrayBlank(int width, int height, uint32_t layers) {
    if (!g || g->device == VK_NULL_HANDLE || width <= 0 || height <= 0 || layers == 0) return 0;
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, layers,
                     VK_FORMAT_R8G8B8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &img, &mem))
        return 0;
    VkImageView view = CreateImageView(img, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                       VK_IMAGE_ASPECT_COLOR_BIT, 1, layers);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    const bool ok = SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue cv{};
        cv.float32[0] = 1.0f; cv.float32[1] = 1.0f; cv.float32[2] = 1.0f; cv.float32[3] = 1.0f;
        VkImageSubresourceRange range{};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.baseMipLevel = 0;
        range.levelCount = 1;
        range.baseArrayLayer = 0;
        range.layerCount = layers;
        vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    if (!ok) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    ArrayObj a;
    a.img = img;
    a.mem = mem;
    a.view = view;
    a.w = width;
    a.h = height;
    a.layers = layers;
    g->viewLayouts[view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const ArrHandle h = g->nextArr++;
    g->arrays.emplace(h, a);
    return h;
}

void UpdateTextureArrayLayers(ArrHandle h, const uint32_t* layers, const uint8_t* const* data,
                              uint32_t count, int width, int height) {
    if (!g || !layers || !data || count == 0 || width <= 0 || height <= 0) return;
    ArrayObj* a = FindArray(h);
    if (!a || width != a->w || height != a->h) return;
    const size_t layerBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    Staging st;
    if (!CreateStaging(layerBytes * count, st)) return;
    for (uint32_t i = 0; i < count; ++i) {
        if (!data[i] || layers[i] >= a->layers) { DestroyStaging(st); return; }
        memcpy(static_cast<uint8_t*>(st.mapped) + layerBytes * i, data[i], layerBytes);
    }
    SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, a->img, VK_IMAGE_ASPECT_COLOR_BIT, 1, a->layers,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkBufferImageCopy> regs(count);
        for (uint32_t i = 0; i < count; ++i) {
            regs[i] = VkBufferImageCopy{};
            regs[i].bufferOffset = layerBytes * i;
            regs[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            regs[i].imageSubresource.mipLevel = 0;
            regs[i].imageSubresource.baseArrayLayer = layers[i];
            regs[i].imageSubresource.layerCount = 1;
            regs[i].imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        }
        vkCmdCopyBufferToImage(cmd, st.buf, a->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, regs.data());
        BarrierImage(cmd, a->img, VK_IMAGE_ASPECT_COLOR_BIT, 1, a->layers,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    DestroyStaging(st);
    g->viewLayouts[a->view] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void DestroyTextureArray(ArrHandle h) {
    ArrayObj* a = FindArray(h);
    if (!a) return;
    if (g && g->device != VK_NULL_HANDLE) {
        if (a->view) { g->viewLayouts.erase(a->view); vkDestroyImageView(g->device, a->view, nullptr); }
        if (a->img) vkDestroyImage(g->device, a->img, nullptr);
        if (a->mem) vkFreeMemory(g->device, a->mem, nullptr);
    }
    g->arrays.erase(h);
}

VkImageView GetArrayView(ArrHandle h) {
    ArrayObj* a = FindArray(h);
    return a ? a->view : VK_NULL_HANDLE;
}

VkSampler GetArraySampler(ArrHandle h) {
    ArrayObj* a = FindArray(h);
    if (!a) return VK_NULL_HANDLE;
    return g->samplerLinearRepeat;
}

// 存储/浮点图像
ImgHandle CreateStorageImage(int width, int height, VkFormat format) {
    if (!g || g->device == VK_NULL_HANDLE || width <= 0 || height <= 0 ||
        format == VK_FORMAT_UNDEFINED)
        return 0;
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(g->phys, format, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        std::cerr << "[VK] 图像格式不支持 storage image: " << static_cast<int>(format) << std::endl;
        return 0;
    }
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (!CreateImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, 1, format,
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     &img, &mem))
        return 0;
    VkImageView view = CreateImageView(img, format, VK_IMAGE_VIEW_TYPE_2D,
                                       VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
    if (view == VK_NULL_HANDLE) {
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    const bool ok = SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    });
    if (!ok) {
        vkDestroyImageView(g->device, view, nullptr);
        vkDestroyImage(g->device, img, nullptr);
        vkFreeMemory(g->device, mem, nullptr);
        return 0;
    }
    FloatObj f;
    f.img = img;
    f.mem = mem;
    f.view = view;
    f.format = format;
    f.w = width;
    f.h = height;
    g->viewLayouts[view] = VK_IMAGE_LAYOUT_GENERAL;
    const ImgHandle h = g->nextImg++;
    g->floats.emplace(h, f);
    return h;
}

ImgHandle CreateFloatImage(int width, int height) {
    return CreateStorageImage(width, height, VK_FORMAT_R32G32B32A32_SFLOAT);
}

void ClearFloatImage(ImgHandle h, float cr, float cg, float cb, float ca) {
    if (!g) return;
    FloatObj* f = FindFloat(h);
    if (!f || g->device == VK_NULL_HANDLE) return;
    VkClearColorValue cv{};
    cv.float32[0] = cr; cv.float32[1] = cg; cv.float32[2] = cb; cv.float32[3] = ca;
    SubmitImmediate([&](VkCommandBuffer cmd) {
        BarrierImage(cmd, f->img, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        VkImageSubresourceRange range{};
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.baseMipLevel = 0; range.levelCount = 1;
        range.baseArrayLayer = 0; range.layerCount = 1;
        vkCmdClearColorImage(cmd, f->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
    });
}

void DestroyFloatImage(ImgHandle h) {
    if (!g) return;
    auto it = g->floats.find(h);
    if (it == g->floats.end()) return;
    FloatObj& f = it->second;
    if (g->device != VK_NULL_HANDLE) {
        if (f.view) { g->viewLayouts.erase(f.view); vkDestroyImageView(g->device, f.view, nullptr); }
        if (f.img) vkDestroyImage(g->device, f.img, nullptr);
        if (f.mem) vkFreeMemory(g->device, f.mem, nullptr);
    }
    g->floats.erase(it);
}

VkImageView GetFloatView(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->view : VK_NULL_HANDLE;
}

VkImage GetFloatImage(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->img : VK_NULL_HANDLE;
}

VkFormat GetFloatFormat(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->format : VK_FORMAT_UNDEFINED;
}

int GetFloatWidth(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->w : 0;
}

int GetFloatHeight(ImgHandle h) {
    FloatObj* f = FindFloat(h);
    return f ? f->h : 0;
}

} // namespace Cubewright::VK
