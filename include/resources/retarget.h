// include/resources/retarget.h
// 通用人形动画重定向与烘焙：把外部动画集（GLB/FBX，源骨架）+ humanoid映射表
// 烘焙成目标骨架节点索引的原生AnimationClip（追加到模型的动画列表），运行时直接复用
// 现有采样/混合/蒙皮管线，无需逐帧重定向。
#pragma once
#include "resources/animation.h"
#include <vector>

namespace Cubewright::Retarget {

// 从指定的动画集清单（JSON）烘焙目标骨架的人形动画。
// manifestPath可以是全局resources/animations/ 下的清单，也可以是场景局部
// resources/scenes/<场景>/animations/ 下的清单；清单内clip/参考剪辑路径相对清单所在目录，
// 映射表优先使用清单同目录/上级目录的humanoid_map.json，其次全局resources/animations/。
// 成功时把烘焙后的剪辑追加到outClips并返回true；目标骨架不匹配或资源缺失/无效时
// 返回false（outClips不被修改）。仅读文件。
bool BuildClipsFromManifest(const Skeleton& target, const std::string& manifestPath,
                            std::vector<AnimationClip>& outClips);

// 兼容旧入口：读取全局resources/animations/kinemiq/locomotion.json。
bool TryBuildLocomotionClips(const Skeleton& target, std::vector<AnimationClip>& outClips);

} // namespace Cubewright::Retarget
