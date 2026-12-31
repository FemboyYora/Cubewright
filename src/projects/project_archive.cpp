// src/projects/project_archive.cpp
// 项目存档解析：读取 <目录名>.cwproj（cubewright.cwproj/1）并做字段级校验。
// 所有错误/警告均携带 文件+ JSON路径（如"$.models[0].path"），便于直接定位坏数据。
#include "pch.h"
#include "projects/project_archive.h"
#include "utils/defines.h"

namespace fs = std::filesystem;

namespace Cubewright::Projects {

namespace {

std::string TypeName(const json& v) {
    if (v.is_null()) return "null";
    if (v.is_boolean()) return "boolean";
    if (v.is_number()) return "number";
    if (v.is_string()) return "string";
    if (v.is_array()) return "array";
    if (v.is_object()) return "object";
    return "unknown";
}

std::string JoinPath(const std::string& base, const std::string& key) {
    return (base == "$") ? ("$." + key) : (base + "." + key);
}

std::string JoinIndex(const std::string& base, size_t i) {
    return base + "[" + std::to_string(i) + "]";
}

struct Ctx {
    ProjectArchive& a;
    std::string file;
    bool ok = true;

    void err(const std::string& path, const std::string& msg) {
        a.errors.push_back({file, path, msg});
        ok = false;
    }
    void warn(const std::string& path, const std::string& msg) {
        a.warnings.push_back({file, path, msg});
    }
};

// 未知字段警告（保留原始组件类对象请勿传入）
void CheckKeys(Ctx& c, const json& obj, const std::string& base,
               std::initializer_list<const char*> allowed) {
    if (!obj.is_object()) return;
    for (const auto& [key, val] : obj.items()) {
        bool known = false;
        for (const char* k : allowed) {
            if (key == k) { known = true; break; }
        }
        if (!known) c.warn(JoinPath(base, key), "未知字段（已忽略）");
    }
}

bool ReadString(Ctx& c, const json& obj, const char* key, std::string& out,
                const std::string& base, bool required, const std::string& def = "") {
    if (!obj.contains(key)) {
        if (required) { c.err(JoinPath(base, key), "缺少必填字段（字符串）"); return false; }
        out = def;
        return true;
    }
    const json& v = obj[key];
    if (!v.is_string()) {
        c.err(JoinPath(base, key), std::string("应为字符串，实际为 ") + TypeName(v));
        return false;
    }
    out = v.get<std::string>();
    return true;
}

bool ReadNumber(Ctx& c, const json& obj, const char* key, float& out,
                const std::string& base, bool required, float def = 0.0f) {
    if (!obj.contains(key)) {
        if (required) { c.err(JoinPath(base, key), "缺少必填字段（数字）"); return false; }
        out = def;
        return true;
    }
    const json& v = obj[key];
    if (!v.is_number()) {
        c.err(JoinPath(base, key), std::string("应为数字，实际为 ") + TypeName(v));
        return false;
    }
    out = v.get<float>();
    return true;
}

bool ReadBool(Ctx& c, const json& obj, const char* key, bool& out,
              const std::string& base, bool def) {
    if (!obj.contains(key)) { out = def; return true; }
    const json& v = obj[key];
    if (!v.is_boolean()) {
        c.err(JoinPath(base, key), std::string("应为布尔值，实际为 ") + TypeName(v));
        return false;
    }
    out = v.get<bool>();
    return true;
}

bool ReadVec3(Ctx& c, const json& obj, const char* key, vec3& out,
              const std::string& base, bool required, vec3 def) {
    if (!obj.contains(key)) {
        if (required) { c.err(JoinPath(base, key), "缺少必填字段（三维数组 [x,y,z]）"); return false; }
        out = def;
        return true;
    }
    const json& v = obj[key];
    const std::string path = JoinPath(base, key);
    if (!v.is_array() || v.size() < 3) {
        c.err(path, std::string("应为长度 3 的数字数组 [x,y,z]，实际为 ") + TypeName(v));
        return false;
    }
    float f[3] = {0.0f, 0.0f, 0.0f};
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        if (!v[i].is_number()) {
            c.err(path + "[" + std::to_string(i) + "]", std::string("应为数字，实际为 ") + TypeName(v[i]));
            ok = false;
        } else {
            f[i] = v[i].get<float>();
        }
    }
    if (ok) out = vec3(f[0], f[1], f[2]);
    return ok;
}

bool ReadVec2(Ctx& c, const json& obj, const char* key, vec2& out,
              const std::string& base, bool required, vec2 def) {
    if (!obj.contains(key)) {
        if (required) { c.err(JoinPath(base, key), "缺少必填字段（二维数组 [x,y]）"); return false; }
        out = def;
        return true;
    }
    const json& v = obj[key];
    const std::string path = JoinPath(base, key);
    if (!v.is_array() || v.size() < 2) {
        c.err(path, std::string("应为长度 2 的数字数组 [x,y]，实际为 ") + TypeName(v));
        return false;
    }
    float f[2] = {0.0f, 0.0f};
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        if (!v[i].is_number()) {
            c.err(path + "[" + std::to_string(i) + "]", std::string("应为数字，实际为 ") + TypeName(v[i]));
            ok = false;
        } else {
            f[i] = v[i].get<float>();
        }
    }
    if (ok) out = vec2(f[0], f[1]);
    return ok;
}

