// include/loaders/material.inl
#pragma once

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;

// Loaders::Material 类中的模板实现

// LoaderFunc 模板
template <typename LoaderFunc>
TexPtrArray Loaders::Material::LoadTextures(aiMaterial* mat, aiTextureType type, const string& type_name, LoaderFunc loader) {
    TexPtrArray textures;
    constexpr bool is_async_during_compi = std::is_invocable_v<LoaderFunc, string, string, TexLoadCallback>;

    // 先收集有效纹理路径：跳过空引用（如 mtl 中空的 map_Ns）。
    // 空路径若进入加载队列会导致无效加载；异步模式下还会让待加载计数无法归零。
    std::vector<string> validPaths;
    const unsigned texCount = mat->GetTextureCount(type);
    validPaths.reserve(texCount);
    for (unsigned i = 0; i < texCount; ++i) {
        aiString str;
        mat->GetTexture(type, i, &str);
        if (str.length == 0) continue;               // 空引用，跳过
        string path = BuildTexPath(str.C_Str());
        if (path.empty()) continue;                  // 解析后仍为空，跳过
        validPaths.push_back(std::move(path));
    }

    if constexpr (is_async_during_compi) { // 异步模式分支
        auto batch = std::make_shared<AsyncTextureBatch>();
        batch->output = &textures;
        // 计数必须基于有效路径数，否则跳过空路径后永远减不到 0 → 等待超时
        batch->pendingCount.store(static_cast<int>(validPaths.size()));
        if (DEBUG_INFO_LV > 1) std::cout << "[TEXTURE] LoadTextures type=" << type_name
            << " 有效待加载数=" << batch->pendingCount.load() << std::endl;

        // 没有该类型纹理时，必须立即兑现 promise，否则 WaitForCompletion 会永久等待
        if (validPaths.empty()) {
            batch->completionPromise.set_value();
            return textures;
        }

        for (auto& path : validPaths) {
            // 显式捕获 path 副本
            loader(path, type_name, [batch, path](TexturePtr tex) {
                Material::OnTextureLoaded(batch, path, tex);
            });
        }

        WaitForCompletion(batch);
    } else { // 同步模式分支
        for (auto& path : validPaths) {
            if (auto tex = loader(path, type_name)) { // 直接获取返回值
                textures.push_back(tex);
            }
        }
    }

    return textures;
}

}   // namespace Cubewright
