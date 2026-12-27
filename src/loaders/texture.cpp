// src/loaders/texture.cpp
// 纹理加载：异步解码贴图、缓存查询与去重，并在主线程创建/更新GPU纹理资源。
#include "pch.h"
#include "resources/place_holder.h"
#include "resources/texture.h"
#include "loaders/texture.h"
#include "loaders/resource.h"
#include "loaders/progress_tracker.h"
#include "graphics/vk.h"

// 别名
using TLS = Cubewright::Texture::LoadState;

namespace Cubewright {

// 外部变量声明
extern unsigned int DEBUG_INFO_LV;

TexturePtr TL::TryGetCached(const string& path) {
    std::lock_guard lock(s_TextureMutex);
    auto it = s_TexturePool.find(path);
    if (it == s_TexturePool.end()) return nullptr;
    
    auto tex = it->second.lock();
    if (!tex || !tex->m_Valid.load()) return nullptr;
    
    return tex->State.load() == TLS::Ready ? tex : nullptr;
}

// 异步加载纹理
void TL::LoadAsync(const string& path, const string& type, TexLoadCallback cb) {

    // 添加纹理资源到跟踪系统
    ProgressTracker::Get().AddResource(
        ProgressTracker::TEXTURE_IO, 
        path
    );
    ProgressTracker::Get().AddResource(
        ProgressTracker::TEXTURE_GPU, 
        path
    );

    // 优先返回缓存：缓存纹理已是Ready，直接同步回调即可。
    // 若投递到主线程队列，562网格重复纹理时会产生海量任务并使WaitForCompletion空等队列排空（forest场景9秒瓶颈）。
    if (auto cached = TryGetCached(path)) {
        cb(cached);
        return;
    }

    if(DEBUG_INFO_LV > 1) std::cout << "[TEXTURE] 提交异步加载 路径:" << path << " 提交线程:" << std::this_thread::get_id() << std::endl;

    s_ActiveLoads.fetch_add(1);

    auto decode = [=]() mutable {
        try {
            CreateTexAsync(path, type, cb);

        } catch(...) {
             // 纹理创建失败时保留占位符
            auto placeholder = PlaceHolder::Create(path, type);
            placeholder->State.store(TLS::Failed);
            cb(placeholder);

            if(DEBUG_INFO_LV > 0) std::cerr << "[TEXTURE] IO加载失败 路径:" << path << std::endl;
        }
    };

    // 模型解析本身运行在IO线程池中：若再多模型并行加载时把纹理解码任务投回同一个IO队列，
    // 全部IO线程都在等待各自的贴图批次完成时队列将被占满的模型任务堵住（死锁，直到等待超时）。
    // 因此IO线程上的纹理解码直接就地执行（不占用额外IO槽位），非IO线程调用仍投递IO队列；
    // GL创建始终由CreateTexAsync投递主线程队列，线程边界不变。
    if (RL::IsIOThread()) decode();
    else RL::EnqueueIOJob([decode]() mutable { decode(); });
}

// 异步创建纹理
void TL::CreateTexAsync(const string& path, const string& type, TexLoadCallback cb) {
    
    // 确保只添加一次
    static std::mutex add_mutex;
    {
        std::lock_guard lock(add_mutex);
        ProgressTracker::Get().AddResource(
            ProgressTracker::TEXTURE_IO, 
            path
        );
        ProgressTracker::Get().AddResource(
            ProgressTracker::TEXTURE_GPU, 
            path
        );
    }
    
    auto image_data = IL::Load(path); // 返回shared_ptr

    if(DEBUG_INFO_LV > 1) std::cout << "[TEXTURE] 开始IO加载 路径:" << path << " 处理线程:" << std::this_thread::get_id() << std::endl;

    // 更新IO进度
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::TEXTURE_IO, 
        path, 1.0f
    );

