// src/graphics/ray_tracing/dlss_rr.cpp
// NVIDIA DLSS Ray Reconstruction（NGX）动态加载与逐帧评估实现。
// 不静态链接NGX SDK库：运行时优先从程序目录（bin/nvngx.dll，随程序部署）加载，
// 通过导出函数指针调用NGX C接口；NVSDK_NGX_Parameter的C包装按官方加载器的
// 虚表槽位映射直接转发（避免MSVC/GCC C++ ABI差异）。
#include "pch.h"
#include "graphics/ray_tracing/dlss_rr.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "nvsdk_ngx_helpers_vk.h"
#include "nvsdk_ngx_helpers_dlssd_vk.h"

namespace Cubewright {
extern unsigned int DEBUG_INFO_LV;
}

namespace Cubewright::RT {
namespace {

using PfnInit = NVSDK_NGX_Result (NVSDK_CONV *)(unsigned long long, const wchar_t*, VkInstance,
                                                VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr,
                                                PFN_vkGetDeviceProcAddr, const NVSDK_NGX_FeatureCommonInfo*,
                                                NVSDK_NGX_Version);
using PfnGetCapabilityParameters = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter**);
using PfnCreateFeature = NVSDK_NGX_Result (NVSDK_CONV *)(VkCommandBuffer, NVSDK_NGX_Feature,
                                                        NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
using PfnCreateFeature1 = NVSDK_NGX_Result (NVSDK_CONV *)(VkDevice, VkCommandBuffer, NVSDK_NGX_Feature,
                                                         NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
using PfnEvaluateFeature = NVSDK_NGX_Result (NVSDK_CONV *)(VkCommandBuffer, const NVSDK_NGX_Handle*,
                                                          const NVSDK_NGX_Parameter*,
                                                          PFN_NVSDK_NGX_ProgressCallback);
using PfnReleaseFeature = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Handle*);
using PfnShutdown1 = NVSDK_NGX_Result (NVSDK_CONV *)(VkDevice);
using PfnDestroyParameters = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*);

struct NgxApi {
    HMODULE mod = nullptr;
    PfnInit init = nullptr;
    PfnGetCapabilityParameters getCapabilityParameters = nullptr;
    PfnCreateFeature createFeature = nullptr;
    PfnCreateFeature1 createFeature1 = nullptr;
    PfnEvaluateFeature evaluateFeature = nullptr;
    PfnReleaseFeature releaseFeature = nullptr;
    PfnShutdown1 shutdown1 = nullptr;
    PfnDestroyParameters destroyParameters = nullptr;
};

struct DlssState {
    bool attempted = false;   // 已尝试过初始化（失败后不再每帧重试）
    bool available = false;   // NGX已初始化且功能可创建
    bool created = false;     // 功能句柄已创建
    int width = 0, height = 0;
    std::string status;       // 当前状态/失败原因

    NgxApi api;
    NVSDK_NGX_Parameter* params = nullptr;
    NVSDK_NGX_Handle* handle = nullptr;

    // 传给NGX的路径字符串（需在NGX生命周期内保持有效）
    std::vector<std::wstring> searchPaths;
    std::vector<const wchar_t*> searchPathPtrs;
    std::wstring appDataPath;
};

DlssState s;

// ---------------- NGX参数对象虚表转发----------------
// 与官方静态加载器nvsdk_ngx_s.lib使用的槽位一致（_nvngx.dll实际ABI）：
//   Set: void*[0] ULL[7] I[3] UI[4] D[5] F[6]
//   Get: void*[8] I[11] UI[12] D[13] F[14] ULL[15]
inline void** ParamVt(NVSDK_NGX_Parameter* p) {
    return p ? *reinterpret_cast<void***>(p) : nullptr;
}

template <typename Fn>
inline Fn ParamSlot(NVSDK_NGX_Parameter* p, int slot) {
    void** vt = ParamVt(p);
    return vt ? reinterpret_cast<Fn>(vt[slot]) : nullptr;
}

std::string ResultCodeHex(NVSDK_NGX_Result r) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(r));
    return buf;
}

