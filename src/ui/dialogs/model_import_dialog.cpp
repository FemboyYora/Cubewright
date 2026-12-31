// src/ui/dialogs/model_import_dialog.cpp
// “导入模型”对话框：选择模型文件 → 预览识别结果（模型/附属文件/贴图/预览图）→
// 确认名称与描述 → 复制进当前场景models/<id>/、写入场景文件（.cwproj）并异步载入模型列表。
#include "pch.h"
#include "ui/dialogs/model_import_dialog.h"
#include "ui/theme.h"
#include "ui/widgets.h"
#include "ui/toast.h"
#include "ui/edit/model_table.h"
#include "graphics/vk.h"
#include "loaders/font.h"
#include "loaders/image.h"
#include "loaders/texture.h"
#include "loaders/model_initer.h"
#include "resources/model.h"
#include "projects/project_library.h"
#include "projects/project_archive.h"
#include "loaders/resource.h"
#include "ui/operations/model_operations.h"
#include "ui/uiscale.h"
#include "utils/defines.h"
#include "utils/font_defines.h"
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

constexpr const char* kPopupId = "ModelImportDialog";

string TrimCopy(const string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool IsNameErrorKey(const string& key) {
    return key == "import_model.err_name_empty" || key == "import_model.err_name_invalid";
}

// UTF-8路径 → 仅文件名（用于界面显示）
string FileNameOf(const string& path) {
    const fs::path p(path);
    const std::u8string u8 = p.filename().u8string();
    return string(reinterpret_cast<const char*>(u8.c_str()), u8.size());
}

void CopyToBuf(char* buf, size_t cap, const string& text) {
    if (!buf || cap == 0) return;
    const size_t n = std::min(text.size(), cap - 1);
    std::memcpy(buf, text.data(), n);
    buf[n] = '\0';
}

string DisplayFileName(const string& path, float maxWidth) {
    string name = FileNameOf(path);
    if (ImGui::CalcTextSize(name.c_str()).x <= maxWidth) return name;
    while (name.size() > 3 && ImGui::CalcTextSize((name + "...").c_str()).x > maxWidth) {
        // 按UTF-8字符边界收缩
        size_t n = name.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) --n;
        name.resize(n);
    }
    return name + "...";
}

// 列表摘要：最多显示maxShow项文件名，其余以 “等N个” 提示
string SummarizeFiles(const std::vector<Projects::PackageFile>& files, size_t maxShow = 5) {
    if (files.empty()) return L("import_model.pkg_none");
    string out;
    for (size_t i = 0; i < files.size() && i < maxShow; ++i) {
        if (!out.empty()) out += ", ";
        out += FileNameOf(files[i].dstRel.empty() ? files[i].src : files[i].dstRel);
    }
    if (files.size() > maxShow) out += ", " + LF("import_model.pkg_more", files.size() - maxShow);
    return out;
}

// 低饱和的按钮绘制封装：统一圆角与主题配色；disabled=true时呈现灰色禁用态且不响应点击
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

void BeginInputStyle() {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, US::S(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, US::S(1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, Theme::FrameBg());
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Theme::FrameBgHovered());
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, Theme::FrameBgActive());
    ImGui::PushStyleColor(ImGuiCol_Border, Theme::Separator());
}

void EndInputStyle() {
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
}

// 系统文件选择对话框：模型包或模型文件；返回UTF-8路径
bool PickSourceFile(string& outPath) {
#ifdef _WIN32
    wchar_t buf[1024] = L"";
    const std::wstring title = StringConvertor::U8_to_Wstring(L("import_model.choose_title"));
    std::wstring filter;
    filter += StringConvertor::U8_to_Wstring(L("import_model.filter_model")) + L" (*.obj;*.fbx;*.gltf;*.glb;*.dae;*.stl;*.ply)";
    filter.push_back(L'\0');
    filter += L"*.obj;*.fbx;*.gltf;*.glb;*.dae;*.stl;*.ply";
    filter.push_back(L'\0');
    filter += StringConvertor::U8_to_Wstring(L("import_model.filter_all")) + L" (*.*)";
    filter.push_back(L'\0');
    filter += L"*.*";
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

} // namespace

void ModelImportDialog::Open() {
    ResetState();
    s_OpenRequested = true;
    INPUTS::s_UiModalOpen = true;
}