bool ReadNumberArray(Ctx& c, const json& obj, const char* key, std::vector<float>& out,
                     const std::string& base, const std::vector<float>& def) {
    if (!obj.contains(key)) { out = def; return true; }
    const json& v = obj[key];
    const std::string path = JoinPath(base, key);
    if (!v.is_array()) {
        c.err(path, std::string("应为数字数组，实际为 ") + TypeName(v));
        return false;
    }
    std::vector<float> arr;
    bool ok = true;
    for (size_t i = 0; i < v.size(); ++i) {
        if (!v[i].is_number()) {
            c.err(path + "[" + std::to_string(i) + "]", std::string("应为数字，实际为 ") + TypeName(v[i]));
            ok = false;
        } else {
            arr.push_back(v[i].get<float>());
        }
    }
    if (ok) out = std::move(arr);
    return ok;
}

// id：全局唯一，小写字母开头，仅[a-z0-9_.]
bool ValidateId(Ctx& c, const std::string& id, const std::string& path,
                std::unordered_set<std::string>& used) {
    if (id.empty()) { c.err(path, "id 不能为空"); return false; }
    const bool firstOk = (id[0] >= 'a' && id[0] <= 'z');
    bool restOk = true;
    for (size_t i = 1; i < id.size(); ++i) {
        const char ch = id[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.')) {
            restOk = false;
            break;
        }
    }
    if (!firstOk || !restOk) {
        c.err(path, "id \"" + id + "\" 非法：需以小写字母开头，仅允许小写字母/数字/下划线/点");
        return false;
    }
    if (!used.insert(id).second) {
        c.err(path, "id \"" + id + "\" 重复（同一项目内所有对象 id 必须唯一）");
        return false;
    }
    return true;
}

// 相对场景目录的路径校验：拒绝绝对路径、盘符与 ".."；统一为 '/' 分隔
bool ValidateRelPath(Ctx& c, const json& obj, const char* key, std::string& out,
                     const std::string& base, bool required) {
    std::string raw;
    if (!ReadString(c, obj, key, raw, base, required)) return false;
    if (raw.empty()) {
        if (required) { c.err(JoinPath(base, key), "路径不能为空"); return false; }
        out.clear();
        return true;
    }
    const std::string path = JoinPath(base, key);
    std::string norm = raw;
    std::replace(norm.begin(), norm.end(), '\\', '/');
    fs::path p(norm);
    if (p.is_absolute() || p.has_root_name() || (!norm.empty() && norm[0] == '/')) {
        c.err(path, "必须为相对于项目目录的路径，不能是绝对路径: \"" + raw + "\"");
        return false;
    }
    std::string joined;
    for (const auto& part : p) {
        const std::string s = part.generic_string();
        if (s.empty() || s == ".") continue;
        if (s == "..") {
            c.err(path, "路径不能越出项目目录（不允许 \"..\"）: \"" + raw + "\"");
            return false;
        }
        if (!joined.empty()) joined += '/';
        joined += s;
    }
    if (joined.empty()) { c.err(path, "路径无效: \"" + raw + "\""); return false; }
    out = joined;
    return true;
}

bool ReadJsonFile(Ctx& c, const fs::path& full, json& out) {
    std::error_code ec;
    if (!fs::exists(full, ec) || !fs::is_regular_file(full, ec)) {
        c.err("$", "文件不存在: " + full.generic_string());
        return false;
    }
    std::ifstream ifs(full);
    if (!ifs.is_open()) {
        c.err("$", "无法打开文件: " + full.generic_string());
        return false;
    }
    try {
        ifs >> out;
    } catch (const json::exception& e) {
        c.err("$", std::string("JSON 解析失败: ") + e.what());
        return false;
    }
    return true;
}

// 解析一个段落；若段落为{"$ref": "parts/xxx.json"}则从外部文件读取并切换错误文件名
json ResolveSection(Ctx& c, const json& parent, const char* key, const string& projectDir,
                    std::string& activeFile, const std::string& baseFile) {
    activeFile = baseFile;
    if (!parent.contains(key)) return json();
    const json& v = parent[key];
    if (v.is_object() && v.size() == 1 && v.contains("$ref")) {
        const std::string path = JoinPath("$", key);
        std::string raw;
        if (!v["$ref"].is_string()) {
            c.err(path + ".$ref", std::string("$ref 应为字符串，实际为 ") + TypeName(v["$ref"]));
            return json();
        }
        std::string rel;
        if (!ValidateRelPath(c, v, "$ref", rel, path, true)) return json();
        json out;
        activeFile = rel;
        c.file = rel;
        if (!ReadJsonFile(c, fs::path(projectDir) / rel, out)) {
            activeFile = baseFile;
            c.file = baseFile;
            return json();
        }
        return out;
    }
    return v;
}

