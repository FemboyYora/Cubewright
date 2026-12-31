// src/ui/edit/model_table.cpp
// 编辑模式-模型列表：展示场景模型、选中高亮与模型属性（变换/材质/删除/传送等）编辑。
#include "pch.h"
#include "ui/widgets.h"
#include "ui/edit/model_table.h"
#include "ui/edit/preset_table.h"
#include "resources/model.h"
#include "resources/model_registry.h"
#include "loaders/texture.h"
#include "projects/project_library.h"
#include "utils/defines.h"
#include "utils/font_defines.h"
#include "utils/graphic_drawing.inl"
#include "ui/theme.h"
#include "prefabs/preset_registry.h"
#include "graphics/vk.h"
#include "loaders/model_initer.h"
#include "projects/project_archive.h"
#include "ui/dialogs/model_import_dialog.h"
#include "ui/dialogs/model_delete_dialog.h"
#include "ui/operations/model_operations.h"
#include "ui/toast.h"
#include "utils/defines.h"
#include "utils/paths.h"

namespace Cubewright::UI {
constexpr float CARD_SPACING_X = 8.0f;   // 卡片所在单元格的左右内边距
constexpr float CARD_SPACING_Y = 12.0f;  // 卡片所在单元格的上下内边距

// 静态成员初始化
std::vector<string> CMTP::s_AvailableModels;
string CMTP::m_SelectedModel = "";
ImVec2 CMTP::m_PreviewSize = ImVec2(0, 0);
unsigned int CMTP::m_Framebuffer = 0;
unsigned int CMTP::m_Texture = 0;
unsigned int CMTP::m_RBO = 0;
Shader* CMTP::m_PreviewShader = nullptr;
bool CMTP::s_FBO_Inited = false;

namespace {
// 在当前场景存档models[]中按显示名查找模型条目（未加载模型的重载依据）
const Projects::ArchiveModel* FindArchiveModelByName(const string& name) {
    auto* project = Projects::Library().Current();
    if (!project) return nullptr;
    const auto* archive = project->GetProjectInfo().archive.get();
    if (!archive) return nullptr;
    for (const auto& m : archive->models) {
        if ((m.name.empty() ? m.id : m.name) == name) return &m;
    }
    return nullptr;
}
} // namespace

// 重新加载当前场景中模型的预览图
// 预览图统一使用模型目录下的preview.png（仅支持方形图），按以下顺序查找：
//   1.项目目录/<当前项目>/models/<模型文件夹>/preview.png（或存档icon_path）
//   2.resources/prefabs/<模型文件夹>/preview.png（预设库回退）
// 已缓存且仍在列表中的预览不重复加载；已卸载模型保留原预览缓存。
void CMTP::LoadPreviews() {
    // 移除已不在可用列表中的模型的预览纹理
    for (auto it = s_PreviewTextures.begin(); it != s_PreviewTextures.end();) {
        if (std::find(s_AvailableModels.begin(), s_AvailableModels.end(), it->first) == s_AvailableModels.end())
            it = s_PreviewTextures.erase(it);
        else
            ++it;
    }
    for (const string& name : s_AvailableModels) LoadPreviewFor(name);
}

void CMTP::LoadPreviewFor(const string& name) {
    if (name.empty() || s_PreviewTextures.find(name) != s_PreviewTextures.end()) return;
    std::vector<fs::path> candidates;
    auto* project = Projects::Library().Current();
    const fs::path projectDir = project ? fs::path(project->GetProjectInfo().resourcePath) : fs::path();
    const Projects::ArchiveModel* am = FindArchiveModelByName(name);
    // 1. 场景存档显式指定的图标优先：同一目录下的多个模型（如拆分后的场景物品）可各自拥有缩略图
    if (project && am && !am->iconPath.empty()) candidates.push_back(projectDir / am->iconPath);
    // 2. 已加载模型：回退到模型所在目录的preview.png（或预制库同名目录）
    for (auto* model : ModelRegistry::All()) {
        if (model == nullptr || model->IsPrefabInstance()) continue;
        if (model->GetName() != name) continue;
        const fs::path modelDir = fs::path(model->m_Path).parent_path();
        candidates.push_back(modelDir / "preview.png");
        candidates.push_back(fs::path(PREFAB_PATH) / modelDir.filename() / "preview.png");
        break;
    }
    // 3. 未加载（已卸载/尚未载入）模型：按场景存档条目的目录定位默认预览
    if (project && am) {
        const fs::path modelDir = (projectDir / am->path).parent_path();
        candidates.push_back(modelDir / "preview.png");
        if (!modelDir.empty()) candidates.push_back(fs::path(PREFAB_PATH) / modelDir.filename() / "preview.png");
    }
    // 去重并跳过不存在的文件
    std::vector<fs::path> tried;
    for (const auto& previewPath : candidates) {
        if (previewPath.empty()) continue;
        bool seen = false;
        for (const auto& prev : tried) {
            if (prev.lexically_normal() == previewPath.lexically_normal()) { seen = true; break; }
        }
        if (seen) continue;
        tried.push_back(previewPath);
        std::error_code ec;
        if (!fs::exists(previewPath, ec) || ec) continue;
        TexturePtr texture = TL::LoadSync(previewPath.string(), "preview");
        if (texture && texture->State.load() == Texture::LoadState::Ready) {
            s_PreviewTextures[name] = texture;
            break;
        }
    }
}

void CMTP::EnsureModelInList(const string& name) {
    if (name.empty()) return;
    if (std::find(s_AvailableModels.begin(), s_AvailableModels.end(), name) == s_AvailableModels.end())
        s_AvailableModels.push_back(name);
}

void CMTP::RemoveAvailableModel(const string& name) {
    s_AvailableModels.erase(std::remove(s_AvailableModels.begin(), s_AvailableModels.end(), name),
                            s_AvailableModels.end());
    s_PreviewTextures.erase(name);
    if (m_SelectedModel == name) m_SelectedModel.clear();
    if (s_LoadingModel == name) s_LoadingModel.clear();
    if (s_LoadFailedModel == name) s_LoadFailedModel.clear();
}

void CMTP::RebuildAvailableModelList() {
    const string prevSelected = m_SelectedModel;
    s_AvailableModels.clear();
    // 场景存档models[]是模型列表的完整集合：已卸载/尚未载入的模型也保留卡片，详情页可重新加载
    if (auto* project = Projects::Library().Current()) {
        if (const Projects::ProjectArchive* archive = project->GetProjectInfo().archive.get()) {
            for (const auto& m : archive->models) EnsureModelInList(m.name.empty() ? m.id : m.name);
        }
    }
    // 运行期新增但尚未写入存档的普通模型（正常导入时会同步写入场景文件）
    for (auto* model : ModelRegistry::All()) {
        if (model == nullptr || model->IsPrefabInstance()) continue;
        EnsureModelInList(model->GetName());
    }
    LoadPreviews();
    // 选中的模型已不在当前场景中：退出详情页
    if (!prevSelected.empty() &&
        std::find(s_AvailableModels.begin(), s_AvailableModels.end(), prevSelected) == s_AvailableModels.end()) {
        m_SelectedModel.clear();
    }
}

void CMTP::ResetTransientState() {
    s_LoadingModel.clear();
    s_LoadFailedModel.clear();
}

void CMTP::Render(Camera* camera) {

    // 创建窗口容器-模型列表和详情共享的容器
    ImGui::BeginChild("PresetTableContainer", ImVec2(0, 0), true);
    
    // 状态驱动渲染：根据是否有选中的模型决定显示内容
    if (m_SelectedModel.empty()) {

        // 搜索+过滤功能
        static char searchFilter[128] = "";
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.7f);
        ImGui::InputTextWithHint("##Search", (string(ICON_FA_SEARCH " ") + L("edit.search_model")).c_str(), searchFilter, IM_ARRAYSIZE(searchFilter));

        // 大小写不敏感子串过滤（中文按UTF-8字节子串匹配）
        const string keyword = Utils::ToLower(string(searchFilter));
        std::vector<string> filtered;
        filtered.reserve(s_AvailableModels.size());
        for (const string& name : s_AvailableModels) {
            if (keyword.empty() || Utils::ToLower(name).find(keyword) != string::npos) {
                filtered.push_back(name);
            }
        }

        // 一级界面：模型列表
        RenderModelList(filtered);

    } else RenderModelDetail(camera); // 二级界面：模型详情

