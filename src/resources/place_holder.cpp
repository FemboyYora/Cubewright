// src/resources/place_holder.cpp
// 占位贴图生成：为缺失或加载中的资源创建棋盘格临时纹理并上传 GPU。
#include "pch.h"
#include "resources/place_holder.h"
#include "graphics/vk.h"

namespace Cubewright {

namespace {
    // 生成RGBA8棋盘纹理数据
    std::array<unsigned char, 32 * 32 * 4> GenerateCheckerboardData() {
        std::array<unsigned char, 32 * 32 * 4> data{};
        const unsigned char light[3] = {0xF0, 0xF0, 0xF0};  // 浅色(浅灰)
        const unsigned char dark[3] = {0x40, 0x40, 0x40};   // 深色(深灰)
        const int cellSize = 4;  // 每个棋格子的大小(像素)

        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 32; x++) {
                int cellX = x / cellSize;
                int cellY = y / cellSize;
                bool isLight = (cellX + cellY) % 2 == 0;

                int index = (y * 32 + x) * 4;
                const unsigned char* color = isLight ? light : dark;

                data[index]     = color[0];
                data[index + 1] = color[1];
                data[index + 2] = color[2];
                data[index + 3] = 255;
            }
        }
        return data;
    }
}

TexturePtr PlaceHolder::Create(const string& path, const string& type) {
    auto placeholder = TexturePtr(new Texture());
    placeholder->Path = path;
    placeholder->Type = type;
    placeholder->State.store(LoadState::Placeholder);

    // Vulkan资源只能在主线程创建：主线程直接执行，工作线程投递到主线程队列（非阻塞）
    auto createGPU = [placeholder]() {
        auto data = GenerateCheckerboardData();
        unsigned int handle = VK::CreateTextureRGBA(data.data(), 32, 32, true);
        placeholder->ID.store(handle);
        placeholder->MarkValid(handle != 0);
        placeholder->State.store(handle != 0 ? LoadState::Ready : LoadState::Failed);
    };

    if (TaskQueue::IsMainThread()) {
        createGPU();
    } else {
        // 工作线程：投递后立即返回（状态保持Placeholder，等待线程会轮询到Ready）
        TaskQueue::AddTasks(createGPU, true);
    }

    std::lock_guard lock(s_TextureMutex);
    s_TexturePool[path] = placeholder;
    return placeholder;
}
} // namespace Cubewright
