// include/managers/fwd.h
#pragma once

namespace Cubewright::Managers {

// 向前声明
    // 模型管理器
    class ModelMng; class ModelGetter; class uiMng;
    class LightMng; class SceneMng;
}

using ModelMng = Cubewright::Managers::ModelMng;
using SceneMng = Cubewright::Managers::SceneMng;
using LightMng = Cubewright::Managers::LightMng;
using uiMng = Cubewright::Managers::uiMng;