// ------------------------------------------------------------------ manifest: meta / defaults
void ParseMeta(Ctx& c, const json& root, ProjectArchive& a) {
    a.meta.id = a.projectId;
    a.meta.name = a.projectId;
    if (root.contains("id")) {
        std::string id;
        if (ReadString(c, root, "id", id, "$", true)) {
            // 场景id可与目录名不同，但同样要求合法标识符
            std::unordered_set<std::string> dummy;
            if (ValidateId(c, id, "$.id", dummy)) a.meta.id = id;
        }
    } else {
        c.warn("$.id", "缺少 id，使用目录名 \"" + a.projectId + "\"");
    }
    if (!root.contains("meta")) {
        c.warn("$.meta", "缺少 meta，使用默认元数据");
        return;
    }
    if (!root["meta"].is_object()) {
        c.err("$.meta", std::string("应为对象，实际为 ") + TypeName(root["meta"]));
        return;
    }
    const json& m = root["meta"];
    CheckKeys(c, m, "$.meta", {"name", "description", "author", "version", "tags", "preview"});
    if (ReadString(c, m, "name", a.meta.name, "$.meta", true)) {}
    ReadString(c, m, "description", a.meta.description, "$.meta", false);
    ReadString(c, m, "author", a.meta.author, "$.meta", false);
    ReadString(c, m, "version", a.meta.version, "$.meta", false);
    ReadString(c, m, "preview", a.meta.preview, "$.meta", false);
    if (m.contains("tags")) {
        if (!m["tags"].is_array()) {
            c.err("$.meta.tags", std::string("应为字符串数组，实际为 ") + TypeName(m["tags"]));
        } else {
            for (size_t i = 0; i < m["tags"].size(); ++i) {
                if (!m["tags"][i].is_string()) {
                    c.err(JoinIndex("$.meta.tags", i), std::string("应为字符串，实际为 ") + TypeName(m["tags"][i]));
                } else {
                    a.meta.tags.push_back(m["tags"][i].get<std::string>());
                }
            }
        }
    }
}

void ParseDefaults(Ctx& c, const json& root, ProjectArchive& a) {
    if (!root.contains("defaults")) return;
    const json& d = root["defaults"];
    if (!d.is_object()) {
        c.err("$.defaults", std::string("应为对象，实际为 ") + TypeName(d));
        return;
    }
    CheckKeys(c, d, "$.defaults", {"camera", "environment"});
    if (d.contains("camera")) {
        const json& cam = d["camera"];
        const std::string base = "$.defaults.camera";
        if (!cam.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(cam));
        } else {
            a.camera.present = true;
            CheckKeys(c, cam, base, {"position", "rotation", "yaw", "pitch", "attributes"});
            ReadVec3(c, cam, "position", a.camera.position, base, false, a.camera.position);
            vec2 rot(a.camera.yaw, a.camera.pitch);
            ReadVec2(c, cam, "rotation", rot, base, false, rot);
            a.camera.yaw = rot.x;
            a.camera.pitch = rot.y;
            ReadNumber(c, cam, "yaw", a.camera.yaw, base, false, a.camera.yaw);
            ReadNumber(c, cam, "pitch", a.camera.pitch, base, false, a.camera.pitch);
            if (cam.contains("attributes")) {
                const json& at = cam["attributes"];
                const std::string abase = base + ".attributes";
                if (!at.is_object()) {
                    c.err(abase, std::string("应为对象，实际为 ") + TypeName(at));
                } else {
                    CheckKeys(c, at, abase, {"movement_speed", "mouse_sensitivity", "mouse_senstivity", "fov", "jump_force", "near", "far"});
                    ReadNumber(c, at, "movement_speed", a.camera.movementSpeed, abase, false, a.camera.movementSpeed);
                    if (at.contains("mouse_sensitivity")) {
                        ReadNumber(c, at, "mouse_sensitivity", a.camera.mouseSensitivity, abase, false, a.camera.mouseSensitivity);
                    } else if (at.contains("mouse_senstivity")) { // 旧拼写兼容
                        ReadNumber(c, at, "mouse_senstivity", a.camera.mouseSensitivity, abase, false, a.camera.mouseSensitivity);
                    }
                    ReadNumber(c, at, "fov", a.camera.fov, abase, false, a.camera.fov);
                }
            }
        }
    }
    if (d.contains("environment")) {
        const json& e = d["environment"];
        const std::string base = "$.defaults.environment";
        if (!e.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(e));
        } else {
            a.environment.present = true;
            CheckKeys(c, e, base, {"ambient", "sky", "ground"});
            ReadVec3(c, e, "ambient", a.environment.ambient, base, false, a.environment.ambient);
            ReadVec3(c, e, "sky", a.environment.sky, base, false, a.environment.sky);
            ReadVec3(c, e, "ground", a.environment.ground, base, false, a.environment.ground);
        }
    }
}

