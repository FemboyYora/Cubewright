// src/graphics/vulkan/context.cpp
// Vulkan设备上下文与生命周期：全局状态、实例/物理设备/逻辑设备创建、命令池与同步对象、描述符布局/池、Arena与全屏三角形，以及Init/Shutdown、ImGui后端初始化。
#include "pch.h"
#include "graphics/vulkan/internal.h"
#include <cstring>

namespace Cubewright::VK {

// 全局后端状态
std::unique_ptr<Backend> g;

// 初始化子步骤
namespace {
bool CreateInstanceAndSurface() {
    VkApplicationInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "Cubewright";
    ai.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    ai.pEngineName = "Cubewright";
    ai.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    ai.apiVersion = VK_API_VERSION_1_3;

    // 实例扩展由GLFW按当前平台提供（Windows: Win32 surface / Linux: X11或Wayland / macOS: Metal），
    // 表面也统一通过glfwCreateWindowSurface创建，避免在业务代码里写死任何平台原生窗口API。
    uint32_t glfwExtCount = 0;
    const char** glfwExts = glfwGetRequiredInstanceExtensions(&glfwExtCount);
    if (!glfwExts || glfwExtCount == 0) {
        std::cerr << "[VK] GLFW未能提供Vulkan表面扩展（Vulkan 不可用或窗口系统不受支持）" << std::endl;
        return false;
    }

    std::vector<const char*> exts(glfwExts, glfwExts + glfwExtCount);
    auto hasExt = [&exts](const char* name) {
        return std::any_of(exts.begin(), exts.end(), [name](const char* e) {
            return std::strcmp(e, name) == 0;
        });
    };

    VkInstanceCreateFlags instanceFlags = 0;
#if defined(__APPLE__) && defined(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)
    // macOS（MoltenVK）：启用可移植性枚举，才能发现MoltenVK设备
    if (!hasExt(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    }
    instanceFlags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.flags = instanceFlags;
    ici.pApplicationInfo = &ai;
    ici.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    ici.ppEnabledExtensionNames = exts.data();

    VkResult r = vkCreateInstance(&ici, nullptr, &g->instance);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateInstance 失败: " << r << std::endl;
        return false;
    }

    r = glfwCreateWindowSurface(g->instance, g->window, nullptr, &g->surface);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] glfwCreateWindowSurface 失败: " << r << std::endl;
        return false;
    }
    return true;
}

