#pragma once
#include <Kite/Types.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/MaterialPreviewEnvironment.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/RHIViewportDescriptor.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/RenderService.hpp>
#include <atomic>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    namespace RHI { class RHITexture; }

    enum class PreviewEnvironmentMode {
        Studio = 0,
        MatchScene = 1
    };

    class AssetPreviewPanel {
    public:
        AssetPreviewPanel();
        ~AssetPreviewPanel();

        void SetAsset(const std::filesystem::path& assetPath);
        const std::filesystem::path& GetCurrentAsset() const { return m_CurrentAssetPath; }
        bool HasAsset() const { return m_HasAsset; }
        bool IsMaterialPreview() const { return m_IsMaterialAsset; }
        bool IsPreviewDirty() const noexcept { return m_PreviewRenderDirty; }
        bool HasValidPreviewFrame() const noexcept { return m_HasValidPreviewFrame; }
        bool IsPrefab() const { return m_IsPrefab; }
        const PrefabDocument& GetPrefabDocument() const { return m_CurrentPrefab; }
        const KiteLoadedPackage& GetPackageData() const { return m_CurrentPackage; }
        const glm::vec3& GetBoundsSize() const { return m_Size; }
        size_t GetTotalVertices() const { return m_TotalVertices; }
        size_t GetTotalTriangles() const { return m_TotalTriangles; }

        void SetSceneContext(Scene* scene, PhysicsScene* physicsScene, const SceneSerializerContext* serializerContext = nullptr);
        void InitRHI(ImGuiLayer* imguiLayer);
        PreviewMeshType GetPreviewMeshType() const { return m_PreviewMeshType; }
        void SetPreviewMeshType(PreviewMeshType type);
        void LoadCustomPreviewMesh(const std::filesystem::path& meshPath);
        float GetSunAzimuth() const { return m_SunAzimuth; }
        void SetSunAzimuth(float deg);
        float GetSunElevation() const { return m_SunElevation; }
        void SetSunElevation(float deg);
        void SetEnvironmentMode(PreviewEnvironmentMode mode);
        PreviewEnvironmentMode GetEnvironmentMode() const { return m_EnvironmentMode; }
        void SetPreviewPreset(MaterialPreviewPreset preset);
        MaterialPreviewPreset GetPreviewPreset() const { return m_LookDevConfig.Preset; }
        void SetTessellationEnabled(bool enabled);
        bool IsTessellationEnabled() const { return m_TessellationOverride.value_or(MaterialPreviewEnvironment::MaterialWantsAutoTessellation(m_ActiveMaterial)); }
        void SetPreviewUVTiling(float tiling);
        void SetGroundPreview(float elevationDeg) {
            SetPreviewMeshType(PreviewMeshType::SubdividedPlane);
            m_ObjectPitch = -90.f;
            m_Pitch = elevationDeg;
            m_GroundDistance = 1.4f;
            m_PendingHistoryReset = true;
        }
        void SetPreviewMapping(const PreviewMapping& mapping) {
            m_LookDevConfig.Mapping = mapping;
            ApplyPreviewMaterialToEntity();
            MarkPreviewDirty();
        }
        float GetPreviewUVTiling() const { return m_LookDevConfig.PreviewUVTiling; }
        const MaterialPreviewLookDevConfig& GetLookDevConfig() const { return m_LookDevConfig; }
        MaterialPreviewTelemetrySummary GetTelemetrySummary() const;
        void SetMatchSceneRenderPolicy(bool enabled);
        bool GetMatchSceneRenderPolicy() const { return m_MatchSceneRenderPolicy; }
        void SetSceneRenderSettings(const SceneRenderSettings& settings);
        const SceneRenderSettings& GetEffectivePreviewRenderSettings() const { return m_LastEffectiveSettings; }
        const std::string& GetEnvironmentFallbackReason() const { return m_EnvironmentFallbackReason; }
        RHIViewportDescriptor* GetRHIViewport() const { return m_RHIViewport.get(); }
        bool RenderHeadlessPreview(uint32_t width, uint32_t height, RHI::RHITexture* colorTarget, RHI::RHITexture* depthTarget, const std::shared_ptr<RHI::RHIViewTargets>& viewTargets);
        Scene* GetPreviewScene() const { return m_PreviewScene.get(); }
        void ShutdownPreview();
        const std::string& GetRenderDiagnostic() const { return m_RenderDiagnostic; }
        const EffectiveRouteReport& GetLastEffectiveRoute() const { return m_LastEffectiveRoute; }
        uint32_t GetLastMaterialIndex() const { return m_LastMaterialIndex; }
        const glm::mat4& GetLastPreviewProjection() const { return m_LastPreviewProjection; }
        bool PreviewMapsPresent() const;
        void EnableDepthVerification() { m_DepthVerification = true; }
        SceneRenderSettings VerificationSettings() const;
        bool IsLastMaterialDecalEligible() const { return m_LastMaterialDecalEligible; }
        const std::string& GetLastMaterialDecalSummary() const { return m_LastMaterialDecalSummary; }
        void UpdateMaterialPreview(const MaterialComponent& mat);
        bool IsLoadingTextures() const noexcept { return m_TexturePreloadPending; }
        void FlushTexturePreload();

        void RenderPreviewViewport();
        void OnImGuiRender(bool* p_open = nullptr);

    private:
        struct PendingTexturePreload {
            uint64_t Generation = 0;
            std::string Signature;
            std::vector<std::future<void>> Jobs;
            std::atomic<size_t> Remaining{0};
        };

        std::string m_RenderDiagnostic;
        EffectiveRouteReport m_LastEffectiveRoute{};
        bool m_LastMaterialDecalEligible = true;
        std::string m_LastMaterialDecalSummary;
        void RefreshMaterialDecalEligibility(const std::filesystem::path& assetPath);
        bool RenderPreviewCore(float width, float height, RHI::RHITexture* colorTarget, RHI::RHITexture* depthTarget, const std::shared_ptr<RHI::RHIViewTargets>& viewTargets);
        void RenderPreview(float width, float height);
        void RebuildPreviewScene();
        void StartMaterialTexturePreload(const MaterialComponent& mat);
        void PollMaterialTexturePreload();
        void ApplyPreviewMaterialToEntity();
        void RetirePendingPreloads(bool waitForCompletion);
        void MarkPreviewDirty() noexcept {
            m_PreviewRenderDirty = true;
            m_CachedTelemetryDirty = true;
        }
        void SyncMatchedSceneLighting();
        void ClearMatchedSceneLighting();
        SceneRenderSettings BuildEffectivePreviewSettings(bool isMaterial, bool wantsSSS) const;
        glm::quat GetPreviewRotation() const;
        float GetPreviewScale() const;
        glm::mat4 GetPreviewTransform() const;
        void DrawPedestalGrid(const glm::mat4& viewProj, float radius);
        void SpawnCurrentAssetIntoScene();

    private:
        std::filesystem::path m_CurrentAssetPath;
        KiteLoadedPackage m_CurrentPackage;
        bool m_IsMaterialAsset = false;
        bool m_IsPrefab = false;
        PrefabDocument m_CurrentPrefab;
        bool m_HasAsset = false;

        // Viewport & Rendering
        std::unique_ptr<RHIViewportDescriptor> m_RHIViewport;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiTextureRegistrar m_TextureRegistrar;
        GuiDeferredReleaser m_DeferredRelease;
        u32 m_ViewportWidth = 380;
        u32 m_ViewportHeight = 320;

        // Fixed camera framing; mouse gestures transform the preview object.
        float m_Pitch = 22.0f;
        float m_Yaw = 40.0f;
        float m_Zoom = 1.0f;
        glm::vec3 m_PanOffset{ 0.0f };

        // Interaction States
        bool m_TurntableActive = false;
        float m_TurntableSpeed = 1.0f;
        bool m_WireframeMode = false;
        bool m_ShowPedestal = true;
        PreviewMeshType m_PreviewMeshType = PreviewMeshType::Sphere;
        bool m_IsViewportHovered = false;
        float m_SunAzimuth = 38.0f;
        float m_SunElevation = 32.0f;
        PreviewEnvironmentMode m_EnvironmentMode = PreviewEnvironmentMode::Studio;
        MaterialPreviewLookDevConfig m_LookDevConfig{};
        std::optional<bool> m_TessellationOverride;
        uint32_t m_LastMicroTriangles = 0u;
        uint32_t m_LastMaterialIndex = UINT32_MAX;
        mutable bool m_CachedTelemetryDirty = true;
        mutable std::string m_CachedTelemetryText;
        bool m_DepthVerification = false;
        glm::mat4 m_LastPreviewProjection{1.0f};
        bool m_MatchSceneRenderPolicy = false;
        bool m_HasSceneRenderSettings = false;
        SceneRenderSettings m_SceneRenderSettings{};
        SceneRenderSettings m_LastEffectiveSettings{};
        bool m_PendingHistoryReset = false;
        bool m_PreviewRenderDirty = true;
        bool m_HasValidPreviewFrame = false;
        uint64_t m_LastPreviewDeviceEpoch = 0;
        std::string m_EnvironmentFallbackReason;
        std::vector<Entity> m_MatchedEnvEntities;
        bool m_HasMatchedSceneLights = false;
        std::filesystem::path m_CustomMeshPath;

        // Cached Bounds
        glm::vec3 m_Center{ 0.0f };
        glm::vec3 m_Size{ 1.0f };
        float m_MaxDim = 1.0f;
        float m_GroundDistance = 0.f;
        size_t m_TotalVertices = 0;
        size_t m_TotalTriangles = 0;

        // Scene linkage for spawning
        Scene* m_Scene = nullptr;
        PhysicsScene* m_PhysicsScene = nullptr;
        const SceneSerializerContext* m_SerializerContext = nullptr;

        // Multi-Backend Scene & Lighting Preview
        std::shared_ptr<Scene> m_PreviewScene;
        Entity m_PreviewEntity;
        Entity m_PreviewLight;
        Entity m_PreviewFillLight;
        Entity m_PreviewSky;
        float m_ObjectYaw = 0.0f;
        float m_ObjectPitch = 0.0f;
        MaterialComponent m_ActiveMaterial;
        bool m_SceneNeedsRebuild = true;
        bool m_TexturePreloadPending = false;
        uint64_t m_TexturePreloadGeneration = 0;
        std::string m_PreloadedTextureSignature;
        std::shared_ptr<PendingTexturePreload> m_PendingPreload;
        std::vector<std::shared_ptr<PendingTexturePreload>> m_RetiredPreloads;

        // Studio Light controls (Godot parity)
        bool m_EnableKeyLight = true;
        bool m_EnableSecondaryLight = true;
        void UpdatePreviewLighting();
    };

}
