// src/ui/dialogs/new_project_dialog.cpp
// 新建项目对话框：响应式表单+预览图选择/预览；确认后在项目根目录/<id>/生成<id>.cwproj。
#include "pch.h"
#include "ui/dialogs/new_project_dialog.h"
#include "ui/theme.h"
#include "ui/widgets.h"
#include "ui/toast.h"
#include "ui/main_menu/panel.h"
#include "graphics/vk.h"
#include "loaders/font.h"
#include "loaders/image.h"
#include "loaders/texture.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "utils/defines.h"
#include "utils/font_defines.h"
#include "utils/paths.h"
#include "utils/string_conv.h"

#include <cctype>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#include <commdlg.h>
#endif

namespace fs = std::filesystem;

namespace Cubewright::UI {

namespace {

constexpr const char* kPopupId = "NewProjectDialog";

bool IsNameErrorKey(const string& key) {
    return key.rfind("new_project.err_name", 0) == 0;
}

string TrimCopy(const string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// 仅保留文件名（UTF-8），用于界面显示
string FileNameOf(const string& path) {
    const std::u8string u8 = fs::path(path).filename().u8string();
    return string(reinterpret_cast<const char*>(u8.c_str()), u8.size());
}

// 文件名超出maxWidth时截断并追加 "..."（按UTF-8字符边界收缩），避免长文件名折行撑出面板
string DisplayFileName(const string& path, float maxWidth) {
    string name = FileNameOf(path);
    if (ImGui::CalcTextSize(name.c_str()).x <= maxWidth) return name;
    while (name.size() > 3 && ImGui::CalcTextSize((name + "...").c_str()).x > maxWidth) {
        size_t n = name.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) --n;
        name.resize(n);
    }
    return name + "...";
}

// 查找与给定名称重名的其他场景（忽略大小写与首尾空白；编辑模式排除自身目录）。
// 返回重名场景的显示名称；无重名返回空串。
string FindDuplicateProjectName(const string& name, const string& excludeProjectDir) {
    const string key = Utils::ToLower(TrimCopy(name));
    if (key.empty()) return {};
    for (const auto& kv : Projects::Library().All()) {
        Projects::Project* project = kv.second;
        if (!project) continue;
        const Projects::ProjectInfo& info = project->GetProjectInfo();
        if (!excludeProjectDir.empty()) {
            // 编辑模式排除被编辑场景自身（比较规范化路径；回退比较场景目录名，避免路径分隔符差异误判重名）
            std::error_code ec;
            if (info.resourcePath == excludeProjectDir ||
                fs::path(info.resourcePath).lexically_normal() == fs::path(excludeProjectDir).lexically_normal() ||
                fs::equivalent(fs::path(info.resourcePath), fs::path(excludeProjectDir), ec) ||
                fs::path(info.resourcePath).filename() == fs::path(excludeProjectDir).filename()) {
                continue;
            }
        }
        const string other = info.archive ? info.archive->meta.name : info.name;
        if (Utils::ToLower(TrimCopy(other)) == key) return TrimCopy(other);
    }
    return {};
}

// 场景名称 -> 合法且唯一的目录id（小写字母开头，仅[a-z0-9_]）；中文名生成project、project_2...
string MakeUniqueProjectId(const string& name, const fs::path& projectsRoot) {
    string slug;
    for (unsigned char ch : name) {
        if (ch < 128 && std::isalnum(ch)) {
            slug.push_back(static_cast<char>(std::tolower(ch)));
        } else if (!slug.empty() && slug.back() != '_') {
            slug.push_back('_');
        }
    }
    while (!slug.empty() && slug.back() == '_') slug.pop_back();
    if (slug.empty()) slug = "project";
    if (!(slug[0] >= 'a' && slug[0] <= 'z')) slug = "project_" + slug;
    string candidate = slug;
    for (int n = 2; fs::exists(projectsRoot / candidate); ++n) {
        candidate = slug + "_" + std::to_string(n);
    }
    return candidate;
}

// 系统文件选择对话框（仅图片）；返回UTF-8路径
bool PickImageFile(string& outPath) {
#ifdef _WIN32
    wchar_t buf[1024] = L"";
    const std::wstring title = StringConvertor::U8_to_Wstring(L("new_project.choose_title"));
    const std::wstring label = StringConvertor::U8_to_Wstring(L("new_project.file_filter"));
    std::wstring filter;
    filter += label + L" (*.png;*.jpg;*.jpeg;*.bmp;*.tga;*.webp)";
    filter.push_back(L'\0');
    filter += L"*.png;*.jpg;*.jpeg;*.bmp;*.tga;*.webp";
    filter.push_back(L'\0');

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.lpstrTitle = title.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return false;
    outPath = StringConvertor::Wstring_to_U8(buf);
    return !outPath.empty();
#else
    (void)outPath;
    return false;
#endif
}

// 低饱和的按钮绘制封装：统一圆角与主题配色（文字由调用方从语言文件取）
// disabled=true时呈现灰色禁用态且不响应点击（如场景重名时的“创建/保存”按钮）
bool ActionButton(const char* label, const ImVec2& size, const ImVec4& bg, const ImVec4& hovered,
                  const ImVec4& active, bool disabled = false) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    if (disabled) {
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonDisabled());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonDisabled());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonDisabled());
        ImGui::PushStyleColor(ImGuiCol_Text, Theme::TextFaint());
        const bool clicked = UI::WrappedButton(label, size);
        (void)clicked;
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar();
        return false;
    }
    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    const bool clicked = UI::WrappedButton(label, size);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    return clicked;
}