bool PickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(g->instance, &count, nullptr);
    if (count == 0) {
        std::cerr << "[VK] 未发现任何Vulkan设备" << std::endl;
        return false;
    }
    std::vector<VkPhysicalDevice> devs(count);
    vkEnumeratePhysicalDevices(g->instance, &count, devs.data());

    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties chosenProps{};
    uint32_t chosenFamily = 0;
    int bestScore = -1;

    for (auto d : devs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) continue;

        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, qs.data());
        int fam = -1;
        for (uint32_t i = 0; i < qcount; ++i) {
            if (!(qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (!(qs[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(d, i, g->surface, &present);
            if (!present) continue;
            fam = static_cast<int>(i);
            break;
        }
        if (fam < 0) continue;

        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(d, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(d, nullptr, &extCount, exts.data());
        bool hasSwap = false;
        for (const auto& e : exts) {
            if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) { hasSwap = true; break; }
        }
        if (!hasSwap) continue;

        int score = 1;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 1000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 500;
        if (score > bestScore) {
            bestScore = score;
            chosen = d;
            chosenProps = props;
            chosenFamily = static_cast<uint32_t>(fam);
        }
    }

    if (chosen == VK_NULL_HANDLE) {
        std::cerr << "[VK] 找不到支持Vulkan 1.3与交换链的物理设备" << std::endl;
        return false;
    }
    g->phys = chosen;
    g->devProps = chosenProps;
    g->queueFamily = chosenFamily;
    vkGetPhysicalDeviceMemoryProperties(chosen, &g->memProps);

    // 硬件光线追踪能力检测：VK_KHR_acceleration_structure + VK_KHR_ray_query + bufferDeviceAddress。
    // 支持设备（NVIDIA RTX 20系及以上、AMD RDNA2+、Intel Arc等）可在路径追踪中启用“硬件加速”。
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(chosen, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(chosen, nullptr, &extCount, exts.data());
        bool hasAs = false, hasRq = false;
        for (const auto& e : exts) {
            if (std::strcmp(e.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0) hasAs = true;
            if (std::strcmp(e.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0) hasRq = true;
        }
        VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{};
        asf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        VkPhysicalDeviceRayQueryFeaturesKHR rqf{};
        rqf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        VkPhysicalDeviceVulkan12Features f12{};
        f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        VkPhysicalDeviceFeatures2 f2{};
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f2.pNext = &f12;
        f12.pNext = &asf;
        asf.pNext = &rqf;
        vkGetPhysicalDeviceFeatures2(chosen, &f2);
        g->supportsRayTracing = hasAs && hasRq && asf.accelerationStructure && rqf.rayQuery &&
                                f12.bufferDeviceAddress;
        if (g->supportsRayTracing) {
            std::cout << "[VK] 硬件光线追踪可用: " << chosenProps.deviceName
                      << " (VK_KHR_acceleration_structure + VK_KHR_ray_query)" << std::endl;
        } else {
            std::cout << "[VK] 硬件光线追踪不可用: " << chosenProps.deviceName
                      << " 缺少 KHR 加速结构/RayQuery 能力，路径追踪仅使用软件 BVH" << std::endl;
        }
    }
    return true;
}

bool CreateDevice() {
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = g->queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.scalarBlockLayout = VK_TRUE;
    f13.pNext = &f12;

    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f13;
    // G-buffer的R10G10B10A2_UNORM存储图像需要扩展存储图像格式能力（RTX20系及以上均支持）
    VkPhysicalDeviceFeatures avail{};
    vkGetPhysicalDeviceFeatures(g->phys, &avail);
    f2.features.shaderStorageImageExtendedFormats = avail.shaderStorageImageExtendedFormats;
    if (!avail.shaderStorageImageExtendedFormats) {
        std::cerr << "[VK] 设备不支持 shaderStorageImageExtendedFormats，"
                     "R10G10B10A2_UNORM 存储图像（G-buffer）可能不可用" << std::endl;
    }
    // NRD的SPIR-V需要无格式读写存储图像（R8/R16/R32等存储纹理不携带格式能力），以及描述符写入后读取
    f2.features.shaderStorageImageReadWithoutFormat = avail.shaderStorageImageReadWithoutFormat;
    f2.features.shaderStorageImageWriteWithoutFormat = avail.shaderStorageImageWriteWithoutFormat;
    if (!avail.shaderStorageImageReadWithoutFormat || !avail.shaderStorageImageWriteWithoutFormat) {
        std::cerr << "[VK] 设备不支持 shaderStorageImageRead/WriteWithoutFormat，NRD 降噪可能不可用" << std::endl;
    }
    // NRD部分SPIR-V模块使用16位整数类型计算tile/pixel索引，以及64位整数寻址
    f2.features.shaderInt16 = avail.shaderInt16;
    f2.features.shaderInt64 = avail.shaderInt64;
    if (!avail.shaderInt16 || !avail.shaderInt64) {
        std::cerr << "[VK] 设备不支持 shaderInt16/shaderInt64，NRD 降噪可能不可用" << std::endl;
    }

    std::vector<const char*> devExts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (g->supportsRayTracing) {
        devExts.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        devExts.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        // VK_KHR_acceleration_structure依赖VK_KHR_deferred_host_operations（Vulkan 1.3核心，
        // 部分驱动仍以扩展名暴露；保留启用以求稳妥）
        uint32_t rtExtCount = 0;
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &rtExtCount, nullptr);
        std::vector<VkExtensionProperties> rtExts(rtExtCount);
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &rtExtCount, rtExts.data());
        for (const auto& e : rtExts) {
            if (std::strcmp(e.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0) {
                devExts.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
                break;
            }
        }
        // NVIDIA NGX（DLSS Ray Reconstruction）所需的Vulkan设备扩展（RTX/驱动支持时启用，缺失不影响其他渲染功能）
        static const char* const kNgxDevExts[] = {
            VK_NVX_BINARY_IMPORT_EXTENSION_NAME,
            VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME,
            VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
            VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
        };
        for (const char* want : kNgxDevExts) {
            for (const auto& e : rtExts) {
                if (std::strcmp(e.extensionName, want) == 0) {
                    devExts.push_back(want);
                    if (std::strcmp(want, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0)
                        g->hasNgxExtBufferDeviceAddress = true;
                    break;
                }
            }
        }
    }
#if defined(__APPLE__) && defined(VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME)
    // MoltenVK设备会要求启用VK_KHR_portability_subset（若该设备暴露了它）
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> avail(extCount);
        vkEnumerateDeviceExtensionProperties(g->phys, nullptr, &extCount, avail.data());
        for (const auto& e : avail) {
            if (std::strcmp(e.extensionName, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME) == 0) {
                devExts.push_back(VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME);
                break;
            }
        }
    }
#endif
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    // 硬件光追特性链（仅设备支持时启用，避免向不支持的设备请求未知/未启用扩展特性）
    VkPhysicalDeviceAccelerationStructureFeaturesKHR rtAsf{};
    rtAsf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR rtRqf{};
    rtRqf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    VkPhysicalDeviceBufferDeviceAddressFeaturesEXT ngxBda{};
    ngxBda.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT;
    if (g->supportsRayTracing) {
        f12.bufferDeviceAddress = VK_TRUE;
        rtAsf.accelerationStructure = VK_TRUE;
        rtRqf.rayQuery = VK_TRUE;
        f12.pNext = &rtAsf;
        rtAsf.pNext = &rtRqf;
        if (g->hasNgxExtBufferDeviceAddress) {
            ngxBda.bufferDeviceAddress = VK_TRUE;
            rtRqf.pNext = &ngxBda;
        }
    }
    dci.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
    dci.ppEnabledExtensionNames = devExts.data();
    dci.pEnabledFeatures = nullptr;

    VkResult r = vkCreateDevice(g->phys, &dci, nullptr, &g->device);
    if (r != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateDevice 失败: " << r << std::endl;
        return false;
    }
    vkGetDeviceQueue(g->device, g->queueFamily, 0, &g->queue);

    const auto& p = g->devProps;
    std::string ver = "Vulkan " + std::to_string(VK_API_VERSION_MAJOR(p.apiVersion)) + "." +
                      std::to_string(VK_API_VERSION_MINOR(p.apiVersion)) + "." +
                      std::to_string(VK_API_VERSION_PATCH(p.apiVersion));
    if (p.deviceName[0]) ver += std::string(" - ") + p.deviceName;
    g->versionStr = ver;
    return true;
}

bool CreateCommandsAndSync() {
    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g->queueFamily;
    if (vkCreateCommandPool(g->device, &pci, nullptr, &g->framePool) != VK_SUCCESS) return false;
    if (vkCreateCommandPool(g->device, &pci, nullptr, &g->uploadPool) != VK_SUCCESS) return false;

    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    ai.commandPool = g->framePool;
    if (vkAllocateCommandBuffers(g->device, &ai, &g->cmd) != VK_SUCCESS) return false;
    ai.commandPool = g->uploadPool;
    if (vkAllocateCommandBuffers(g->device, &ai, &g->uploadCmd) != VK_SUCCESS) return false;

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateFence(g->device, &fci, nullptr, &g->uploadFence) != VK_SUCCESS) return false;
    fci.flags = 0;
    if (vkCreateFence(g->device, &fci, nullptr, &g->frameFence) != VK_SUCCESS) return false;

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(g->device, &sci, nullptr, &g->semAcquire) != VK_SUCCESS) return false;
    if (vkCreateSemaphore(g->device, &sci, nullptr, &g->semRender) != VK_SUCCESS) return false;

    VkQueryPoolCreateInfo qpci{};
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = 2;
    if (vkCreateQueryPool(g->device, &qpci, nullptr, &g->timerPool) != VK_SUCCESS) return false;
    return true;
}

VkSampler MakeSampler(VkFilter filter, VkSamplerMipmapMode mip, VkSamplerAddressMode addr) {
    VkSamplerCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = filter;
    ci.minFilter = filter;
    ci.mipmapMode = mip;
    ci.addressModeU = addr;
    ci.addressModeV = addr;
    ci.addressModeW = addr;
    ci.mipLodBias = 0.0f;
    ci.anisotropyEnable = VK_FALSE;
    ci.maxAnisotropy = 1.0f;
    ci.compareEnable = VK_FALSE;
    ci.compareOp = VK_COMPARE_OP_ALWAYS;
    ci.minLod = 0.0f;
    ci.maxLod = VK_LOD_CLAMP_NONE;
    ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    VkSampler s = VK_NULL_HANDLE;
    if (vkCreateSampler(g->device, &ci, nullptr, &s) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateSampler 失败" << std::endl;
        return VK_NULL_HANDLE;
    }
    return s;
}

bool CreateSamplers() {
    g->samplerLinearRepeat = MakeSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    g->samplerLinearClamp = MakeSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    g->samplerNearestClamp = MakeSampler(VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    return g->samplerLinearRepeat && g->samplerLinearClamp && g->samplerNearestClamp;
}

bool CreateDescriptorLayouts() {
    auto mk = [](const std::vector<VkDescriptorSetLayoutBinding>& bs) -> VkDescriptorSetLayout {
        VkDescriptorSetLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = static_cast<uint32_t>(bs.size());
        ci.pBindings = bs.data();
        VkDescriptorSetLayout l = VK_NULL_HANDLE;
        if (vkCreateDescriptorSetLayout(g->device, &ci, nullptr, &l) != VK_SUCCESS) {
            std::cerr << "[VK] vkCreateDescriptorSetLayout 失败" << std::endl;
            return VK_NULL_HANDLE;
        }
        return l;
    };
    const VkShaderStageFlags C = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags F = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkShaderStageFlags VF = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    const VkDescriptorType UBOD = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    const VkDescriptorType SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const VkDescriptorType CIS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType SIMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorType ACCEL = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

    const VkDescriptorType SBDYN = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    // set0: binding0=动态UBO(FrameUBO)，binding1=动态SSBO(蒙皮矩阵行数据，顶点着色器读取)
    g->modelUboLayout = mk({{0, UBOD, 1, VF, nullptr}, {1, SBDYN, 1, VF, nullptr}});
    // 模型材质贴图集（set1）：map_Kd/map_Ks/map_Bump/map_d/map_Ka/map_refl/map_Pr
    g->modelTexLayout = mk({{0, CIS, 1, F, nullptr}, {1, CIS, 1, F, nullptr}, {2, CIS, 1, F, nullptr},
                            {3, CIS, 1, F, nullptr}, {4, CIS, 1, F, nullptr}, {5, CIS, 1, F, nullptr},
                            {6, CIS, 1, F, nullptr}, {7, CIS, 1, F, nullptr}});
    g->copyLayout = mk({{0, CIS, 1, F, nullptr}});
    // 统一显示：0场景HDR/累积图像，1Bloom结果（RGBA16F）
    g->displayLayout = mk({{0, CIS, 1, F, nullptr}, {1, CIS, 1, F, nullptr}});
    g->debugLayout = mk({{0, CIS, 1, F, nullptr}, {1, CIS, 1, F, nullptr}});
    g->hybridLayout = mk({{0, CIS, 1, F, nullptr}, {1, CIS, 1, F, nullptr}});
    // Bloom计算：0源图像采样，1Bloom结果存储图像（RGBA16F），2Bloom参数UBO
    g->bloomLayout = mk({{0, CIS, 1, C, nullptr}, {1, SIMG, 1, C, nullptr}, {2, UBO, 1, C, nullptr}});
    // 后处理栈计算：0场景HDR采样，1深度采样，2运动向量采样，3后处理输出存储图像（RGBA16F），4参数UBO
    g->postFxLayout = mk({{0, CIS, 1, C, nullptr}, {1, CIS, 1, C, nullptr}, {2, CIS, 1, C, nullptr},
                          {3, SIMG, 1, C, nullptr}, {4, UBO, 1, C, nullptr}});

    // 路径追踪描述符集（与rt_path_trace.slang的绑定约定一致）：
    //   0..6SSBO（TLAS节点/实例/BLAS节点/三角形/UV/材质/灯光），7sampler2DArray纹理数组，
    //   8HDR累积，9..12主射线G-buffer（法线+粗糙度/材质ID、线性viewZ、运动向量、albedo+命中掩码），
    //   13UBO参数，14SSBO平滑法线，
    //   15..17NRD输入（diffuse radiance+hitT、specular radiance+hitT、自发光/天空），
    //   18SSBO动态实例运动矩阵（每实例64B：prevFromCur，供运动向量重投影）
    std::vector<VkDescriptorSetLayoutBinding> pt;
    for (uint32_t i = 0; i < 7; ++i) pt.push_back({i, SSBO, 1, C, nullptr});
    pt.push_back({7, CIS, 1, C, nullptr});
    for (uint32_t i = 8; i <= 12; ++i) pt.push_back({i, SIMG, 1, C, nullptr});
    pt.push_back({13, UBO, 1, C, nullptr});
    pt.push_back({14, SSBO, 1, C, nullptr});
    for (uint32_t i = 15; i <= 17; ++i) pt.push_back({i, SIMG, 1, C, nullptr});
    pt.push_back({18, SSBO, 1, C, nullptr});
    // 硬件光追：binding 19为场景TLAS（RaytracingAccelerationStructure），仅设备支持时加入布局；
    // 软件/硬件两套路径追踪着色器共用同一描述符集布局（软件变体不使用该绑定）。
    if (g->supportsRayTracing) pt.push_back({19, ACCEL, 1, C, nullptr});
    // DLSS RR引导缓冲（颜色/漫反射反照率/镜面反照率/法线+粗糙度/线性深度/运动向量/镜面命中距离）
    for (uint32_t i = 20; i <= 26; ++i) pt.push_back({i, SIMG, 1, C, nullptr});
    // 参与介质体积SSBO（均匀AABB体积：透射率/单次散射入射，丁达尔效应）
    pt.push_back({27, SSBO, 1, C, nullptr});
    // 三角形角点切线SSBO（法线/凹凸贴图TBN）
    pt.push_back({28, SSBO, 1, C, nullptr});
    // 三角形角点前一帧世界坐标SSBO（蒙皮/morph/刚体统一的逐顶点运动向量）
    pt.push_back({29, SSBO, 1, C, nullptr});
    // 动画/刚体连续帧渐进累积重投影历史：30=上一帧累积颜色采样，31=上一帧累积元数据(视图空间Z)采样，
    // 32=当前帧累积元数据写入（R32F：主命中viewZ，天空哨兵值）
    pt.push_back({30, CIS, 1, C, nullptr});
    pt.push_back({31, CIS, 1, C, nullptr});
    pt.push_back({32, SIMG, 1, C, nullptr});
    // 33=NRD专用世界空间运动向量（RGBA16F，XYZ=上一帧世界坐标-当前世界坐标）
    pt.push_back({33, SIMG, 1, C, nullptr});
    g->ptLayout = mk(pt);

    // À-Trous降噪描述符集：0输入辐射度，1G0法线+粗糙度，2G1viewZ，3G3albedo+命中掩码，
    // 4输出图像，5UBO，6原始累积图像（末遍降噪强度混合用）
    g->denoiseLayout = mk({{0, CIS, 1, C, nullptr}, {1, CIS, 1, C, nullptr}, {2, CIS, 1, C, nullptr},
                           {3, CIS, 1, C, nullptr}, {4, SIMG, 1, C, nullptr}, {5, UBO, 1, C, nullptr},
                           {6, CIS, 1, C, nullptr}});

    std::vector<VkDescriptorSetLayoutBinding> pri;
    for (uint32_t i = 0; i < 5; ++i) pri.push_back({i, SSBO, 1, C, nullptr});
    pri.push_back({5, SIMG, 1, C, nullptr});
    pri.push_back({6, SIMG, 1, C, nullptr});
    pri.push_back({7, UBO, 1, C, nullptr});
    g->primaryLayout = mk(pri);

    std::vector<VkDescriptorSetLayoutBinding> hocc;
    for (uint32_t i = 0; i < 6; ++i) hocc.push_back({i, SSBO, 1, C, nullptr});
    hocc.push_back({6, SIMG, 1, C, nullptr});
    hocc.push_back({7, UBO, 1, C, nullptr});
    g->hybridOccLayout = mk(hocc);

    // NRD合成描述符集：0NRD diffuse输出（RGBA16F，YCoCg，已解调），1NRD specular输出（RGBA16F，YCoCg），
    // 2emission/天空（RGBA16F，a=命中掩码），3合成输出（RGBA32F线性辐射度），4G3albedo（RGBA16F，重调制），
    // 5/6本帧原始NRD噪声输入（降噪强度0..1混合），7合成参数UBO（blend），
    // 8渐进累积缓冲（RGBA32F，rgb=辐射度和/a=样本数；透射材质主命中绕过NRD时直接输出）
    g->nrdCompLayout = mk({{0, CIS, 1, C, nullptr}, {1, CIS, 1, C, nullptr},
                           {2, CIS, 1, C, nullptr}, {3, SIMG, 1, C, nullptr},
                           {4, CIS, 1, C, nullptr}, {5, CIS, 1, C, nullptr},
                           {6, CIS, 1, C, nullptr}, {7, UBO, 1, C, nullptr},
                           {8, CIS, 1, C, nullptr}});

    // 自动曝光亮度采样：0最终HDR图像，164x64对数亮度样本（SSBO），2采样参数（UBO）
    g->exposureLayout = mk({{0, CIS, 1, C, nullptr}, {1, SSBO, 1, C, nullptr},
                            {2, UBO, 1, C, nullptr}});

    if (!g->modelUboLayout || !g->modelTexLayout || !g->copyLayout || !g->displayLayout ||
        !g->debugLayout || !g->hybridLayout || !g->bloomLayout || !g->postFxLayout || !g->ptLayout || !g->denoiseLayout ||
        !g->primaryLayout || !g->hybridOccLayout || !g->nrdCompLayout || !g->exposureLayout)
        return false;

    // 模型管线布局（set0=动态UBO，set1=漫反射贴图）
    VkDescriptorSetLayout modelSets[2] = {g->modelUboLayout, g->modelTexLayout};
    VkPipelineLayoutCreateInfo mlci{};
    mlci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    mlci.setLayoutCount = 2;
    mlci.pSetLayouts = modelSets;
    if (vkCreatePipelineLayout(g->device, &mlci, nullptr, &g->modelPipeLayout) != VK_SUCCESS) return false;
    return true;
}

bool CreateDescriptorPoolAndSets() {
    VkDescriptorPoolSize sizes[9] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
        // 模型绘制描述符集（modelUboLayout/arenaSet）使用动态UBO（UBOD），Vulkan按描述符类型
        // 独立计数：普通UNIFORM_BUFFER的配额不能代替，缺失时严格驱动（如AMD）直接返回
        // VK_ERROR_OUT_OF_POOL_MEMORY，而NVIDIA驱动较宽松才未暴露。
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 256},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
        // NRD描述符集：set0为独立的采样图像（SAMPLED_IMAGE）与存储图像（STORAGE_IMAGE），
        // set1采样器为不可变采样器+UBO（采样器不消耗池配额）
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 1024},
        {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 256},
        // 模型蒙皮矩阵动态SSBO（modelUboLayout binding1）
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 256},
    };
    VkDescriptorPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pci.maxSets = 16384;
    pci.poolSizeCount = g->supportsRayTracing ? 9u : 8u;
    pci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(g->device, &pci, nullptr, &g->persistPool) != VK_SUCCESS) {
        std::cerr << "[VK] vkCreateDescriptorPool 失败" << std::endl;
        return false;
    }
    g->setCopy = AllocSetInternal(g->copyLayout);
    g->setDisplay = AllocSetInternal(g->displayLayout);
    g->setDebug = AllocSetInternal(g->debugLayout);
    g->setHybrid = AllocSetInternal(g->hybridLayout);
    g->setBloom = AllocSetInternal(g->bloomLayout);
    g->setPostFx = AllocSetInternal(g->postFxLayout);
    g->arenaSet = AllocSetInternal(g->modelUboLayout);
    return g->setCopy && g->setDisplay && g->setDebug && g->setHybrid && g->setBloom && g->setPostFx && g->arenaSet;
}

