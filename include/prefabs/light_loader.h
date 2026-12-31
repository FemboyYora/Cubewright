// include/prefabs/light_loader.h
// 光源配置加载：把场景存档解析器生成的灯光条目JSON解析为各类光源对象。
#pragma once

namespace Cubewright::Prefabs {

struct LightLoadResult {
    std::vector<DL*> dirLights;
    std::vector<PL*> pointLights;
    std::vector<SL*> spotLights;
    std::vector<SkL*> skyLights;
    std::vector<AL*> areaLights;
};

// 解析JSON数组形式的灯光条目（ProjectArchive已转换为运行时可读的扁平条目）；未知类型打印警告并忽略
LightLoadResult LoadLightsFromJson(const json& config);

} // namespace Cubewright::Prefabs
