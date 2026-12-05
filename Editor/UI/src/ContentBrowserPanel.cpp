#include "ContentBrowserInternal.hpp"

#include <Kite/AssetManager.hpp>
#include <Kite/AssetThumbnailManager.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/Path.hpp>
#include <imgui.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cctype>
#include <vector>

namespace Kite {

    bool CaseInsensitiveFindCB(const std::string& str, const std::string& query) {
        if (query.empty()) return true;
        auto it = std::search(
            str.begin(), str.end(),
            query.begin(), query.end(),
            [](char c1, char c2) { return std::tolower(static_cast<unsigned char>(c1)) == std::tolower(static_cast<unsigned char>(c2)); }
        );
        return it != str.end();
    }

    void ContentBrowserPanel::SetImGuiLayer(ImGuiLayer* layer) {
        m_ImGuiLayer = layer;
        if (m_ThumbnailManager) {
            m_ThumbnailManager->SetImGuiLayer(layer);
        }
    }

    ContentBrowserPanel::ContentBrowserPanel() {
        m_ThumbnailManager = std::make_unique<AssetThumbnailManager>();
        SetRootPath(FileSystem::GetAssetDirectory());
    }

    ContentBrowserPanel::ContentBrowserPanel(const std::filesystem::path& rootPath) {
        m_ThumbnailManager = std::make_unique<AssetThumbnailManager>();
        SetRootPath(rootPath);
    }

    ContentBrowserPanel::~ContentBrowserPanel() = default;

    void ContentBrowserPanel::SetRootPath(const std::filesystem::path& rootPath) {
        m_RootDirectory = rootPath;
        if (!std::filesystem::exists(m_RootDirectory)) {
            std::filesystem::create_directories(m_RootDirectory);
        }
        m_CurrentDirectory = m_RootDirectory;
        AssetManager::Sync(m_RootDirectory);
    }

    void ContentBrowserPanel::RefreshThumbnails() {
        if (m_ThumbnailManager) {
            m_ThumbnailManager->Clear();
        }
        AssetManager::Sync(m_CurrentDirectory);
    }

    void ContentBrowserPanel::SetStatusNotification(const std::string& message, float duration) {
        m_StatusNotificationMessage = message;
        m_StatusNotificationTimer = duration;
    }

