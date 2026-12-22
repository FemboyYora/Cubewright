// include/prefabs/light_loader.h
// 光源配置加载：把场景 prefabs 中 type=light 的 JSON 配置解析为各类光源对象。
#pragma once

namespace Cubewright::Prefabs {

struct LightLoadResult {
    std::vector<DL*> dirLights;
    std::vector<PL*> pointLights;
    std::vector<SL*> spotLights;
    std::vector<SkL*> skyLights;
};

// 从 JSON 数组配置加载全部光源；未知类型会打印警告并忽略
LightLoadResult LoadLightsFromConfig(const string& configPath);

} // namespace Cubewright::Prefabs
