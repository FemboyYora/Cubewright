// src/utils/json_config.cpp
// JSON配置工具：读取配置/字体/模型JSON文件，解析字体字形范围与模型属性、变换、材质等配置。
#include "pch.h"

namespace Cubewright::Utils {

json JsonConfig::GetFileData(const string& config_path) {
    std::ifstream file(config_path);
    if (!file.is_open()) {
        throw std::runtime_error("无法打开配置文件: " + config_path);
    }
    json config;
    file >> config;
    return config;
}

// 十六进制字符串转ImWchar
ImWchar JsonConfig::HexStringToImWchar(const string& hex_str) {
    unsigned int value;
    std::stringstream ss;
    ss << std::hex << hex_str;
    ss >> value;
    return static_cast<ImWchar>(value);
}
// 加载字体配置
FontConfig JsonConfig::LoadFontConfig(const string& config_path) {
    
    json config = GetFileData(config_path);

    FontConfig font_config;

    // 仅解析ImWideCharRanges（CustomChars已废弃）
    const auto& ranges = config["ImWideCharRanges"];

    // 基础拉丁字符
    for (const auto& hex_str : ranges["basic_latin_chars"]) {
        font_config.unicode_ranges.push_back(HexStringToImWchar(hex_str));
    }

    // 自定义字符集
    for (const auto& hex_str : ranges["custom_char_sets"]) {
        font_config.unicode_ranges.push_back(HexStringToImWchar(hex_str));
    }

    // 结束符
    font_config.unicode_ranges.push_back(0);

    return font_config;
}

}   // namespace Cubewright::Utils