    // 将GL操作提交到主线程队列（非阻塞）
    TaskQueue::AddTasks([image_data, path, type, cb]() {

        // 再次检查缓存
        std::lock_guard lock(s_TextureMutex);
        auto existing = s_TexturePool[path].lock();
        if (existing && existing->State == TLS::Ready) {
            {
                std::lock_guard lock(m_PrintMutex);
            
                if (m_PrintedPaths.insert(path).second && DEBUG_INFO_LV > 1) std::cout << "[TEXTURE] 异步复用: " << path << std::endl;
            }
            cb(existing); return;
        }

        // 更新GPU进度
        ProgressTracker::Get().UpdateProgress(
            ProgressTracker::TEXTURE_GPU, 
            path, 0.5f
        );

        // 创建纹理。任何失败都必须仍然回调cb，否则OnTexLoaded的
        // pendingCount不会归零，等待方会卡满20秒超时（森林夜晚卡死根因）。
        TexturePtr tex;
        try {
            tex = CreateFromData(image_data, path, type);
        } catch (const std::exception& e) {
            if (DEBUG_INFO_LV > 0) std::cerr << "[TEXTURE] GL 创建失败，使用失败态纹理: " << path
                << " - " << e.what() << std::endl;

            // 直接创建失败态纹理并回调，保证pendingCount归零不卡死。
            auto failedTex = TexturePtr(new Texture());
            failedTex->Path = path;
            failedTex->Type = type;
            failedTex->State.store(TLS::Failed);
            cb(failedTex);
            return;
        }

        if(DEBUG_INFO_LV > 0) std::cout << "[TEXTURE] 完成加载回调 路径:" << path << " 状态:" << static_cast<int>(tex->State.load()) << std::endl;

        if (existing) {
            // 转移Vulkan纹理句柄到占位符（清空临时对象句柄，避免析构时重复销毁）
            existing->ID.store(tex->ID.exchange(0));
            existing->State.store(TLS::Ready);
            cb(existing);
        } else {
            s_TexturePool[path] = tex;
            cb(tex);
        }

        // 完成GPU进度
        ProgressTracker::Get().FinishResource(
            ProgressTracker::TEXTURE_GPU, 
            path
        );

    }, true);
}

