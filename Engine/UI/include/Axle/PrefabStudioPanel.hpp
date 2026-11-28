#pragma once

#include <Axle/Types.hpp>
#include <Axle/PrefabComposer.hpp>
#include <Axle/PrefabSerializer.hpp>
#include <Axle/Framebuffer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/RHIViewportDescriptor.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Axle {

    class PrefabStudioPanel {
    public:
        PrefabStudioPanel();
        ~PrefabStudioPanel() = default;

        bool SetPrefab(const std::filesystem::path& filepath);
        const std::filesystem::path& GetCurrentAsset() const { return m_CurrentAssetPath; }
        void RelocateCleanDocument(const std::filesystem::path& path);

        void SetSceneContext(Scene* scene, PhysicsScene* physicsScene, const SceneSerializerContext* serializerContext);
        void SetOpenPrefabCallback(std::function<void(const std::filesystem::path&)> callback) { m_OnOpenPrefabCallback = std::move(callback); }
        void SetComponentDrawers(std::function<bool(Entity)> draw, std::function<bool(Entity)> add) {
            m_ComponentDrawer = std::move(draw);
            m_AddComponentDrawer = std::move(add);
        }

        void OnImGuiRender(bool* p_open = nullptr);

        bool IsOpen() const { return m_IsOpen; }
        void SetOpen(bool open) { m_IsOpen = open; }

        Scene* GetPreviewScene() const { return m_PreviewScene.get(); }
        const PrefabDocument& GetPrefabDocument() const { return m_PrefabData; }
        const ComposedPrefabResult& GetComposedResult() const { return m_ComposedResult; }
        const ComposedPrefabResult& GetParentBaseResult() const { return m_ParentBaseResult; }
        bool IsEditingVariant() const { return m_HasPrefab && m_PrefabData.IsVariant(); }

        void SyncPreviewScene();
        bool IsDirty() const { return m_IsDirty; }
        bool SaveDocument();
        void DiscardChanges();
        void ShutdownPreview();

        // Studio authoring operations (shared between ImGui controls and headless tests)
        bool CreateNewPrefab(const std::filesystem::path& outputPath, const std::string& prefabName, std::string* outError = nullptr);
        bool CreateVariantFromCurrent(const std::filesystem::path& outputPath, const std::string& variantName, std::string* outError = nullptr);
        UUID AddChildNode(UUID parentNodeUUID, const std::string& tag = "");
        bool DeleteNode(UUID nodeUUID);
        bool AttachNestedPrefabMount(UUID parentNodeUUID,
                                     const std::filesystem::path& nestedPrefabPath,
                                     const std::string& mountTag = "",
                                     std::string* outError = nullptr);
        bool RevertPropertyOverride(UUID targetNodeUUID, std::string_view componentName, std::string_view propertyPath);
        bool RevertComponentOverride(UUID targetNodeUUID, std::string_view componentName);
        bool RevertAllVariantOverrides();
        bool ClearUnresolvedOverride(size_t index);
        bool ClearAllUnresolvedOverrides();

        void SelectNode(UUID nodeUUID);
        UUID GetSelectedNodeUUID() const { return UUID(m_SelectedNodeUUID); }

        void InitRHI(ImGuiLayer* layer);
        RHIViewportDescriptor* GetRHIViewport() { return &m_RHIViewport; }
        const std::shared_ptr<Framebuffer>& GetGLFramebuffer() const { return m_Framebuffer; }
        void RenderPreviewViewport(float width, float height) { RenderPreview(width, height); }

    private:
        void RenderPreview(float width, float height);
        void DrawNodeHierarchy(PrefabNode& node, std::uint64_t& selectedId, PrefabNode*& selectedNode);
        void DrawNodeInspector(PrefabNode* node);
        void DrawVariantOverridesInspector(const PrefabNode* node);
        bool SavePrefab();
        bool CapturePreviewData();
        bool RefreshComposition(bool refreshParentBase = true);
        void InstantiateIntoScene();
        std::filesystem::path ResolveImmediateBasePath() const;

    private:
        std::filesystem::path m_CurrentAssetPath;
        PrefabDocument m_PrefabData;
        ComposedPrefabResult m_ComposedResult;
        ComposedPrefabResult m_ParentBaseResult;
        bool m_HasPrefab = false;
        bool m_IsOpen = false;
        bool m_IsDirty = false;

        std::uint64_t m_SelectedNodeUUID = 0;
        PrefabNode* m_SelectedNode = nullptr;
        std::unordered_map<std::uint64_t, uint32_t> m_NodeUUIDToEntityID;

        Scene* m_Scene = nullptr;
        PhysicsScene* m_PhysicsScene = nullptr;
        const SceneSerializerContext* m_SerializerContext = nullptr;

        std::unique_ptr<Scene> m_PreviewScene;

        RHIViewportDescriptor m_RHIViewport;
        ImGuiLayer* m_ImGuiLayer = nullptr;
        GuiDeferredReleaser m_DeferredRelease;
        std::shared_ptr<Framebuffer> m_Framebuffer;
        u32 m_ViewportWidth = 480;
        u32 m_ViewportHeight = 360;

        float m_Pitch = 22.0f;
        float m_Yaw = 40.0f;
        float m_Zoom = 1.0f;
        glm::vec3 m_PanOffset{ 0.0f };

        bool m_TurntableActive = false;
        float m_TurntableSpeed = 1.0f;
        bool m_WireframeMode = false;
        bool m_ShowPedestal = true;
        bool m_ShowCollisionWireframes = true;
        bool m_IsViewportHovered = false;

        std::string m_StatusMessage;
        float m_StatusTimer = 0.0f;
        std::string m_DiagnosticMessage;
        std::function<bool(Entity)> m_ComponentDrawer;
        std::function<bool(Entity)> m_AddComponentDrawer;
        std::function<void(const std::filesystem::path&)> m_OnOpenPrefabCallback;
    };

} // namespace Axle
