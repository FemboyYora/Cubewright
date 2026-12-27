// include/resources/texture.h
#pragma once
#include "resources/fwd.h"

namespace Cubewright {

class Texture {
public:
    explicit Texture();

    enum class LoadState {
        Init,           // 初始化
        Uninited,  // 初始状态
        Placeholder,    // 使用占位纹理
        Loading,        // 正在异步加载
        Ready,          // 加载完成可用
        Failed          // 最终加载失败
    };

    ~Texture();
    // 禁用构造函数拷贝
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    // 立即绑定纹理到指定纹理单元
    void Bind(unsigned int slot) const;
    void MarkValid(bool valid);


    std::atomic<bool> m_Valid = true;     // 有效性标志（原子）
    std::atomic<int> m_RetryCount = 0;    // 当前重试次数
    string Type;                          //纹理类型（diffuse/normal等）
    std::atomic<unsigned int> ID = 0;     // Vulkan纹理句柄（VK::TexHandle）
    // 纹理像素内容版本号：CPU侧更新像素数据（如预制体纯色贴图改色）时自增，
    // 供路径追踪纹理数组重建判定/动态场景快照签名失效检测
    std::atomic<unsigned int> ContentVersion = 0;
    //加载任务数
    std::atomic<LoadState> State{LoadState::Uninited}; // 当前状态
    string Path;    // 原始文件路径
    bool LinearData = false; // 非颜色数据（法线/粗糙度/透明度/环境遮蔽/凹凸高度）：上传纹理数组时不做sRGB→线性转换

}; }    // namespace Cubewright

// 关于LoadState结构体的枚举参数声明
#include "resources/texture.inl"