const char* ResultHint(NVSDK_NGX_Result r) {
    const unsigned int code = static_cast<unsigned int>(r);
    if (code == NVSDK_NGX_Result_Success) return "成功";
    switch (code) {
        case NVSDK_NGX_Result_FAIL_FeatureNotSupported: return "设备/驱动不支持该功能";
        case NVSDK_NGX_Result_FAIL_PlatformError: return "平台错误";
        case NVSDK_NGX_Result_FAIL_FeatureNotFound: return "未找到功能（缺少 nvngx_dlssd.dll？）";
        case NVSDK_NGX_Result_FAIL_InvalidParameter: return "参数无效";
        case NVSDK_NGX_Result_FAIL_NotInitialized: return "NGX 未初始化";
        case NVSDK_NGX_Result_FAIL_UnsupportedInputFormat: return "输入格式不支持";
        case NVSDK_NGX_Result_FAIL_RWFlagMissing: return "资源缺少读写标志";
        case NVSDK_NGX_Result_FAIL_MissingInput: return "缺少必需输入";
        case NVSDK_NGX_Result_FAIL_UnableToInitializeFeature: return "功能初始化失败";
        case NVSDK_NGX_Result_FAIL_OutOfDate: return "驱动版本过旧";
        case NVSDK_NGX_Result_FAIL_OutOfGPUMemory: return "显存不足";
        case NVSDK_NGX_Result_FAIL_UnsupportedFormat: return "格式不支持";
        case NVSDK_NGX_Result_FAIL_UnableToWriteToAppDataPath: return "无法写入应用数据目录";
        default: return "未知错误";
    }
}

bool FileExistsW(const std::wstring& path) {
#ifdef _WIN32
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    (void)path;
    return false;
#endif
}

std::wstring ExecutableDir() {
#ifdef _WIN32
    wchar_t buf[2048] = {0};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return L"";
    std::wstring p(buf, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : p.substr(0, slash + 1);
#else
    return L"";
#endif
}

std::string WideToUtf8(const std::wstring& w) {
#ifdef _WIN32
    if (w.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), need,
                        nullptr, nullptr);
    return out;
#else
    return std::string(w.begin(), w.end());
#endif
}

// NGX需要一个可写的应用数据目录（写内部日志等）。优先程序目录；若程序目录只读
// （如放在Program Files/共享目录/只读盘），回退到%LOCALAPPDATA%\Cubewright或临时目录。
std::wstring WritableAppDataDir() {
#ifdef _WIN32
    auto writable = [](const std::wstring& dir) -> bool {
        if (dir.empty()) return false;
        wchar_t tmp[MAX_PATH] = {0};
        if (GetTempFileNameW(dir.c_str(), L"cwb", 0, tmp) == 0) return false;
        DeleteFileW(tmp);
        return true;
    };
    const std::wstring exeDir = ExecutableDir();
    if (!exeDir.empty() && writable(exeDir)) return exeDir;
    wchar_t local[2048] = {0};
    const DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, static_cast<DWORD>(std::size(local)));
    if (ln > 0 && ln < std::size(local)) {
        std::wstring dir(local, ln);
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');
        dir += L"Cubewright\\";
        CreateDirectoryW(dir.c_str(), nullptr);
        if (writable(dir)) return dir;
    }
    wchar_t tmpDir[MAX_PATH] = {0};
    const DWORD tn = GetTempPathW(static_cast<DWORD>(std::size(tmpDir)), tmpDir);
    if (tn > 0 && tn < std::size(tmpDir)) {
        std::wstring dir(tmpDir, tn);
        if (writable(dir)) return dir;
    }
    return exeDir;
#else
    return L"";
#endif
}

