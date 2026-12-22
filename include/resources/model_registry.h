// include/resources/model_registry.h
// 当前场景模型列表的唯一持有者：登记、移除与统一释放模型。
#pragma once

namespace Cubewright {
class Model;
}

namespace Cubewright::ModelRegistry {

// 登记一个属于当前场景的模型（忽略空指针）
void Add(Model* model);

// 从列表移除（不负责 delete）；返回是否确实移除了该项
bool Remove(Model* model);

// 删除列表中的所有模型并清空
void DeleteAll();

// 删除所有模型的着色器（保留模型对象）
void DeleteAllShaders();

// 只读访问当前模型列表
const std::vector<Model*>& All();

} // namespace Cubewright::ModelRegistry
