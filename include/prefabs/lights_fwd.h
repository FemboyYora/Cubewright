// include/prefabs/lights_fwd.h
#pragma once

namespace Cubewright::Prefabs {
// 光源预制体
    // 光源数据
    struct DirLight; struct PointLight; struct SpotLight; struct SkyLight; struct AreaLight;
    // 几何体
}

// 别名
using DL = Cubewright::Prefabs::DirLight;
using PL = Cubewright::Prefabs::PointLight;
using SL = Cubewright::Prefabs::SpotLight;
using SkL = Cubewright::Prefabs::SkyLight;
using AL = Cubewright::Prefabs::AreaLight;
