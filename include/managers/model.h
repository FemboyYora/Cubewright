// include/managers/model.h
#pragma once
#include "resources/model.h"
#include "prefabs/lights.h"

namespace Cubewright::Managers {

class ModelMng {
public:
    static ModelMng* CreateInst();
    static void RemoveInst(ModelMng** ptr);
    void RmvAllModels();
    void RmvAllShaders();

};
}   // namespace Cubewright::Managers

// 全局别名
using ModelMng = Cubewright::Managers::ModelMng;
