// src/resources/model_registry.cpp
// 全局模型注册表：登记当前场景的模型、移除模型并统一释放全部模型及其着色器。
#include "pch.h"
#include "resources/model_registry.h"
#include "resources/model.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::ModelRegistry {
namespace {
std::vector<Model*> s_Models;
}

void Add(Model* model) {
    if (model) s_Models.push_back(model);
}

bool Remove(Model* model) {
    auto it = std::find(s_Models.begin(), s_Models.end(), model);
    if (it == s_Models.end()) return false;
    std::iter_swap(it, s_Models.end() - 1);
    s_Models.pop_back();
    return true;
}

const std::vector<Model*>& All() {
    return s_Models;
}

void DeleteAll() {
    if (s_Models.empty()) return;

    if (DEBUG_INFO_LV > 1) std::cout << "\n[DELETER]===========" << std::endl;
    for (Model* model : s_Models) {
        if (!model) continue;
        if (DEBUG_INFO_LV > 0) std::cout << "  删除模型: " << model << " (" << model->GetID() << ")" << std::endl;
        delete model;
    }
    s_Models.clear();
    if (DEBUG_INFO_LV > 1) std::cout << "\n================" << std::endl;
}

void DeleteAllShaders() {
    for (Model* model : s_Models) {
        if (!model || !model->ModelShader) continue;
        delete model->ModelShader;
        model->ModelShader = nullptr;
    }
}

} // namespace Cubewright::ModelRegistry