    ImGui::EndChild();
}

// 一级界面：模型列表
void CMTP::RenderModelList(const std::vector<string>& models) {
    // 导入模型入口：始终显示（含空列表），便于直接向当前场景导入新模型
    {
        const float btnW = ImGui::GetContentRegionAvail().x;
        const string importLabel = string(ICON_FA_FILE_CIRCLE_PLUS " ") + L("edit.import_model");
        if (WrappedButton(importLabel.c_str(), ImVec2(btnW, US::S(44.0f)))) {
            ModelImportDialog::Open();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", L("edit.import_model_hint").c_str());
        ImGui::Spacing();
    }

    ImGui::Text(L("edit.available_models").c_str());
    ImGui::Spacing();

    if (s_AvailableModels.empty()) {
        ImGui::TextDisabled("%s", L("edit.no_models").c_str());
        return;
    }
    if (models.empty()) {
        ImGui::TextDisabled("%s", L("edit.no_model_found").c_str());
        return;
    }
    
    // 网格布局-使用表格确保正确的从左到右排列
    if (ImGui::BeginChild("ModelGrid", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        // 使用等宽自适应列表格；卡片宽度取单元格实际可用宽度，
        // 列数随面板宽度自适应（目标卡片宽约设计像素132），避免宽面板下卡片过大。
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, US::S(CARD_SPACING_X, CARD_SPACING_Y));
        const int cols = CardGridColumns(ImGui::GetContentRegionAvail().x, 132.0f, 2, 8);
        if (ImGui::BeginTable("ModelTable", cols,
                ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) {
            for (size_t i = 0; i < models.size(); i++) {
                if (i % static_cast<size_t>(cols) == 0) ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(static_cast<int>(i % static_cast<size_t>(cols)));

                const float cardWidth = ImGui::GetContentRegionAvail().x;
                const float cardHeight = cardWidth * 1.15f;
                ModelCard(models[i], cardWidth, cardHeight);
            }
            ImGui::EndTable();
        }
        
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
}

// 模型卡片组件
void CMTP::ModelCard(const string& model_name, float width, float height) {
    bool isSelected = (m_SelectedModel == model_name);
    ImGui::PushID(model_name.c_str());
    
    // 获取当前绘制位置
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 card_size(width, height);
    
    // 添加垂直间距
    ImGui::Dummy(US::S(0.0f, CARD_SPACING_Y / 4));
    p = ImGui::GetCursorScreenPos(); // 更新位置
    
    // 不可见按钮（覆盖整个卡片区域）
    if (ImGui::InvisibleButton("##card", card_size)) {
        m_SelectedModel = model_name; // 设置选中模型
        PresetTable::ResetSelection(); // 避免同时高亮预制体
    }
    
    // 绘制卡片背景
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    
    // 卡片圆角
    const float rounding = US::S(12.0f);
    
    // 卡片背景颜色（随主题）
    ImU32 bgColor = isSelected
        ? Theme::CardSelectedFill()
        : Theme::CardBg();

    // 使用兼容方法绘制圆角矩形
    Utils::AddRectFilledRounded(draw_list, p, ImVec2(p.x + card_size.x, p.y + card_size.y), bgColor, rounding);

    // 绘制高亮边框（选中状态）
    if (isSelected) {
        Utils::AddRectRounded(draw_list, p, ImVec2(p.x + card_size.x, p.y + card_size.y), Theme::CardSelectedBorder(), rounding, US::S(2.0f));
    }

    // 添加卡片悬停效果
    if (ImGui::IsItemHovered()) {
        Utils::AddRectFilledRounded(draw_list, p, ImVec2(p.x + card_size.x, p.y + card_size.y), Theme::CardHover(), rounding);
    }
    
    // 预览图区域
    float imageSize = std::min(width * 0.8f, height * 0.6f);
    float imageX = p.x + (width - imageSize) * 0.5f;
    float imageY = p.y + US::S(15.0f);
    const float imgPad = US::S(5.0f);
    
    // 绘制预览图背景
    Utils::AddRectFilledRounded(draw_list,
        ImVec2(imageX - imgPad, imageY - imgPad),
        ImVec2(imageX + imageSize + imgPad, imageY + imageSize + imgPad),
        Theme::PreviewBg(),
        US::S(6.0f)
    );
    
    // 绘制预览图：使用模型目录下的preview.png（方形图），缺失时显示占位图标
    ImVec4 tintColor = ImGui::IsItemHovered() ? 
        ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : 
        ImVec4(0.8f, 0.8f, 0.8f, 1.0f);

    // Vulkan后端下Texture::ID是VK纹理句柄，ImGui绘制需要转换后的ImGui纹理ID（VkDescriptorSet）；
    // 直接把原始句柄当ImTextureID传入会在模型列表绘制卡片时绑定无效描述符集导致崩溃。
    unsigned long long previewID = 0;
    if (auto it = s_PreviewTextures.find(model_name); it != s_PreviewTextures.end()) {
        const TexturePtr& preview = it->second;
        if (preview && preview->State.load() == Texture::LoadState::Ready) {
            previewID = VK::GetImGuiTextureId(preview->ID.load());
        }
    }

    if (previewID != 0) {
        draw_list->AddImageRounded(
            (ImTextureID)(intptr_t)previewID,
            ImVec2(imageX, imageY),
            ImVec2(imageX + imageSize, imageY + imageSize),
            ImVec2(0, 0), ImVec2(1, 1),
            ImGui::GetColorU32(tintColor),
            US::S(6.0f)
        );
    } else {
        // 未提供preview.png时显示图片占位图标，避免出现一块纯黑区域
        const char* placeholderIcon = ICON_FA_IMAGE;
        ImVec2 iconSize = ImGui::CalcTextSize(placeholderIcon);
        draw_list->AddText(
            ImVec2(
                imageX + (imageSize - iconSize.x) * 0.5f,
                imageY + (imageSize - iconSize.y) * 0.5f
            ),
            IM_COL32(115, 120, 132, 170),
            placeholderIcon
        );
    }
    
    // 模型名称处理-确保不会超出卡片
    std::string displayName = model_name;
    ImVec2 text_size = ImGui::CalcTextSize(displayName.c_str());
    float maxTextWidth = width - US::S(20.0f); // 留出边距
    
    if (text_size.x > maxTextWidth) {
        // 计算可以显示的字符数
        int numChars = displayName.length();
        while (numChars > 3 && ImGui::CalcTextSize((displayName.substr(0, numChars) + "...").c_str()).x > maxTextWidth) {
            numChars--;
        }
        displayName = displayName.substr(0, numChars) + "...";
        text_size = ImGui::CalcTextSize(displayName.c_str());
    }
    
    float text_pos_x = p.x + (width - text_size.x) * 0.5f;
    float text_pos_y = p.y + height - text_size.y - US::S(25.0f);
    const float txPad = US::S(8.0f), tyPad = US::S(5.0f);
    
    // 绘制模型名称背景
    Utils::AddRectFilledRounded(draw_list,
        ImVec2(text_pos_x - txPad, text_pos_y - tyPad),
        ImVec2(text_pos_x + text_size.x + txPad, text_pos_y + text_size.y + tyPad),
        ImColor(0.12f, 0.12f, 0.14f, 0.9f),
        US::S(8.0f)
    );
    
    // 绘制模型名称
    draw_list->AddText(
        ImVec2(text_pos_x, text_pos_y), 
        isSelected ? ImColor(0.9f, 0.9f, 1.0f, 1.0f) : ImColor(1.0f, 1.0f, 1.0f, 1.0f),
        displayName.c_str()
    );
    
    // 更新光标位置并添加底部间距
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + height));
    ImGui::Dummy(US::S(0.0f, CARD_SPACING_Y / 4));
    
    ImGui::PopID();
}

// 二级界面：模型详情
void CMTP::RenderModelDetail(Camera* camera) {
    // 顶部返回按钮
    if (WrappedButton((string(ICON_FA_ARROW_LEFT " ") + L("edit.back_to_list")).c_str(), US::S(180.0f, 50.0f))) {
        m_SelectedModel.clear(); // 清除选中状态
    }

    // 查找对应的模型实例与项目存档条目
    Model* targetModel = nullptr;
    for (auto* model : ModelRegistry::All()) {
        if (model->GetName() == m_SelectedModel) {
            targetModel = model;
            break;
        }
    }
    const Projects::ArchiveModel* archiveEntry = FindArchiveModelByName(m_SelectedModel);
    string infoId, infoType, infoDesc;
    fs::path infoFolder;
    if (targetModel) {
        infoId = targetModel->GetID();
        infoType = targetModel->GetType();
        infoDesc = targetModel->GetDescription();
        if (!targetModel->GetPath().empty()) infoFolder = fs::path(targetModel->GetPath()).parent_path();
    }
    if (archiveEntry) {
        if (infoId.empty()) infoId = archiveEntry->id;
        if (infoType.empty()) infoType = archiveEntry->type;
        if (infoDesc.empty()) infoDesc = archiveEntry->description;
        if (infoFolder.empty()) {
            if (auto* project = Projects::Library().Current()) {
                infoFolder = (fs::path(project->GetProjectInfo().resourcePath) / archiveEntry->path).parent_path();
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 双栏布局：左侧预览（上）+ 名称（下）；右侧 ID/类型/描述/打开文件夹
    const float gap = US::S(12.0f);
    const float width = ImGui::GetContentRegionAvail().x;
    const float leftW = std::max(US::S(110.0f), (width - gap) * 0.46f);
    const float rightW = std::max(US::S(110.0f), width - gap - leftW);
    const float previewH = std::max(US::S(130.0f), leftW * 0.92f);
    const float nameH = US::S(56.0f);
    const float vGap = US::S(8.0f);

    ImGui::BeginGroup();
    ImGui::BeginChild("ModelPreview", ImVec2(leftW, previewH), false);
    RenderModelPreview();
    ImGui::EndChild();
    ImGui::BeginChild("ModelNameBox", ImVec2(leftW, nameH), false);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float maxW = std::max(ws.x - US::S(20.0f), US::S(20.0f));
        const ImVec2 textSize = ImGui::CalcTextSize(m_SelectedModel.c_str(), nullptr, false, maxW);
        const float topY = wp.y + std::max((ws.y - textSize.y) * 0.5f, US::S(4.0f));
        DrawCenteredWrappedText(dl, m_SelectedModel.c_str(), wp.x + ws.x * 0.5f, topY, maxW,
                                ImGui::GetColorU32(Theme::Text()));
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginGroup();
    ImGui::BeginChild("ModelInfoBox", ImVec2(rightW, previewH + vGap + nameH), false);
    ImGui::TextDisabled(L("edit.id").c_str(), infoId.c_str());
    ImGui::TextDisabled(L("edit.type_label").c_str(), infoType.c_str());
    ImGui::TextDisabled("%s", L("edit.description_label").c_str());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextWrapped("%s", infoDesc.empty() ? L("menu.no_description").c_str() : infoDesc.c_str());
    ImGui::PopTextWrapPos();
    if (!infoFolder.empty() && fs::is_directory(infoFolder)) {
        const string openLabel = string(ICON_FA_FOLDER_OPEN " ") + L("edit.open_folder");
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, Theme::Button());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonHovered());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonActive());
        if (WrappedButton(openLabel.c_str(), ImVec2(ImGui::GetContentRegionAvail().x, US::S(42.0f)))) {
            if (!Paths::OpenDirectory(infoFolder.generic_string())) {
                std::cerr << "[ModelTable] 无法打开模型文件夹: " << infoFolder.generic_string() << std::endl;
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", infoFolder.generic_string().c_str());
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    ImGui::Spacing();

    // 渲染变换控件和操作按钮
    if (targetModel) {
        TransformCtrls(targetModel);
        AnimationCtrls(targetModel);
        ImGui::Spacing();
        ModelActions(targetModel, camera);
    } else {
        // 已卸载/尚未加载的模型：显示提示与“加载该模型”按钮（按项目存档条目重新载入）
        ImGui::Text(L("edit.model_not_loaded").c_str(), m_SelectedModel.c_str());
        ImGui::Spacing();
        if (!archiveEntry) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Theme::ErrorText(), "%s", L("edit.model_missing").c_str());
            ImGui::PopTextWrapPos();
        } else {
            const float buttonWidth = ImGui::GetContentRegionAvail().x;
            const float buttonHeight = US::S(50.0f);
            const bool loading = (s_LoadingModel == m_SelectedModel);
            const string label = string(loading ? ICON_FA_UNDO : ICON_FA_PLAY) + " " +
                                 L(loading ? "edit.model_loading" : "edit.load_model");
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonPrimary());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonPrimaryHovered());
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonPrimaryActive());
            if (loading) ImGui::BeginDisabled();
            if (WrappedButton(label.c_str(), ImVec2(buttonWidth, buttonHeight))) {
                StartLoadSelectedModel();
            }
            if (loading) ImGui::EndDisabled();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar();

            // 未加载模型可连同其模型文件夹一并移至回收站（弹出确认框；加载中禁用）
            ImGui::Dummy(US::S(0.0f, 8.0f));
            const string trashLabel = string(ICON_FA_TRASH " ") + L("menu.move_to_trash");
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, US::S(8.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, Theme::ButtonDanger());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::ButtonDangerHovered());
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, Theme::ButtonDangerActive());
            if (loading) ImGui::BeginDisabled();
            if (WrappedButton(trashLabel.c_str(), ImVec2(buttonWidth, buttonHeight))) {
                if (auto* project = Projects::Library().Current()) {
                    ModelDeleteDialog::Open(project->GetProjectInfo().resourcePath, archiveEntry->id, m_SelectedModel);
                }
            }
            if (loading) ImGui::EndDisabled();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar();

            if (s_LoadFailedModel == m_SelectedModel) {
                ImGui::Spacing();
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(Theme::ErrorText(), "%s", L("edit.model_load_failed").c_str());
                ImGui::PopTextWrapPos();
            }
        }
    }
}

