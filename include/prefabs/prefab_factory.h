// include/prefabs/prefab_factory.h
// 运行时预制体工厂：程序化几何体->可用Model；纯色纹理供颜色参数编辑。
#pragma once
#include "prefabs/geometry.h"
#include "resources/model.h"

namespace Cubewright::Prefabs {

// 创建一个1x1纯色纹理（type固定texture_diffuse1），颜色可用Update修改
TexturePtr CreateSolidTexture(const vec3& color, float alpha = 1.0f);
void UpdateSolidTexture(const TexturePtr& tex, const vec3& color, float alpha = 1.0f);

// 几何体预制体材质参数（由PresetParams映射而来，设置到统一Material的全部PBR/高级字段）
struct PrimitiveMaterialParams {
    vec3 baseColor = vec3(1.0f);
    float opacity = 1.0f;
    float metallic = 0.0f;
    float roughness = 0.24f;
    vec3 specular = vec3(0.5f);
    vec3 transmission = vec3(0.0f);
    float ior = 1.5f;
    float clearcoat = 0.0f;
    float clearcoatRoughness = 0.03f;
    float sheen = 0.0f;
    float sheenRoughness = 0.5f;
    float fur = 0.0f;
};

// 从程序化几何体创建一个已就绪的Model，并加入当前场景
// 返回创建的Model指针（失败返回nullptr）
::Cubewright::Model* SpawnPrimitive(
    PrimitiveKind kind,
    const vec3& position,
    const vec3& rotationDeg,
    const vec3& scale,
    const PrimitiveMaterialParams& materialParams,
    const vec3& emission = vec3(0.0f),
    TexturePtr* outSolidTex = nullptr,
    ::Cubewright::Model* shaderSource = nullptr
);

} // namespace Cubewright::Prefabs
