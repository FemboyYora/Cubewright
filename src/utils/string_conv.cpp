// src/utils/string_conv.cpp
// 字符串编码转换：UTF-8 与平台宽字符/本地编码之间的互转（Windows 使用 Win32 API，其他平台为内置 UTF-8 实现）。
#include "pch.h"

#ifdef _WIN32
#include <Windows.h>
#else
#include <cstddef>
#endif

namespace Cubewright {

#ifdef _WIN32
// Windows实现
wstring StringConvertor::U8_to_Wstring(const string& str) {
    if (str.empty()) return L"";
    
    int size_needed = MultiByteToWideChar(
        CP_UTF8, 0, 
        str.c_str(), (int)str.size(), 
        NULL, 0
    );
    
    wstring wstr(size_needed, 0);
    MultiByteToWideChar(
        CP_UTF8, 0, 
        str.c_str(), (int)str.size(), 
        &wstr[0], size_needed
    );
    
    return wstr;
}

string StringConvertor::Wstring_to_U8(const wstring& wstr) {
    if (wstr.empty()) return "";
    
    int size_needed = WideCharToMultiByte(
        CP_UTF8, 0,
        wstr.c_str(), (int)wstr.size(),
        NULL, 0, NULL, NULL
    );
    
    string str(size_needed, 0);
    WideCharToMultiByte(
        CP_UTF8, 0,
        wstr.c_str(), (int)wstr.size(),
        &str[0], size_needed,
        NULL, NULL
    );
    
    return str;
}

string StringConvertor::U8_to_Native(const string& str) {
    // Windows本地编码是ANSI
    wstring wstr = U8_to_Wstring(str);
    
    int size_needed = WideCharToMultiByte(
        CP_ACP, 0,
        wstr.c_str(), (int)wstr.size(),
        NULL, 0, NULL, NULL
    );
    
    string native(size_needed, 0);
    WideCharToMultiByte(
        CP_ACP, 0,
        wstr.c_str(), (int)wstr.size(),
        &native[0], size_needed,
        NULL, NULL
    );
    
    return native;
}

string StringConvertor::Native_to_U8(const string& str) {
    // Windows本地编码是ANSI
    int size_needed = MultiByteToWideChar(
        CP_ACP, 0,
        str.c_str(), (int)str.size(),
        NULL, 0
    );
    
    wstring wstr(size_needed, 0);
    MultiByteToWideChar(
        CP_ACP, 0,
        str.c_str(), (int)str.size(),
        &wstr[0], size_needed
    );
    
    return Wstring_to_U8(wstr);
}

#else
// macOS/Linux 实现：手写 UTF-8 <-> wchar_t 转换。
// 不使用 std::wstring_convert/std::codecvt（C++17 起弃用、C++26 移除）。
namespace {

void AppendUtf8CodePoint(string& out, char32_t cp) {
    if (cp > 0x10FFFF) cp = 0xFFFD;
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

} // namespace

wstring StringConvertor::U8_to_Wstring(const string& str) {
    wstring out;
    out.reserve(str.size());
    const auto* bytes = reinterpret_cast<const unsigned char*>(str.data());
    const size_t n = str.size();
    size_t i = 0;
    while (i < n) {
        const unsigned char c = bytes[i];
        char32_t cp = 0;
        size_t extra = 0;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F;
            extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F;
            extra = 2;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07;
            extra = 3;
        } else {
            out.push_back(static_cast<wchar_t>(0xFFFD));
            ++i;
            continue;
        }
        if (i + extra >= n) {
            out.push_back(static_cast<wchar_t>(0xFFFD));
            break;
        }
        bool valid = true;
        for (size_t k = 1; k <= extra; ++k) {
            const unsigned char cc = bytes[i + k];
            if ((cc & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            cp = (cp << 6) | (cc & 0x3F);
        }
        const bool overlong = (extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) ||
                              (extra == 3 && cp < 0x10000);
        const bool surrogate = (cp >= 0xD800 && cp <= 0xDFFF);
        if (!valid || overlong || surrogate || cp > 0x10FFFF) {
            out.push_back(static_cast<wchar_t>(0xFFFD));
            ++i;
            continue;
        }
        if constexpr (sizeof(wchar_t) >= 4) {
            out.push_back(static_cast<wchar_t>(cp));
        } else {
            if (cp <= 0xFFFF) {
                out.push_back(static_cast<wchar_t>(cp));
            } else {
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
            }
        }
        i += extra + 1;
    }
    return out;
}

string StringConvertor::Wstring_to_U8(const wstring& wstr) {
    string out;
    out.reserve(wstr.size());
    for (size_t i = 0; i < wstr.size(); ++i) {
        char32_t cp = static_cast<char32_t>(wstr[i]);
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < wstr.size()) {
                const char32_t low = static_cast<char32_t>(wstr[i + 1]);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    ++i;
                } else {
                    cp = 0xFFFD;
                }
            } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
        }
        AppendUtf8CodePoint(out, cp);
    }
    return out;
}

// 在非Windows系统上，本地编码通常是UTF-8
string StringConvertor::U8_to_Native(const string& str) {
    return str;
}

string StringConvertor::Native_to_U8(const string& str) {
    return str;
}

#endif

} // namespace Cubewright