bool CreateArenaAndQuad() {
    g->arenaSize = kArenaBytes;
    g->arenaBufH = CreateUniformBuffer(kArenaBytes);
    BufferObj* ab = FindBuf(g->arenaBufH);
    if (!ab) return false;
    g->arenaBuf = ab->buf;
    g->arenaMapped = ab->mapped;
    g->arenaOffset = 0;

    VkDescriptorBufferInfo bi{};
    bi.buffer = g->arenaBuf;
    bi.offset = 0;
    bi.range = kArenaBytes;
    VkWriteDescriptorSet w[2]{};
    w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[0].dstSet = g->arenaSet;
    w[0].dstBinding = 0;
    w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    w[0].pBufferInfo = &bi;
    // binding1：动态存储缓冲（蒙皮矩阵），与binding0共用同一Arena缓冲，由动态偏移区分
    w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[1].dstSet = g->arenaSet;
    w[1].dstBinding = 1;
    w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    w[1].pBufferInfo = &bi;
    vkUpdateDescriptorSets(g->device, 2, w, 0, nullptr);

    // 全屏三角形：NDC(-1,-1)为左上角，对应uv(0,0)
    const float verts[18] = {
        -1.0f, -1.0f,  0.0f, 0.0f,
         3.0f, -1.0f,  2.0f, 0.0f,
        -1.0f,  3.0f,  0.0f, 2.0f
    };
    g->quadBufH = CreateVertexBuffer(verts, sizeof(verts));
    BufferObj* qb = FindBuf(g->quadBufH);
    if (!qb) return false;
    g->quadBuf = qb->buf;
    return true;
}
} // namespace

