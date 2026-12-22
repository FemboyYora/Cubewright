// src/resources/texture.cpp
// 纹理资源对象的基础实现：生命周期管理、有效性/加载状态维护与延迟释放 GPU 纹理。
#include "pch.h"
#include "resources/texture.h"
#include "graphics/vk.h"

namespace Cubewright {

Texture::Texture()
    : ID(0),
      m_Valid(true),
      State(LoadState::Init),
      m_RetryCount(0) {}

Texture::~Texture() {
    // 在主线程释放Vulkan纹理；工作线程析构时投递任务（先等待GPU空闲，避免销毁仍在使用的资源）
    unsigned int id = ID.exchange(0);
    if (id == 0) return;

    // 不在析构时阻塞等待GPU：登记到后端延迟队列，下一帧帧首（上一帧围栏已等待）统一释放。
    // 场景清理/退出路径会先WaitIdle再释放模型，登记的纹理由后端在后续BeginFrame/Shutdown清理。
    auto destroyTex = [id]() { VK::DestroyTextureDeferred(id); };
    if (TaskQueue::IsMainThread()) {
        destroyTex();
    } else {
        // 捕获id而非this，避免悬空指针
        TaskQueue::AddTasks(destroyTex, false);
    }
}

void Texture::Bind(unsigned int slot) const {
    // Vulkan下纹理通过描述符集合绑定（VK::RecordModelDraw），此处保留空实现兼容旧调用
    (void)slot;
}

void Texture::MarkValid(bool valid) {
    m_Valid.store(valid, std::memory_order_release);
    if (!valid) State.store(LoadState::Failed);
}

}   // namespace Cubewright