void ModelImportDialog::Close() {
    s_OpenRequested = false;
    s_IsShowing = false;
    s_ScanJob.reset();
    s_Scanning = false;
    ClearPreview();
    s_SourcePath.clear();
    s_Pkg = Projects::ModelPackage{};
    s_PkgValid = false;
    s_ErrorKey.clear();
    s_ErrorDetail.clear();
    INPUTS::s_UiModalOpen = false;
}

bool ModelImportDialog::IsOpen() { return s_IsShowing || s_OpenRequested; }

void ModelImportDialog::ResetState() {
    s_NameBuf[0] = '\0';
    s_DescBuf[0] = '\0';
    s_SourcePath.clear();
    s_Pkg = Projects::ModelPackage{};
    s_PkgValid = false;
    s_ScanJob.reset();
    s_Scanning = false;
    ClearPreview();
    s_ErrorKey.clear();
    s_ErrorDetail.clear();
    s_FocusNameNext = true;
}

void ModelImportDialog::ClearPreview() {
    s_PreviewTex.reset();
    s_PreviewW = s_PreviewH = 0;
}

void ModelImportDialog::LoadPreviewTexture(const string& path) {
    ClearPreview();
    if (path.empty()) return;
    try {
        ImagePtr data = IL::Load(path);
        if (!data || !data->data || data->width <= 0 || data->height <= 0) return;
        s_PreviewTex = TL::CreateFromData(data, path, "ui_model_import_preview");
        s_PreviewW = data->width;
        s_PreviewH = data->height;
    } catch (const std::exception& e) {
        std::cerr << "[ModelImport] 预览图读取失败: " << e.what() << std::endl;
        ClearPreview();
    }
}

void ModelImportDialog::SetSource(const string& path) {
    s_SourcePath = path;
    s_Pkg = Projects::ModelPackage{};
    s_PkgValid = false;
    s_ErrorDetail.clear();
    if (!IsNameErrorKey(s_ErrorKey)) s_ErrorKey.clear();
    ClearPreview();
    // 依赖扫描（大OBJ流式读取/MTL解析/贴图目录扫描）放到IO线程，弹窗不阻塞；完成后由PollScan应用结果
    auto job = std::make_shared<ScanJob>();
    s_ScanJob = job;
    s_Scanning = true;
    RL::EnqueueIOJob([job, path]() {
        bool ok = false;
        string err;
        try {
            ok = Projects::BuildModelPackage(path, job->pkg, err);
        } catch (const std::exception& e) {
            ok = false;
            err = e.what();
        } catch (...) {
            ok = false;
            err = L("import_model.err_scan_unknown");
        }
        job->ok = ok;
        job->error = err;
        job->done.store(true, std::memory_order_release);
    });
}

void ModelImportDialog::PollScan() {
    if (!s_Scanning || !s_ScanJob || !s_ScanJob->done.load(std::memory_order_acquire)) return;
    auto job = s_ScanJob;
    s_ScanJob.reset();
    s_Scanning = false;
    if (!job->ok) {
        s_PkgValid = false;
        s_ErrorKey = "import_model.err_package";
        s_ErrorDetail = job->error;
        return;
    }
    s_Pkg = job->pkg;
    s_PkgValid = true;
    s_ErrorKey.clear();
    CopyToBuf(s_NameBuf, sizeof(s_NameBuf), s_Pkg.name);
    s_DescBuf[0] = '\0';
    if (!s_Pkg.previewFile.empty()) LoadPreviewTexture(s_Pkg.previewFile);
    std::cout << "[ModelImport] 已识别模型: " << s_Pkg.modelFile
              << " (附属 " << s_Pkg.auxFiles.size() << "，贴图 " << s_Pkg.textureFiles.size()
              << "，预览 " << (s_Pkg.previewFile.empty() ? "无" : "有") << ")" << std::endl;
    for (const auto& w : s_Pkg.warnings) std::cout << "[ModelImport] 提示: " << w << std::endl;
}

