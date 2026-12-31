// src/gameplay/player_controller.cpp
// 玩家角色控制器实现：切换玩家模式、角色移动/朝向、Idle/Walk/Run动画切换、第一/第三人称相机跟随。
#include "pch.h"
#include "gameplay/player_controller.h"
#include "gameplay/world_collision.h"
#include "core/camera.h"
#include "core/inputs.h"
#include "core/window.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "ui/edit/model_table.h"
#include "ui/screens/loading.h"
#include "graphics/bound_sphere.h"
#include "scripting/script_system.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::Gameplay {

namespace {

struct State {
    bool active = false;
    bool firstPerson = false;
    bool f5WasDown = false;
    bool vWasDown = false;
    Model* model = nullptr;
    // 跳跃：0=地面1=起跳(JumpStart) 2=滞空(JumpAir) 3=落地(JumpLand)
    int jumpPhase = 0;
    float jumpPhaseTime = 0.0f;
    float jumpPhaseDuration = 0.0f;
    float verticalVelocity = 0.0f;
    float groundY = 0.0f;
    bool grounded = true;
    bool spaceWasDown = false;
    // 场景静态模型三角网格碰撞（Lumen-Museum等由C++控制器驱动的场景防穿模）
    WorldCollision collision;
    bool useCollision = false;
    // 进入玩家模式前保存的编辑器面板状态，退出时恢复
    bool savedEdit = false;
    bool savedPreset = false;
    bool savedDebug = false;
};

State s;

constexpr float kTurnSpeed = 12.0f;      // 角色转向速度（弧度/秒）

float ClipDuration(const Model* model, const char* name) {
    if (!model) return 0.0f;
    const int idx = model->FindAnimation(name);
    if (idx < 0) return 0.0f;
    const auto& clips = model->GetAnimations();
    if (idx >= static_cast<int>(clips.size())) return 0.0f;
    return std::max(clips[static_cast<size_t>(idx)].duration, 0.05f);
}

void PlayClip(Model* model, const char* name, bool loop, float blend, float speed) {
    if (!model) return;
    const int idx = model->FindAnimation(name);
    if (idx < 0) return;
    model->SetAnimationSpeed(speed);
    model->PlayAnimationIndex(idx, loop, blend);
}

void ResetJumpState() {
    s.jumpPhase = 0;
    s.jumpPhaseTime = 0.0f;
    s.jumpPhaseDuration = 0.0f;
    s.verticalVelocity = 0.0f;
    s.grounded = true;
    s.spaceWasDown = false;
}

bool IsModelAlive(Model* model) {
    if (!model) return false;
    for (Model* m : ModelRegistry::All()) {
        if (m == model) return true;
    }
    return false;
}

// 选择可控角色：优先player_controller.lua / Player.setActor指定的模型，
// 其次编辑面板当前选中的带骨骼模型，最后取场景中首个就绪的带骨骼模型
Model* PickCharacterModel() {
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const string configured = Scripting::ScriptSystem::GetPlayerActorName();
    if (!configured.empty()) {
        const string want = lower(configured);
        for (Model* m : ModelRegistry::All()) {
            if (!m || !m->IsReady() || !m->HasSkeleton() || !m->IsVisible()) continue;
            if (lower(m->GetName()) == want || lower(m->GetID()) == want) return m;
        }
    }
    const string& selected = UI::ModelTablePanel::GetSelectedModel();
    if (!selected.empty()) {
        for (Model* m : ModelRegistry::All()) {
            if (m && m->GetName() == selected && m->IsReady() && m->HasSkeleton() && m->IsVisible()) return m;
        }
    }
    for (Model* m : ModelRegistry::All()) {
        if (m && m->IsReady() && m->HasSkeleton() && m->IsVisible()) return m;
    }
    return nullptr;
}

void ApplyIdle(Model* model) {
    if (!model) return;
    const int idle = model->FindAnimation("Idle");
    if (idle >= 0) {
        model->SetAnimationSpeed(1.0f);
        if (model->GetCurrentAnimationIndex() != idle) model->PlayAnimationIndex(idle, true, 0.25f);
    }
}

void UpdateCameraPose(Camera* camera) {
    if (!camera || !s.model) return;
    const mat4& modelMat = s.model->GetModelMatrix();
    const BoundingSphere& b = s.model->bounds;
    const vec3 worldCenter = vec3(modelMat * vec4(b.Center, 1.0f));
    const vec3 sc = glm::abs(s.model->GetScale());
    const float maxScale = std::max({sc.x, sc.y, sc.z, 1e-4f});
    const float worldRad = std::max(b.Rad * maxScale, 0.25f);
    const float yawRad = glm::radians(camera->rotation.yaw);
    const vec3 fwdH(std::cos(yawRad), 0.0f, std::sin(yawRad));

    if (s.firstPerson) {
        // 第一人称：相机放在头部并略向前，避免近裁剪面切入自身头部
        const vec3 eye = worldCenter + vec3(0.0f, worldRad * 0.42f, 0.0f) + fwdH * (worldRad * 0.55f);
        camera->SetPose(eye, camera->rotation.yaw, camera->rotation.pitch);
    } else {
        // 第三人称：绕角色头部后方跟随，与鼠标视角方向一致
        const vec3 target = worldCenter + vec3(0.0f, worldRad * 0.35f, 0.0f);
        vec3 desired = target - camera->direction.front * (worldRad * 1.9f);
        const float minY = s.model->GetPosition().y + worldRad * 0.2f;
        if (desired.y < minY) desired.y = minY;
        camera->SetPose(desired, camera->rotation.yaw, camera->rotation.pitch);
    }
}

void ExitPlayerMode(GLFWwindow* window) {
    if (!s.active) return;
    s.active = false;
    s.model = nullptr;
    s.collision.Clear();
    s.useCollision = false;
    INPUTS::s_GameplayActive = false;
    INPUTS::s_isEditMode = s.savedEdit;
    INPUTS::s_isPresetVsble = s.savedPreset;
    INPUTS::s_isDebugVsble = s.savedDebug;
    // 退出玩家模式后恢复引擎默认光标模式：无面板时隐藏并锁定（自由相机视角），
    // 编辑/预设面板打开时 ApplyCursorMode 会自动显示光标
    INPUTS::SetCursorMode(INPUTS::CursorMode::Captured, window);
}

void TryEnterPlayerMode(GLFWwindow* window, Camera* camera) {
    if (!window || !camera) return;
    Model* model = PickCharacterModel();
    if (!model) {
        std::cerr << "[玩家] 未找到可操控的带骨骼角色模型" << std::endl;
        return;
    }
    s.model = model;
    s.active = true;
    s.firstPerson = false;
    s.f5WasDown = true;
    s.vWasDown = (glfwGetKey(window, GLFW_KEY_V) == GLFW_PRESS);
    ResetJumpState();
    s.groundY = model->GetPosition().y;
    s.spaceWasDown = (glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS);
    // 为当前场景构建静态模型碰撞网格（排除玩家自身与带骨骼角色）
    s.collision.Build(ModelRegistry::All(), model);
    s.useCollision = !s.collision.Empty();
    if (DEBUG_INFO_LV > 0) {
        std::cout << "[玩家] 场景碰撞网格: " << (s.useCollision ? "已构建" : "无静态模型，使用地面兜底") << std::endl;
    }
    s.savedEdit = INPUTS::s_isEditMode;
    s.savedPreset = INPUTS::s_isPresetVsble;
    s.savedDebug = INPUTS::s_isDebugVsble;
    INPUTS::s_isEditMode = false;
    INPUTS::s_isPresetVsble = false;
    INPUTS::s_isDebugVsble = false;
    if (INPUTS::s_isProjectPaused) INPUTS::SetPaused(window, false);
    INPUTS::s_GameplayActive = true;
    INPUTS::SetCursorMode(INPUTS::CursorMode::Captured, window);
    ApplyIdle(s.model);
    UpdateCameraPose(camera);
}

} // namespace