// 公共接口：生命周期与设备信息
bool Init(GLFWwindow* window) {
    if (g && g->ready) return true;
    if (g) Shutdown();
    if (!window) {
        std::cerr << "[VK] Init: 窗口为空" << std::endl;
        return false;
    }
    g = std::make_unique<Backend>();
    g->window = window;

    if (!CreateInstanceAndSurface() || !PickPhysicalDevice() || !CreateDevice() ||
        !CreateCommandsAndSync() || !CreateSamplers() || !CreateDescriptorLayouts() ||
        !CreateDescriptorPoolAndSets() || !CreateArenaAndQuad()) {
        Shutdown();
        return false;
    }
    if (!RecreateSwapchain()) {
        std::cerr << "[VK] 交换链初始化失败" << std::endl;
        Shutdown();
        return false;
    }
    if (!CreateInternalPipelines()) {
        Shutdown();
        return false;
    }
    const uint8_t white[4] = {255, 255, 255, 255};
    g->whiteTex = CreateTextureRGBA(white, 1, 1, false);
    if (g->whiteTex == 0) {
        Shutdown();
        return false;
    }
    g->ready = true;
    std::cout << "[VK] Vulkan渲染后端初始化完成: " << g->devProps.deviceName
              << " | " << g->versionStr << std::endl;
    return true;
}