bool ModelImportDialog::TryImport() {
    s_ErrorDetail.clear();
    if (s_Scanning) {
        s_ErrorKey = "import_model.err_scanning";
        return false;
    }
    if (!s_PkgValid || s_SourcePath.empty()) {
        s_ErrorKey = "import_model.err_no_source";
        return false;
    }
    const string name = TrimCopy(s_NameBuf);
    const string desc = TrimCopy(UnwrapWrappedText(s_DescBuf));
    if (name.empty()) {
        s_ErrorKey = "import_model.err_name_empty";
        s_FocusNameNext = true;
        return false;
    }
    for (unsigned char ch : name) {
        static constexpr const char* kInvalid = "\\/:*?\"<>|";
        if (ch < 0x20 || std::strchr(kInvalid, static_cast<int>(ch)) != nullptr) {
            s_ErrorKey = "import_model.err_name_invalid";
            s_FocusNameNext = true;
            return false;
        }
    }
    auto* project = Projects::Library().Current();
    if (!project) {
        s_ErrorKey = "import_model.err_import";
        s_ErrorDetail = "当前没有打开的项目";
        return false;
    }
    const string projectDir = project->GetProjectInfo().resourcePath;

    // 默认落位：相机前方3米
    vec3 place(0.0f, 1.0f, 0.0f);
    if (Camera* cam = Camera::GetCamera()) {
        place = cam->Position + cam->direction.front * 3.0f;
    }

    // 复制任务所需数据，然后先关闭对话框（释放模态与预览纹理），再进入全屏进度导入流程：
    // 后台复制文件 → 主线程写入场景文件 → 分帧上传模型/纹理 → 等待光追同步 → 刷新并选中新模型。
    const Projects::ModelPackage pkgCopy = s_Pkg;
    Close();
    string err;
    if (!ModelOps::StartImport(projectDir, pkgCopy, name, desc, place, err)) {
        std::cerr << "[ModelImport] 启动导入失败: " << err << std::endl;
        UI::Toast::Show(L("import_model.err_import") + " " + err, true);
    }
    return true; // 对话框已关闭，调用方需CloseCurrentPopup
}