void BeginInputStyle(bool error = false) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, US::S(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, US::S(error ? 2.0f : 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, error ? ImVec4(Theme::FrameBg().x, Theme::FrameBg().y, Theme::FrameBg().z, Theme::FrameBg().w) : Theme::FrameBg());
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Theme::FrameBgHovered());
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, Theme::FrameBgActive());
    ImGui::PushStyleColor(ImGuiCol_Border, error ? Theme::ErrorText() : Theme::Separator());
}

void EndInputStyle() {
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
}

} // namespace

void NewProjectDialog::Open() {
    ResetState();
    s_OpenRequested = true;
    INPUTS::s_UiModalOpen = true;
}

void NewProjectDialog::Close() {
    s_OpenRequested = false;
    s_IsShowing = false;
    s_EditMode = false;
    s_EditProjectDir.clear();
    s_PreviewChanged = false;
    s_PreviewTex.reset();
    s_PreviewPath.clear();
    s_PreviewW = s_PreviewH = 0;
    s_ErrorKey.clear();
    INPUTS::s_UiModalOpen = false;
}

void NewProjectDialog::OpenEdit(const string& projectDir) {
    const Projects::ProjectArchive* archive = Projects::Library().ArchiveByDir(projectDir);
    if (!archive) {
        std::cerr << "[ProjectEdit] 无法编辑场景：存档不存在 " << projectDir << std::endl;
        return;
    }
    ResetState();
    s_EditMode = true;
    s_EditProjectDir = projectDir;
    auto copyBuf = [](char* buf, size_t cap, const string& text) {
        const size_t n = std::min(text.size(), cap - 1);
        std::memcpy(buf, text.data(), n);
        buf[n] = '\0';
    };
    copyBuf(s_NameBuf, sizeof(s_NameBuf), archive->meta.name);
    copyBuf(s_AuthorBuf, sizeof(s_AuthorBuf), archive->meta.author);
    copyBuf(s_DescBuf, sizeof(s_DescBuf), archive->meta.description);
    // 现有预览图：存在且可读时作为当前预览显示
    if (!archive->meta.preview.empty()) {
        const fs::path previewAbs = fs::path(projectDir) / archive->meta.preview;
        std::error_code ec;
        if (fs::is_regular_file(previewAbs, ec) && !ec) {
            LoadPreviewTexture(previewAbs.string());
            s_PreviewPath = previewAbs.string();
        }
        s_ErrorKey.clear(); // 旧预览图解码失败不应阻止编辑
        s_PreviewChanged = false;
    }
    s_OpenRequested = true;
    INPUTS::s_UiModalOpen = true;
}

bool NewProjectDialog::IsOpen() { return s_IsShowing || s_OpenRequested; }

void NewProjectDialog::ResetState() {
    s_NameBuf[0] = '\0';
    s_AuthorBuf[0] = '\0';
    s_DescBuf[0] = '\0';
    s_PreviewTex.reset();
    s_PreviewPath.clear();
    s_PreviewW = s_PreviewH = 0;
    s_ErrorKey.clear();
    s_FocusNameNext = true;
    s_EditMode = false;
    s_EditProjectDir.clear();
    s_PreviewChanged = false;
}

void NewProjectDialog::LoadPreviewTexture(const string& path) {
    s_PreviewTex.reset();
    s_PreviewPath.clear();
    s_PreviewW = s_PreviewH = 0;
    try {
        ImagePtr data = IL::Load(path);
        if (!data || !data->data || data->width <= 0 || data->height <= 0) {
            throw std::runtime_error("无效的图像数据");
        }
        s_PreviewTex = TL::CreateFromData(data, path, "ui_new_project_preview");
        s_PreviewW = data->width;
        s_PreviewH = data->height;
        s_PreviewPath = path;
        if (s_ErrorKey == "new_project.err_preview_load") s_ErrorKey.clear();
    } catch (const std::exception& e) {
        std::cerr << "[NewProject] 预览图读取失败: " << e.what() << std::endl;
        s_PreviewTex.reset();
        s_PreviewPath.clear();
        s_ErrorKey = "new_project.err_preview_load";
    }
}