void LoadNgxModule() {
    if (s.api.mod) return;
#ifdef _WIN32
    std::vector<std::wstring> dirs;
    const std::wstring exeDir = ExecutableDir();
    if (!exeDir.empty()) dirs.push_back(exeDir);
#ifdef CUBEWRIGHT_PDT_BIN_DIR
    // CMake传入的依赖bin目录（D:/PDT-C/bin）；统一为宽字符并带尾部分隔符
    std::string pdt(CUBEWRIGHT_PDT_BIN_DIR);
    std::replace(pdt.begin(), pdt.end(), '\\', '/');
    if (!pdt.empty() && pdt.back() != '/') pdt.push_back('/');
    dirs.emplace_back(pdt.begin(), pdt.end());
#endif
    std::wstring modPath;
    for (const std::wstring& d : dirs) {
        const std::wstring cand = d + L"nvngx.dll";
        if (FileExistsW(cand)) {
            s.api.mod = LoadLibraryW(cand.c_str());
            if (s.api.mod) { modPath = cand; break; }
        }
    }
    if (!s.api.mod) {
        // 兜底：交给系统搜索路径（若驱动已把nvngx.dll放入PATH）
        s.api.mod = LoadLibraryW(L"nvngx.dll");
        if (s.api.mod) {
            wchar_t buf[2048] = {0};
            const DWORD n = GetModuleFileNameW(s.api.mod, buf, static_cast<DWORD>(std::size(buf)));
            if (n > 0 && n < std::size(buf)) modPath.assign(buf, n);
        }
    }
    if (!s.api.mod) {
        s.status = "未找到 nvngx.dll（请将 nvngx.dll、_nvngx.dll、nvngx_dlssd.dll 与程序放在同一目录）";
        return;
    }
    if (DEBUG_INFO_LV > 0) {
        std::cout << "[DLSS-RR] 已加载 NGX 运行库: " << (modPath.empty() ? std::string("(系统搜索路径)") : WideToUtf8(modPath))
                  << std::endl;
    }
    const size_t slash = modPath.find_last_of(L"\\/");
    const std::wstring modDir = slash == std::wstring::npos ? std::wstring() : modPath.substr(0, slash + 1);
    auto addPath = [&](const std::wstring& dir) {
        if (dir.empty()) return;
        std::wstring d = dir;
        if (d.back() != L'\\' && d.back() != L'/') d.push_back(L'\\');
        if (std::find(s.searchPaths.begin(), s.searchPaths.end(), d) == s.searchPaths.end())
            s.searchPaths.push_back(std::move(d));
    };
    addPath(modDir);
    if (!exeDir.empty()) addPath(exeDir);
    s.searchPathPtrs.clear();
    for (const std::wstring& p : s.searchPaths) s.searchPathPtrs.push_back(p.c_str());

    auto sym = [&](const char* name) -> void* {
        return reinterpret_cast<void*>(GetProcAddress(s.api.mod, name));
    };
    s.api.init = reinterpret_cast<PfnInit>(sym("NVSDK_NGX_VULKAN_Init"));
    s.api.getCapabilityParameters =
        reinterpret_cast<PfnGetCapabilityParameters>(sym("NVSDK_NGX_VULKAN_GetCapabilityParameters"));
    s.api.createFeature = reinterpret_cast<PfnCreateFeature>(sym("NVSDK_NGX_VULKAN_CreateFeature"));
    s.api.createFeature1 = reinterpret_cast<PfnCreateFeature1>(sym("NVSDK_NGX_VULKAN_CreateFeature1"));
    s.api.evaluateFeature = reinterpret_cast<PfnEvaluateFeature>(sym("NVSDK_NGX_VULKAN_EvaluateFeature"));
    s.api.releaseFeature = reinterpret_cast<PfnReleaseFeature>(sym("NVSDK_NGX_VULKAN_ReleaseFeature"));
    s.api.shutdown1 = reinterpret_cast<PfnShutdown1>(sym("NVSDK_NGX_VULKAN_Shutdown1"));
    s.api.destroyParameters =
        reinterpret_cast<PfnDestroyParameters>(sym("NVSDK_NGX_VULKAN_DestroyParameters"));
    if (!s.api.init || !s.api.getCapabilityParameters || !s.api.createFeature1 ||
        !s.api.evaluateFeature || !s.api.releaseFeature || !s.api.shutdown1 ||
        !s.api.destroyParameters) {
        s.status = "nvngx.dll 缺少所需 NGX 导出函数（运行库版本不匹配）";
        FreeLibrary(s.api.mod);
        s.api = NgxApi{};
        return;
    }
#else
    s.status = "DLSS RR 仅支持 Windows/Vulkan";
#endif
}