// ------------------------------------------------------------------ manifest: models
void ParseModels(Ctx& c, const json& arr, ProjectArchive& a, const string& projectDir,
                 std::unordered_set<std::string>& used) {
    if (!arr.is_array()) {
        c.err("$.models", std::string("应为数组，实际为 ") + TypeName(arr));
        return;
    }
    for (size_t i = 0; i < arr.size(); ++i) {
        const std::string base = JoinIndex("$.models", i);
        const json& o = arr[i];
        if (!o.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(o));
            continue;
        }
        CheckKeys(c, o, base, {"id", "name", "type", "path", "prefab", "icon_path", "description", "shaders",
                               "transform", "loaded", "lod", "tags"});
        ArchiveModel m;
        if (!ReadString(c, o, "id", m.id, base, true)) continue;
        ValidateId(c, m.id, base + ".id", used);
        ReadString(c, o, "name", m.name, base, false, m.id);
        ReadString(c, o, "type", m.type, base, false, "model.project");
        ReadString(c, o, "description", m.description, base, false);
        ReadString(c, o, "prefab", m.prefab, base, false);
        if (!m.prefab.empty()) {
            // 引用共享预制体模型：路径由resources/prefabs/<prefab>/config.json提供
            if (m.prefab.find_first_of("/\\") != std::string::npos || m.prefab.find("..") != std::string::npos) {
                c.err(base + ".prefab", "预制体名非法（不能包含路径分隔符或 ..）: \"" + m.prefab + "\"");
                continue;
            }
            std::error_code ec;
            if (!fs::is_directory(fs::path(PREFAB_PATH) / m.prefab, ec)) {
                c.warn(base + ".prefab", "预制体不存在，已跳过该模型: " + m.prefab);
                continue;
            }
            m.path.clear();
        } else {
            std::string rel;
            if (!ValidateRelPath(c, o, "path", rel, base, true)) continue;
            m.path = rel;
            // 模型文件不存在时只警告并跳过该模型：删掉某个模型文件夹不应让整个场景从场景列表消失
            std::error_code ec;
            if (!fs::exists(fs::path(projectDir) / rel, ec)) {
                c.warn(base + ".path", "模型文件不存在，已跳过该模型: " + rel);
                continue;
            }
        }
        std::string iconRel;
        if (ValidateRelPath(c, o, "icon_path", iconRel, base, false)) m.iconPath = iconRel;
        if (o.contains("shaders")) {
            const json& sh = o["shaders"];
            const std::string sbase = base + ".shaders";
            if (!sh.is_object()) {
                c.err(sbase, std::string("应为对象，实际为 ") + TypeName(sh));
            } else {
                CheckKeys(c, sh, sbase, {"vertex", "fragment"});
                ReadString(c, sh, "vertex", m.vertexShader, sbase, false, m.vertexShader);
                ReadString(c, sh, "fragment", m.fragmentShader, sbase, false, m.fragmentShader);
            }
        }
        if (o.contains("transform")) {
            const json& t = o["transform"];
            const std::string tbase = base + ".transform";
            if (!t.is_object()) {
                c.err(tbase, std::string("应为对象，实际为 ") + TypeName(t));
            } else {
                CheckKeys(c, t, tbase, {"position", "rotation", "scale"});
                ReadVec3(c, t, "position", m.position, tbase, false, m.position);
                ReadVec3(c, t, "rotation", m.rotation, tbase, false, m.rotation);
                ReadVec3(c, t, "scale", m.scale, tbase, false, m.scale);
            }
        }
        if (o.contains("loaded")) {
            ReadBool(c, o, "loaded", m.loaded, base, m.loaded);
        }
        if (o.contains("lod")) {
            const json& l = o["lod"];
            const std::string lbase = base + ".lod";
            if (!l.is_object()) {
                c.err(lbase, std::string("应为对象，实际为 ") + TypeName(l));
            } else {
                CheckKeys(c, l, lbase, {"enabled", "ratios", "thresholds"});
                ReadBool(c, l, "enabled", m.lodEnabled, lbase, m.lodEnabled);
                ReadNumberArray(c, l, "ratios", m.lodRatios, lbase, m.lodRatios);
                ReadNumberArray(c, l, "thresholds", m.lodThresholds, lbase, m.lodThresholds);
            }
        }
        if (o.contains("tags")) {
            if (!o["tags"].is_array()) {
                c.err(base + ".tags", std::string("应为字符串数组，实际为 ") + TypeName(o["tags"]));
            } else {
                for (size_t k = 0; k < o["tags"].size(); ++k) {
                    if (!o["tags"][k].is_string()) {
                        c.err(JoinIndex(base + ".tags", k), std::string("应为字符串，实际为 ") + TypeName(o["tags"][k]));
                    }
                }
            }
        }
        a.models.push_back(std::move(m));
    }
}

