// src/prefabs/prefab_factory.cpp
// 运行时预制体工厂：创建程序化几何体/自定义模型的Model，并生成纯色纹理以支持颜色参数编辑。
#include "pch.h"
#include "prefabs/prefab_factory.h"
#include "projects/project_library.h"
#include "resources/texture.h"
#include "resources/material.h"
#include "graphics/vk.h"
#include "utils/defines.h"

namespace Cubewright::Prefabs {

TexturePtr CreateSolidTexture(const vec3& color, float alpha) {
    auto tex = TexturePtr(new Texture());
    tex->Type = "texture_diffuse1";
    tex->Path = "procedural_solid";
    tex->MarkValid(true);
    tex->State.store(Texture::LoadState::Ready);

    auto upload = [tex, color, alpha]() {
        unsigned char px[4] = {
            static_cast<unsigned char>(glm::clamp(color.r, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(glm::clamp(color.g, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(glm::clamp(color.b, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(glm::clamp(alpha,  0.0f, 1.0f) * 255.0f)
        };
        unsigned int id = tex->ID.load();
        if (id == 0) {
            id = VK::CreateTextureRGBA(px, 1, 1, false);
            tex->ID.store(id);
        } else {
            VK::UpdateTextureRGBA(id, px, 1, 1);
        }
        tex->ContentVersion.fetch_add(1, std::memory_order_release);
    };
    if (TaskQueue::IsMainThread()) upload();
    else TaskQueue::AddTasks(upload, true);
    return tex;
}

void UpdateSolidTexture(const TexturePtr& tex, const vec3& color, float alpha) {
    if (!tex) return;
    auto update = [tex, color, alpha]() {
        unsigned char px[4] = {
            static_cast<unsigned char>(glm::clamp(color.r, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(glm::clamp(color.g, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(glm::clamp(color.b, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(glm::clamp(alpha,  0.0f, 1.0f) * 255.0f)
        };
        unsigned int id = tex->ID.load();
        if (id == 0) {
            id = VK::CreateTextureRGBA(px, 1, 1, false);
            tex->ID.store(id);
        } else {
            VK::UpdateTextureRGBA(id, px, 1, 1);
        }
        tex->ContentVersion.fetch_add(1, std::memory_order_release);
    };
    if (TaskQueue::IsMainThread()) update();
    else TaskQueue::AddTasks(update, true);
}

::Cubewright::Model* SpawnPrimitive(
    PrimitiveKind kind, const vec3& position,
    const vec3& rotationDeg, const vec3& scale,
    const PrimitiveMaterialParams& mp, const vec3& emission,
    TexturePtr* outSolidTex, ::Cubewright::Model* shaderSource) {

    auto prim = MakePrimitive(kind, emission);

    auto* model = new ::Cubewright::Model("");
    // Model本身提供服务全部属性访问器，这里直接用model指针
    auto getter = model;

    // 纯色纹理+统一材质：贴图只负责基础色，不透明度/透射等由材质字段统一控制
    TexturePtr tex = CreateSolidTexture(mp.baseColor, 1.0f);
    if (outSolidTex) *outSolidTex = tex;
    auto material = MaterialPtr(new Material());
    material->baseColor = mp.baseColor;
    material->specular = glm::clamp(mp.specular, vec3(0.0f), vec3(1.0f));
    material->emission = emission;
    material->metallic = glm::clamp(mp.metallic, 0.0f, 1.0f);
    material->roughness = glm::clamp(mp.roughness, 0.04f, 1.0f);
    material->opacity = glm::clamp(mp.opacity, 0.0f, 1.0f);
    material->transmission = glm::clamp(mp.transmission, vec3(0.0f), vec3(1.0f));
    material->ior = glm::clamp(mp.ior, 1.0f, 2.5f);
    material->clearcoat = glm::clamp(mp.clearcoat, 0.0f, 1.0f);
    material->clearcoatRoughness = glm::clamp(mp.clearcoatRoughness, 0.01f, 1.0f);
    material->sheen = glm::clamp(mp.sheen, 0.0f, 1.0f);
    material->sheenRoughness = glm::clamp(mp.sheenRoughness, 0.05f, 1.0f);
    material->fur = glm::clamp(mp.fur, 0.0f, 1.0f);

    TexPtrArray textures;
    textures.push_back(tex);
    Mesh mesh(prim.vertices, prim.indices, textures, material);
    getter->GetMeshes().push_back(std::move(mesh));

    // 变换（旋转由角度转弧度）
    const vec3 rotRad = glm::radians(rotationDeg);
    getter->SetTransform(position, rotRad, scale);

    // 属性
    getter->SetID("prim_" + std::to_string(reinterpret_cast<uintptr_t>(model)));
    getter->SetName("primitive");
    getter->SetType("model.primitive");
    model->SetPrefabInstance(true); // 归预制体系统管理，不进入编辑面板模型列表
    // 继承当前场景模型的着色器（白天generic/夜晚night），保证光照风格一致。
    // GetVshPath返回的是完整路径，用Raw版本直接赋值避免重复加前缀。
    if (shaderSource != nullptr &&
        !shaderSource->GetVshPath().empty() && !shaderSource->GetFshPath().empty()) {
        getter->SetShaderPathsRaw(shaderSource->GetVshPath(), shaderSource->GetFshPath());
    } else {
        // SetShaderPaths内部会加VSH_PATH/FSH_PATH前缀，这里传相对路径
        getter->SetShaderPaths("model/generic.slang", "model/generic.slang");
    }
    getter->CreateShader();

    // 包围球+就绪标记
    model->bounds.Calc(getter->GetMeshes());
    getter->SetMeshMarker().store(true);
    getter->SetLoadingMarker().store(false);

    // 加入当前场景
    if (auto* project = Projects::Library().Current()) {
        project->AddModel(model);
    }
    return model;
}

} // namespace Cubewright::Prefabs