// 尝试初始化NGX（幂等；失败记录状态）
bool EnsureInitialized() {
    if (s.attempted) return s.available;
    s.attempted = true;
    s.available = false;
    if (!VK::IsReady() || VK::Device() == VK_NULL_HANDLE || VK::Instance() == VK_NULL_HANDLE ||
        VK::PhysicalDevice() == VK_NULL_HANDLE) {
        s.status = "Vulkan 设备未就绪";
        return false;
    }
    LoadNgxModule();
    if (!s.api.mod) return false;

    // 应用数据目录（NGX写日志）：优先程序所在目录，只读时回退到用户目录/临时目录
    s.appDataPath = WritableAppDataDir();
    if (s.appDataPath.empty()) s.appDataPath = L".\\";

    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo.Path = s.searchPathPtrs.empty() ? nullptr : s.searchPathPtrs.data();
    info.PathListInfo.Length = static_cast<unsigned int>(s.searchPathPtrs.size());
    info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;

    // 应用ID：与NVIDIA Vulkan DLSS-RR官方示例相同（非0占位）
    constexpr unsigned long long kApplicationId = 0xbaadf00dbaadcafeull;
    const NVSDK_NGX_Result r = s.api.init(kApplicationId, s.appDataPath.c_str(), VK::Instance(),
                                          VK::PhysicalDevice(), VK::Device(), nullptr, nullptr, &info,
                                          NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(r)) {
        s.status = "NGX 初始化失败: " + ResultCodeHex(r) + "（" + ResultHint(r) + "）";
        return false;
    }
    NVSDK_NGX_Result pr = s.api.getCapabilityParameters(&s.params);
    if (NVSDK_NGX_FAILED(pr) || !s.params) {
        s.status = "获取 NGX 能力参数失败: " + ResultCodeHex(pr) + "（" + ResultHint(pr) + "）";
        s.api.shutdown1(VK::Device());
        return false;
    }
    // 能力查询：光追重建（DLSSD）是否对当前设备/驱动可用；为0时直接判为不可用并给出原因
    unsigned int avail = 0;
    if (NVSDK_NGX_SUCCEED(NVSDK_NGX_Parameter_GetUI(
            s.params, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &avail))) {
        if (DEBUG_INFO_LV > 0) {
            std::cout << "[DLSS-RR] NGX 已初始化, 光线重建可用=" << (avail ? "是" : "否") << std::endl;
        }
        if (!avail) {
            unsigned int needsDriver = 0, minMajor = 0, minMinor = 0;
            NVSDK_NGX_Parameter_GetUI(s.params, NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needsDriver);
            NVSDK_NGX_Parameter_GetUI(s.params, NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &minMajor);
            NVSDK_NGX_Parameter_GetUI(s.params, NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &minMinor);
            s.status = "当前设备/驱动不支持 DLSS 光线重建（NGX 光线重建可用=否";
            if (needsDriver) {
                s.status += "，需要更新 NVIDIA 显卡驱动";
                if (minMajor || minMinor) {
                    s.status += "到 " + std::to_string(minMajor) + "." + std::to_string(minMinor) + " 或更高版本";
                }
            } else {
                s.status += "；请确认程序目录含 nvngx.dll、_nvngx.dll、nvngx_dlssd.dll 且版本匹配";
            }
            s.status += "）";
            std::cerr << "[DLSS-RR] " << s.status << std::endl;
            s.api.shutdown1(VK::Device());
            return false;
        }
    } else if (DEBUG_INFO_LV > 0) {
        std::cout << "[DLSS-RR] NGX 已初始化（未提供光线重建能力查询结果）" << std::endl;
    }
    s.available = true;
    s.status = "可用";
    return true;
}

