#pragma once
#include <Kite/Types.hpp>
#include <filesystem>
#include <string>
#include <functional>

namespace Kite {

    class ImGuiLayer;
    class AssetThumbnailManager;
    class AssetPreviewPanel;

    class ContentBrowserPanel {
    public:
        ContentBrowserPanel();
        ContentBrowserPanel(const std::filesystem::path& rootPath);
        ~ContentBrowserPanel();

        void SetRootPath(const std::filesystem::path& rootPath);
        void SetScriptsDirectory(const std::filesystem::path& scriptsDir) { m_ScriptsDirectory = scriptsDir; }
        const std::filesystem::path& GetScriptsDirectory() const { return m_ScriptsDirectory; }
        const std::filesystem::path& GetCurrentPath() const { return m_CurrentDirectory; }
        bool IsWindowHovered() const { return m_IsHovered; }

        void SetAssetPreviewPanel(AssetPreviewPanel* previewPanel) { m_AssetPreviewPanel = previewPanel; }
        void SetCompileAssetsCallback(std::function<void()> callback) { m_OnCompileAssetsCallback = callback; }
        void SetOpenSceneCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenSceneCallback = callback; }
        void SetOpenProjectCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenProjectCallback = callback; }
        void SetOpenPrefabStudioCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenPrefabStudioCallback = callback; }
        void SetInstantiatePrefabCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnInstantiatePrefabCallback = callback; }
        void SetSelectAssetCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnSelectAssetCallback = callback; }
        void SetPackageEntityCallback(std::function<void(uint32_t, const std::filesystem::path&)> callback) { m_OnPackageEntityCallback = callback; }
        void RefreshThumbnails();
        void SetStatusNotification(const std::string& message, float duration = 4.0f);

        // Asset Creation API (Right-Click Menu & Programmatic Creation)
        static std::filesystem::path CreateNewFolder(const std::filesystem::path& parentDir, const std::string& baseName = "New_Folder");
        static std::filesystem::path CreateNewScene(const std::filesystem::path& parentDir, const std::string& baseName = "New_Scene");
        static std::filesystem::path CreateNewMaterial(const std::filesystem::path& parentDir, const std::string& baseName = "New_Material");
        static std::filesystem::path CreateNewMaterialGraph(const std::filesystem::path& parentDir, const std::string& baseName = "New_MaterialGraph");
        static std::filesystem::path CreateNewMaterialInstance(const std::filesystem::path& parentDir, const std::string& parentMaterialPath = "", const std::string& baseName = "New_MaterialInstance");
        static std::filesystem::path CreateNewTexture(const std::filesystem::path& parentDir, const std::string& baseName = "New_Texture");
        static std::filesystem::path CreateNewVFXAsset(const std::filesystem::path& parentDir, const std::string& baseName = "New_ParticleEmitter");
        static std::filesystem::path CreateNewCanvas(const std::filesystem::path& parentDir, const std::string& baseName = "New_Canvas");
        static std::filesystem::path CreateNewMesh(const std::filesystem::path& parentDir, const std::string& baseName = "New_Mesh");
        static std::filesystem::path CreateNewScript(const std::filesystem::path& parentDir, const std::string& baseName = "NewScript");
        static std::pair<std::filesystem::path, std::filesystem::path> CreateNewClass(const std::filesystem::path& parentDir, const std::string& baseName = "NewClass");
        static std::filesystem::path CreateNewPhysicsMaterial(const std::filesystem::path& parentDir, const std::string& baseName = "New_PhysicsMaterial");
        static std::filesystem::path CreateNewTerrain(const std::filesystem::path& parentDir, const std::string& baseName = "New_Terrain");
        static std::filesystem::path CreateNewHLSLShader(const std::filesystem::path& parentDir, const std::string& baseName = "New_CustomShader");
        static std::filesystem::path CreateNewAnimationClip(const std::filesystem::path& parentDir, const std::string& baseName = "New_AnimationClip");
        static std::filesystem::path CreateNewAnimatorController(const std::filesystem::path& parentDir, const std::string& baseName = "New_AnimatorController");
        static std::filesystem::path CreateNewRetargetProfile(const std::filesystem::path& parentDir, const std::string& baseName = "New_RetargetProfile");

        void OnImGuiRender(bool* p_open = nullptr);
        void SetImGuiLayer(ImGuiLayer* layer);

    private:
        friend struct ContentBrowserAccess;
        void RenderTopBar();
        void RenderBreadcrumb();
        void RenderFolderTree(float height);
        void DrawFolderTreeNode(const std::filesystem::path& dirPath);
        void RenderDirectoryContents(size_t* outFolderCount = nullptr, size_t* outFileCount = nullptr, float height = 0.0f);
        void RenderStatusBar(size_t folderCount, size_t fileCount);

    private:
        std::filesystem::path m_RootDirectory;
        std::filesystem::path m_ScriptsDirectory;
        std::filesystem::path m_CurrentDirectory;
        std::filesystem::path m_SelectedEntry;

        char m_SearchFilter[64] = "";
        float m_Padding = 14.0f;
        float m_ThumbnailSize = 88.0f;
        bool m_ShowHiddenFiles = false;
        bool m_ShowFolderTree = true;
        bool m_IsHovered = false;

        std::string m_StatusNotificationMessage;
        float m_StatusNotificationTimer = 0.0f;

        ImGuiLayer* m_ImGuiLayer = nullptr;
        std::unique_ptr<AssetThumbnailManager> m_ThumbnailManager;
        AssetPreviewPanel* m_AssetPreviewPanel = nullptr;
        std::function<void()> m_OnCompileAssetsCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenSceneCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenProjectCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenPrefabStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnInstantiatePrefabCallback;
        std::function<void(const std::filesystem::path&)> m_OnSelectAssetCallback;
        std::function<void(uint32_t, const std::filesystem::path&)> m_OnPackageEntityCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenUICanvasCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenHLSLStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenVFXCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenMaterialGraphCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenMaterialInstanceCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenFlatMaterialInStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnConvertFlatMaterialToInstanceCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenAnimationStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnImportModelCallback;
        std::function<void(const std::filesystem::path&)> m_OnImportMaterialPackCallback;
        std::function<void(const std::filesystem::path&)> m_OnImportAnimationCallback;
        std::function<void(const std::filesystem::path&)> m_OnImportMediaCallback;
    public:
        bool OpenAssetPath(const std::filesystem::path& path);
        void SetOpenUICanvasCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenUICanvasCallback = callback; }
        void SetOpenHLSLStudioCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenHLSLStudioCallback = callback; }
        void SetOpenVFXCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenVFXCallback = callback; }
        void SetOpenMaterialGraphCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenMaterialGraphCallback = callback; }
        void SetOpenMaterialInstanceCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenMaterialInstanceCallback = callback; }
        void SetOpenFlatMaterialInStudioCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenFlatMaterialInStudioCallback = callback; }
        void SetConvertFlatMaterialToInstanceCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnConvertFlatMaterialToInstanceCallback = callback; }
        void SetOpenAnimationStudioCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenAnimationStudioCallback = callback; }
        void SetImportModelCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnImportModelCallback = callback; }
        void SetImportMaterialPackCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnImportMaterialPackCallback = callback; }
        void SetImportAnimationCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnImportAnimationCallback = callback; }
        void SetImportMediaCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnImportMediaCallback = callback; }
    };

}