// 把当前选中的未加载模型按场景存档条目异步载入运行时（不阻塞UI帧）
void CMTP::StartLoadSelectedModel() {
    if (m_SelectedModel.empty() || s_LoadingModel == m_SelectedModel) return;
    auto* project = Projects::Library().Current();
    if (!project) return;
    const Projects::ArchiveModel* entry = FindArchiveModelByName(m_SelectedModel);
    if (!entry) {
        s_LoadFailedModel = m_SelectedModel;
        return;
    }
    const string projectDir = project->GetProjectInfo().resourcePath;
    const string name = m_SelectedModel;
    const Projects::ArchiveModel entryCopy = *entry; // 异步加载期间存档可能变化，先拷贝
    s_LoadingModel = name;
    s_LoadFailedModel.clear();
    // 走带全屏进度条与分帧上传的模型操作流程（大模型不再卡死界面）
    const bool started = ModelOps::StartLoadModel(projectDir, entryCopy, name, [name](bool ok) {
        if (ModelTablePanel::s_LoadingModel == name) ModelTablePanel::s_LoadingModel.clear();
        if (!ok) {
            ModelTablePanel::s_LoadFailedModel = name;
            std::cerr << "[ModelTable] 加载模型失败: " << name << std::endl;
            UI::Toast::Show(L("edit.model_load_failed"), true);
            return;
        }
        ModelTablePanel::LoadPreviews();
        ModelTablePanel::SelectModelByName(name);
        // 重新加载属于场景编辑状态变更：退出场景/切换场景时需要提示保存
        Prefabs::MarkProjectDirty();
        UI::Toast::Show(L("edit.model_loaded"));
        std::cout << "[ModelTable] 模型已重新加载: " << name << std::endl;
    });
    if (!started) {
        s_LoadingModel.clear();
        s_LoadFailedModel = name;
    }
}