// 编辑模式保存：更新场景meta（名称/作者/描述/预览图），可选替换或移除预览图
bool NewProjectDialog::TrySaveEdit() {
    if (s_EditProjectDir.empty()) return false;
    Projects::ProjectArchive* archive = Projects::Library().ArchiveByDirMutable(s_EditProjectDir);
    if (!archive || !archive->raw.is_object()) {
        s_ErrorKey = "new_project.err_create";
        return false;
    }
    const fs::path projectDir(s_EditProjectDir);
    const string name = TrimCopy(s_NameBuf);
    const string author = TrimCopy(s_AuthorBuf);
    const string desc = TrimCopy(UnwrapWrappedText(s_DescBuf));
    if (!FindDuplicateProjectName(name, s_EditProjectDir).empty()) {
        s_ErrorKey = "new_project.err_name_duplicate";
        return false;
    }

    // ---- 预览图：仅当用户在本次编辑中更换或移除时才动文件 ----
    string newPreviewRel = archive->meta.preview; // 默认保持原样
    if (s_PreviewChanged) {
        if (s_PreviewPath.empty()) {
            newPreviewRel.clear(); // 移除预览图
        } else {
            if (!s_PreviewTex || s_PreviewTex->State.load() != Texture::LoadState::Ready) {
                s_ErrorKey = "new_project.err_preview_load";
                return false;
            }
            string ext = fs::path(s_PreviewPath).extension().string();
            for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (ext.empty()) ext = ".png";
            newPreviewRel = "preview" + ext;
            std::error_code ec;
            const fs::path dst = projectDir / newPreviewRel;
            fs::path srcPath(s_PreviewPath);
            bool sameFile = false;
            std::error_code eqEc;
            if (fs::exists(dst, eqEc) && fs::exists(srcPath, eqEc) && fs::equivalent(srcPath, dst, eqEc) && !eqEc) sameFile = true;
            if (!sameFile) {
                fs::copy_file(srcPath, dst, fs::copy_options::overwrite_existing, ec);
                if (ec) {
                    s_ErrorKey = "new_project.err_preview_copy";
                    return false;
                }
            }
        }
    }

    // ---- 写回场景文件（只改meta字段，保留其余段落；assets由SaveProjectFile重新扫描）----
    json newRaw = archive->raw;
    if (!newRaw.contains("meta") || !newRaw["meta"].is_object()) newRaw["meta"] = json::object();
    json& meta = newRaw["meta"];
    meta["name"] = name;
    meta["author"] = author;
    meta["description"] = desc;
    meta["preview"] = newPreviewRel;

    // 先删除被替换/移除的旧预览文件（仅当旧路径不再被meta引用），再扫描assets写盘
    const string oldPreview = archive->meta.preview;
    if (s_PreviewChanged && !oldPreview.empty() && oldPreview != newPreviewRel) {
        std::error_code ec;
        fs::remove(projectDir / oldPreview, ec);
    }
    {
        string saveErr;
        if (!Projects::SaveProjectFile(s_EditProjectDir, newRaw, saveErr)) {
            std::cerr << "[ProjectEdit] 写入场景文件失败: " << saveErr << std::endl;
            s_ErrorKey = "new_project.err_save";
            return false;
        }
    }

    // ---- 同步内存存档与场景库中的ProjectInfo ----
    archive->raw = std::move(newRaw);
    archive->meta.name = name;
    archive->meta.author = author;
    archive->meta.description = desc;
    archive->meta.preview = newPreviewRel;
    for (const auto& [projectKey, projectPtr] : Projects::Library().All()) {
        if (projectPtr && projectPtr->GetProjectInfo().archive.get() == archive) projectPtr->SyncInfoFromArchive();
    }

    // 刷新主菜单列表并保持选中被编辑的场景
    const string projectKey = fs::path(s_EditProjectDir).filename().string();
    const string editedDir = s_EditProjectDir;
    Close();
    MainMenuPanel::RefreshProjectList(projectKey);
    UI::Toast::Show(L("edit_project.success"));
    std::cout << "[ProjectEdit] 已更新场景信息: " << editedDir << std::endl;
    return true;
}

