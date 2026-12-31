// src/utils/paths.cpp
// 跨平台路径工具：定位可执行文件目录、解析资源根目录与拼接资源路径。
#include "pch.h"
#include "utils/paths.h"

#include <cstdlib>
#ifdef _WIN32
#include <shellapi.h>
#include <shlobj.h>
#endif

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
        // 缓冲区不足：扩容重试；Windows路径上限约32767，超过则放弃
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
    // 解析符号链接与".."（例如/usr/bin/cubewright -> /opt/...），失败则保留原路径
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

        // 1.显式环境变量覆盖（便于安装/测试时指定资源目录）
        if (const char* env = std::getenv("CUBEWRIGHT_RESOURCE_DIR"); env && *env) {
            const fs::path overridePath(env);
            if (isDir(overridePath)) return accept(overridePath);
        }

        // 2.基于可执行文件位置查找
        std::vector<fs::path> candidates;
        const std::string exeDir = ExecutableDir();
        if (!exeDir.empty()) {
            const fs::path exe(exeDir);
            candidates.push_back(exe / ".." / "resources");   // 源码树布局：bin/Cubewright -> ../resources
            candidates.push_back(exe / "resources");          // 便携/安装布局：可执行文件旁放resources/
            candidates.push_back(exe / ".." / "Resources");   // macOS .app：Contents/MacOS -> Contents/Resources
        }

        // 3.兼容旧启动方式（工作目录为bin/或工程根）
        const fs::path cwd = fs::current_path(ec);
        if (!ec && !cwd.empty()) {
            candidates.push_back(cwd / ".." / "resources");
            candidates.push_back(cwd / "resources");
        }

        // 4.编译期源码目录兜底（非标准输出目录直接运行时仍可找到资源）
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

namespace {
std::string s_ProjectsOverride;
std::string s_ProjectsDirCache;
bool s_ProjectsDirDirty = true;

std::string TrimPath(const std::string& raw) {
    size_t b = raw.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = raw.find_last_not_of(" \t\r\n");
    return raw.substr(b, e - b + 1);
}
} // namespace

std::string DocumentsDir() {
    std::error_code ec;
#ifdef _WIN32
    wchar_t buf[MAX_PATH] = L"";
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL | CSIDL_FLAG_CREATE, nullptr, 0, buf)) && buf[0] != L'\0') {
        const std::string utf8 = StringConvertor::Wstring_to_U8(buf);
        if (!utf8.empty()) return NormalizePath(fs::path(utf8));
    }
#else
    if (const char* home = std::getenv("HOME"); home && *home) {
        return NormalizePath(fs::path(home) / "Documents");
    }
#endif
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile) {
        return NormalizePath(fs::path(profile) / "Documents");
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return NormalizePath(fs::path(home) / "Documents");
    }
    // 极端兜底：可执行文件所在目录
    const std::string exeDir = ExecutableDir();
    return exeDir.empty() ? NormalizePath(fs::current_path(ec)) : exeDir;
}

std::string UserDataDir() {
    static const std::string dir = NormalizePath(fs::path(DocumentsDir()) / "Cubewright");
    return dir;
}

std::string DefaultProjectsDir() {
    static const std::string dir = NormalizePath(fs::path(UserDataDir()) / "Projects");
    return dir;
}

void SetProjectsDirOverride(const std::string& dir) {
    const std::string trimmed = TrimPath(dir);
    s_ProjectsOverride = trimmed.empty() ? std::string() : NormalizePath(fs::path(trimmed));
    s_ProjectsDirDirty = true;
}

const std::string& ProjectsDir() {
    if (s_ProjectsDirDirty) {
        s_ProjectsDirCache = s_ProjectsOverride.empty() ? DefaultProjectsDir() : s_ProjectsOverride;
        s_ProjectsDirDirty = false;
    }
    return s_ProjectsDirCache;
}

bool EnsureUserDirs(std::string* error) {
    std::error_code ec;
    fs::create_directories(fs::path(ProjectsDir()), ec);
    if (ec) {
        if (error) *error = "无法创建项目目录: " + ProjectsDir();
        return false;
    }
    ec.clear();
    fs::create_directories(fs::path(SavesDir()), ec);
    if (ec) {
        if (error) *error = "无法创建存档目录: " + SavesDir();
        return false;
    }
    return true;
}

std::string SavesDir() {
    return NormalizePath(fs::path(UserDataDir()) / "Saves");
}

bool OpenDirectory(const std::string& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(dir), ec);
    if (ec || p.empty()) p = fs::path(dir);
    ec.clear();
    if (!fs::is_directory(p, ec) || ec) return false;
#ifdef _WIN32
    const std::wstring wpath = p.wstring();
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(r) > 32;
#elif defined(__APPLE__)
    const std::string cmd = "open \"" + p.string() + "\"";
    return std::system(cmd.c_str()) == 0;
#else
    const std::string cmd = "xdg-open \"" + p.string() + "\" >/dev/null 2>&1 &";
    return std::system(cmd.c_str()) == 0;
#endif
}

bool MoveToRecycleBin(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(path), ec);
    if (ec || p.empty()) p = fs::absolute(fs::path(path), ec).lexically_normal();
    ec.clear();
    if (!fs::exists(p, ec) || ec) return false;
    const bool isDir = fs::is_directory(p, ec);
#ifdef _WIN32
    // SHFileOperation需要双NUL结尾的宽字符路径；目录末尾加反斜杠避免部分系统下误判
    std::wstring from = StringConvertor::U8_to_Wstring(p.generic_string());
    for (wchar_t& ch : from) if (ch == L'/') ch = L'\\';
    if (isDir && (from.empty() || from.back() != L'\\')) from.push_back(L'\\');
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    const int ret = SHFileOperationW(&op);
    if (ret != 0 || op.fAnyOperationsAborted) return false;
    ec.clear();
    return !fs::exists(p, ec);
#else
    // 非Windows平台暂以直接删除作为回退（目标平台为Windows）
    const std::uintmax_t removed = fs::remove_all(p, ec);
    return !ec && removed > 0;
#endif
}

bool ShowInExplorer(const std::string& filePath) {
    if (filePath.empty()) return false;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(filePath), ec);
    if (ec || p.empty()) p = fs::absolute(fs::path(filePath), ec).lexically_normal();
    if (!fs::exists(p, ec) || ec) return false;
#ifdef _WIN32
    std::wstring native = p.wstring();
    for (wchar_t& ch : native) if (ch == L'/') ch = L'\\';
    const std::wstring params = L"/select,\"" + native + L"\"";
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(r) > 32;
#elif defined(__APPLE__)
    const std::string cmd = "open -R \"" + p.string() + "\"";
    return std::system(cmd.c_str()) == 0;
#else
    return OpenDirectory(p.parent_path().string());
#endif
}

bool OpenFile(const std::string& filePath) {
    if (filePath.empty()) return false;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(filePath), ec);
    if (ec || p.empty()) p = fs::absolute(fs::path(filePath), ec).lexically_normal();
    if (!fs::is_regular_file(p, ec) || ec) return false;
#ifdef _WIN32
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", p.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(r) > 32;
#elif defined(__APPLE__)
    const std::string cmd = "open \"" + p.string() + "\"";
    return std::system(cmd.c_str()) == 0;
#else
    const std::string cmd = "xdg-open \"" + p.string() + "\" >/dev/null 2>&1 &";
    return std::system(cmd.c_str()) == 0;
#endif
}

} // namespace Cubewright::Paths
