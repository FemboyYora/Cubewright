// src/ui/prefab_previews.cpp
// 预制体预览图资源的懒加载与 ImGui 纹理ID缓存（内置几何体/光源 + 自定义模型缩略图）。
#include "pch.h"
#include "ui/prefab_previews.h"
#include "loaders/texture.h"
#include "graphics/vk.h"
#include "utils/defines.h"
#include "resources/model.h"

namespace Cubewright::UI::PrefabPreviews {

namespace {
// 与 AllPresets() 内置顺序一致：0立方体 1球体 2三棱锥 3方向光 4聚光 5点光 6面光
constexpr int kPreviewCount = 7;
const char* const kPreviewFiles[kPreviewCount] = {
    "cube.png", "sphere.png", "tetrahedron.png",
    "dir_light.png", "spot_light.png", "point_light.png", "area_light.png"
};
TexturePtr s_Textures[kPreviewCount];
bool s_Tried[kPreviewCount] = {};
// 自定义模型（及额外图标文件）按绝对路径缓存
std::unordered_map<string, TexturePtr> s_PathTextures;
std::unordered_set<string> s_PathTried;

unsigned long long ToImGuiId(const TexturePtr& tex) {
    if (!tex || tex->State.load() != Texture::LoadState::Ready) return 0;
    return static_cast<unsigned long long>(VK::GetImGuiTextureId(tex->ID.load()));
}

unsigned long long LoadPreviewFile(const string& path) {
    if (path.empty()) return 0;
    std::error_code ec;
    const fs::path norm = fs::weakly_canonical(fs::path(path), ec);
    const string key = ec ? path : norm.generic_string();
    auto it = s_PathTextures.find(key);
    if (it != s_PathTextures.end()) return ToImGuiId(it->second);
    if (s_PathTried.find(key) != s_PathTried.end()) return 0;
    s_PathTried.insert(key);
    std::error_code ec2;
    if (!fs::exists(path, ec2) || ec2) return 0;
    try {
        TexturePtr tex = TL::LoadSync(path, "preview");
        if (tex && tex->State.load() == Texture::LoadState::Ready) {
            s_PathTextures.emplace(key, tex);
            return ToImGuiId(tex);
        }
    } catch (...) {
    }
    return 0;
}

unsigned long long LoadPreview(int index) {
    if (index < 0 || index >= kPreviewCount) return 0;
    if (!s_Tried[index]) {
        s_Tried[index] = true;
        const string path = string(PREFAB_PATH) + "previews/" + kPreviewFiles[index];
        std::error_code ec;
        if (fs::exists(path, ec) && !ec) {
            try {
                TexturePtr tex = TL::LoadSync(path, "preview");
                if (tex && tex->State.load() == Texture::LoadState::Ready) s_Textures[index] = tex;
            } catch (...) {
                s_Textures[index].reset();
            }
        }
    }
    return ToImGuiId(s_Textures[index]);
}

// 自定义模型：优先 json 的 icon_path；缺失时回退模型同目录 preview.png / icon.png
unsigned long long LoadCustomModelPreview(const string& iconPath, const string& modelPath) {
    if (!iconPath.empty()) {
        if (auto id = LoadPreviewFile(iconPath)) return id;
    }
    if (!modelPath.empty()) {
        const fs::path dir = fs::path(modelPath).parent_path();
        if (!dir.empty()) {
            if (auto id = LoadPreviewFile((dir / "preview.png").generic_string())) return id;
            if (auto id = LoadPreviewFile((dir / "icon.png").generic_string())) return id;
        }
    }
    return 0;
}
} // namespace

unsigned long long ImGuiTextureIdForPreset(int presetIndex) {
    const auto& presets = Prefabs::AllPresets();
    if (presetIndex < 0 || presetIndex >= static_cast<int>(presets.size())) return 0;
    const Prefabs::PresetEntry& e = presets[presetIndex];
    switch (e.type) {
        case Prefabs::PresetType::Primitive:
            switch (e.primitive) {
                case Prefabs::PrimitiveKind::Cube: return LoadPreview(0);
                case Prefabs::PrimitiveKind::Sphere: return LoadPreview(1);
                case Prefabs::PrimitiveKind::Tetrahedron: return LoadPreview(2);
            }
            return 0;
        case Prefabs::PresetType::DirLight: return LoadPreview(3);
        case Prefabs::PresetType::SpotLight: return LoadPreview(4);
        case Prefabs::PresetType::PointLight: return LoadPreview(5);
        case Prefabs::PresetType::AreaLight: return LoadPreview(6);
        case Prefabs::PresetType::CustomModel:
            return LoadCustomModelPreview(e.iconPath, e.modelPath);
    }
    return 0;
}

unsigned long long ImGuiTextureIdForInstance(const Prefabs::PlacedInstance& inst) {
    switch (inst.type) {
        case Prefabs::PresetType::Primitive:
            if (inst.presetIndex >= 0 && inst.presetIndex < static_cast<int>(Prefabs::AllPresets().size()))
                return ImGuiTextureIdForPreset(inst.presetIndex);
            return LoadPreview(0);
        case Prefabs::PresetType::DirLight: return LoadPreview(3);
        case Prefabs::PresetType::SpotLight: return LoadPreview(4);
        case Prefabs::PresetType::PointLight: return LoadPreview(5);
        case Prefabs::PresetType::AreaLight: return LoadPreview(6);
        case Prefabs::PresetType::CustomModel: {
            const auto& presets = Prefabs::AllPresets();
            if (inst.presetIndex >= 0 && inst.presetIndex < static_cast<int>(presets.size()) &&
                presets[inst.presetIndex].type == Prefabs::PresetType::CustomModel) {
                if (auto id = ImGuiTextureIdForPreset(inst.presetIndex)) return id;
            }
            // 兜底：从容器的模型对象路径定位目录 preview.png
            if (inst.handle.object) {
                if (auto* model = static_cast<Model*>(inst.handle.object)) {
                    return LoadCustomModelPreview(model->GetIconPath(), model->GetPath());
                }
            }
            return 0;
        }
    }
    return 0;
}

void ResetCache() {
    for (int i = 0; i < kPreviewCount; ++i) {
        s_Textures[i].reset();
        s_Tried[i] = false;
    }
    s_PathTextures.clear();
    s_PathTried.clear();
}

} // namespace Cubewright::UI::PrefabPreviews