bool NewProjectDialog::TryCreate() {
    const string name = TrimCopy(s_NameBuf);
    const string author = TrimCopy(s_AuthorBuf);
    const string desc = TrimCopy(UnwrapWrappedText(s_DescBuf));

    if (name.empty()) {
        s_ErrorKey = "new_project.err_name_empty";
        s_FocusNameNext = true;
        return false;
    }
    for (unsigned char ch : name) {
        static constexpr const char* kInvalid = "\\/:*?\"<>|";
        if (ch < 0x20 || std::strchr(kInvalid, static_cast<int>(ch)) != nullptr) {
            s_ErrorKey = "new_project.err_name_invalid";
            s_FocusNameNext = true;
            return false;
        }
    }
    if (!FindDuplicateProjectName(name, string()).empty()) {
        s_ErrorKey = "new_project.err_name_duplicate";
        s_FocusNameNext = true;
        return false;
    }

    std::error_code ec;
    const fs::path projectsRoot(PROJECT_DIR);
    fs::create_directories(projectsRoot, ec);
    if (ec) {
        s_ErrorKey = "new_project.err_create";
        return false;
    }
    const string id = MakeUniqueProjectId(name, projectsRoot);
    const fs::path projectDir = projectsRoot / id;
    if (!fs::create_directories(projectDir, ec) || ec) {
        s_ErrorKey = "new_project.err_create";
        return false;
    }

    auto failCleanup = [&](const char* key) {
        std::error_code rec;
        fs::remove_all(projectDir, rec);
        s_ErrorKey = key;
        return false;
    };

    // 可选预览图：复制到场景目录并保持原扩展名（meta.preview指向它）
    string previewRel;
    if (!s_PreviewPath.empty() && !s_PreviewTex) return failCleanup("new_project.err_preview_load");
    if (!s_PreviewPath.empty()) {
        string ext = fs::path(s_PreviewPath).extension().string();
        for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (ext.empty()) ext = ".png";
        previewRel = "preview" + ext;
        fs::copy_file(fs::path(s_PreviewPath), projectDir / previewRel, fs::copy_options::overwrite_existing, ec);
        if (ec) return failCleanup("new_project.err_preview_copy");
    }

    // 默认棋盘地板：从共享模板复制到场景models/checker_floor/（新场景自带UE风格棋盘地板）
    json defaultModels = json::array();
    {
        const fs::path floorTemplate = fs::path(PREFAB_PATH) / "CheckerFloor";
        std::error_code floorEc;
        if (fs::is_regular_file(floorTemplate / "floor.obj", floorEc)) {
            const fs::path dstDir = projectDir / "models" / "checker_floor";
            fs::create_directories(dstDir / "textures", ec);
            if (ec) return failCleanup("new_project.err_create");
            const char* floorFiles[][2] = {
                {"floor.obj", "floor.obj"},
                {"floor.mtl", "floor.mtl"},
                {"preview.png", "preview.png"},
                {"textures/checker.png", "textures/checker.png"},
            };
            for (const auto& f : floorFiles) {
                std::error_code copyEc;
                fs::copy_file(floorTemplate / f[0], dstDir / f[1], fs::copy_options::overwrite_existing, copyEc);
                if (copyEc) {
                    std::cerr << "[NewProject] 复制默认棋盘地板失败: " << (floorTemplate / f[0]).generic_string() << std::endl;
                    return failCleanup("new_project.err_create");
                }
            }
            defaultModels.push_back(json{
                {"id", "checker_floor"},
                {"name", "棋盘地板"},
                {"type", "model.project"},
                {"path", "models/checker_floor/floor.obj"},
                {"icon_path", "models/checker_floor/preview.png"},
                {"description", "默认棋盘格地板（40m×40m，每格2m）."},
                {"shaders", {{"vertex", "model/generic.slang"}, {"fragment", "model/generic.slang"}}},
                {"transform", {{"position", {0.0f, 0.0f, 0.0f}}, {"rotation", {0.0f, 0.0f, 0.0f}}, {"scale", {1.0f, 1.0f, 1.0f}}}},
            });
        } else {
            std::cerr << "[NewProject] 未找到默认棋盘地板模板: " << floorTemplate.generic_string() << std::endl;
        }
    }

    // 默认方向光：以预制体实例形式加入prefabs[]（presetIndex=3为内置方向光），
    // 加载时由预制体系统重建，因此会直接出现在编辑面板的“预制体”列表中并可编辑/删除。
    // 参数换算：diffuse=baseColor*intensity/10，ambient=lightAmbient*intensity/10。
    json defaultPrefabs = json::array();
    defaultPrefabs.push_back(json{
        {"id", "dir_light_1"},
        {"name", "太阳光"},
        {"type", "prefab.light.dir"},
        {"presetIndex", 3},
        {"params", {
            {"position", {10.0f, 20.0f, 10.0f}},
            {"absolutePos", true},
            {"rotation", {0.0f, 0.0f, 0.0f}},
            {"lightDirection", {-0.45f, -1.0f, -0.35f}},
            {"scale", {1.0f, 1.0f, 1.0f}},
            {"baseColor", {1.0f, 0.9310345f, 0.8103448f, 1.0f}},
            {"emission", {0.0f, 0.0f, 0.0f}},
            {"emissionStrength", 0.0f},
            {"intensity", 29.0f},
            {"lightSize", {2.0f, 2.0f}},
            {"lightConstant", 1.0f},
            {"lightLinear", 0.09f},
            {"lightQuadratic", 0.032f},
            {"spotCutOff", 15.0f},
            {"spotOuterCutOff", 25.0f},
            {"lightAmbient", {0.3275862f, 0.3620690f, 0.4137931f}},
            {"metallic", 0.0f},
            {"roughness", 0.24f},
            {"specular", 0.5f},
            {"transmission", 0.0f},
            {"ior", 1.5f},
            {"clearcoat", 0.0f},
            {"sheen", 0.0f},
            {"fur", 0.0f},
        }},
        {"description", "模拟太阳的默认方向光，照亮新项目（白天）."},
    });

    json doc = {
        {"schema", PROJECT_SCHEMA},
        {"id", id},
        {"meta", {
            {"name", name},
            {"description", desc},
            {"author", author},
            {"version", "1.0.0"},
            {"preview", previewRel},
        }},
        {"defaults", {
            {"camera", {
                {"position", {0.0f, 1.7f, 0.0f}},
                {"rotation", {90.0f, 0.0f}},
                {"attributes", {{"movement_speed", 5.0f}, {"mouse_sensitivity", 0.1f}, {"fov", 70.0f}}},
            }},
        }},
        {"models", defaultModels},
        {"lights", json::array()},
        {"prefabs", defaultPrefabs},
    };
    // 项目文件即<id>.cwproj（包含完整项目数据与assets文件列表）
    {
        string saveErr;
        if (!Projects::SaveProjectFile(projectDir.string(), doc, saveErr)) {
            std::cerr << "[NewProject] 写入场景文件失败: " << saveErr << std::endl;
            return failCleanup("new_project.err_save");
        }
    }

    // 刷新场景库与主菜单列表，并选中最新建的场景
    Projects::Library().Load(PROJECT_DIR);
    MainMenuPanel::RefreshProjectList(id);
    UI::Toast::Show(L("new_project.success"));
    std::cout << "[NewProject] 已创建场景: " << Projects::ProjectFilePath(projectDir.string()) << std::endl;
    Close();
    return true;
}