// ------------------------------------------------------------------ manifest: lights
void ParseLights(Ctx& c, const json& arr, ProjectArchive& a, std::unordered_set<std::string>& used) {
    if (!arr.is_array()) {
        c.err("$.lights", std::string("应为数组，实际为 ") + TypeName(arr));
        return;
    }
    for (size_t i = 0; i < arr.size(); ++i) {
        const std::string base = JoinIndex("$.lights", i);
        const json& o = arr[i];
        if (!o.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(o));
            continue;
        }
        std::string id, name, rawType, icon, desc;
        const bool hasId = ReadString(c, o, "id", id, base, true);
        ReadString(c, o, "name", name, base, false, id);
        ReadString(c, o, "icon_path", icon, base, false, "generic_light_icon.png");
        ReadString(c, o, "description", desc, base, false);
        if (!hasId) continue;
        ValidateId(c, id, base + ".id", used);
        if (!ReadString(c, o, "type", rawType, base, true)) continue;

        std::string type = rawType;
        std::transform(type.begin(), type.end(), type.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (type == "dir" || type == "direction" || type == "directional") type = "directional";
        else if (type == "sun") type = "directional";

        bool supported = (type == "directional" || type == "point" || type == "spot" || type == "sky" || type == "area");
        if (!supported) {
            c.err(base + ".type", "未知灯光类型 \"" + rawType + "\"（支持 directional / point / spot / sky / area）");
            continue;
        }
        CheckKeys(c, o, base, {"id", "name", "type", "icon_path", "description", "position", "direction",
                               "color", "ambient", "specular", "intensity", "attenuation",
                               "constant", "linear", "quadratic", "innerAngle", "outerAngle", "cutOff",
                               "outerCutOff", "size", "right", "up", "cloudColor", "horizonBlend",
                               "groundReflection", "cloudOpacity", "sourceRadius", "sourceSoftness",
                               "atmosphereThickness", "skyColor"});

        ArchiveLight L;
        L.id = id;
        L.name = name;
        L.type = type;
        L.sourceType = rawType;

        vec3 position(0.0f), direction(0.0f, -1.0f, 0.0f), color(1.0f), ambient(0.0f), specular(0.0f);
        ReadVec3(c, o, "position", position, base, false, position);
        ReadVec3(c, o, "direction", direction, base, false, direction);
        ReadVec3(c, o, "color", color, base, false, color);
        ReadVec3(c, o, "ambient", ambient, base, false, ambient);
        ReadVec3(c, o, "specular", specular, base, false, specular);
        float intensity = 1.0f;
        ReadNumber(c, o, "intensity", intensity, base, false, 1.0f);
        if (intensity < 0.0f) c.err(base + ".intensity", "不能为负数");

        json e;
        e["id"] = id;
        e["name"] = name;
        e["icon_path"] = icon;
        e["description"] = desc;
        e["position"] = {position.x, position.y, position.z};
        e["direction"] = {direction.x, direction.y, direction.z};
        e["intensity"] = intensity;

        if (type == "directional") {
            e["type"] = "prefab.dir_light";
            e["diffuse"] = {color.x, color.y, color.z};
            e["ambient"] = {ambient.x, ambient.y, ambient.z};
            e["specular"] = {specular.x, specular.y, specular.z};
            float sr = 0.5f, ss = 0.2f, at = 0.5f;
            ReadNumber(c, o, "sourceRadius", sr, base, false, sr);
            ReadNumber(c, o, "sourceSoftness", ss, base, false, ss);
            ReadNumber(c, o, "atmosphereThickness", at, base, false, at);
            vec3 skyColor(0.4f, 0.6f, 0.8f);
            ReadVec3(c, o, "skyColor", skyColor, base, false, skyColor);
            e["sourceRadius"] = sr;
            e["sourceSoftness"] = ss;
            e["atmosphereThickness"] = at;
            e["skyColor"] = {skyColor.x, skyColor.y, skyColor.z};
        } else if (type == "point" || type == "spot") {
            e["type"] = (type == "point") ? "prefab.point_light" : "prefab.spot_light";
            e["diffuse"] = {color.x, color.y, color.z};
            e["ambient"] = {ambient.x, ambient.y, ambient.z};
            e["specular"] = {specular.x, specular.y, specular.z};
            float constant = 1.0f, linear = 0.0f, quadratic = 0.0f;
            if (o.contains("attenuation")) {
                const json& at = o["attenuation"];
                const std::string abase = base + ".attenuation";
                if (!at.is_object()) {
                    c.err(abase, std::string("应为对象，实际为 ") + TypeName(at));
                } else {
                    CheckKeys(c, at, abase, {"constant", "linear", "quadratic"});
                    ReadNumber(c, at, "constant", constant, abase, false, constant);
                    ReadNumber(c, at, "linear", linear, abase, false, linear);
                    ReadNumber(c, at, "quadratic", quadratic, abase, false, quadratic);
                }
            } else {
                ReadNumber(c, o, "constant", constant, base, false, constant);
                ReadNumber(c, o, "linear", linear, base, false, linear);
                ReadNumber(c, o, "quadratic", quadratic, base, false, quadratic);
            }
            if (constant < 0.0f) c.err(base + ".attenuation.constant", "不能为负数");
            if (linear < 0.0f) c.err(base + ".attenuation.linear", "不能为负数");
            if (quadratic < 0.0f) c.err(base + ".attenuation.quadratic", "不能为负数");
            e["constant"] = constant;
            e["linear"] = linear;
            e["quadratic"] = quadratic;
            if (type == "spot") {
                float inner = 30.0f, outer = 45.0f;
                if (o.contains("innerAngle")) ReadNumber(c, o, "innerAngle", inner, base, false, inner);
                else if (o.contains("cutOff")) ReadNumber(c, o, "cutOff", inner, base, false, inner);
                if (o.contains("outerAngle")) ReadNumber(c, o, "outerAngle", outer, base, false, outer);
                else if (o.contains("outerCutOff")) ReadNumber(c, o, "outerCutOff", outer, base, false, outer);
                if (inner <= 0.0f || inner >= 90.0f) c.err(base + ".innerAngle", "需在 (0, 90) 度范围内");
                if (outer <= 0.0f || outer >= 90.0f) c.err(base + ".outerAngle", "需在 (0, 90) 度范围内");
                if (inner > outer) c.warn(base + ".outerAngle", "外锥角应不小于内锥角（当前内锥角更大，可能形成硬边光斑）");
                e["cutOff"] = inner;
                e["outerCutOff"] = outer;
            }
        } else if (type == "sky") {
            e["type"] = "prefab.sky_light";
            vec3 cloud(0.9f, 0.9f, 0.95f);
            ReadVec3(c, o, "cloudColor", cloud, base, false, cloud);
            float horizon = 0.0f, groundRefl = 0.3f, cloudOpacity = 0.4f;
            ReadNumber(c, o, "horizonBlend", horizon, base, false, horizon);
            ReadNumber(c, o, "groundReflection", groundRefl, base, false, groundRefl);
            ReadNumber(c, o, "cloudOpacity", cloudOpacity, base, false, cloudOpacity);
            e["color"] = {color.x, color.y, color.z};
            e["cloudColor"] = {cloud.x, cloud.y, cloud.z};
            e["horizonBlend"] = horizon;
            e["groundReflection"] = groundRefl;
            e["cloudOpacity"] = cloudOpacity;
        } else { // area
            e["type"] = "prefab.area_light";
            e["color"] = {color.x, color.y, color.z};
            vec2 size(2.0f, 2.0f);
            ReadVec2(c, o, "size", size, base, false, size);
            if (size.x <= 0.0f || size.y <= 0.0f) c.err(base + ".size", "尺寸需大于 0");
            vec3 right(1.0f, 0.0f, 0.0f), up(0.0f, 0.0f, 1.0f);
            ReadVec3(c, o, "right", right, base, false, right);
            ReadVec3(c, o, "up", up, base, false, up);
            e["size"] = {size.x, size.y};
            e["right"] = {right.x, right.y, right.z};
            e["up"] = {up.x, up.y, up.z};
        }
        L.loaderEntry = std::move(e);
        a.lights.push_back(std::move(L));
    }
}