void ModelImportDialog::Render() {
    PollScan();
    if (s_OpenRequested) {
        ImGui::OpenPopup(kPopupId);
        s_OpenRequested = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 maxSize(vp->WorkSize.x - US::S(40.0f), vp->WorkSize.y - US::S(40.0f));
    const ImVec2 windowSize(std::min(US::S(980.0f), maxSize.x), std::min(US::S(704.0f), maxSize.y));
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(windowSize, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, Theme::ModalDimBg());
    ImVec4 popupBg = Theme::PopupBg();
    popupBg.w = 0.0f;
    ImGui::PushStyleColor(ImGuiCol_PopupBg, popupBg);

    const bool opened = ImGui::BeginPopupModal(kPopupId, nullptr,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);

    if (opened) {
        s_IsShowing = true;
        const ImVec2 pmin = ImGui::GetWindowPos();
        const ImVec2 psize = ImGui::GetWindowSize();
        const float W = psize.x, H = psize.y;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        // ---- 窗口底色与描边 ----
        const float rounding = US::S(16.0f);
        dl->AddRectFilled(pmin, ImVec2(pmin.x + W, pmin.y + H), Theme::DialogBg(), rounding);
        dl->AddRect(pmin, ImVec2(pmin.x + W, pmin.y + H), ImGui::GetColorU32(Theme::Separator()), rounding, 0, US::S(1.0f));

        const float pad = US::S(34.0f);

        // ---- 标题区 ----
        ImGui::SetCursorPos(ImVec2(pad, US::S(18.0f)));
        {
            ImFont* headerFont = FL::GetHeaderFont();
            if (headerFont) ImGui::PushFont(headerFont, 0.0f);
            ImGui::TextColored(Theme::Accent(), "%s", ICON_FA_FILE_CIRCLE_PLUS);
            ImGui::SameLine(0, US::S(10.0f));
            ImGui::TextColored(Theme::Text(), "%s", L("import_model.title").c_str());
            if (headerFont) ImGui::PopFont();
        }
        // 副标题按窗口宽度换行（中英文行数不同），分隔线与内容区随实际高度下移
        const string subtitleText = L("import_model.subtitle");
        const float subtitleY = US::S(58.0f);
        const float subtitleWrapW = W - pad * 2.0f;
        const float subtitleH = ImGui::CalcTextSize(subtitleText.c_str(), nullptr, false, subtitleWrapW).y;
        const float dividerY = subtitleY + subtitleH + US::S(12.0f);
        ImGui::SetCursorPos(ImVec2(pad, subtitleY));
        ImGui::PushTextWrapPos(pad + subtitleWrapW);
        ImGui::TextColored(Theme::TextMuted(), "%s", subtitleText.c_str());
        ImGui::PopTextWrapPos();
        ImGui::SetCursorPos(ImVec2(pad, dividerY));
        ImGui::Separator();

        // ---- 内容区几何 ----
        const float contentTop = dividerY + US::S(16.0f);
        const float footerLineY = H - US::S(88.0f);
        const float contentH = footerLineY - US::S(10.0f) - contentTop;
        const float contentW = W - pad * 2.0f;
        const float colGap = US::S(26.0f);
        const float leftW = (contentW - colGap) * 0.50f;
        const float rightW = contentW - colGap - leftW;
        const float panelX = pad + leftW + colGap;
        const float panelY = contentTop;

        // 固定页脚处（左侧错误提示 / 右侧按钮）：先占位绘制在内容之后，这里只计算坐标
        const float footerBtnY = H - US::S(68.0f);
        const float footerBtnH = US::S(46.0f);

        // =============================================================== 左栏：表单
        ImGui::SetCursorPos(ImVec2(pad, contentTop));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, US::S(0.0f, 6.0f));
        auto FieldLabel = [](const char* labelKey, const char* tagKey, const ImVec4& tagColor) {
            ImGui::TextColored(Theme::Text(), "%s", L(labelKey).c_str());
            if (tagKey) {
                ImGui::SameLine(0, US::S(8.0f));
                ImGui::TextColored(tagColor, "%s", L(tagKey).c_str());
            }
            ImGui::Dummy(US::S(0.0f, 4.0f));
        };

        // ---- 模型来源 ----
        FieldLabel("import_model.source", "import_model.required", Theme::ErrorText());
        {
            const float boxH = US::S(42.0f);
            const ImVec2 bp = ImGui::GetCursorScreenPos();
            const ImVec2 bmax(bp.x + leftW, bp.y + boxH);
            dl->AddRectFilled(bp, bmax, ImGui::GetColorU32(Theme::FrameBg()), US::S(8.0f));
            dl->AddRect(bp, bmax, ImGui::GetColorU32(Theme::Separator()), US::S(8.0f), 0, US::S(1.0f));
            ImGui::InvisibleButton("##mi_source_box", ImVec2(leftW, boxH));
            const bool boxHovered = ImGui::IsItemHovered();
            if (boxHovered) {
                dl->AddRect(bp, bmax, ImGui::GetColorU32(Theme::Accent()), US::S(8.0f), 0, US::S(1.5f));
                if (!s_SourcePath.empty()) ImGui::SetTooltip("%s", s_SourcePath.c_str());
            }
            const string shown = s_SourcePath.empty()
                ? L("import_model.no_source")
                : DisplayFileName(s_SourcePath, leftW - US::S(24.0f));
            ImGui::SetCursorScreenPos(ImVec2(bp.x + US::S(12.0f), bp.y + (boxH - ImGui::GetTextLineHeight()) * 0.5f));
            ImGui::TextColored(s_SourcePath.empty() ? Theme::TextFaint() : Theme::Text(), "%s", shown.c_str());

            ImGui::Dummy(US::S(0.0f, 6.0f));
            const string pickLabel = string(ICON_FA_FILE " ") +
                (s_SourcePath.empty() ? L("import_model.choose") : L("import_model.change"));
            if (ActionButton(pickLabel.c_str(), ImVec2(leftW, US::S(38.0f)),
                             Theme::Button(), Theme::ButtonHovered(), Theme::ButtonActive()) || boxHovered && ImGui::IsMouseClicked(0)) {
                string picked;
                if (PickSourceFile(picked)) SetSource(picked);
            }
        }
        ImGui::Dummy(US::S(0.0f, 12.0f));

        // ---- 显示名称（必填）----
        FieldLabel("import_model.name", "import_model.required", Theme::ErrorText());
        BeginInputStyle();
        ImGui::SetNextItemWidth(leftW);
        if (s_FocusNameNext) {
            ImGui::SetKeyboardFocusHere();
            s_FocusNameNext = false;
        }
        if (ImGui::InputTextWithHint("##mi_name", L("import_model.name_hint").c_str(),
                                     s_NameBuf, IM_ARRAYSIZE(s_NameBuf))) {
            if (IsNameErrorKey(s_ErrorKey)) s_ErrorKey.clear();
        }
        EndInputStyle();
        if (IsNameErrorKey(s_ErrorKey)) {
            ImGui::Dummy(US::S(0.0f, 4.0f));
            ImGui::PushTextWrapPos(pad + leftW);
            ImGui::TextColored(Theme::ErrorText(), "%s", L(s_ErrorKey.c_str()).c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::Dummy(US::S(0.0f, 12.0f));

        // ---- 描述（选填）----
        FieldLabel("import_model.description", "import_model.optional", Theme::TextFaint());
        BeginInputStyle();
        ImGui::SetNextItemWidth(leftW);
        InputTextMultilineWrapped("##mi_desc", s_DescBuf, IM_ARRAYSIZE(s_DescBuf), ImVec2(leftW, US::S(78.0f)));
        EndInputStyle();
        ImGui::Dummy(US::S(0.0f, 10.0f));
        ImGui::PopStyleVar(); // ItemSpacing

        // =============================================================== 右栏：识别结果
        const ImVec2 panelMin = ImVec2(pmin.x + panelX, pmin.y + panelY);
        const ImVec2 panelMax = ImVec2(panelMin.x + rightW, panelMin.y + contentH);
        dl->AddRectFilled(panelMin, panelMax, ImGui::GetColorU32(Theme::ChildBg()), US::S(14.0f));
        dl->AddRect(panelMin, panelMax, ImGui::GetColorU32(Theme::Separator()), US::S(14.0f), 0, US::S(1.0f));

        const float pp = US::S(18.0f);
        ImGui::SetCursorPos(ImVec2(panelX + pp, panelY + US::S(14.0f)));
        ImGui::TextColored(Theme::AccentText(), "%s", ICON_FA_BOOK);
        ImGui::SameLine(0, US::S(8.0f));
        ImGui::TextColored(Theme::Text(), "%s", L("import_model.pkg_title").c_str());

        // 16:9预览框
        const float boxW = rightW - pp * 2.0f;
        const float boxH = boxW * 9.0f / 16.0f;
        const float boxX = panelX + pp;
        const float boxY = panelY + US::S(48.0f);
        const ImVec2 boxMin(pmin.x + boxX, pmin.y + boxY);
        const ImVec2 boxMax(boxMin.x + boxW, boxMin.y + boxH);
        dl->AddRectFilled(boxMin, boxMax, Theme::PreviewBg(), US::S(10.0f));
        dl->AddRect(boxMin, boxMax, Theme::PreviewFrame(), US::S(10.0f), 0, US::S(1.0f));

        const bool hasPreview = s_PkgValid && s_PreviewTex && s_PreviewTex->State.load() == Texture::LoadState::Ready;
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
                                    ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32_WHITE, US::S(6.0f));
            }
        } else {
            const float iconSize = US::S(34.0f);
            const ImVec2 iconDim = ImGui::GetFont()->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, ICON_FA_IMAGE);
            const ImVec2 c(boxMin.x + boxW * 0.5f, boxMin.y + boxH * 0.5f);
            const float maxTextW = std::max(boxW - US::S(24.0f), 1.0f);
            const string hint = s_Scanning ? L("import_model.scanning")
                : (s_PkgValid ? L("import_model.preview_none") : L("import_model.pkg_empty"));
            const float textH = ImGui::CalcTextSize(hint.c_str(), nullptr, false, maxTextW).y;
            const float iconTextGap = US::S(4.0f);
            const float topY = c.y - (iconDim.y + iconTextGap + textH) * 0.5f;
            dl->AddText(ImGui::GetFont(), iconSize,
                        ImVec2(c.x - iconDim.x * 0.5f, topY),
                        ImGui::GetColorU32(Theme::TextFaint()), ICON_FA_IMAGE);
            UI::DrawCenteredWrappedText(dl, hint.c_str(), c.x, topY + iconDim.y + iconTextGap,
                                        maxTextW, ImGui::GetColorU32(Theme::TextFaint()));
        }

        // 信息列表（可滚动，避免贴图很多时撑出面板）
        const float infoX = panelX + pp;
        const float infoY = boxY + boxH + US::S(12.0f);
        const float infoW = rightW - pp * 2.0f;
        const float infoH = std::max(US::S(60.0f), contentTop + contentH - infoY - US::S(10.0f));
        ImGui::SetCursorPos(ImVec2(infoX, infoY));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, US::S(0.0f, 0.0f));
        ImGui::BeginChild("##mi_pkg_info", ImVec2(infoW, infoH), false, ImGuiWindowFlags_NoBackground);
        if (s_Scanning) {
            ImGui::TextColored(Theme::TextMuted(), "%s", L("import_model.scanning").c_str());
        } else if (!s_PkgValid) {
            // 空状态提示已显示在预览框内，这里留空避免重复
        } else {
            ImGui::PushTextWrapPos(infoX + infoW);
            auto InfoRow = [](const char* labelKey, const string& value) {
                ImGui::TextColored(Theme::TextMuted(), "%s", L(labelKey).c_str());
                ImGui::SameLine(0, US::S(8.0f));
                ImGui::TextUnformatted(value.c_str());
            };
            InfoRow("import_model.pkg_model", FileNameOf(s_Pkg.modelFile));
            InfoRow("import_model.pkg_aux", SummarizeFiles(s_Pkg.auxFiles));
            InfoRow("import_model.pkg_textures", SummarizeFiles(s_Pkg.textureFiles));
            const string pv = s_Pkg.previewFile.empty() ? L("import_model.pkg_none") : FileNameOf(s_Pkg.previewFile);
            InfoRow("import_model.pkg_preview", pv);
            if (!s_Pkg.warnings.empty()) {
                ImGui::Dummy(US::S(0.0f, 4.0f));
                for (const auto& w : s_Pkg.warnings) {
                    ImGui::TextColored(Theme::TextGold(), "%s %s", ICON_FA_INFO_CIRCLE, w.c_str());
                }
            }
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        // =============================================================== 底栏
        ImGui::SetCursorPos(ImVec2(pad, footerLineY));
        ImGui::Separator();

        const string confirmLabel = string(ICON_FA_CHECK " ") + L("import_model.confirm");
        // 按钮宽度按文字实际宽度自适应，避免英文 “Import Model” 换行后被按钮高度裁切
        const float fgap = US::S(12.0f);
        const float confirmW = std::max(US::S(190.0f), ImGui::CalcTextSize(confirmLabel.c_str()).x + US::S(44.0f));
        const float cancelW = std::max(US::S(140.0f), ImGui::CalcTextSize(L("import_model.cancel").c_str()).x + US::S(44.0f));
        const float confirmX = W - pad - confirmW;
        const float cancelX = confirmX - fgap - cancelW;

        if (!s_ErrorKey.empty() && !IsNameErrorKey(s_ErrorKey)) {
            ImGui::SetCursorPos(ImVec2(pad, footerBtnY + US::S(4.0f)));
            ImGui::PushTextWrapPos(std::max(cancelX - US::S(12.0f), pad + US::S(80.0f)));
            ImGui::TextColored(Theme::ErrorText(), "%s", L(s_ErrorKey.c_str()).c_str());
            if (!s_ErrorDetail.empty()) {
                ImGui::SameLine(0, US::S(6.0f));
                ImGui::TextColored(Theme::ErrorText(), "%s", s_ErrorDetail.c_str());
            }
            ImGui::PopTextWrapPos();
        }

        ImGui::SetCursorPos(ImVec2(cancelX, footerBtnY));
        if (ActionButton(L("import_model.cancel").c_str(), ImVec2(cancelW, footerBtnH),
                         Theme::Button(), Theme::ButtonHovered(), Theme::ButtonActive())) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetCursorPos(ImVec2(confirmX, footerBtnY));
        if (ActionButton(confirmLabel.c_str(), ImVec2(confirmW, footerBtnH),
                         Theme::ButtonPrimary(), Theme::ButtonPrimaryHovered(), Theme::ButtonPrimaryActive(),
                         s_Scanning)) {
            if (TryImport()) {
                ImGui::CloseCurrentPopup();
            }
        }

        // Esc关闭（文本输入态先由输入框消费）
        if (!ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            Close();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (s_IsShowing) {
        // 模态被外部关闭：同步状态，避免残留全局快捷键屏蔽
        s_IsShowing = false;
        INPUTS::s_UiModalOpen = false;
        s_ScanJob.reset();
        s_Scanning = false;
        ClearPreview();
        s_SourcePath.clear();
        s_PkgValid = false;
    }
    ImGui::PopStyleColor(2);
}

} // namespace Cubewright::UI