    void ContentBrowserPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) return;

        ImGui::SetNextWindowSize(ImVec2(650.0f, 320.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Project", nullptr)) {
            m_IsHovered = false;
            ImGui::End();
            return;
        }

        m_IsHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows);

        if (m_StatusNotificationTimer > 0.0f) {
            m_StatusNotificationTimer -= ImGui::GetIO().DeltaTime;
            if (m_StatusNotificationTimer < 0.0f) {
                m_StatusNotificationTimer = 0.0f;
            }
        }

        if (m_ThumbnailManager) {
            m_ThumbnailManager->OnUpdate();
        }

        RenderTopBar();
        ImGui::Spacing();
        RenderBreadcrumb();
        ImGui::Separator();

        size_t folderCount = 0;
        size_t fileCount = 0;
        const float splitHeight = (std::max)(80.0f, ImGui::GetContentRegionAvail().y - 38.0f);

        if (m_ShowFolderTree) {
            if (ImGui::BeginTable("CB_SplitView", 2,
                    ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoPadOuterX,
                    ImVec2(0.0f, splitHeight))) {
                ImGui::TableSetupColumn("CB_TreeCol", ImGuiTableColumnFlags_WidthFixed, 200.0f);
                ImGui::TableSetupColumn("CB_GridCol", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableNextRow();

                ImGui::TableSetColumnIndex(0);
                RenderFolderTree(splitHeight);

                ImGui::TableSetColumnIndex(1);
                RenderDirectoryContents(&folderCount, &fileCount, splitHeight);

                ImGui::EndTable();
            }
        } else {
            RenderDirectoryContents(&folderCount, &fileCount, splitHeight);
        }

        RenderStatusBar(folderCount, fileCount);

        ImGui::End();
    }

    void ContentBrowserPanel::DrawFolderTreeNode(const std::filesystem::path& dirPath) {
        std::error_code ec;
        if (!std::filesystem::exists(dirPath, ec) || !std::filesystem::is_directory(dirPath, ec)) {
            return;
        }

        std::vector<std::filesystem::path> childDirs;
        for (const auto& entry : std::filesystem::directory_iterator(dirPath, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (!entry.is_directory(ec)) continue;
            const std::string name = PathToUtf8(entry.path().filename());
            if (!m_ShowHiddenFiles && !name.empty() && name[0] == '.') continue;
            childDirs.push_back(entry.path());
        }
        std::sort(childDirs.begin(), childDirs.end(), [](const auto& a, const auto& b) {
            return PathToUtf8(a.filename()) < PathToUtf8(b.filename());
        });

        const bool isRoot = (dirPath == m_RootDirectory);
        const bool isSelected = (m_CurrentDirectory.lexically_normal() == dirPath.lexically_normal());
        const auto rel = m_CurrentDirectory.lexically_normal().lexically_relative(dirPath.lexically_normal());
        const bool isAncestor = !isSelected && !rel.empty() && rel != "." && *rel.begin() != "..";

        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding;
        if (isSelected) flags |= ImGuiTreeNodeFlags_Selected;
        if (childDirs.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
        if (isRoot || isAncestor) flags |= ImGuiTreeNodeFlags_DefaultOpen;

        const std::string label = isRoot ? "Assets" : PathToUtf8(dirPath.filename());
        const ImVec2 rowStart = ImGui::GetCursorScreenPos();
        ImGui::PushID(PathToUtf8(dirPath).c_str());
        const bool opened = ImGui::TreeNodeEx("##FolderNode", flags, "     %s", label.c_str());

        const float iconSize = 14.0f;
        const float iconX = rowStart.x + ImGui::GetTreeNodeToLabelSpacing();
        const float iconY = rowStart.y + (ImGui::GetFrameHeight() - iconSize) * 0.5f;
        const EditorIconId folderIcon = (isSelected || opened) ? EditorIconId::FolderOpen : EditorIconId::Folder;
        const ImU32 folderTint = isSelected
            ? EditorTheme::ToU32(EditorTheme::AccentPrimaryHover)
            : EditorTheme::ToU32(EditorTheme::IconMuted);
        EditorIconAtlas::Get().Draw(ImGui::GetWindowDrawList(), ImVec2(iconX, iconY), iconSize, folderIcon, folderTint);

        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
            m_CurrentDirectory = dirPath;
            m_SelectedEntry.clear();
        }

        if (opened) {
            for (const auto& sub : childDirs) {
                DrawFolderTreeNode(sub);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    void ContentBrowserPanel::RenderFolderTree(float height) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::BgVoid);
        if (ImGui::BeginChild("CBFolderTreeChild", ImVec2(0.0f, height), false)) {
            ImGui::Spacing();
            DrawFolderTreeNode(m_RootDirectory);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    void ContentBrowserPanel::RenderTopBar() {
        if (EditorWidgets::HudIconButton("##CBTreeToggle",
                m_ShowFolderTree ? KITE_ICON_PANEL_LEFT_CLOSE : KITE_ICON_PANEL_LEFT_OPEN,
                m_ShowFolderTree, "Toggle Folder Tree Sidebar", {}, ImVec2(28.0f, 24.0f))) {
            m_ShowFolderTree = !m_ShowFolderTree;
        }
        ImGui::SameLine(0.0f, 6.0f);

        if (EditorWidgets::AccentButton(KITE_ICON_PLUS " Add " KITE_ICON_CHEVRON_DOWN "##CBAddBtn",
                                        EditorTheme::AccentPrimary, ImVec2(72.0f, 24.0f))) {
            ImGui::OpenPopup("ProjectCreatePopup");
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Create New Asset in Current Directory");
        }

        if (ImGui::BeginPopup("ProjectCreatePopup")) {
            DrawContentBrowserCreateMenuItems(*this, false, false, false);
            ImGui::EndPopup();
        }

        ImGui::SameLine();

        const bool canGoBack = (m_CurrentDirectory != m_RootDirectory) && std::filesystem::exists(m_CurrentDirectory.parent_path());
        if (!canGoBack) {
            ImGui::BeginDisabled(true);
        }
        if (ImGui::Button(KITE_ICON_ARROW_LEFT " Back", ImVec2(64.0f, 24.0f))) {
            m_CurrentDirectory = m_CurrentDirectory.parent_path();
            m_SelectedEntry.clear();
        }
        if (!canGoBack) {
            ImGui::EndDisabled();
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button(KITE_ICON_REFRESH "##CBRefresh", ImVec2(28.0f, 24.0f))) {
            RefreshThumbnails();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Refresh Thumbnails & Directory Listing");
        }

        ImGui::SameLine(0.0f, 6.0f);
        const float searchAvail = ImGui::GetContentRegionAvail().x;
        const float searchW = std::clamp(searchAvail - 220.0f, 95.0f, 195.0f);
        EditorWidgets::SearchInput("##CBSearch", m_SearchFilter, sizeof(m_SearchFilter), "Search assets...", searchW);

        ImGui::SameLine(0.0f, 6.0f);
        EditorWidgets::ToolbarSeparator(16.0f);

        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::Button(KITE_ICON_FOLDER_OPEN " Explore", ImVec2(76.0f, 24.0f))) {
#ifdef _WIN32
            ShellExecuteW(nullptr, L"open", m_CurrentDirectory.c_str(), nullptr, nullptr, SW_SHOWDEFAULT);
#endif
        }

        ImGui::SameLine(0.0f, 6.0f);
        if (EditorWidgets::AccentButton(KITE_ICON_HAMMER " Compile (F9)", EditorTheme::CompileCyan, ImVec2(118.0f, 24.0f))) {
            if (m_OnCompileAssetsCallback) {
                m_OnCompileAssetsCallback();
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Compile modified .kite models into GPU binary cache (.kitebin) and hot-reload active scene entities (F9)");
        }
    }

    void ContentBrowserPanel::RenderBreadcrumb() {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::BgElevated);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::AccentPrimarySoft);

        if (ImGui::Button(KITE_ICON_HOME " Assets")) {
            m_CurrentDirectory = m_RootDirectory;
            m_SelectedEntry.clear();
        }

        std::error_code ec;
        auto relative = std::filesystem::relative(m_CurrentDirectory, m_RootDirectory, ec);
        if (!ec && relative != "." && !relative.empty()) {
            std::filesystem::path accum = m_RootDirectory;
            for (const auto& part : relative) {
                accum /= part;
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::TextColored(EditorTheme::TextMuted, KITE_ICON_CHEVRON_RIGHT);
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button(PathToUtf8(part).c_str())) {
                    m_CurrentDirectory = accum;
                    m_SelectedEntry.clear();
                }
            }
        }

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
    }

    void ContentBrowserPanel::RenderStatusBar(size_t folderCount, size_t fileCount) {
        ImGui::Separator();

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(EditorTheme::TextSecondary, "%zu folder%s, %zu file%s",
            folderCount, folderCount == 1 ? "" : "s",
            fileCount, fileCount == 1 ? "" : "s");

        if (!m_SelectedEntry.empty() && std::filesystem::exists(m_SelectedEntry)) {
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::TextMuted, "|");
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::AccentPrimaryHover, "%s", PathToUtf8(m_SelectedEntry.filename()).c_str());
        }

        if (m_StatusNotificationTimer > 0.0f && !m_StatusNotificationMessage.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::TextMuted, "|");
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::PlayGreen, KITE_ICON_CIRCLE_CHECK " %s", m_StatusNotificationMessage.c_str());
        }

        const float sliderWidth = 104.0f;
        const float totalRightW = sliderWidth + 74.0f;
        const float rightX = ImGui::GetWindowWidth() - totalRightW - 14.0f;
        if (rightX > ImGui::GetCursorPosX()) {
            ImGui::SameLine(rightX);
            ImGui::TextColored(EditorTheme::TextMuted, KITE_ICON_ZOOM_OUT);
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(sliderWidth);
            ImGui::SliderFloat("##ThumbnailSize", &m_ThumbnailSize, 52.0f, 148.0f, "%.0f px");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Adjust Asset Card Size (52px - 148px)");
            }
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextColored(EditorTheme::TextMuted, KITE_ICON_ZOOM_IN);
        }
    }

    void ContentBrowserPanel::RenderDirectoryContents(size_t* outFolderCount, size_t* outFileCount, float height) {
        if (outFolderCount) *outFolderCount = 0;
        if (outFileCount) *outFileCount = 0;
        if (!std::filesystem::exists(m_CurrentDirectory)) {
            ImGui::TextColored(EditorTheme::ErrorRed, "Directory not found: %s", PathToUtf8(m_CurrentDirectory).c_str());
            return;
        }

        std::vector<std::filesystem::directory_entry> directories;
        std::vector<std::filesystem::directory_entry> files;

        for (const auto& entry : std::filesystem::directory_iterator(m_CurrentDirectory)) {
            const auto filename = PathToUtf8(entry.path().filename());
            if (!m_ShowHiddenFiles && !filename.empty() && filename[0] == '.') continue;
            if (entry.path().extension() == ".meta") continue;
            if (m_SearchFilter[0] != '\0' && !CaseInsensitiveFindCB(filename, m_SearchFilter)) continue;

            if (entry.is_directory()) directories.push_back(entry);
            else files.push_back(entry);
        }

        std::sort(directories.begin(), directories.end(), [](const auto& a, const auto& b) {
            return PathToUtf8(a.path().filename()) < PathToUtf8(b.path().filename());
        });
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
            return PathToUtf8(a.path().filename()) < PathToUtf8(b.path().filename());
        });

        std::vector<std::filesystem::directory_entry> allEntries;
        allEntries.reserve(directories.size() + files.size());
        allEntries.insert(allEntries.end(), directories.begin(), directories.end());
        allEntries.insert(allEntries.end(), files.begin(), files.end());

        if (outFolderCount) *outFolderCount = directories.size();
        if (outFileCount) *outFileCount = files.size();

        if (allEntries.empty()) {
            if (ImGui::BeginChild("CBGridChild", ImVec2(0.0f, height), false)) {
                ImGui::Spacing();
                ImGui::TextColored(EditorTheme::TextMuted, "  This folder is empty.");
            }
            ImGui::EndChild();
            return;
        }

        const float panelWidth = ImGui::GetContentRegionAvail().x;
        const float cellSize = m_ThumbnailSize + m_Padding;
        int columnCount = static_cast<int>(panelWidth / cellSize);
        if (columnCount < 1) columnCount = 1;

        if (ImGui::BeginChild("CBGridChild", ImVec2(0.0f, height), false)) {
            if (ImGui::BeginTable("CBGridTable", columnCount)) {
                int itemIndex = 0;
                for (const auto& entry : allEntries) {
                    ImGui::TableNextColumn();
                    ImGui::PushID(itemIndex++);

                    const bool isSelected = (m_SelectedEntry == entry.path());
                    bool navigatedToFolder = false;
                    DrawContentBrowserCard(*this, entry, m_ThumbnailSize, isSelected, navigatedToFolder);

                    ImGui::PopID();
                    if (navigatedToFolder) {
                        break;
                    }
                }
                ImGui::EndTable();
            }

            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                    const uint32_t droppedId = *static_cast<const uint32_t*>(payload->Data);
                    if (m_OnPackageEntityCallback) {
                        m_OnPackageEntityCallback(droppedId, m_CurrentDirectory);
                        RefreshThumbnails();
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) {
                m_SelectedEntry.clear();
                if (m_OnSelectAssetCallback) {
                    m_OnSelectAssetCallback({});
                }
            }

            if (ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
                DrawContentBrowserBlankContextMenu(*this);
                ImGui::EndPopup();
            }
        }
        ImGui::EndChild();
    }

} // namespace Kite