void Shutdown() {
    if (!g) return;
    if (g->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g->device);
        FlushPendingTextureDeletes();
        DestroyAllAccelerations();
        DestroyPostProcess();
    }

    for (auto& kv : g->buffers) DestroyBufferObj(kv.second);
    g->buffers.clear();
    g->texSetCache.clear();
    for (auto& kv : g->textures) DestroyTextureObj(kv.second);
    g->textures.clear();
    for (auto& kv : g->floats) {
        FloatObj& f = kv.second;
        if (g->device != VK_NULL_HANDLE) {
            if (f.view) { g->viewLayouts.erase(f.view); vkDestroyImageView(g->device, f.view, nullptr); }
            if (f.img) vkDestroyImage(g->device, f.img, nullptr);
            if (f.mem) vkFreeMemory(g->device, f.mem, nullptr);
        }
    }
    g->floats.clear();
    for (auto& kv : g->arrays) {
        ArrayObj& a = kv.second;
        if (g->device != VK_NULL_HANDLE) {
            if (a.view) { g->viewLayouts.erase(a.view); vkDestroyImageView(g->device, a.view, nullptr); }
            if (a.img) vkDestroyImage(g->device, a.img, nullptr);
            if (a.mem) vkFreeMemory(g->device, a.mem, nullptr);
        }
    }
    g->arrays.clear();

    if (g->device != VK_NULL_HANDLE) {
        DestroyStaging(g->captureStaging);
        DestroyTarget(g->project);
        DestroyTarget(g->preview);

        auto killPipe = [](VkPipeline& p) { if (p) { vkDestroyPipeline(g->device, p, nullptr); p = VK_NULL_HANDLE; } };
        auto killPL = [](VkPipelineLayout& p) { if (p) { vkDestroyPipelineLayout(g->device, p, nullptr); p = VK_NULL_HANDLE; } };
        auto killDSL = [](VkDescriptorSetLayout& p) { if (p) { vkDestroyDescriptorSetLayout(g->device, p, nullptr); p = VK_NULL_HANDLE; } };
        auto killSamp = [](VkSampler& p) { if (p) { vkDestroySampler(g->device, p, nullptr); p = VK_NULL_HANDLE; } };

        killPipe(g->pipeCopy);
        killPipe(g->pipeDisplay);
        killPipe(g->pipeDebug);
        killPipe(g->pipeHybrid);
        killPL(g->layoutCopy);
        killPL(g->layoutDisplay);
        killPL(g->layoutDebug);
        killPL(g->layoutHybrid);
        killPL(g->modelPipeLayout);

        if (g->persistPool) vkDestroyDescriptorPool(g->device, g->persistPool, nullptr);
        killDSL(g->modelUboLayout);
        killDSL(g->modelTexLayout);
        killDSL(g->copyLayout);
        killDSL(g->displayLayout);
        killDSL(g->debugLayout);
        killDSL(g->hybridLayout);
        killDSL(g->bloomLayout);
        killDSL(g->postFxLayout);
        killDSL(g->ptLayout);
        killDSL(g->denoiseLayout);
        killDSL(g->primaryLayout);
        killDSL(g->hybridOccLayout);
        killDSL(g->nrdCompLayout);
        killSamp(g->samplerLinearRepeat);
        killSamp(g->samplerLinearClamp);
        killSamp(g->samplerNearestClamp);

        if (g->timerPool) vkDestroyQueryPool(g->device, g->timerPool, nullptr);
        if (g->semAcquire) vkDestroySemaphore(g->device, g->semAcquire, nullptr);
        if (g->semRender) vkDestroySemaphore(g->device, g->semRender, nullptr);
        if (g->frameFence) vkDestroyFence(g->device, g->frameFence, nullptr);
        if (g->uploadFence) vkDestroyFence(g->device, g->uploadFence, nullptr);
        if (g->framePool) vkDestroyCommandPool(g->device, g->framePool, nullptr);
        if (g->uploadPool) vkDestroyCommandPool(g->device, g->uploadPool, nullptr);

        for (auto v : g->swapViews) if (v) vkDestroyImageView(g->device, v, nullptr);
        g->swapViews.clear();
        if (g->swapchain) vkDestroySwapchainKHR(g->device, g->swapchain, nullptr);
    }
    if (g->surface && g->instance) vkDestroySurfaceKHR(g->instance, g->surface, nullptr);
    if (g->device) vkDestroyDevice(g->device, nullptr);
    if (g->instance) vkDestroyInstance(g->instance, nullptr);
    g.reset();
}

