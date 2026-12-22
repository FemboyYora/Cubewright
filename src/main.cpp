// src/main.cpp
// 程序入口：初始化引擎与窗口，运行主循环，最后执行资源清理。
#include "pch.h"

// 主程序模块
#include "main/init.h"
#include "main/loop.h"
#include "main/cleanup.h"

using CMR = Cubewright::Camera;

int main(int argc, char* argv[]) {

    /* --------------初始化-------------*/

    // 窗口创建
    GLFWwindow* window = Cubewright::Init(argc, argv);
    if (!window) return EXIT_FAILURE;

    // 加载摄像机的指针
    CMR* camera = CMR::GetCamera();

    /* --------------程序主循环-------------*/

    Cubewright::MainLoop(window, camera);

    /* --------------资源清理-------------*/

    // 程序结束
    Cubewright::Cleanup(window, camera);
    camera = nullptr;

    return 0;
}
