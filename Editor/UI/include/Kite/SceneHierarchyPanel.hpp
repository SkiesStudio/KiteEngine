#pragma once
#include <Kite/Types.hpp>
#include <Kite/GuiTextureLease.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/CustomShaderPicker.hpp>
#include <Kite/MaterialInspectorControls.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/FileSystem.hpp>
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace Kite {

    class AssetPreviewPanel;
    class AudioSource;
    class UINode;
    class ImGuiLayer;
    struct UICanvasComponent;
    namespace RHI { class RHITexture; }

    enum class InspectorMode {
        Entity = 0,
        Asset = 1
    };

    class SceneHierarchyPanel {
    public:
        SceneHierarchyPanel() = default;
        SceneHierarchyPanel(Scene* scene, PhysicsScene* physicsScene = nullptr);
        ~SceneHierarchyPanel();
        void SetImGuiLayer(ImGuiLayer* layer);

        void SetContext(Scene* scene, PhysicsScene* physicsScene = nullptr);
        void SetLayerNames(const std::array<std::string, 32>& layerNames) { m_LayerNames = layerNames; }

        void SetAssetPreviewPanel(AssetPreviewPanel* panel) { m_AssetPreviewPanel = panel; }
        void SetActiveRenderSettings(const SceneRenderSettings& settings) {
            m_ActiveRenderSettings = settings;
            m_HasActiveRenderSettings = true;
        }

        void OnImGuiRender(bool* p_hierarchyOpen = nullptr, bool* p_propertiesOpen = nullptr);

        Entity GetSelectedEntity() const { return m_SelectedEntity; }
        void SetSelectedEntity(Entity entity);

        void SetSelectedAsset(const std::filesystem::path& assetPath);
        const std::filesystem::path& GetSelectedAsset() const { return m_SelectedAsset; }
        void ClearSelectedAsset();

        InspectorMode GetInspectorMode() const { return m_InspectorMode; }
        void SetInspectorMode(InspectorMode mode) { m_InspectorMode = mode; }

        void SetSpawnAssetCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnSpawnAssetCallback = callback; }
        void SetOpenPrefabStudioCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenPrefabStudioCallback = callback; }
        void SetOpenUICanvasDesignerCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenUICanvasDesignerCallback = callback; }
        void SetOpenVFXEditorCallback(std::function<void(Entity)> callback) { m_OnOpenVFXEditorCallback = callback; }
        void SetOpenVFXAssetCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenVFXAssetCallback = std::move(callback); }
        void SetOpenHLSLStudioCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenHLSLStudioCallback = callback; }
        void SetOpenMaterialGraphCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenMaterialGraphCallback = callback; }
        void SetOpenMaterialInstanceCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenMaterialInstanceCallback = std::move(callback); }
        void SetOpenFlatMaterialInStudioCallback(std::function<void(const std::filesystem::path&, const MaterialComponent*)> callback) {
            m_OnOpenFlatMaterialInStudioCallback = std::move(callback);
        }
        void SetOpenAnimationStudioCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnOpenAnimationStudioCallback = std::move(callback);
        }
        void SetCustomComponentDrawer(std::function<void(Entity)> callback) { m_CustomComponentDrawer = callback; }
        void SetCustomAddComponentDrawer(std::function<void(Entity)> callback) { m_CustomAddComponentDrawer = callback; }
        void SetCustomCreateEntityDrawer(std::function<void()> callback) { m_CustomCreateEntityDrawer = std::move(callback); }
        void SetCameraPilotCallbacks(std::function<bool(Entity)> isPiloting, std::function<void(Entity)> togglePilot) {
            m_IsPilotingCameraCallback = std::move(isPiloting);
            m_TogglePilotCameraCallback = std::move(togglePilot);
        }
        void SetSceneTransactionCallbacks(
            std::function<void(const std::string& label, const std::string& coalesceKey, Entity targetEntity)> beginFn,
            std::function<void(bool allowCoalesce)> commitFn,
            std::function<void()> cancelFn = {}) {
            m_OnBeginSceneTransaction = std::move(beginFn);
            m_OnCommitSceneTransaction = std::move(commitFn);
            m_OnCancelSceneTransaction = std::move(cancelFn);
        }

        void StopAudioPreview();

        Entity CreatePrimitive(int primitiveType, const glm::vec3& position = glm::vec3(0.0f, 2.0f, 0.0f), bool isDynamic = false);
        Entity CreateDecalVolume(const glm::vec3& position = glm::vec3(0.0f, 1.0f, 0.0f), Entity parent = {});
        void DrawCreateMenu();

        static bool ValidateDecalMaterialDiagnostic(const DecalVolumeComponent& decal,
                                                   std::string* outMessage = nullptr,
                                                   std::string* outCode = nullptr,
                                                   DecalMaterialEligibility* outEligibility = nullptr);

        static void SyncDirectionalLightTransformFromAngles(Entity entity);
        static void SyncDirectionalLightAnglesFromTransform(Entity entity);

        static void DrawVec3Control(const std::string& label, glm::vec3& values, float resetValue = 0.0f, float columnWidth = 100.0f, float speed = 0.1f);
        static bool SaveMaterialAsset(const std::filesystem::path& path, const MaterialComponent& mat);
        static bool LoadMaterialAsset(const std::filesystem::path& path, MaterialComponent& mat);
        static bool ApplyMaterialAssetToComponent(const std::filesystem::path& path, MaterialComponent& mat, std::string* outError = nullptr);

    private:
        friend struct InspectorAccess;
        void RenderInspectorWindow(bool* p_propertiesOpen);
        void DrawEntityNode(Entity entity);
        void DrawComponents(Entity entity);
        void DrawAddComponentPopup(Entity entity);
        void DrawAssetProperties(const std::filesystem::path& path);
        void DrawMaterialAssetProperties(const std::filesystem::path& path);

    private:
        Scene* m_Scene = nullptr;
        PhysicsScene* m_PhysicsScene = nullptr;
        Entity m_SelectedEntity{};
        std::filesystem::path m_SelectedAsset;
        InspectorMode m_InspectorMode = InspectorMode::Entity;
        AssetPreviewPanel* m_AssetPreviewPanel = nullptr;
        std::vector<Entity> m_EntitiesToDestroy;

        std::filesystem::path m_LoadedMaterialPath;
        MaterialAssetFormat m_LoadedMaterialFormat = MaterialAssetFormat::Unknown;
        MaterialComponent m_ActiveMaterialAsset;
        MaterialGraphDocument m_ActiveMaterialGraphAsset;
        MaterialInstanceDocument m_ActiveMaterialInstanceAsset;
        ResolvedMaterialInstance m_ActiveResolvedMaterialInstance;
        std::string m_MaterialGraphError;
        bool m_MaterialAssetLoaded = false;
        struct CachedGraphAssetView {
            std::string CanonicalPath;
            FileSystem::FileStatResult Stat;
            MaterialGraphDocument Document;
            bool Loaded = false;
            std::string Error;
        };
        CachedGraphAssetView m_EntityGraphCache;
        struct CachedSelectedAssetMetadata {
            std::filesystem::path Path;
            FileSystem::FileStatResult Stat{};
            bool HasStat = false;
            std::string Filename;
            std::string ExtLower;
            std::string RelativePath;
            std::string SizeStr;
            AssetKind DslKind = AssetKind::Unknown;
            bool IsMaterialGraph = false;
            uint64_t LastCheckFrame = 0;
            uint64_t LastSourceGeneration = 0;
        };
        CachedSelectedAssetMetadata m_CachedAssetMetadata;
        CustomShaderPicker m_CustomShaderPicker;
        MaterialInspectorControls m_MaterialInspectorControls;

        std::shared_ptr<AudioSource> m_EditorPreviewAudioSource;
        std::string m_EditorPreviewPath;

        void LoadTexturePreview(const std::filesystem::path& path);
        void ClearTexturePreview();

        ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiTextureRegistrar m_TextureRegistrar;
        GuiDeferredReleaser m_DeferredRelease;
        GuiTextureLease m_TexturePreviewLease;
        std::filesystem::path m_LoadedTexturePath;
        uint32_t m_LoadedTextureWidth = 0;
        uint32_t m_LoadedTextureHeight = 0;
        uint32_t m_LoadedTextureChannels = 0;
        uint64_t m_TexturePreviewImGuiID = 0;
        std::shared_ptr<RHI::RHITexture> m_RHITexturePreview;

        char m_SearchFilter[64] = "";
        char m_ComponentSearchFilter[64] = "";

        std::function<void(const std::filesystem::path&)> m_OnSpawnAssetCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenPrefabStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenUICanvasDesignerCallback;
        std::function<void(Entity)> m_OnOpenVFXEditorCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenVFXAssetCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenHLSLStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenMaterialGraphCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenMaterialInstanceCallback;
        std::function<void(const std::filesystem::path&, const MaterialComponent*)> m_OnOpenFlatMaterialInStudioCallback;
        std::function<void(const std::filesystem::path&)> m_OnOpenAnimationStudioCallback;
        std::function<void(Entity)> m_CustomComponentDrawer;
        std::function<void(Entity)> m_CustomAddComponentDrawer;
        std::function<void()> m_CustomCreateEntityDrawer;
        std::function<bool(Entity)> m_IsPilotingCameraCallback;
        std::function<void(Entity)> m_TogglePilotCameraCallback;
        std::function<void(const std::string& label, const std::string& coalesceKey, Entity targetEntity)> m_OnBeginSceneTransaction;
        std::function<void(bool allowCoalesce)> m_OnCommitSceneTransaction;
        std::function<void()> m_OnCancelSceneTransaction;
        bool m_InspectorWidgetTxOpen = false;
        UUID m_InspectorWidgetEntityUUID{ 0 };

        SceneRenderSettings m_ActiveRenderSettings;
        bool m_HasActiveRenderSettings = false;
        std::array<std::string, 32> m_LayerNames = []() {
            std::array<std::string, 32> names{};
            names[0] = "Default";
            for (size_t i = 1; i < 32; ++i) names[i] = "Layer " + std::to_string(i);
            return names;
        }();
    };

}
