// src/utils/paths.cpp
// 跨平台路径工具：定位可执行文件目录、解析资源根目录与拼接资源路径。
#include "pch.h"
#include "utils/paths.h"

#include <cstdlib>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif !defined(_WIN32)
#include <unistd.h>
#endif

namespace Cubewright::Paths {
namespace fs = std::filesystem;

namespace {

std::string NormalizePath(const fs::path& p) {
    return p.lexically_normal().generic_string();
}

// 查询当前可执行文件的绝对/相对路径（失败返回空路径）
fs::path QueryExecutablePath() {
#ifdef _WIN32
    std::vector<wchar_t> buffer(1024);
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) return {};
        if (len < buffer.size() - 1) return fs::path(std::wstring(buffer.data(), len));
        // 缓冲区不足：扩容重试；Windows 路径上限约 32767，超过则放弃
        if (buffer.size() >= 32768) return {};
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) return {};
    std::vector<char> buffer(size);
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
    return fs::path(buffer.data());
#elif defined(__linux__)
    std::vector<char> buffer(1024);
    for (;;) {
        const ssize_t len = readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
        if (len < 0) return {};
        if (static_cast<size_t>(len) < buffer.size() - 1) {
            buffer[static_cast<size_t>(len)] = '\0';
            return fs::path(buffer.data());
        }
        if (buffer.size() >= (1u << 20)) return {};
        buffer.resize(buffer.size() * 2);
    }
#else
    return {};
#endif
}

} // namespace

std::string ExecutableDir() {
    std::error_code ec;
    fs::path exe = QueryExecutablePath();
    if (exe.empty()) return {};
    // 解析符号链接与 ".."（例如 /usr/bin/cubewright -> /opt/...），失败则保留原路径
    fs::path canonical = fs::weakly_canonical(exe, ec);
    if (!ec && !canonical.empty()) exe = canonical;
    return NormalizePath(exe.parent_path());
}

const std::string& ResourcesDir() {
    static const std::string dir = []() -> std::string {
        std::error_code ec;
        auto isDir = [&ec](const fs::path& p) {
            ec.clear();
            return !p.empty() && fs::is_directory(p, ec) && !ec;
        };
        auto accept = [&ec](const fs::path& p) {
            ec.clear();
            fs::path normalized = fs::weakly_canonical(p, ec);
            if (ec || normalized.empty()) normalized = p;
            return NormalizePath(normalized);
        };

        // 1. 显式环境变量覆盖（便于安装/测试时指定资源目录）
        if (const char* env = std::getenv("CUBEWRIGHT_RESOURCE_DIR"); env && *env) {
            const fs::path overridePath(env);
            if (isDir(overridePath)) return accept(overridePath);
        }

        // 2. 基于可执行文件位置查找
        std::vector<fs::path> candidates;
        const std::string exeDir = ExecutableDir();
        if (!exeDir.empty()) {
            const fs::path exe(exeDir);
            candidates.push_back(exe / ".." / "resources");   // 源码树布局：bin/Cubewright -> ../resources
            candidates.push_back(exe / "resources");          // 便携/安装布局：可执行文件旁放 resources/
            candidates.push_back(exe / ".." / "Resources");   // macOS .app：Contents/MacOS -> Contents/Resources
        }

        // 3. 兼容旧启动方式（工作目录为 bin/ 或工程根）
        const fs::path cwd = fs::current_path(ec);
        if (!ec && !cwd.empty()) {
            candidates.push_back(cwd / ".." / "resources");
            candidates.push_back(cwd / "resources");
        }

        // 4. 编译期源码目录兜底（非标准输出目录直接运行时仍可找到资源）
#ifdef CUBEWRIGHT_SOURCE_DIR
        candidates.push_back(fs::path(CUBEWRIGHT_SOURCE_DIR) / "resources");
#endif

        for (const fs::path& candidate : candidates) {
            if (isDir(candidate)) return accept(candidate);
        }
        return std::string("resources");
    }();
    return dir;
}

std::string ResourcePath(const std::string& relativePath) {
    std::string rel = relativePath;
    for (char& c : rel) {
        if (c == '\\') c = '/';
    }
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());

    const std::string& root = ResourcesDir();
    if (rel.empty()) return root;
    if (root.empty() || root == "." ) return rel;
    if (root.back() == '/') return root + rel;
    return root + "/" + rel;
}

} // namespace Cubewright::Paths
