// include/loaders/material.h
#pragma once
#include "loaders/fwd.h"
#include "loaders/texture.h"
#include "resources/fwd.h"

namespace Cubewright {

class Loaders::Material {
public:
    string Directory;
    void ProcMaterial(aiMesh** mesh, const aiScene** project, TexPtrArray& textures, bool is_aync);
    MaterialPtr CreateMaterial(aiMaterial* aiMat, const TexPtrArray* textures = nullptr);
    // 扫描OBJ引用的MTL，读取注释形式的扩展PBR键（# CW_Xc/Xcr/Xcc/Xccr/Xan/Xanr/Xfur/Tf/Ni）
    static void LoadMtlExtensions(const string& assetPath);

    // 一批异步加载贴图的共享上下文：全部完成后把结果写回output
    struct AsyncTextureBatch {
        TexPtrArray* output = nullptr;
        std::mutex mutex;
        TexPtrArray loadedTextures;
        std::atomic<int> pendingCount{0};
        std::promise<void> completionPromise;
    };

    // 异步贴图加载完成回调（由纹理加载回调触发）
    static void OnTextureLoaded(const std::shared_ptr<AsyncTextureBatch>& batch,
                                const string& path, TexturePtr tex);

private:
    static void LogTextureState(TexturePtr tex, const string& path);
    string BuildTexPath(const char* aiPath) const;
    void WaitForCompletion(const std::shared_ptr<AsyncTextureBatch>& batch);

    template<typename LoaderFunc>
    TexPtrArray LoadTextures(aiMaterial*, aiTextureType, const string&, LoaderFunc);

    // 异步加载入口
    TexPtrArray LoadTex(aiMaterial* mat, aiTextureType type, const string& type_name, bool is_async);
};
}

// 模板实现
#include "loaders/material.inl"
