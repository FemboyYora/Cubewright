// src/core/MONITOR.cpp
// 系统监控实现：跨平台采集内存占用以及CPU型号、核心数与频率信息。
#include "pch.h"
#include "core/monitor.h"

namespace Cubewright::System {
namespace {
// CPUID /系统接口返回的CPU型号字符串常以空格补齐到固定长度（如48字节），
// 显示前去掉末尾空白，避免"CPU: xxx        , 3.79 GHz"中间出现大段留白。
void TrimTrailingSpaces(string& s) {
    while (!s.empty()) {
        const char c = s.back();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0') s.pop_back();
        else break;
    }
}
} // anonymous namespace
// 获取内存用量
float MONITOR::GetMemoryUsageMB() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return pmc.WorkingSetSize / (1024.0f * 1024.0f);
    }
#elif defined(__linux__)
    long rss = 0;
    FILE* fp = nullptr;
    if ((fp = fopen("/proc/self/statm", "r")) == nullptr) return -1;
    if (fscanf(fp, "%*s%ld", &rss) != 1) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    return (rss * sysconf(_SC_PAGESIZE)) / (1024.0f * 1024.0f);
#elif defined(__APPLE__)
    // macOS：使用Mach task_info读取进程常驻内存（resident_size，单位字节）
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        return static_cast<float>(info.resident_size) / (1024.0f * 1024.0f);
    }
#elif defined(__unix__)
    // 其他类Unix：getrusage的ru_maxrss（Linux为KB，BSD/macOS为字节）
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        return static_cast<float>(ru.ru_maxrss) / 1024.0f;
    }
#endif
    return -1.0f;
}

// 获取CPU信息(型号,时钟频率,核心数)
CPUInfo MONITOR::GetCPUInfo() {
    CPUInfo info{};
    info.physicalCores = 0;
    info.logicalCores = 0;
    info.clockSpeed = 0.0f;

#if defined(_WIN32)
    // Windows实现
    char cpuVendor[13] = {0};
    int cpuInfo[4] = {-1};

    // 获取CPU厂商
    __cpuid(cpuInfo, 0);
    *reinterpret_cast<int*>(cpuVendor) = cpuInfo[1];
    *reinterpret_cast<int*>(cpuVendor+4) = cpuInfo[3];
    *reinterpret_cast<int*>(cpuVendor+8) = cpuInfo[2];
    info.vendor = cpuVendor;

    // 获取CPU品牌
    char cpuBrand[0x40] = {0};
    __cpuid(cpuInfo, 0x80000000);
    unsigned int nExIds = cpuInfo[0];

    for (unsigned int i = 0x80000000; i <= nExIds; ++i) {
        __cpuid(cpuInfo, i);
        if (i == 0x80000002)
            memcpy(cpuBrand, cpuInfo, sizeof(cpuInfo));
        else if (i == 0x80000003)
            memcpy(cpuBrand + 16, cpuInfo, sizeof(cpuInfo));
        else if (i == 0x80000004)
            memcpy(cpuBrand + 32, cpuInfo, sizeof(cpuInfo));
    }
    info.brand = cpuBrand;

    // 获取核心信息
    SYSTEM_INFO sysInfo;
    GetSystemInfo(&sysInfo);
    info.logicalCores = sysInfo.dwNumberOfProcessors;

    // 物理核心需要特殊处理
    DWORD length = 0;
    GetLogicalProcessorInformation(NULL, &length);
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION* buffer =
        (SYSTEM_LOGICAL_PROCESSOR_INFORMATION*)malloc(length);
    if (buffer && GetLogicalProcessorInformation(buffer, &length)) {
        info.physicalCores = 0;
        for (DWORD i = 0; i < length / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION); i++) {
            if (buffer[i].Relationship == RelationProcessorCore) {
                info.physicalCores++;
            }
        }
    }
    free(buffer);
    if (info.physicalCores <= 0) info.physicalCores = info.logicalCores;

    // 获取时钟速度
    HKEY hKey;
    DWORD speedMHz = 0;
    DWORD size = sizeof(speedMHz);

    // 使用ANSI字符串版本
    const char* subKey = "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    const char* valueName = "~MHz";

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
        subKey,
        0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        if (RegQueryValueExA(hKey, valueName, NULL, NULL,
            reinterpret_cast<LPBYTE>(&speedMHz), &size) == ERROR_SUCCESS) {
            info.clockSpeed = speedMHz / 1000.0f;
        }
        RegCloseKey(hKey);
    } else {
        // 如果注册表读取失败，使用默认值
        info.clockSpeed = 3.0f;
    }

