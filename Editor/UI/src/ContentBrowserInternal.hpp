#pragma once

#include <Kite/ContentBrowserPanel.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <imgui.h>
#include <filesystem>
#include <string>

namespace Kite {

    enum class CBAssetKind {
        Folder,
        Assembly,
        Model3D,
        Texture,
        Shader,
        Scene,
        Project,
        Material,
        PhysicsMaterial,
        Script,
        Audio,
        Document,
        Other
    };

    struct AssetVisualMeta {
        CBAssetKind Kind = CBAssetKind::Other;
        EditorIconId IconId = EditorIconId::Entity;
        const char* TypeLabel = "File";
        const char* Tag = "FILE";
        ImU32 AccentColor = IM_COL32(140, 150, 165, 255);
    };

    struct ContentBrowserAccess {
        static const std::filesystem::path& RootDir(const ContentBrowserPanel& p) { return p.m_RootDirectory; }
        static const std::filesystem::path& ScriptsDir(const ContentBrowserPanel& p) { return p.m_ScriptsDirectory; }
        static std::filesystem::path& CurrentDir(ContentBrowserPanel& p) { return p.m_CurrentDirectory; }
        static std::filesystem::path& SelectedEntry(ContentBrowserPanel& p) { return p.m_SelectedEntry; }
        static AssetThumbnailManager* ThumbManager(ContentBrowserPanel& p) { return p.m_ThumbnailManager.get(); }
        static ImGuiLayer* GuiLayer(ContentBrowserPanel& p) { return p.m_ImGuiLayer; }
        static void SetGuiLayerPtr(ContentBrowserPanel& p, ImGuiLayer* layer) { p.m_ImGuiLayer = layer; }
        static AssetPreviewPanel* PreviewPanel(ContentBrowserPanel& p) { return p.m_AssetPreviewPanel; }

        static auto& OnOpenScene(ContentBrowserPanel& p) { return p.m_OnOpenSceneCallback; }
        static auto& OnOpenProject(ContentBrowserPanel& p) { return p.m_OnOpenProjectCallback; }
        static auto& OnOpenPrefabStudio(ContentBrowserPanel& p) { return p.m_OnOpenPrefabStudioCallback; }
        static auto& OnInstantiatePrefab(ContentBrowserPanel& p) { return p.m_OnInstantiatePrefabCallback; }
        static auto& OnSelectAsset(ContentBrowserPanel& p) { return p.m_OnSelectAssetCallback; }
        static auto& OnOpenUICanvas(ContentBrowserPanel& p) { return p.m_OnOpenUICanvasCallback; }
        static auto& OnOpenHLSLStudio(ContentBrowserPanel& p) { return p.m_OnOpenHLSLStudioCallback; }
        static auto& OnOpenVFX(ContentBrowserPanel& p) { return p.m_OnOpenVFXCallback; }
        static auto& OnOpenMaterialGraph(ContentBrowserPanel& p) { return p.m_OnOpenMaterialGraphCallback; }
        static auto& OnOpenMaterialInstance(ContentBrowserPanel& p) { return p.m_OnOpenMaterialInstanceCallback; }
        static auto& OnOpenFlatMaterialInStudio(ContentBrowserPanel& p) { return p.m_OnOpenFlatMaterialInStudioCallback; }
        static auto& OnConvertFlatMaterialToInstance(ContentBrowserPanel& p) { return p.m_OnConvertFlatMaterialToInstanceCallback; }
        static auto& OnOpenAnimationStudio(ContentBrowserPanel& p) { return p.m_OnOpenAnimationStudioCallback; }
        static auto& OnImportModel(ContentBrowserPanel& p) { return p.m_OnImportModelCallback; }
        static auto& OnImportMaterialPack(ContentBrowserPanel& p) { return p.m_OnImportMaterialPackCallback; }
        static auto& OnImportAnimation(ContentBrowserPanel& p) { return p.m_OnImportAnimationCallback; }
        static auto& OnImportMedia(ContentBrowserPanel& p) { return p.m_OnImportMediaCallback; }
    };

    bool CaseInsensitiveFindCB(const std::string& str, const std::string& query);
    AssetVisualMeta GetAssetVisualMeta(const std::filesystem::directory_entry& entry);

    void DrawContentBrowserCard(ContentBrowserPanel& panel,
                                const std::filesystem::directory_entry& entry,
                                float thumbnailSize,
                                bool isSelected,
                                bool& outNavigatedToFolder);

    void DrawContentBrowserCreateMenuItems(ContentBrowserPanel& panel,
                                           bool includeFolder,
                                           bool notifySelection,
                                           bool refreshOnCreate);

    void DrawContentBrowserAssetContextMenu(ContentBrowserPanel& panel,
                                            const std::filesystem::path& path,
                                            const std::string& filenameStr,
                                            bool isDir);

    void DrawContentBrowserBlankContextMenu(ContentBrowserPanel& panel);

} // namespace Kite