void WaitIdle() {
    if (g && g->device) {
        vkDeviceWaitIdle(g->device);
        FlushPendingTextureDeletes();
    }
}

bool IsReady() { return g && g->ready; }

const char* DeviceName() {
    if (g && g->phys) return g->devProps.deviceName;
    return "Vulkan 未初始化";
}

const char* VersionString() {
    if (g && !g->versionStr.empty()) return g->versionStr.c_str();
    return "Vulkan 未初始化";
}

VkInstance Instance() { return g ? g->instance : VK_NULL_HANDLE; }
VkPhysicalDevice PhysicalDevice() { return g ? g->phys : VK_NULL_HANDLE; }
VkQueue Queue() { return g ? g->queue : VK_NULL_HANDLE; }
uint32_t QueueFamily() { return g ? g->queueFamily : 0u; }

void OnFramebufferResize() {
    if (g) g->swapDirty = true;
}

void SetVSync(bool vsync) {
    if (g && g->vsync != vsync) {
        g->vsync = vsync;
        g->swapDirty = true;
    }
}

// ImGui后端
bool InitImGuiBackend() {
    if (!g || !g->ready) return false;
    if (g->imguiReady) return true;
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = g->instance;
    info.PhysicalDevice = g->phys;
    info.Device = g->device;
    info.QueueFamily = g->queueFamily;
    info.Queue = g->queue;
    info.DescriptorPool = VK_NULL_HANDLE;
    info.DescriptorPoolSize = 256;
    info.RenderPass = VK_NULL_HANDLE;
    info.MinImageCount = g->swapMinImageCount < 2 ? 2 : g->swapMinImageCount;
    uint32_t imgCount = static_cast<uint32_t>(g->swapImages.size());
    if (imgCount < info.MinImageCount) imgCount = info.MinImageCount;
    info.ImageCount = imgCount;
    info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.UseDynamicRendering = true;
    info.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g->swapFormat;
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::cerr << "[VK] ImGui_ImplVulkan_Init 失败" << std::endl;
        return false;
    }
    g->imguiReady = true;
    g->imguiImageCount = imgCount;
    return true;
}

void ShutdownImGuiBackend() {
    if (!g || !g->imguiReady) return;
    if (g->device) vkDeviceWaitIdle(g->device);
    ImGui_ImplVulkan_Shutdown();
    g->imguiReady = false;
    g->previewImguiSet = VK_NULL_HANDLE;
    for (auto& kv : g->textures) kv.second.imguiSet = VK_NULL_HANDLE;
}

} // namespace Cubewright::VK