void PlayerController::HandleInput(GLFWwindow* window, Camera* camera, float deltaTime) {
    if (!window || !camera) return;

    // F5切换玩家模式（UI模态/加载/主菜单期间忽略）
    const bool f5Down = (glfwGetKey(window, GLFW_KEY_F5) == GLFW_PRESS);
    if (f5Down && !s.f5WasDown) {
        s.f5WasDown = true;
        // 场景Lua脚本若定义了on_f5钩子，则由脚本接管F5（自定义关卡模式）
        if (Scripting::ScriptSystem::DispatchF5()) {
            // handled by project script
        } else if (s.active) {
            ExitPlayerMode(window);
        } else if (!INPUTS::s_UiModalOpen && !UI::LoadingScreen::s_isLoading) {
            TryEnterPlayerMode(window, camera);
        }
    } else if (!f5Down) {
        s.f5WasDown = false;
    }

    if (!s.active) return;
    if (!IsModelAlive(s.model)) {
        // 角色模型被卸载/场景切换：直接退出，不再访问悬空指针
        ExitPlayerMode(window);
        return;
    }
    if (INPUTS::s_isProjectPaused || INPUTS::s_UiModalOpen || UI::LoadingScreen::s_isLoading) return;

    const float dt = std::clamp(deltaTime, 0.0f, 0.1f);

    // V切换第一/第三人称
    const bool vDown = (glfwGetKey(window, GLFW_KEY_V) == GLFW_PRESS);
    if (vDown && !s.vWasDown) s.firstPerson = !s.firstPerson;
    s.vWasDown = vDown;

    // WASD / 方向键输入，相对镜头水平朝向
    auto keyDown = [&](int k) { return glfwGetKey(window, k) == GLFW_PRESS; };
    const float moveF = (keyDown(GLFW_KEY_W) || keyDown(GLFW_KEY_UP) ? 1.0f : 0.0f)
                      - (keyDown(GLFW_KEY_S) || keyDown(GLFW_KEY_DOWN) ? 1.0f : 0.0f);
    const float moveR = (keyDown(GLFW_KEY_D) || keyDown(GLFW_KEY_RIGHT) ? 1.0f : 0.0f)
                      - (keyDown(GLFW_KEY_A) || keyDown(GLFW_KEY_LEFT) ? 1.0f : 0.0f);
    const bool running = keyDown(GLFW_KEY_LEFT_SHIFT) || keyDown(GLFW_KEY_RIGHT_SHIFT);

    const float worldRad = std::max(s.model->bounds.Rad *
        std::max({glm::abs(s.model->GetScale()).x, glm::abs(s.model->GetScale()).y,
                  glm::abs(s.model->GetScale()).z, 1e-4f}), 0.25f);
    const float radius = worldRad;
    const float walkSpeed = radius * 1.05f;
    const float runSpeed = radius * 3.25f;
    const float charHeight = std::max(worldRad * 2.0f, 0.8f);
    const float jumpSpeed = charHeight * 3.3f;   // 起跳初速度，跳跃高度约0.6倍身高
    const float gravity = charHeight * 9.0f;

    const float yawRad = glm::radians(camera->rotation.yaw);
    const vec3 fwdH(std::cos(yawRad), 0.0f, std::sin(yawRad));
    const vec3 rightH = glm::normalize(glm::cross(fwdH, vec3(0.0f, 1.0f, 0.0f)));
    vec3 wish = fwdH * moveF + rightH * moveR;
    const bool moving = glm::length(wish) > 1e-4f;
    if (moving) wish = glm::normalize(wish);
    const float moveSpeed = running ? runSpeed : walkSpeed;
    const vec3 horizDelta = moving ? wish * (moveSpeed * dt) : vec3(0.0f);
    vec3 pos = s.model->GetPosition();

    // 碰撞胶囊尺寸随角色实际体型缩放
    const float collRadius = std::max(worldRad * 0.30f, 0.12f);
    const float collHeight = std::max(worldRad * 1.85f, collRadius * 2.0f + 0.05f);

    // 跳跃输入与竖直运动：Space起跳，重力下落，落回地面触发落地动画
    const bool spaceDown = keyDown(GLFW_KEY_SPACE);
    const bool jumpPressed = spaceDown && !s.spaceWasDown;
    s.spaceWasDown = spaceDown;
    if (jumpPressed && s.grounded && s.jumpPhase != 3) {
        s.grounded = false;
        s.verticalVelocity = jumpSpeed;
        s.jumpPhase = 1;
        s.jumpPhaseTime = 0.0f;
        s.jumpPhaseDuration = std::clamp(ClipDuration(s.model, "JumpStart") * 0.30f, 0.18f, 0.36f);
        PlayClip(s.model, "JumpStart", false, 0.08f, 1.35f);
    }
    auto TriggerLanding = [&]() {
        s.grounded = true;
        s.verticalVelocity = 0.0f;
        s.jumpPhase = 3;
        s.jumpPhaseTime = 0.0f;
        const float landDur = ClipDuration(s.model, "JumpLand");
        s.jumpPhaseDuration = std::clamp(landDur / 1.4f, 0.25f, 0.65f);
        if (s.model->FindAnimation("JumpLand") >= 0) PlayClip(s.model, "JumpLand", false, 0.10f, 1.4f);
    };

    if (s.useCollision) {
        // 重力+胶囊体对静态三角网格的碰撞解算（贴墙滑移、站上地面/物体表面、顶头）
        s.verticalVelocity -= gravity * dt;
        const vec3 delta = horizDelta + vec3(0.0f, s.verticalVelocity * dt, 0.0f);
        bool groundedNow = false;
        s.collision.MoveCapsule(pos, collRadius, collHeight, delta, s.verticalVelocity, groundedNow);
        if (groundedNow) {
            if (!s.grounded && (s.jumpPhase == 1 || s.jumpPhase == 2)) TriggerLanding();
            s.grounded = true;
            if (s.verticalVelocity < 0.0f) s.verticalVelocity = 0.0f;
        } else {
            s.grounded = false;
            // 安全兜底：异常掉出场景碰撞网格时回到初始地面高度
            if (pos.y < s.groundY - 8.0f * std::max(charHeight, 1.0f)) {
                pos.y = s.groundY;
                s.verticalVelocity = 0.0f;
                s.grounded = true;
            }
        }
    } else {
        // 无静态碰撞网格时的兜底：水平直接移动，竖直落回初始地面高度
        pos += horizDelta;
        if (!s.grounded) {
            s.verticalVelocity -= gravity * dt;
            pos.y += s.verticalVelocity * dt;
            if (pos.y <= s.groundY) {
                pos.y = s.groundY;
                TriggerLanding();
            }
        }
    }
    s.model->SetPosition(pos);

    // 角色朝向：第三人称面向移动方向；第一人称始终与镜头朝向对齐（便于相机始终位于头部前方）
    if (moving || s.firstPerson) {
        const vec3 faceDir = s.firstPerson ? fwdH : wish;
        vec3 rot = s.model->GetRotation();
        const float targetYaw = std::atan2(faceDir.x, faceDir.z);
        float diff = targetYaw - rot.y;
        diff = std::remainder(diff, glm::two_pi<float>());
        const float step = std::clamp(diff, -kTurnSpeed * dt, kTurnSpeed * dt);
        rot.y += step;
        s.model->SetRotation(rot);
    }

    // 动画状态机：跳跃三阶段（JumpStart -> JumpAir循环 -> JumpLand）优先，其余为Idle / Walk / Run
    s.jumpPhaseTime += dt;
    if (!s.grounded) {
        if (s.jumpPhase == 1) {
            const bool needAir = s.jumpPhaseTime >= s.jumpPhaseDuration || s.verticalVelocity <= 0.0f;
            if (needAir) {
                s.jumpPhase = 2;
                if (s.model->FindAnimation("JumpAir") >= 0) PlayClip(s.model, "JumpAir", true, 0.18f, 1.0f);
            }
        } else if (s.jumpPhase == 2) {
            const int airIdx = s.model->FindAnimation("JumpAir");
            if (airIdx >= 0 && s.model->GetCurrentAnimationIndex() != airIdx) {
                PlayClip(s.model, "JumpAir", true, 0.0f, 1.0f);
            }
        }
    } else if (s.jumpPhase == 3) {
        if (s.jumpPhaseTime >= s.jumpPhaseDuration) s.jumpPhase = 0;
    } else {
        const char* wanted = moving ? (running ? "Run" : "Walk") : "Idle";
        const int idx = s.model->FindAnimation(wanted);
        if (idx >= 0 && s.model->GetCurrentAnimationIndex() != idx) {
            PlayClip(s.model, wanted, true, 0.18f, 1.0f);
        }
    }

    UpdateCameraPose(camera);
}

bool PlayerController::IsActive() { return s.active && INPUTS::s_GameplayActive; }
bool PlayerController::IsFirstPerson() { return s.active && s.firstPerson; }
Model* PlayerController::GetPlayerModel() { return s.active ? s.model : nullptr; }

void PlayerController::OnProjectCleanup() {
    if (!s.active) {
        INPUTS::s_GameplayActive = false;
        return;
    }
    s.active = false;
    s.model = nullptr;
    s.collision.Clear();
    s.useCollision = false;
    INPUTS::s_GameplayActive = false;
    INPUTS::s_isEditMode = false;
    INPUTS::s_isPresetVsble = false;
    INPUTS::s_isDebugVsble = false;
    if (GLFWwindow* window = WINDOW::GetWindow()) INPUTS::SetCursorMode(INPUTS::CursorMode::Captured, window);
}

} // namespace Cubewright::Gameplay
