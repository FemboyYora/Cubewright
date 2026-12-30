// src/main/init.cpp
// 程序启动初始化：解析命令行参数、加载设置与语言、创建窗口与Vulkan后端、初始化场景库、相机与ImGui。
#include "pch.h"
#include "main/init.h"
#include "main/global_variables.h"
#include "scenes/scene_library.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "prefabs/light_loader.h"
#include "loaders/model_initer.h"
#include "loaders/progress_tracker.h"
#include "loaders/resource.h"
#include "ui/ui_system.h"
#include "graphics/ray_tracing/render.h"
#include "graphics/ray_tracing/path_tracer.h"
#include "graphics/vk.h"
#include "scenes/scene_importer.h"
#include "utils/defines.h"
#include <cctype>

namespace Cubewright {

namespace {
// 启动期致命错误提示：双击启动时没有控制台，用系统消息框告知用户而不是白窗闪退。
// 只负责提示，不改变退出流程（调用方仍会回收IO线程并返回失败）。
void ShowFatalMessage(const char* detail) {
    std::string message = "Cubewright 初始化失败，程序无法启动。\n\n";
    if (detail && *detail) {
        message += detail;
        message += "\n\n";
    }
    message += "请确认显卡驱动已更新并支持Vulkan 1.3，然后重试。";
#ifdef _WIN32
    MessageBoxA(nullptr, message.c_str(), "Cubewright 启动失败",
                MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
#else
    // 非Windows平台没有系统消息框：直接输出到标准错误（由桌面环境/日志记录）
    std::cerr << "[INITER_ERROR] 启动失败: " << message << std::endl;
#endif
}
}  // namespace

// 启动时直接打开.cwscene：匹配已注册场景目录，否则作为场景包导入后进入
void ResolveStartupSceneFile() {
    if (CLI_OPEN_SCENE_FILE.empty() || !CLI_SCENE_ID.empty()) return;
    std::error_code ec;
    fs::path filePath = fs::weakly_canonical(fs::path(CLI_OPEN_SCENE_FILE), ec);
    if (ec || filePath.empty()) filePath = fs::absolute(fs::path(CLI_OPEN_SCENE_FILE), ec).lexically_normal();
    if (!fs::is_regular_file(filePath, ec) || ec) {
        std::cerr << "[CLI] 场景文件不存在: " << CLI_OPEN_SCENE_FILE << std::endl;
        return;
    }
    const fs::path sceneDir = filePath.parent_path();
    for (const auto& [key, scene] : Scenes::Library().All()) {
        if (!scene) continue;
        std::error_code dirEc;
        const fs::path registered = fs::weakly_canonical(fs::path(scene->GetSceneInfo().resourcePath), dirEc);
        if (!dirEc && registered == sceneDir) {
            CLI_SCENE_ID = key;
            std::cout << "[CLI] 打开场景文件: " << filePath.generic_string() << " -> 场景 " << key << std::endl;
            return;
        }
    }
    // 场景文件不在resources/scenes内：按场景包导入后载入
    Scenes::SceneImportResult result;
    std::string err;
    if (Scenes::ImportScenePackage(filePath.string(), SCENE_CONF_PATH, result, err) && !result.sceneId.empty()) {
        Scenes::Library().Load(SCENE_CONF_PATH);
        CLI_SCENE_ID = result.sceneId;
        std::cout << "[CLI] 已导入并打开场景文件: " << filePath.generic_string()
                  << " -> 场景 " << result.sceneId << std::endl;
    } else {
        std::cerr << "[CLI] 打开场景文件失败: " << (err.empty() ? filePath.generic_string() : err) << std::endl;
    }
}

// Init函数
GLFWwindow* Init(int argc, char* argv[]) {

    /* 解析参数*/
    if(argc != 0) parsing_arguments(argc, argv);

    if (!init_program_core()) {
        ShowFatalMessage("窗口系统（GLFW）初始化失败。");
        return nullptr;
    }
    try {
        WINDOW::Init(1920, 1080, "Cubewright");
    } catch (const std::exception& e) {
        std::cerr << "[INITER_ERROR] 窗口创建失败: " << e.what() << std::endl;
        Loaders::Resource::Shutdown();  // 回收IO线程，避免exit/析构时joinable线程触发std::terminate
        ShowFatalMessage(e.what());
        return nullptr;
    }
    if (!VK::Init(WINDOW::GetWindow())) {
        std::cerr << "[INITER_ERROR] Vulkan初始化失败" << std::endl;
        // 先停止并等待IO线程池退出，不能直接exit：静态std::thread析构时仍joinable会调用std::terminate
        Loaders::Resource::Shutdown();
        if (GLFWwindow* w = WINDOW::GetWindow()) glfwDestroyWindow(w);
        glfwTerminate();
        ShowFatalMessage("Vulkan 渲染后端初始化失败（详细错误信息打印在标准错误输出，"
                         "命令行启动可查看控制台）。");
        return nullptr;
    }
    std::cout << "Vulkan: " << VK::VersionString() << std::endl;
    std::cout << "GPU: " << VK::DeviceName() << std::endl;
    init_camera();          // 摄像机
    // 重建按键映射（不依赖ImGui，可提前）
    INPUTS::RebuildKeyMappings();
    // 载入持久化的设置（在参数解析之后，让-sync等命令行参数仍能覆盖）
    Settings::Load();
    // 按配置中保存的语言代码加载（支持重启后保持语言切换结果）
    Lang::Load(Settings::Data().language);

    Scenes::Library().Load();   // 扫描并加载场景配置
    ResolveStartupSceneFile();  // 双击.cwscene启动时自动进入对应场景
    UI::Init();                 // GUI（创建ImGui上下文、字体与主题）
    if (!VK::InitImGuiBackend()) {
        std::cerr << "[INITER_ERROR] ImGui Vulkan后端初始化失败" << std::endl;
    }
    // 应用主题：UI::Init()已按Data().theme配置初始样式，这里同步响应式缩放基准
    UI::SetTheme(Settings::Data().theme);
    // 应用设置：必须在UI::Init()之后，因为ApplyVideo会使用ImGui::GetIO()
    Settings::ApplyAll(Camera::GetCamera());

    /* ----------结束------------*/
    std::cout << "[INITER] 初始化阶段结束\n" << std::endl;

    // 返回窗口
    return WINDOW::GetWindow();
}

// 解析参数
void parsing_arguments(int argc, char* argv[]) {
    // 解析命令行参数
    for (int i = 1; i < argc; ++i) {
        string arg = argv[i];
        
        if(arg == "-sync") {
            // debug安全模式：关闭异步加载。设置项也同步置位，
            // 避免Init末尾的Settings::ApplyAll()把模式又改回异步。
            DEBUG_SYNC_MODE = true;
            Settings::Data().asyncLoading = false;
        }
        if(arg == "-debug1") DEBUG_INFO_LV = 1; // 调试信息详细等级:1
        if(arg == "-debug2") DEBUG_INFO_LV = 2; // 调试信息详细等级:2
        if(arg == "-nolod") DEBUG_LOD_ENABLED = false; // 关闭LOD（性能对比用）
        // 自动化：-scene <id>直接进入场景；-cam x y z yaw pitch覆盖相机；
        // -frames <N>加载完成后等待N帧；-shot <png路径> 截图保存后退出
        if (arg == "-scene" && i + 1 < argc) CLI_SCENE_ID = argv[++i];
        if (!arg.empty() && arg[0] != '-') {
            // 双击.cwscene文件关联启动：文件路径作为普通参数传入
            string lower = arg;
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (lower.size() > 8 && lower.rfind(".cwscene") == lower.size() - 8) {
                CLI_OPEN_SCENE_FILE = arg;
            }
        }
        if (arg == "-shot" && i + 1 < argc) CLI_SHOT_PATH = argv[++i];
        if (arg == "-frames" && i + 1 < argc) CLI_SHOT_FRAMES = std::max(1, std::atoi(argv[++i]));
        if (arg == "-cam" && i + 5 < argc) {
            CLI_CAM_POS = vec3(std::strtof(argv[i + 1], nullptr), std::strtof(argv[i + 2], nullptr),
                               std::strtof(argv[i + 3], nullptr));
            CLI_CAM_YAW = std::strtof(argv[i + 4], nullptr);
            CLI_CAM_PITCH = std::strtof(argv[i + 5], nullptr);
            CLI_HAS_CAM = true;
            i += 5;
        }
    }
}
// 程序核心初始化（GLFW、线程池等）
// 返回false表示GLFW初始化失败（线程池已回收），调用方应终止启动。
bool init_program_core() {

    // 分配线程数量：默认异步模式用CPU核心数，同步安全模式只需1个
    unsigned int cores = std::thread::hardware_concurrency();
    if (cores == 0) cores = 2;
    const unsigned int MAX_THREADS = DEBUG_SYNC_MODE ? 1 : cores;
    Cubewright::Loaders::Resource::Init(MAX_THREADS);

    // 初始化GLFW（仅窗口/输入，不创建任何图形上下文；渲染上下文由Vulkan后端创建）
    if (!glfwInit()) {
        std::cerr << "[INITER_ERROR] GLFW初始化失败" << std::endl;
        Loaders::Resource::Shutdown();
        return false;
    }
    glfwSetErrorCallback([](int error, const char* what) {
        std::cerr << "[INITER_ERROR] GLFW错误 " << error << ": " << what << std::endl;
    });
    return true;
}
// 初始化相机
void init_camera() {
    Camera* camera = new Camera(
        vec3(0.5f, 0.5f, 3.0f),
        vec3(0.0f, 1.0f, 0.0f),
        -90.0f, 0.0f
    );

    if (!camera) {
        glfwTerminate();
        glfwDestroyWindow(WINDOW::GetWindow());
        throw std::runtime_error("[INITER_ERROR] 窗口创建失败");
    }
    Camera::SaveCamera(camera);
}
}   // namespace Cubewright