// ------------------------------------------------------------------ manifest: volumes
void ParseVolumes(Ctx& c, const json& arr, ProjectArchive& a, std::unordered_set<std::string>& used) {
    if (!arr.is_array()) {
        c.err("$.volumes", std::string("应为数组，实际为 ") + TypeName(arr));
        return;
    }
    for (size_t i = 0; i < arr.size(); ++i) {
        const std::string base = JoinIndex("$.volumes", i);
        const json& o = arr[i];
        if (!o.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(o));
            continue;
        }
        CheckKeys(c, o, base, {"id", "name", "shape", "bounds", "density", "albedo", "anisotropy"});
        ArchiveVolume v;
        if (!ReadString(c, o, "id", v.id, base, true)) continue;
        ValidateId(c, v.id, base + ".id", used);
        ReadString(c, o, "name", v.name, base, false, v.id);
        std::string shape = "box";
        ReadString(c, o, "shape", shape, base, false, "box");
        if (shape != "box") c.err(base + ".shape", "不支持的体积形状 \"" + shape + "\"（当前仅支持 box）");
        if (!o.contains("bounds")) {
            c.err(base + ".bounds", "缺少必填字段（对象 {min:[x,y,z], max:[x,y,z]}）");
        } else {
            const json& b = o["bounds"];
            const std::string bbase = base + ".bounds";
            if (!b.is_object()) {
                c.err(bbase, std::string("应为对象，实际为 ") + TypeName(b));
            } else {
                CheckKeys(c, b, bbase, {"min", "max"});
                ReadVec3(c, b, "min", v.boundsMin, bbase, true, v.boundsMin);
                ReadVec3(c, b, "max", v.boundsMax, bbase, true, v.boundsMax);
            }
        }
        ReadNumber(c, o, "density", v.density, base, false, 0.02f);
        if (v.density < 0.0f) c.err(base + ".density", "不能为负数");
        ReadVec3(c, o, "albedo", v.albedo, base, false, v.albedo);
        ReadNumber(c, o, "anisotropy", v.anisotropy, base, false, 0.0f);
        if (v.anisotropy <= -1.0f || v.anisotropy >= 1.0f) c.warn(base + ".anisotropy", "各向异性 g 超出 (-1,1)，当前仍按等向散射处理");
        a.volumes.push_back(std::move(v));
    }
}

// ------------------------------------------------------------------ manifest: entities / prefabs / scripts
void ParseEntities(Ctx& c, const json& arr, ProjectArchive& a, std::unordered_set<std::string>& used) {
    if (!arr.is_array()) {
        c.err("$.entities", std::string("应为数组，实际为 ") + TypeName(arr));
        return;
    }
    for (size_t i = 0; i < arr.size(); ++i) {
        const std::string base = JoinIndex("$.entities", i);
        const json& o = arr[i];
        if (!o.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(o));
            continue;
        }
        ArchiveEntity e;
        if (!ReadString(c, o, "id", e.id, base, true)) continue;
        ValidateId(c, e.id, base + ".id", used);
        ReadString(c, o, "name", e.name, base, false, e.id);
        if (o.contains("components") && !o["components"].is_object()) {
            c.err(base + ".components", std::string("应为对象，实际为 ") + TypeName(o["components"]));
        }
        e.data = o;
        a.entities.push_back(std::move(e));
    }
}