void DestroyFeature() {
    if (!s.handle) return;
    if (s.params) NVSDK_NGX_Parameter_SetI(s.params, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    if (s.api.releaseFeature) {
        const NVSDK_NGX_Result r = s.api.releaseFeature(s.handle);
        if (NVSDK_NGX_FAILED(r) && DEBUG_INFO_LV > 0) {
            std::cerr << "[DLSS-RR] 释放功能失败: " << ResultCodeHex(r) << std::endl;
        }
    }
    s.handle = nullptr;
    s.created = false;
    s.width = s.height = 0;
}

bool EnsureFeature(int width, int height) {
    if (s.created && s.handle && s.width == width && s.height == height) return true;
    // 尺寸变化（应用新分辨率/交换链重建）：先释放旧尺寸功能句柄，再按新尺寸重建；
    // 否则句柄仍存在会使下方创建分支被跳过、每帧评估失败并回退NRD/À-Trous。
    if (s.handle && (s.width != width || s.height != height)) {
        DestroyFeature();
    }
    if (s.available && !s.handle) {
        // 功能创建放在独立即时命令缓冲并等待完成（与官方示例一致），避免与帧录制交错
        NVSDK_NGX_DLSSD_Create_Params cp{};
        cp.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
        cp.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed; // 粗糙度打包在法线A通道
        cp.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_Linear;        // 输入为正view-space线性深度
        cp.InWidth = static_cast<unsigned int>(width);
        cp.InHeight = static_cast<unsigned int>(height);
        cp.InTargetWidth = static_cast<unsigned int>(width);      // DLAA档：输入=输出分辨率
        cp.InTargetHeight = static_cast<unsigned int>(height);
        cp.InPerfQualityValue = NVSDK_NGX_PerfQuality_Value_DLAA;
        cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
                                  NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;

        // 渲染预设：使用最新Transformer模型（E），六个质量档预设键统一设置（DLAA档亦需单独设置）。
        // 注意：Preset_F（RR2）在当前运行库中不受支持会输出全黑，勿选用。
        const int preset = NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E;
        NVSDK_NGX_Parameter_SetUI(s.params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA, preset);
        NVSDK_NGX_Parameter_SetUI(s.params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality, preset);
        NVSDK_NGX_Parameter_SetUI(s.params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality, preset);
        NVSDK_NGX_Parameter_SetUI(s.params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced, preset);
        NVSDK_NGX_Parameter_SetUI(s.params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance, preset);
        NVSDK_NGX_Parameter_SetUI(s.params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance, preset);

        NVSDK_NGX_Result r = NVSDK_NGX_Result_FAIL_NotInitialized;
        const bool submitted = VK::RunImmediate([&](VkCommandBuffer cmd) {
            r = NGX_VULKAN_CREATE_DLSSD_EXT1(VK::Device(), cmd, 1u, 1u, &s.handle, s.params, &cp);
        });
        if (!submitted || NVSDK_NGX_FAILED(r) || !s.handle) {
            s.status = "创建 DLSS RR 功能失败: " + ResultCodeHex(r) + "（" + ResultHint(r) + "）";
            if (DEBUG_INFO_LV > 0 || true) {
                std::cerr << "[DLSS-RR] " << s.status << std::endl;
            }
            s.handle = nullptr;
            s.available = false;
            return false;
        }
        s.width = width;
        s.height = height;
        s.created = true;
        s.status = "可用";
        std::cout << "[DLSS-RR] NGX 光线重建功能已创建: " << width << "x" << height
                  << " (DLAA, 线性深度, 法线+粗糙度打包, HDR, 预设 E/最新Transformer)" << std::endl;
        return true;
    }
    return false;
}

NVSDK_NGX_Resource_VK MakeImageResource(VK::ImgHandle h, bool readWrite) {
    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.baseMipLevel = 0;
    range.levelCount = 1;
    range.baseArrayLayer = 0;
    range.layerCount = 1;
    return NVSDK_NGX_Create_ImageView_Resource_VK(
        VK::GetFloatView(h), VK::GetFloatImage(h), range, VK::GetFloatFormat(h),
        static_cast<unsigned int>(VK::GetFloatWidth(h)), static_cast<unsigned int>(VK::GetFloatHeight(h)),
        readWrite);
}

} // namespace