// 把指定模型渲染到当前内容区（预制体编辑页与模型列表共用）
void CMTP::RenderPreviewFor(Model* model) {
    using namespace glm;

    // 确保预览着色器已初始化
    if (!s_FBO_Inited) InitFramebuffer();

    const ImVec2 preview_size = ImGui::GetContentRegionAvail();
    // 离屏预览目标为固定方形（1024x1024），显示区域取内容区内的最大正方形以避免拉伸
    const float side = std::max(1.0f, std::min(preview_size.x, preview_size.y));

    if (preview_size.x > 0.0f && preview_size.y > 0.0f && m_PreviewShader) {
        // 开始Vulkan离屏预览通道（固定1024x1024，清除颜色/深度，负高度视口对齐GL相机约定）
        VK::BeginPreviewRaster();

        mat4 projection = perspective(radians(45.0f), 1.0f, 0.1f, 100.0f);
        mat4 view = lookAt(vec3(0.0f, 1.0f, 3.0f), vec3(0.0f, 0.0f, 0.0f), vec3(0.0f, 1.0f, 0.0f));

        m_PreviewShader->Use();
        m_PreviewShader->SetMat4("projection", projection);
        m_PreviewShader->SetMat4("view", view);
        // 预览环境相机位置与着色器中的主补光/视差方向一致
        m_PreviewShader->SetViewPos(vec3(0.0f, 1.0f, 3.0f));
        m_PreviewShader->SetMat4("lightSpaceMatrix", mat4(1.0f));
        m_PreviewShader->SetInt("dir_count", 0);
        m_PreviewShader->SetInt("point_count", 0);
        m_PreviewShader->SetInt("spot_count", 0);
        m_PreviewShader->SetInt("sky_count", 0);
        m_PreviewShader->SetInt("area_count", 0);

        if (model) {
            // 按模型包围球居中并归一化尺寸：不同局部原点的独立物品模型（拆分后的场景构件等）
            // 都能完整落在详情预览框内，而不是依赖固定的 -1偏移与0.3缩放。
            const float radius = std::max(model->bounds.Rad, 1e-4f);
            const float fitScale = 0.82f / radius;
            mat4 modelMat = mat4(1.0f);
            modelMat = scale(modelMat, model->m_Scale * fitScale);
            modelMat = rotate(modelMat, model->m_Rotation.x, vec3(1.0f, 0.0f, 0.0f));
            modelMat = rotate(modelMat, model->m_Rotation.y, vec3(0.0f, 1.0f, 0.0f));
            modelMat = rotate(modelMat, model->m_Rotation.z, vec3(0.0f, 0.0f, 1.0f));
            modelMat = translate(modelMat, -model->bounds.Center);
            m_PreviewShader->SetMat4("model", modelMat);

            mat4 originalModelMatrix = model->GetModelMatrix();
            model->SetModelMatrix(modelMat);
            model->DrawCall(nullptr, false);
            model->SetModelMatrix(originalModelMatrix);
        }

        // 结束预览通道（颜色转入可采样布局）
        VK::EndPreviewRaster();
    }

    const ImTextureID previewTex = reinterpret_cast<ImTextureID>(
        static_cast<uintptr_t>(VK::PreviewImGuiId()));
    ImGui::Image(ImTextureRef(previewTex), ImVec2(side, side));
}