#elif defined(__linux__)
    // Linux实现
    std::ifstream cpuinfo("/proc/cpuinfo");
    string line;
    std::set<string> physicalIds;
    std::set<string> coreIds;

    while (std::getline(cpuinfo, line)) {
        if (line.find("vendor_id") == 0) {
            info.vendor = line.substr(line.find(":") + 2);
        } else if (line.find("model name") == 0) {
            info.brand = line.substr(line.find(":") + 2);
        } else if (line.find("physical id") == 0) {
            physicalIds.insert(line);
        } else if (line.find("core id") == 0) {
            coreIds.insert(line);
        } else if (line.find("cpu MHz") == 0) {
            string speedStr = line.substr(line.find(":") + 2);
            try {
                float speedMHz = std::stof(speedStr);
                info.clockSpeed = speedMHz / 1000.0f;
            } catch (...) {
                // 忽略格式异常的cpu MHz行
            }
        }
    }

    info.logicalCores = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
    if (info.logicalCores <= 0) {
        info.logicalCores = static_cast<int>(std::thread::hardware_concurrency());
    }
    info.physicalCores = static_cast<int>(physicalIds.size() * coreIds.size());
    if (info.physicalCores <= 0 || info.physicalCores > info.logicalCores) {
        info.physicalCores = info.logicalCores;
    }

    // 如果未能获取时钟速度，使用默认值
    if (info.clockSpeed <= 0.0f) {
        info.clockSpeed = 2.5f;
    }

#elif defined(__APPLE__)
    // macOS实现（Intel与Apple Silicon通用；部分sysctl键在Apple Silicon上不存在，需容错）
    char buffer[256];
    size_t size = sizeof(buffer);

    // 获取品牌
    if (sysctlbyname("machdep.cpu.brand_string", buffer, &size, NULL, 0) == 0) {
        info.brand = buffer;
    } else {
        size = sizeof(buffer);
        if (sysctlbyname("hw.model", buffer, &size, NULL, 0) == 0) {
            info.brand = buffer;
        }
    }

    // 获取厂商
    size = sizeof(buffer);
    if (sysctlbyname("machdep.cpu.vendor", buffer, &size, NULL, 0) == 0) {
        info.vendor = buffer;
    }
#if defined(__aarch64__) || defined(__arm64__)
    if (info.vendor.empty()) info.vendor = "Apple";
#endif

    // 获取物理核心数
    int physicalCores = 0;
    size = sizeof(physicalCores);
    if (sysctlbyname("hw.physicalcpu", &physicalCores, &size, NULL, 0) == 0) {
        info.physicalCores = physicalCores;
    }

    // 获取逻辑核心数
    int logicalCores = 0;
    size = sizeof(logicalCores);
    if (sysctlbyname("hw.logicalcpu", &logicalCores, &size, NULL, 0) == 0) {
        info.logicalCores = logicalCores;
    }
    if (info.logicalCores <= 0) {
        info.logicalCores = static_cast<int>(std::thread::hardware_concurrency());
    }
    if (info.physicalCores <= 0 || info.physicalCores > info.logicalCores) {
        info.physicalCores = info.logicalCores;
    }

    // 获取时钟速度（Apple Silicon不提供hw.cpufrequency，失败时使用默认值）
    uint64_t freq = 0;
    size = sizeof(freq);
    if (sysctlbyname("hw.cpufrequency", &freq, &size, NULL, 0) == 0 && freq > 0) {
        info.clockSpeed = freq / 1000000000.0f;
    } else {
        info.clockSpeed = 3.0f;
    }

#endif

    TrimTrailingSpaces(info.brand);
    return info;
}

void Runfn() {
    // 获取CPU信息
    CPUInfo cpuInfo = MONITOR::GetCPUInfo();

    // 打印系统信息
    std::cout << "===== System Information =====\n";
    std::cout << "CPU Vendor: " << cpuInfo.vendor << "\nCPU: " << cpuInfo.brand << std::endl;

    std::cout
        << "核心数: " << cpuInfo.physicalCores << "核"
        << cpuInfo.logicalCores << "线程; 时钟频率: " << cpuInfo.clockSpeed
        << " GHz\n============================="
    << std::endl;
}
}   // namespace Cubewright::System