void ParsePrefabs(Ctx& c, const json& arr, ProjectArchive& a) {
    if (!arr.is_array()) {
        c.err("$.prefabs", std::string("应为数组，实际为 ") + TypeName(arr));
        return;
    }
    json out = json::array();
    std::unordered_set<std::string> prefabIds; // 预制体实例使用独立命名空间（id如"point_light_7"）
    for (size_t i = 0; i < arr.size(); ++i) {
        const std::string base = JoinIndex("$.prefabs", i);
        const json& o = arr[i];
        if (!o.is_object()) {
            c.err(base, std::string("应为对象，实际为 ") + TypeName(o));
            continue;
        }
        std::string id;
        if (o.contains("id")) {
            if (!o["id"].is_string()) {
                c.err(base + ".id", std::string("应为字符串，实际为 ") + TypeName(o["id"]));
            } else {
                id = o["id"].get<std::string>();
                if (id.empty()) {
                    c.err(base + ".id", "id 不能为空");
                } else if (!prefabIds.insert(id).second) {
                    c.err(base + ".id", "id \"" + id + "\" 重复（同一项目内预制体实例 id 必须唯一）");
                } else {
                    // 预制体实例id：字母开头，字母/数字/下划线/点（兼容历史大写id，如Horzie预设生成的id）
                    const bool firstOk = (id[0] >= 'a' && id[0] <= 'z') || (id[0] >= 'A' && id[0] <= 'Z');
                    bool restOk = true;
                    for (size_t k = 1; k < id.size(); ++k) {
                        const char ch = id[k];
                        const bool alnum = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
                        if (!(alnum || ch == '_' || ch == '.')) {
                            restOk = false; break;
                        }
                    }
                    if (!firstOk || !restOk) c.err(base + ".id", "id \"" + id + "\" 非法：需以字母开头，仅允许字母/数字/下划线/点");
                }
            }
        }
        out.push_back(o);
    }
    a.prefabs = std::move(out);
}

void ParseScripts(Ctx& c, const json& root, ProjectArchive& a) {
    if (!root.contains("scripts")) return;
    const json& s = root["scripts"];
    if (!s.is_object()) {
        c.err("$.scripts", std::string("应为对象，实际为 ") + TypeName(s));
        return;
    }
    CheckKeys(c, s, "$.scripts", {"entry", "modules", "hot_reload"});
    std::string entry;
    if (ReadString(c, s, "entry", entry, "$.scripts", false) && !entry.empty()) {
        std::string rel;
        if (ValidateRelPath(c, s, "entry", rel, "$.scripts", true)) {
            std::error_code ec;
            if (!fs::exists(fs::path(a.projectDir) / rel, ec)) {
                c.warn("$.scripts.entry", "脚本文件不存在，已跳过该脚本: " + rel);
            }
        }
    }
    if (s.contains("modules")) {
        if (!s["modules"].is_array()) {
            c.err("$.scripts.modules", std::string("应为字符串数组，实际为 ") + TypeName(s["modules"]));
        } else {
            for (size_t i = 0; i < s["modules"].size(); ++i) {
                const std::string mbase = JoinIndex("$.scripts.modules", i);
                if (!s["modules"][i].is_string()) {
                    c.err(mbase, std::string("应为字符串，实际为 ") + TypeName(s["modules"][i]));
                    continue;
                }
                std::string raw = s["modules"][i].get<std::string>();
                json tmp = {{"m", raw}};
                std::string rel;
                if (ValidateRelPath(c, tmp, "m", rel, mbase, true)) {
                    std::error_code ec;
                    if (!fs::exists(fs::path(a.projectDir) / rel, ec))
                        c.warn(mbase, "脚本文件不存在，已跳过该脚本: " + rel);
                }
            }
        }
    }
    a.scripts = s;
}

void ParseManifest(ProjectArchive& a, const string& projectDir) {
    const string projectFile = ProjectFilePath(projectDir);
    const string projectFileName = fs::path(projectFile).filename().generic_string();
    a.sourceFile = projectFileName;
    Ctx c{a, projectFileName};
    json root;
    if (!ReadJsonFile(c, fs::path(projectFile), root)) return;
    if (!root.is_object()) {
        c.err("$", std::string("根节点应为对象，实际为 ") + TypeName(root));
        return;
    }
    a.raw = root;
    CheckKeys(c, root, "$", {"schema", "id", "meta", "defaults", "models", "lights", "volumes",
                             "entities", "prefabs", "scripts", "assets"});

    // schema版本检查（项目文件统一使用cubewright.cwproj/1）
    if (!root.contains("schema")) {
        c.err("$.schema", std::string("缺少必填字段（当前支持 \"") + PROJECT_SCHEMA + "\"）");
    } else if (!root["schema"].is_string()) {
        c.err("$.schema", std::string("应为字符串，实际为 ") + TypeName(root["schema"]));
    } else {
        a.schema = root["schema"].get<string>();
        const string& s = a.schema;
        const string prefix = PROJECT_SCHEMA;
        const bool ok = s == prefix || (s.rfind(prefix, 0) == 0 && s.size() > prefix.size() && s[prefix.size()] == '.');
        if (!ok) c.err("$.schema", "不支持的项目文件版本 \"" + s + "\"（当前支持 " + std::string(PROJECT_SCHEMA) + "）");
    }

    // assets（资源文件列表）：可选，仅做类型校验，运行时加载不依赖它
    if (root.contains("assets")) {
        if (!root["assets"].is_array()) {
            c.err("$.assets", std::string("应为字符串数组，实际为 ") + TypeName(root["assets"]));
        } else {
            for (size_t i = 0; i < root["assets"].size(); ++i) {
                if (!root["assets"][i].is_string()) {
                    c.err(JoinIndex("$.assets", i), std::string("应为字符串，实际为 ") + TypeName(root["assets"][i]));
                }
            }
        }
    }

    ParseMeta(c, root, a);
    ParseDefaults(c, root, a);
    if (!c.ok) {
        // schema/meta/defaults出现结构性错误时仍继续解析其余段落以尽量多报错误
    }

    std::unordered_set<std::string> used;
    {
        string f = projectFileName;
        const json sec = ResolveSection(c, root, "models", projectDir, f, projectFileName);
        if (!sec.is_null()) ParseModels(c, sec, a, projectDir, used);
        c.file = projectFileName;
    }
    {
        string f = projectFileName;
        const json sec = ResolveSection(c, root, "lights", projectDir, f, projectFileName);
        if (!sec.is_null()) ParseLights(c, sec, a, used);
        c.file = projectFileName;
    }
    {
        string f = projectFileName;
        const json sec = ResolveSection(c, root, "volumes", projectDir, f, projectFileName);
        if (!sec.is_null()) ParseVolumes(c, sec, a, used);
        c.file = projectFileName;
    }
    {
        string f = projectFileName;
        const json sec = ResolveSection(c, root, "entities", projectDir, f, projectFileName);
        if (!sec.is_null()) ParseEntities(c, sec, a, used);
        c.file = projectFileName;
    }
    {
        string f = projectFileName;
        const json sec = ResolveSection(c, root, "prefabs", projectDir, f, projectFileName);
        if (!sec.is_null()) ParsePrefabs(c, sec, a);
        c.file = projectFileName;
    }
    ParseScripts(c, root, a);
    a.valid = a.errors.empty();
}

} // namespace