// 模型预览渲染（复用RenderPreviewFor）
void CMTP::RenderModelPreview() {
    // 查找选中的模型
    Model* model = nullptr;
    if (!m_SelectedModel.empty()) {
        for (auto* m : ModelRegistry::All()) {
            if (m->GetName() == m_SelectedModel) { model = m; break; }
        }
    }
    m_PreviewSize = ImGui::GetContentRegionAvail();
    RenderPreviewFor(model);

    // 叠加提示文本
    const string hintStr = L("edit.model_preview_area");
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 p_min = ImGui::GetCursorScreenPos();
    ImVec2 p_max = ImVec2(p_min.x + m_PreviewSize.x, p_min.y + m_PreviewSize.y);
    ImVec2 hintSize = ImGui::CalcTextSize(hintStr.c_str());
    draw_list->AddText(ImVec2(p_min.x + US::S(10.0f), p_max.y - hintSize.y - US::S(10.0f)),
                       IM_COL32(150, 150, 150, 180), hintStr.c_str());
}

// 初始化预览着色器（Vulkan离屏目标由VK后端内部管理）
void CMTP::InitFramebuffer() {
    if (s_FBO_Inited) return;

    // 创建简化的预览着色器
    m_PreviewShader = new Shader(
        VSH_PATH + string("model/preview.slang"),
        FSH_PATH + string("model/preview.slang")
    );

    s_FBO_Inited = true;
}