// ---------------------------------------------------------------------------
// 实现NGX头文件声明的C接口（动态转发到nvngx.dll；参数接口按虚表槽位转发）
// ---------------------------------------------------------------------------
extern "C" {

void NVSDK_CONV NVSDK_NGX_Parameter_SetULL(NVSDK_NGX_Parameter* p, const char* name, unsigned long long v) {
    using Fn = void (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, unsigned long long);
    if (Fn fn = ParamSlot<Fn>(p, 7)) fn(p, name, v);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetF(NVSDK_NGX_Parameter* p, const char* name, float v) {
    using Fn = void (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, float);
    if (Fn fn = ParamSlot<Fn>(p, 6)) fn(p, name, v);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetD(NVSDK_NGX_Parameter* p, const char* name, double v) {
    using Fn = void (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, double);
    if (Fn fn = ParamSlot<Fn>(p, 5)) fn(p, name, v);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetUI(NVSDK_NGX_Parameter* p, const char* name, unsigned int v) {
    using Fn = void (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, unsigned int);
    if (Fn fn = ParamSlot<Fn>(p, 4)) fn(p, name, v);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetI(NVSDK_NGX_Parameter* p, const char* name, int v) {
    using Fn = void (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, int);
    if (Fn fn = ParamSlot<Fn>(p, 3)) fn(p, name, v);
}
void NVSDK_CONV NVSDK_NGX_Parameter_SetVoidPointer(NVSDK_NGX_Parameter* p, const char* name, void* v) {
    using Fn = void (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, void*);
    if (Fn fn = ParamSlot<Fn>(p, 0)) fn(p, name, v);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetULL(NVSDK_NGX_Parameter* p, const char* name,
                                                       unsigned long long* out) {
    using Fn = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, unsigned long long*);
    Fn fn = ParamSlot<Fn>(p, 15);
    return fn ? fn(p, name, out) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetF(NVSDK_NGX_Parameter* p, const char* name, float* out) {
    using Fn = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, float*);
    Fn fn = ParamSlot<Fn>(p, 14);
    return fn ? fn(p, name, out) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetD(NVSDK_NGX_Parameter* p, const char* name, double* out) {
    using Fn = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, double*);
    Fn fn = ParamSlot<Fn>(p, 13);
    return fn ? fn(p, name, out) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetUI(NVSDK_NGX_Parameter* p, const char* name, unsigned int* out) {
    using Fn = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, unsigned int*);
    Fn fn = ParamSlot<Fn>(p, 12);
    return fn ? fn(p, name, out) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetI(NVSDK_NGX_Parameter* p, const char* name, int* out) {
    using Fn = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, int*);
    Fn fn = ParamSlot<Fn>(p, 11);
    return fn ? fn(p, name, out) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_Parameter_GetVoidPointer(NVSDK_NGX_Parameter* p, const char* name, void** out) {
    using Fn = NVSDK_NGX_Result (NVSDK_CONV *)(NVSDK_NGX_Parameter*, const char*, void**);
    Fn fn = ParamSlot<Fn>(p, 8);
    return fn ? fn(p, name, out) : NVSDK_NGX_Result_FAIL_NotInitialized;
}

NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_Init(unsigned long long InApplicationId,
                                                 const wchar_t* InApplicationDataPath, VkInstance InInstance,
                                                 VkPhysicalDevice InPD, VkDevice InDevice,
                                                 PFN_vkGetInstanceProcAddr InGIPA, PFN_vkGetDeviceProcAddr InGDPA,
                                                 const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo,
                                                 NVSDK_NGX_Version InSDKVersion) {
    if (s.api.init)
        return s.api.init(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InGIPA, InGDPA,
                          InFeatureInfo, InSDKVersion);
    return NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_GetCapabilityParameters(NVSDK_NGX_Parameter** OutParameters) {
    return s.api.getCapabilityParameters ? s.api.getCapabilityParameters(OutParameters)
                                         : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer InCmdList,
                                                          NVSDK_NGX_Feature InFeatureID,
                                                          NVSDK_NGX_Parameter* InParameters,
                                                          NVSDK_NGX_Handle** OutHandle) {
    return s.api.createFeature ? s.api.createFeature(InCmdList, InFeatureID, InParameters, OutHandle)
                               : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_CreateFeature1(VkDevice InDevice, VkCommandBuffer InCmdList,
                                                           NVSDK_NGX_Feature InFeatureID,
                                                           NVSDK_NGX_Parameter* InParameters,
                                                           NVSDK_NGX_Handle** OutHandle) {
    return s.api.createFeature1 ? s.api.createFeature1(InDevice, InCmdList, InFeatureID, InParameters, OutHandle)
                                : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_EvaluateFeature(VkCommandBuffer InCmdList,
                                                             const NVSDK_NGX_Handle* InFeatureHandle,
                                                             const NVSDK_NGX_Parameter* InParameters,
                                                             PFN_NVSDK_NGX_ProgressCallback InCallback) {
    return s.api.evaluateFeature ? s.api.evaluateFeature(InCmdList, InFeatureHandle, InParameters, InCallback)
                                 : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_EvaluateFeature_C(VkCommandBuffer InCmdList,
                                                               const NVSDK_NGX_Handle* InFeatureHandle,
                                                               const NVSDK_NGX_Parameter* InParameters,
                                                               PFN_NVSDK_NGX_ProgressCallback_C InCallback) {
    (void)InCallback;
    return NVSDK_NGX_VULKAN_EvaluateFeature(InCmdList, InFeatureHandle, InParameters, nullptr);
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_ReleaseFeature(NVSDK_NGX_Handle* InHandle) {
    return s.api.releaseFeature ? s.api.releaseFeature(InHandle) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_Shutdown1(VkDevice InDevice) {
    return s.api.shutdown1 ? s.api.shutdown1(InDevice) : NVSDK_NGX_Result_FAIL_NotInitialized;
}
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_VULKAN_DestroyParameters(NVSDK_NGX_Parameter* InParameters) {
    return s.api.destroyParameters ? s.api.destroyParameters(InParameters)
                                   : NVSDK_NGX_Result_FAIL_NotInitialized;
}

} // extern "C"

namespace {

// 资源视图缓存：避免每帧反复查询（NGX只接受当前帧的VkImageView；图像句柄不变时视图不变）
struct EvalRes {
    NVSDK_NGX_Resource_VK colorIn, diffuseAlbedo, specularAlbedo, normalRoughness, depth, motion,
        specHitDist, colorOut;
};

} // namespace



bool DlssRrDenoiser::IsAvailable() {
    if (s.attempted) return s.available;
    return EnsureInitialized();
}

bool DlssRrDenoiser::IsInitialized() {
    return s.available;
}

const char* DlssRrDenoiser::StatusString() {
    return s.status.c_str();
}

bool DlssRrDenoiser::Denoise(const DlssRrInputs& in) {
    if (!in.width || !in.height || !in.colorIn || !in.diffuseAlbedo || !in.specularAlbedo ||
        !in.normalRoughness || !in.depth || !in.motionVectors || !in.specularHitDistance || !in.colorOut)
        return false;
    if (!EnsureInitialized()) return false;
    if (!EnsureFeature(in.width, in.height)) return false;

    EvalRes res{};
    res.colorIn = MakeImageResource(in.colorIn, false);
    res.diffuseAlbedo = MakeImageResource(in.diffuseAlbedo, false);
    res.specularAlbedo = MakeImageResource(in.specularAlbedo, false);
    res.normalRoughness = MakeImageResource(in.normalRoughness, false);
    res.depth = MakeImageResource(in.depth, false);
    res.motion = MakeImageResource(in.motionVectors, false);
    res.specHitDist = MakeImageResource(in.specularHitDistance, false);
    res.colorOut = MakeImageResource(in.colorOut, true);

    NVSDK_NGX_VK_DLSSD_Eval_Params eval{};
    eval.pInColor = &res.colorIn;
    eval.pInOutput = &res.colorOut;
    eval.pInDiffuseAlbedo = &res.diffuseAlbedo;
    eval.pInSpecularAlbedo = &res.specularAlbedo;
    eval.pInNormals = &res.normalRoughness;
    eval.pInRoughness = &res.normalRoughness; // ePacked：与法线同纹理的A通道
    eval.pInDepth = &res.depth;
    eval.pInMotionVectors = &res.motion;
    eval.pInSpecularHitDistance = &res.specHitDist;
    eval.InJitterOffsetX = -in.jitter.x; // 与本项目光线生成抖动方向相反（NGX约定，与官方示例一致）
    eval.InJitterOffsetY = -in.jitter.y;
    eval.InMVScaleX = 1.0f;
    eval.InMVScaleY = 1.0f;
    eval.InRenderSubrectDimensions.Width = static_cast<unsigned int>(in.width);
    eval.InRenderSubrectDimensions.Height = static_cast<unsigned int>(in.height);
    eval.InReset = in.resetHistory ? 1 : 0;
    eval.InPreExposure = 1.0f;
    eval.InExposureScale = 1.0f;
    // 与官方样例vk_denoise_dlssrr一致：GLM列主序矩阵直接传入即可（NGX按行主序+左乘解释，等价于原矩阵）
    eval.pInWorldToViewMatrix = const_cast<float*>(&in.worldToView[0][0]);
    eval.pInViewToClipMatrix = const_cast<float*>(&in.viewToClip[0][0]);

    const VkCommandBuffer cmd = VK::Cmd();
    if (cmd == VK_NULL_HANDLE) return false;
    const NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSSD_EXT(cmd, s.handle, s.params, &eval);
    if (NVSDK_NGX_FAILED(r)) {
        if (DEBUG_INFO_LV > 0) {
            std::cerr << "[DLSS-RR] EvaluateFeature 失败: " << ResultCodeHex(r) << "（" << ResultHint(r)
                      << "）" << std::endl;
        }
        return false;
    }
    return true;
}

void DlssRrDenoiser::ReleaseFeature() {
    DestroyFeature();
}

void DlssRrDenoiser::Release() {
    if (s.api.releaseFeature || s.api.destroyParameters || s.api.shutdown1) {
        DestroyFeature();
        if (s.params && s.api.destroyParameters) s.api.destroyParameters(s.params);
        s.params = nullptr;
        if (s.api.shutdown1 && VK::Device() != VK_NULL_HANDLE) s.api.shutdown1(VK::Device());
    }
#ifdef _WIN32
    if (s.api.mod) FreeLibrary(s.api.mod);
#endif
    s = DlssState{};
}

} // namespace Cubewright::RT
