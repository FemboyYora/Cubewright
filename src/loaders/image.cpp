// src/loaders/image.cpp
// 图像加载：使用 stb_image 解码图片为 RGBA 数据，并提供窗口图标专用加载。
#include "pch.h"
#include "loaders/image.h"
#include "loaders/progress_tracker.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb/stb_image.h"

namespace Cubewright {

ImagePtr IL::Load(const string& path) {

    // 更新进度：开始加载图像
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::TEXTURE_IO, 
        path, 0.0f
    );

    auto data = std::make_shared<IL>();

    // stbi_set_flip_vertically_on_load修改的是stb_image全局静态状态，
    // 并行解码时多线程同时写会造成数据竞争。用call_once只在首次设置一次。
    static std::once_flag flipFlag;
    std::call_once(flipFlag, []{ stbi_set_flip_vertically_on_load(false); });

    // 分阶段更新进度
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::TEXTURE_IO, 
        path, 
        0.5f
    );

    // 保留源文件通道数解码：强制req_comp=4会让部分RGB纹理颜色异常发白。
    // stb_image返回的内存需用stbi_image_free释放，不能交给unique_ptr<unsigned char[]>。
    // 这里统一复制到new[]缓冲区；1/2通道灰度图再展开为RGBA，
    // 统一转为4通道/RGBA，同时不影响RGB/RGBA纹理的显示。
    unsigned char* raw = stbi_load(
        path.c_str(),
        &data->width,
        &data->height,
        &data->channels,
        0
    );
    if(!raw) throw std::runtime_error(stbi_failure_reason());

    const size_t pixelCount = static_cast<size_t>(data->width) * data->height;
    const int srcChannels = data->channels;
    const int dstChannels = (srcChannels == 1 || srcChannels == 2) ? 4 : srcChannels;
    auto owned = std::make_unique<unsigned char[]>(pixelCount * dstChannels);

    if (srcChannels == 3 || srcChannels == 4) {
        // RGB/RGBA已与目标通道数一致：整块拷贝，避免百万级逐像素memcpy
        std::memcpy(owned.get(), raw, pixelCount * static_cast<size_t>(srcChannels));
    } else {
        for (size_t i = 0; i < pixelCount; ++i) {
            const unsigned char* src = raw + i * srcChannels;
            unsigned char* dst = owned.get() + i * dstChannels;
            if (srcChannels == 1) {
                dst[0] = dst[1] = dst[2] = src[0];
                dst[3] = 255;
            } else { // 2通道：灰度+alpha
                dst[0] = dst[1] = dst[2] = src[0];
                dst[3] = src[1];
            }
        }
    }

    stbi_image_free(raw);
    data->data = std::move(owned);
    data->channels = dstChannels;
    
    // 更新IO进度完成
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::TEXTURE_IO,
        path, 1.0f
    );
    return data;
}

ImagePtr IL::LoadWindowIcon(const string& path) {
    auto data = std::make_shared<IL>();
    // 图标固定RGBA，req_comp=4；flip已在Load中call_once设为false，这里保持一致
    unsigned char* raw = stbi_load(path.c_str(), &data->width, &data->height, &data->channels, 4);
    if (!raw) return nullptr; // 图标加载失败不应影响窗口创建
    const size_t bytes = static_cast<size_t>(data->width) * data->height * 4;
    auto owned = std::make_unique<unsigned char[]>(bytes);
    std::memcpy(owned.get(), raw, bytes);
    stbi_image_free(raw);
    data->data = std::move(owned);
    data->channels = 4;
    return data;
}
}   // namespace Cubewright