// 模型变换控件组
void CMTP::TransformCtrls(Model* model) {
    const float columnWidth = ImGui::GetContentRegionAvail().x * 0.7f;
    
    ImGui::Spacing();
    ImGui::Separator();  // 视觉分隔线
    ImGui::Spacing();
    

    // 用本地副本承接控件值，再通过官方setter同步，避免直接改成员造成显示与矩阵不一致。
    vec3 pos = model->GetPosition();
    vec3 rot = model->GetRotation();
    vec3 scl = model->GetScale();

    // 位置控件
    ImGui::Text(L("edit.position").c_str());
    ImGui::PushID(("Position" + model->m_ID).c_str());
    ImGui::SetNextItemWidth(columnWidth);
    if (ImGui::DragFloat3(string("##Pos_" + model->m_ID).c_str(),
                           &pos.x, 0.05f, -50.0f, 50.0f, "%.2f")) {
        model->SetPosition(pos);
        Prefabs::MarkProjectDirty();
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_UNDO, US::S(120.0f, 50.0f))) {
        model->SetPosition(model->m_PosCopy);
    }
    ImGui::PopID();

    // 旋转控件
    ImGui::Text(L("edit.rotation").c_str());
    ImGui::PushID(("Rotation" + model->m_ID).c_str());
    ImGui::SetNextItemWidth(columnWidth);
    if (ImGui::DragFloat3(string("##Rot_" + model->m_ID).c_str(),
                           &rot.x, 0.01f, 0.0f, 6.28f, "%.2f")) {
        model->SetRotation(rot);
        Prefabs::MarkProjectDirty();
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_UNDO, US::S(120.0f, 50.0f))) {
        model->SetRotation(model->m_RotCopy);
    }
    ImGui::PopID();

    // 缩放控件（默认锁定长宽高比，等比例联动）
    static bool s_LockModelScale = true;
    ImGui::Text(L("edit.scale").c_str());
    ImGui::SameLine();
    ImGui::Checkbox(L("edit.lock_ratio").c_str(), &s_LockModelScale);
    ImGui::PushID(("Scale" + model->m_ID).c_str());
    ImGui::SetNextItemWidth(columnWidth);
    {
        vec3 before = scl;
        const bool edited = ImGui::DragFloat3(string("##Scl_" + model->m_ID).c_str(),
                                              &scl.x, 0.01f, 0.1f, 10.0f, "%.2f");
        if (edited) {
            if (s_LockModelScale) {
                for (int i = 0; i < 3; ++i) {
                    if (std::fabs(scl[i] - before[i]) > 1e-6f) {
                        const float ref = std::fabs(before[i]) > 1e-6f ? before[i] : scl[i];
                        if (std::fabs(ref) > 1e-6f) {
                            const float ratio = scl[i] / ref;
                            for (int j = 0; j < 3; ++j) {
                                if (j != i) scl[j] = before[j] * ratio;
                            }
                        }
                        break;
                    }
                }
            }
            model->SetScale(scl);
            Prefabs::MarkProjectDirty();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_UNDO, US::S(120.0f, 50.0f))) {
        model->SetScale(model->m_ScaleCopy);
    }
    ImGui::PopID();
}