// 同步加载纹理
TexturePtr TL::LoadSync(const string& path, const string& type) {

    // 第一层带锁缓存检查
    while(true) {
        std::lock_guard lock(s_TextureMutex);

        // 在纹理池中查找指定路径path对应的条目,并返回一个迭代器给it
        auto it = s_TexturePool.find(path);

        // 若返回的迭代器(即it)存在的话,就不break
        if (it == s_TexturePool.end()) break;

        // 尝试查找哈希表中存储的weak_ptr<Texture>,然后试图升级为shared_ptr
        auto tex = it->second.lock();
        // 纹理已无人持有（如主菜单刷新时旧列表被清空）：移除过期缓存项并重新从磁盘加载，
        // 否则会误返回空指针，导致所有场景卡片退化成占位图
        if (tex == nullptr) {
            s_TexturePool.erase(it);
            break;
        }

        // 如果tex不是nullptr那么将尝试执行复用操作
        {
            std::lock_guard lock(m_PrintMutex);
            if (m_PrintedPaths.insert(path).second && DEBUG_INFO_LV > 1) std::cout << "[TEXTURE]  正在检查路径: " << path << std::endl;
        }

        // 等待异步加载完成（包括占位符转换）
        while (tex->State == TLS::Loading || tex->State == TLS::Placeholder) std::this_thread::sleep_for(millisec(1));

        if (tex->State != TLS::Ready) break;

        // 如果首次插入成功执行复用
        {
            std::lock_guard lock(m_PrintMutex);

            if (m_PrintedPaths.insert(path).second && DEBUG_INFO_LV > 1) std::cout << "[TEXTURE] 同步复用: " << path << std::endl;
        }
        return tex;
    }

    // 同步加载流程
    try {
        // 加载图像数据
        auto image_data = Image::Load(path);
        
        // 在主线程执行Vulkan资源创建
        TexturePtr tex;
        if(TaskQueue::IsMainThread()) {
            tex = CreateFromData(image_data, path, type);
        } else {
            tex = TaskQueue::PushTaskSync([&]{
                return CreateFromData(image_data, path, type);
            });
        }

        // 更新状态
        std::lock_guard lock(s_TextureMutex);
        s_TexturePool[path] = tex; tex->State.store(TLS::Ready);
        // 添加状态验证
        if (tex->State != TLS::Ready) throw std::runtime_error("纹理最终状态异常: " + path);
        return tex;
    }
    catch(const std::exception& e) {
        // 失败处理
        if(DEBUG_INFO_LV > 0) std::cerr << "[TEXTURE]  加载失败 " << path << ": " << e.what() << std::endl;
        // 创建占位符
        auto placeholder = PlaceHolder::Create(path, type);
        placeholder->State.store(TLS::Failed);

        std::lock_guard lock(s_TextureMutex);

        // 加入缓存池
        s_TexturePool[path] = placeholder;
        
        return placeholder;
    }
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize("O2")
#endif
TexturePtr TL::CreateFromData(ImagePtr data, const string& path, const string& type) {
    // 数据贴图（法线/粗糙度/透明度/环境遮蔽）不是颜色，保留线性字节值
    const bool linearData = (type == "texture_normal" || type == "texture_roughness" ||
                             type == "texture_opacity" || type == "texture_ambient");
    // 确保在主线程创建
    if(!TaskQueue::IsMainThread()) throw std::runtime_error("[TEXTURE] Vulkan纹理资源必须在主线程创建!");
    // 参数验证
    if(!data || !data->data) if(DEBUG_INFO_LV > 0) throw std::runtime_error("[TEXTURE] 无效的纹理数据: " + path);

try {
    // 更新进度：开始GPU上传
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::TEXTURE_GPU, 
        path, 
        0.3f
    );

    // 记录创建过程
    if(DEBUG_INFO_LV > 1) std::cout << "[TEXTURE] 开始创建GL纹理 路径:" << path << " 尺寸:" << data->width << "x" << data->height << std::endl;

    auto tex = TexturePtr(new Texture());
    tex->Path = path;
    tex->Type = type;
    tex->LinearData = linearData;

    // 转换为RGBA8并上传到Vulkan纹理（含完整mip链）
    const int width = data->width;
    const int height = data->height;
    if (width <= 0 || height <= 0 || !data->data) {
        throw std::runtime_error("[TEXTURE] 无效的图像数据: " + path);
    }
    const int channels = data->channels;
    if (channels < 1 || channels > 4) {
        throw std::runtime_error("[TEXTURE] 不支持的通道数: " + std::to_string(channels));
    }
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    const uint8_t* src = reinterpret_cast<const uint8_t*>(data->data.get());
    std::vector<uint8_t> rgba;
    const uint8_t* uploadPtr = src;
    if (channels != 4) {
        // 4通道直接上传、零拷贝；其余通道转为RGBA（紧致指针循环，减少大贴图主线程卡顿）
        rgba.resize(pixelCount * 4);
        uint8_t* dst = rgba.data();
        if (channels == 3) {
            for (size_t i = 0; i < pixelCount; ++i, src += 3, dst += 4) {
                dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 255;
            }
        } else if (channels == 2) {
            for (size_t i = 0; i < pixelCount; ++i, src += 2, dst += 4) {
                dst[0] = dst[1] = dst[2] = src[0]; dst[3] = src[1];
            }
        } else { // channels == 1
            for (size_t i = 0; i < pixelCount; ++i, ++src, dst += 4) {
                dst[0] = dst[1] = dst[2] = src[0]; dst[3] = 255;
            }
        }
        uploadPtr = rgba.data();
    }

    // 更新进度：GPU上传完成50%
    ProgressTracker::Get().UpdateProgress(
        ProgressTracker::TEXTURE_GPU, 
        path,
        0.7f
    );

    const unsigned int handle = VK::CreateTextureRGBA(uploadPtr, width, height, true);
    if (handle == 0) {
        throw std::runtime_error("[TEXTURE] Vulkan纹理创建失败: " + path);
    }
    tex->ID.store(handle);

    // 更新进度：GPU上传完成
    ProgressTracker::Get().FinishResource(
        ProgressTracker::TEXTURE_GPU, 
        path
    );

    // 注意：不要在此处锁s_TextureMutex或写s_TexturePool。
    // 所有调用方（异步GL任务、LoadSync）调用本函数时可能已持有该锁，
    // 再次加锁会对同一非递归mutex自锁造成死锁。
    // 缓存池的写入由各调用方负责。
    tex->State.store(TLS::Ready);

    return tex;

} catch(const std::exception& e) {
    // 标记为完成（即使失败）
    ProgressTracker::Get().FinishResource(
        ProgressTracker::TEXTURE_GPU, 
        path
    );

    if(DEBUG_INFO_LV > 0) std::cerr << "[TEXTURE] 创建失败: " << path << " 原因: " << e.what() << " 通道数: " << (data ? std::to_string(data->channels) : "N/A") << std::endl;
    throw;
}}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

string TL::GetStatePrint(TexturePtr tex) {
    string name;

    if (tex->State == LoadState::Uninited) return "LoadState: Uninited";
    if (tex->State == LoadState::Placeholder) return "LoadState: PlaceHolder";
    if (tex->State == LoadState::Loading) return "LoadState: Loading";
    if (tex->State == LoadState::Init) return "LoadState: Init";
    if (tex->State == LoadState::Ready) return "LoadState: Ready";
    if (tex->State == LoadState::Failed) return "LoadState: Failed";
    return "LoadState: ??";
}
void TL::ClearCache() {
    std::lock_guard lock(s_TextureMutex);
    
    // 清除所有弱引用
    s_TexturePool.clear();
    
    // 重置打印记录
    m_PrintedPaths.clear();
    
    // 重置加载计数器
    s_ActiveLoads = 0;
}
}   // namespace Cubewright