std::string ProjectFilePath(const std::string& projectDir) {
    fs::path dir(projectDir);
    dir = dir.lexically_normal();
    if (dir.filename().empty() && dir.has_parent_path()) dir = dir.parent_path();
    const string dirName = dir.filename().string();
    const fs::path preferred = dir / (dirName + PROJECT_FILE_EXT);
    std::error_code ec;
    if (fs::is_regular_file(preferred, ec) && !ec) return preferred.generic_string();

    // 兼容项目目录内使用其它文件名的单个.cwproj
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) continue;
        string ext = entry.path().extension().string();
        for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (ext == ".cwproj") found.push_back(entry.path());
    }
    if (!found.empty()) {
        std::sort(found.begin(), found.end());
        return found.front().generic_string();
    }
    return preferred.generic_string();
}

bool SaveProjectFile(const std::string& projectDir, json& doc, std::string& error) {
    error.clear();
    std::error_code ec;
    fs::path dir(projectDir);
    dir = dir.lexically_normal();
    if (dir.filename().empty() && dir.has_parent_path()) dir = dir.parent_path();
    if (!fs::is_directory(dir, ec) || ec) {
        error = "项目目录不存在: " + dir.generic_string();
        return false;
    }
    if (!doc.is_object()) {
        error = "项目文档根节点应为 JSON 对象";
        return false;
    }
    doc["schema"] = PROJECT_SCHEMA;

    // 刷新assets：项目目录内全部常规文件（排除项目文件自身/其它.cwproj）
    std::vector<string> assets;
    std::error_code itEc;
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, itEc);
         !itEc && it != fs::recursive_directory_iterator(); it.increment(itEc)) {
        std::error_code fec;
        if (!it->is_regular_file(fec) || fec) continue;
        const fs::path abs = it->path();
        string ext = abs.extension().string();
        for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (ext == ".cwproj") continue;
        std::error_code relEc;
        const fs::path rel = fs::relative(abs, dir, relEc);
        if (relEc || rel.empty()) continue;
        const string relStr = rel.generic_string();
        if (relStr.empty() || relStr == ".." || relStr.rfind("../", 0) == 0) continue;
        assets.push_back(relStr);
    }
    std::sort(assets.begin(), assets.end());
    json assetsJson = json::array();
    for (const auto& a : assets) assetsJson.push_back(a);
    doc["assets"] = std::move(assetsJson);

    const string filePath = ProjectFilePath(projectDir);
    std::ofstream ofs(filePath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        error = "无法写入项目文件: " + filePath;
        return false;
    }
    ofs << doc.dump(2) << "\n";
    if (!ofs.good()) {
        error = "写入项目文件失败: " + filePath;
        return false;
    }
    return true;
}

std::shared_ptr<ProjectArchive> ProjectArchive::Load(const string& projectDir) {
    auto a = std::make_shared<ProjectArchive>();
    a->projectDir = projectDir;
    a->projectId = fs::path(projectDir).filename().string();
    a->meta.id = a->projectId;
    a->meta.name = a->projectId;

    // 读取 <目录名>.cwproj（缺失/解析失败由errors给出：文件+ JSON路径）
    ParseManifest(*a, projectDir);
    a->valid = a->errors.empty();
    return a;
}

const ArchiveModel* ProjectArchive::FindModel(const string& id) const {
    for (const auto& m : models) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

const ArchiveLight* ProjectArchive::FindLight(const string& id) const {
    for (const auto& l : lights) {
        if (l.id == id) return &l;
    }
    return nullptr;
}

void ProjectArchive::LogDiagnostics(const string& tag, std::ostream& os, bool includeWarnings) const {
    for (const auto& e : errors) os << "[" << tag << "] 错误: " << e.ToString() << "\n";
    if (includeWarnings) {
        for (const auto& w : warnings) os << "[" << tag << "] 警告: " << w.ToString() << "\n";
    }
}

} // namespace Cubewright::Projects