// 骨骼动画与表情（morph target）控制：剪辑切换（自动交叉淡入淡出混合）、自动眨眼与表情预设
void CMTP::AnimationCtrls(Model* model) {
    if (!model) return;
    const bool hasAnim = !model->GetAnimations().empty();
    const bool hasMorph = model->HasMorphTargets();
    if (!hasAnim && !hasMorph) return;

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::Text(L("edit.animation_title").c_str());
    ImGui::Spacing();

    const ImGuiStyle& style = ImGui::GetStyle();
    const float labelW = std::max(ImGui::CalcTextSize(L("edit.anim_clip").c_str()).x,
                                  ImGui::CalcTextSize(L("edit.anim_expression").c_str()).x) + style.ItemSpacing.x;
    auto setupRowColumns = [&]() {
        ImGui::TableSetupColumn("ctl", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("lbl", ImGuiTableColumnFlags_WidthFixed, labelW);
    };
    const ImGuiTableFlags rowFlags = ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;

    if (hasAnim) {
        const auto names = model->GetAnimationNames();
        const int cur = model->GetCurrentAnimationIndex();
        const char* curName = (cur >= 0 && cur < static_cast<int>(names.size())) ? names[cur].c_str() : "";
        // 左：动画剪辑下拉框；右：说明文字
        if (ImGui::BeginTable("##AnimClipRow", 2, rowFlags)) {
            setupRowColumns();
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##AnimClip", curName)) {
                for (int i = 0; i < static_cast<int>(names.size()); ++i) {
                    const bool selected = (i == cur);
                    if (ImGui::Selectable(names[i].c_str(), selected)) {
                        if (i != cur) model->PlayAnimationIndex(i, true, 0.35f);
                    }
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(L("edit.anim_clip").c_str());
            ImGui::EndTable();
        }
        ImGui::TextDisabled("%s", L("edit.anim_blend_hint").c_str());
        ImGui::Spacing();
    }
    if (hasMorph) {
        if (model->HasBlinkTargets()) {
            bool autoBlink = model->GetAutoBlink();
            if (ImGui::Checkbox(L("edit.anim_auto_blink").c_str(), &autoBlink)) model->SetAutoBlink(autoBlink);
        }
        // 表情预设：仅显示模型实际拥有的morph target
        struct ExprPreset { const char* labelKey; const char* target; };
        static const ExprPreset kPresets[] = {
            {"edit.expr_smile", "smile"}, {"edit.expr_happy", "heart1"},
            {"edit.expr_star", "star"}, {"edit.expr_open", "mouth_A"},
            {"edit.expr_surprise", "mouth_O"},
        };
        std::vector<std::pair<string, const char*>> available;
        available.emplace_back(L("edit.expr_none"), "");
        const auto& morphs = model->GetMorphTargetNames();
        for (const auto& pr : kPresets) {
            if (std::find(morphs.begin(), morphs.end(), pr.target) != morphs.end())
                available.emplace_back(L(pr.labelKey), pr.target);
        }
        static int s_selectedExpr = 0;
        if (s_selectedExpr < 0 || s_selectedExpr >= static_cast<int>(available.size())) s_selectedExpr = 0;
        // 左：表情预设下拉框；右：说明文字
        if (ImGui::BeginTable("##MorphExprRow", 2, rowFlags)) {
            setupRowColumns();
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##MorphExpr", available[s_selectedExpr].first.c_str())) {
                for (int i = 0; i < static_cast<int>(available.size()); ++i) {
                    const bool selected = (i == s_selectedExpr);
                    if (ImGui::Selectable(available[i].first.c_str(), selected)) {
                        s_selectedExpr = i;
                        // 清除所有预设表情目标，再设置新表情权重
                        for (const auto& pr : kPresets) model->SetMorphWeight(pr.target, 0.0f);
                        if (available[i].second[0] != '\0') model->SetMorphWeight(available[i].second, 1.0f);
                    }
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(L("edit.anim_expression").c_str());
            ImGui::EndTable();
        }
        ImGui::TextDisabled("%s", (std::to_string(morphs.size()) + " morph targets").c_str());
    }
    ImGui::Spacing();
}

// 模型操作按钮组：两列布局（一行两个按钮）
void CMTP::ModelActions(Model* model, Camera* camera) {
    const float rowGap = US::S(10.0f);
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - rowGap) * 0.5f;
    const float buttonHeight = US::S(50.0f);
    const ImVec2 buttonSize(buttonWidth, buttonHeight);

    // 第一行：传送模型到相机位置 | 传送相机到模型位置
    ImGui::PushID(("##TPModel_toCam_" + model->m_ID).c_str());
    if (WrappedButton((string(ICON_FA_ARROW_RIGHT " ") + L("edit.teleport_model")).c_str(), buttonSize)) {
        if (camera != nullptr) model->SetPosition(camera->Position - vec3(0.0f, 4.5f, 0.0f));
    }
    ImGui::PopID();
    ImGui::SameLine(0.0f, rowGap);
    ImGui::PushID(("##TPtoModel_" + model->m_ID).c_str());
    if (WrappedButton((string(ICON_FA_ARROW_LEFT " ") + L("edit.teleport_camera")).c_str(), buttonSize)) {
        if (camera != nullptr) camera->TeleportTo(model->m_Position, 4.5f);
    }
    ImGui::PopID();

    // 第二行：卸载模型 | 克隆模型
    ImGui::PushID(("##Unload_" + model->m_ID).c_str());
    if (WrappedButton((string(ICON_FA_POWER_OFF " ") + L("edit.unload_model")).c_str(), buttonSize)) {
        m_SelectedModel.clear();
        Prefabs::ForgetModelInstance(model);
        PresetTable::ResetSelection();
        Prefabs::MarkProjectDirty();
        if (!ModelOps::StartUnloadModel(model, []() { UI::Toast::Show(L("edit.model_unloaded")); })) {
            model->Unload();
            UI::Toast::Show(L("edit.model_unloaded"));
        }
        ImGui::PopID();
        return;
    }
    ImGui::PopID();
    ImGui::SameLine(0.0f, rowGap);
    ImGui::PushID(("##Clone_" + model->m_ID).c_str());
    if (WrappedButton((string(ICON_FA_CLONE " ") + L("edit.clone_model")).c_str(), buttonSize)) {
        // 克隆模型逻辑
    }
    ImGui::PopID();
}

void CMTP::SelectModelByName(const string& name) {
    // 只有存在于可用模型列表中的模型才会被选中（确保列表能显示详情）
    for (const auto& n : s_AvailableModels) {
        if (n == name) {
            m_SelectedModel = name;
            PresetTable::ResetSelection(); // 同一时刻只高亮一个选中对象
            return;
        }
    }
}

void CMTP::ClearSelection() {
    m_SelectedModel.clear();
}

const string& CMTP::GetSelectedModel() {
    return m_SelectedModel;
}

void CMTP::Cleanup() {
    if (s_FBO_Inited) {
        delete m_PreviewShader;
        m_PreviewShader = nullptr;
        s_FBO_Inited = false;
    }
}
} // namespace Cubewright::UI