void NewProjectDialog::Render() {
    if (s_OpenRequested) {
        ImGui::OpenPopup(kPopupId);
        s_OpenRequested = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 maxSize(vp->WorkSize.x - US::S(40.0f), vp->WorkSize.y - US::S(40.0f));
    const ImVec2 windowSize(
        std::min(US::S(1080.0f), maxSize.x),
        std::min(US::S(720.0f), maxSize.y));
    const ImVec2 center = vp->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(windowSize, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, Theme::ModalDimBg());
    // 弹窗自带背景设为透明，让自绘圆角面板边缘外露出半透明遮罩而不是方形底色
    ImVec4 popupBg = Theme::PopupBg();
    popupBg.w = 0.0f;
    ImGui::PushStyleColor(ImGuiCol_PopupBg, popupBg);
    const bool opened = ImGui::BeginPopupModal(kPopupId, nullptr,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);

    if (opened) {
        s_IsShowing = true;
        const ImVec2 pmin = ImGui::GetWindowPos();
        const ImVec2 psize = ImGui::GetWindowSize();
        const float W = psize.x, H = psize.y;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        // 实时重名校验：输入名称与其它已有场景重名时，输入框红框+下方提示，并禁用创建/保存按钮
        const string dupName = FindDuplicateProjectName(s_NameBuf, s_EditMode ? s_EditProjectDir : string());
        const bool nameDuplicate = !dupName.empty();

        // ---- 窗口底色与描边（全部使用主题语义色）----
        const float rounding = US::S(16.0f);
        dl->AddRectFilled(pmin, ImVec2(pmin.x + W, pmin.y + H), Theme::DialogBg(), rounding);
        dl->AddRect(pmin, ImVec2(pmin.x + W, pmin.y + H),
                    ImGui::GetColorU32(Theme::Separator()), rounding, 0, US::S(1.0f));

        const float pad = US::S(36.0f);

        // ---- 标题区 ----
        ImGui::SetCursorPos(ImVec2(pad, US::S(24.0f)));
        {
            ImGui::BeginGroup();
            ImFont* headerFont = FL::GetHeaderFont();
            if (headerFont) ImGui::PushFont(headerFont, 0.0f);
            ImGui::TextColored(Theme::Accent(), "%s", s_EditMode ? ICON_FA_EDIT : ICON_FA_FILE_CIRCLE_PLUS);
            ImGui::SameLine(0, US::S(10.0f));
            ImGui::TextColored(Theme::Text(), "%s", (s_EditMode ? L("edit_project.title") : L("new_project.title")).c_str());
            if (headerFont) ImGui::PopFont();
            ImGui::EndGroup();
        }
        // 副标题：按窗口宽度自动换行（英文较长时会折成两行），并据此动态下移分隔线与内容区
        const string subtitleText = s_EditMode ? L("edit_project.subtitle") : L("new_project.subtitle");
        const float subtitleY = US::S(72.0f);
        const float subtitleWrapW = W - pad * 2.0f;
        const float subtitleH = ImGui::CalcTextSize(subtitleText.c_str(), nullptr, false, subtitleWrapW).y;
        const float dividerY = subtitleY + subtitleH + US::S(10.0f);
        ImGui::SetCursorPos(ImVec2(pad, subtitleY));
        ImGui::PushTextWrapPos(pad + subtitleWrapW);
        ImGui::TextColored(Theme::TextMuted(), "%s", subtitleText.c_str());
        ImGui::PopTextWrapPos();
        ImGui::SetCursorPos(ImVec2(pad, dividerY));
        ImGui::Separator();

        // ---- 内容区：左表单 / 右预览 ----
        const float contentTop = dividerY + US::S(20.0f);
        const float footerLineY = H - US::S(98.0f);
        const float contentH = footerLineY - US::S(10.0f) - contentTop;
        const float contentW = W - pad * 2.0f;
        const float colGap = US::S(30.0f);
        const float leftW = (contentW - colGap) * 0.52f;
        const float rightW = contentW - colGap - leftW;
        const float panelX = pad + leftW + colGap;
        const float panelY = contentTop;

        // 右侧预览面板背景
        const ImVec2 panelMin = ImVec2(pmin.x + panelX, pmin.y + panelY);
        const ImVec2 panelMax = ImVec2(panelMin.x + rightW, panelMin.y + contentH);
        dl->AddRectFilled(panelMin, panelMax, ImGui::GetColorU32(Theme::ChildBg()), US::S(14.0f));
        dl->AddRect(panelMin, panelMax, ImGui::GetColorU32(Theme::Separator()), US::S(14.0f), 0, US::S(1.0f));

        // ---------- 左栏表单 ----------
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, US::S(0.0f, 6.0f));
        auto FieldLabel = [](const char* labelKey, const char* tagKey, const ImVec4& tagColor) {
            ImGui::TextColored(Theme::Text(), "%s", L(labelKey).c_str());
            if (tagKey) {
                ImGui::SameLine(0, US::S(8.0f));
                ImGui::TextColored(tagColor, "%s", L(tagKey).c_str());
            }
            ImGui::Dummy(US::S(0.0f, 4.0f));
        };

        ImGui::SetCursorPos(ImVec2(pad, contentTop + US::S(6.0f)));
        // 编辑模式允许名称留空（主菜单会显示“未知”），因此不显示“必填”标签
        FieldLabel("new_project.name", s_EditMode ? nullptr : "new_project.required", Theme::ErrorText());
        BeginInputStyle(nameDuplicate);
        ImGui::SetNextItemWidth(leftW);
        if (s_FocusNameNext) {
            ImGui::SetKeyboardFocusHere();
            s_FocusNameNext = false;
        }
        if (ImGui::InputTextWithHint("##ns_name", L("new_project.name_hint").c_str(),
                                     s_NameBuf, IM_ARRAYSIZE(s_NameBuf))) {
            if (IsNameErrorKey(s_ErrorKey)) s_ErrorKey.clear();
        }
        EndInputStyle();
        {
            string nameErrorText;
            if (nameDuplicate) nameErrorText = LF("new_project.err_name_duplicate", dupName);
            else if (IsNameErrorKey(s_ErrorKey)) nameErrorText = L(s_ErrorKey.c_str());
            if (!nameErrorText.empty()) {
                ImGui::Dummy(US::S(0.0f, 4.0f));
                ImGui::PushTextWrapPos(pad + leftW);
                ImGui::TextColored(Theme::ErrorText(), "%s", nameErrorText.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::Dummy(US::S(0.0f, 16.0f));

        FieldLabel("new_project.author", "new_project.optional", Theme::TextFaint());
        BeginInputStyle();
        ImGui::SetNextItemWidth(leftW);
        ImGui::InputTextWithHint("##ns_author", L("new_project.author_hint").c_str(),
                                 s_AuthorBuf, IM_ARRAYSIZE(s_AuthorBuf));
        EndInputStyle();
        ImGui::Dummy(US::S(0.0f, 16.0f));

        FieldLabel("new_project.description", "new_project.optional", Theme::TextFaint());
        BeginInputStyle();
        ImGui::SetNextItemWidth(leftW);
        InputTextMultilineWrapped("##ns_desc", s_DescBuf, IM_ARRAYSIZE(s_DescBuf),
                                  ImVec2(leftW, US::S(104.0f)));
        EndInputStyle();
        ImGui::PopStyleVar(); // ItemSpacing

        // ---------- 右栏预览 ----------
        const float pp = US::S(20.0f);
        const float rowX = panelX + pp;
        const float rowW = rightW - pp * 2.0f;
        const bool hasPreview = s_PreviewTex && s_PreviewTex->State.load() == Texture::LoadState::Ready;
        const string& previewHint = L("new_project.preview_hint");
        ImGui::SetCursorPos(ImVec2(panelX + pp, panelY + US::S(16.0f)));
        ImGui::TextColored(Theme::AccentText(), "%s", ICON_FA_IMAGE);
        ImGui::SameLine(0, US::S(8.0f));
        ImGui::TextColored(Theme::Text(), "%s", L("new_project.preview").c_str());

        // 预览框下方信息行高度：有预览图时只显示单行文件名（不显示建议说明）；无预览图时显示可换行的建议说明
        const float infoTextH = hasPreview
            ? ImGui::GetTextLineHeight()
            : ImGui::CalcTextSize(previewHint.c_str(), nullptr, false, rowW).y;

        // 1:1预览框（场景预览图与主菜单卡片/预览面板一致使用方形图）：优先占满右栏宽度，空间不足时按高度收缩并水平居中
        float boxW = rightW - pp * 2.0f;
        float boxH = boxW;
        // 预留：标题(54) +间距(14) +按钮(44) +间距(10) +信息行(infoTextH) +底部留白(14)
        const float reservedH = US::S(54.0f + 14.0f + 44.0f + 10.0f + 14.0f) + infoTextH + US::S(4.0f);
        const float maxBoxH = contentH - reservedH;
        if (maxBoxH > US::S(40.0f) && boxH > maxBoxH) {
            boxH = maxBoxH;
            boxW = boxH;
        }
        const float boxX = panelX + (rightW - boxW) * 0.5f;
        const float boxY = panelY + US::S(54.0f);
        const ImVec2 boxMin = ImVec2(pmin.x + boxX, pmin.y + boxY);
        const ImVec2 boxMax = ImVec2(boxMin.x + boxW, boxMin.y + boxH);
        dl->AddRectFilled(boxMin, boxMax, Theme::PreviewBg(), US::S(10.0f));
        dl->AddRect(boxMin, boxMax, Theme::PreviewFrame(), US::S(10.0f), 0, US::S(1.0f));

        if (hasPreview) {
            const uint64_t texID = VK::GetImGuiTextureId(s_PreviewTex->ID.load());
            if (texID != 0) {
                const float inner = US::S(6.0f);
                const float availW = std::max(boxW - inner * 2.0f, 1.0f);
                const float availH = std::max(boxH - inner * 2.0f, 1.0f);
                const float sc = std::min(availW / static_cast<float>(std::max(s_PreviewW, 1)),
                                          availH / static_cast<float>(std::max(s_PreviewH, 1)));
                const float dw = s_PreviewW * sc, dh = s_PreviewH * sc;
                const ImVec2 imgMin(boxMin.x + (boxW - dw) * 0.5f, boxMin.y + (boxH - dh) * 0.5f);
                ImTextureID imguiTex = reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(texID));
                dl->AddImageRounded(imguiTex, imgMin, ImVec2(imgMin.x + dw, imgMin.y + dh),
                                    ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                                    IM_COL32_WHITE, US::S(6.0f));
            }
        } else {
            // 空状态：居中图标+提示（提示按预览框宽度自动换行，避免英文文案超出方框）
            const float iconSize = US::S(40.0f);
            const ImVec2 iconDim = ImGui::GetFont()->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, ICON_FA_IMAGE);
            const ImVec2 c = ImVec2(boxMin.x + boxW * 0.5f, boxMin.y + boxH * 0.5f);
            const float maxTextW = std::max(boxW - US::S(24.0f), 1.0f);
            const string& hintRef = L("new_project.no_preview");
            const float textH = ImGui::CalcTextSize(hintRef.c_str(), nullptr, false, maxTextW).y;
            const float iconTextGap = US::S(6.0f);
            const float topY = c.y - (iconDim.y + iconTextGap + textH) * 0.5f;
            dl->AddText(ImGui::GetFont(), iconSize,
                        ImVec2(c.x - iconDim.x * 0.5f, topY),
                        ImGui::GetColorU32(Theme::TextFaint()), ICON_FA_IMAGE);
            UI::DrawCenteredWrappedText(dl, hintRef.c_str(), c.x, topY + iconDim.y + iconTextGap,
                                        maxTextW, ImGui::GetColorU32(Theme::TextFaint()));
        }

        // 预览区按钮与说明文字使用右栏完整内容宽度（预览框为1:1收缩后仍保持按钮/说明不拥挤）
        const float gap = US::S(10.0f);
        const float btnH = US::S(44.0f);
        const float btnY = boxY + boxH + US::S(14.0f);
        const float chooseW = hasPreview ? rowW * 0.62f : rowW;
        const float removeW = hasPreview ? (rowW - gap - chooseW) : 0.0f;

        ImGui::SetCursorPos(ImVec2(rowX, btnY));
        const string chooseKey = hasPreview ? "new_project.change_preview" : "new_project.choose_preview";
        const string chooseLabel = string(ICON_FA_IMAGE " ") + L(chooseKey.c_str());
        if (ActionButton(chooseLabel.c_str(), ImVec2(chooseW, btnH),
                         Theme::Button(), Theme::ButtonHovered(), Theme::ButtonActive())) {
            string picked;
            if (PickImageFile(picked)) {
                LoadPreviewTexture(picked);
                if (!s_PreviewTex) s_PreviewPath.clear();
                s_PreviewChanged = true;
            }
        }
        if (hasPreview) {
            ImGui::SetCursorPos(ImVec2(rowX + chooseW + gap, btnY));
            const string removeLabel = string(ICON_FA_TRASH " ") + L("new_project.remove_preview");
            if (ActionButton(removeLabel.c_str(), ImVec2(removeW, btnH),
                             Theme::ButtonDanger(), Theme::ButtonDangerHovered(), Theme::ButtonDangerActive())) {
                s_PreviewTex.reset();
                s_PreviewPath.clear();
                s_PreviewW = s_PreviewH = 0;
                s_PreviewChanged = true;
                if (s_ErrorKey == "new_project.err_preview_load" || s_ErrorKey == "new_project.err_preview_copy") {
                    s_ErrorKey.clear();
                }
            }
        }

        // 有预览图时仅显示文件名（过长截断为单行）；没有预览图时显示图片格式/比例建议
        const float infoY = btnY + btnH + US::S(10.0f);
        if (hasPreview) {
            const string shownName = DisplayFileName(s_PreviewPath, rowW);
            ImGui::SetCursorPos(ImVec2(rowX, infoY));
            ImGui::TextColored(Theme::TextMuted(), "%s", shownName.c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", FileNameOf(s_PreviewPath).c_str());
            }
        } else {
            ImGui::SetCursorPos(ImVec2(rowX, infoY));
            ImGui::PushTextWrapPos(rowX + rowW);
            ImGui::TextColored(Theme::TextFaint(), "%s", previewHint.c_str());
            ImGui::PopTextWrapPos();
        }

        // ---------- 底栏 ----------
        ImGui::SetCursorPos(ImVec2(pad, footerLineY));
        ImGui::Separator();
        const float footerBtnY = H - US::S(76.0f);
        const float footerBtnH = US::S(50.0f);
        const string createLabel = string(ICON_FA_CHECK " ") + (s_EditMode ? L("edit_project.save") : L("new_project.create"));
        // 按钮宽度按文字实际宽度自适应（英文标签较长时不再换行/裁切）
        const float fgap = US::S(12.0f);
        const float createW = std::max(US::S(190.0f), ImGui::CalcTextSize(createLabel.c_str()).x + US::S(44.0f));
        const float cancelW = std::max(US::S(140.0f), ImGui::CalcTextSize(L("new_project.cancel").c_str()).x + US::S(44.0f));
        const float createX = W - pad - createW;
        const float cancelX = createX - fgap - cancelW;

        if (!s_ErrorKey.empty() && !IsNameErrorKey(s_ErrorKey)) {
            ImGui::SetCursorPos(ImVec2(pad, footerBtnY + US::S(14.0f)));
            ImGui::PushTextWrapPos(std::max(cancelX - US::S(12.0f), pad + US::S(80.0f)));
            ImGui::TextColored(Theme::ErrorText(), "%s", L(s_ErrorKey.c_str()).c_str());
            ImGui::PopTextWrapPos();
        }

        ImGui::SetCursorPos(ImVec2(cancelX, footerBtnY));
        if (ActionButton(L("new_project.cancel").c_str(), ImVec2(cancelW, footerBtnH),
                         Theme::Button(), Theme::ButtonHovered(), Theme::ButtonActive())) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetCursorPos(ImVec2(createX, footerBtnY));
        if (ActionButton(createLabel.c_str(), ImVec2(createW, footerBtnH),
                         Theme::ButtonPrimary(), Theme::ButtonPrimaryHovered(), Theme::ButtonPrimaryActive(),
                         nameDuplicate)) {
            const bool saved = s_EditMode ? TrySaveEdit() : TryCreate();
            if (saved) {
                ImGui::CloseCurrentPopup();
            }
        }

        // Esc关闭（文本输入态时先让输入框消费）
        if (!ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (s_IsShowing) {
        // 模态被外部关闭：同步状态，避免残留全局快捷键屏蔽
        s_IsShowing = false;
        s_EditMode = false;
        s_EditProjectDir.clear();
        s_PreviewChanged = false;
        INPUTS::s_UiModalOpen = false;
        s_PreviewTex.reset();
        s_PreviewPath.clear();
        s_PreviewW = s_PreviewH = 0;
    }
    ImGui::PopStyleColor(2);
}

} // namespace Cubewright::UI
