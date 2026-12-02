#pragma once
#include <Kite/RenderWorld.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderer.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderRollout.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace Kite {

    struct MaterialGraphDocument;
    struct MaterialGraphReadyGeneration;
    struct VFXReadyGeneration;

    enum class RenderServiceState {
        Stopped,
        Starting,
        Running,
        SurfaceRebuildRequired,
        DeviceLost,
        Draining,
        Failed
    };

    struct RenderStateSnapshot {
        RenderServiceState State = RenderServiceState::Stopped;
        uint64_t StateEpoch = 0;
    };

    struct RenderOwnershipReport {
        RenderServiceState State = RenderServiceState::Stopped;
        uint64_t StateEpoch = 0;
        bool OwnerBound = false;
        bool IsOwnerThread = false;
        bool NativeReady = false;
        bool ContextReady = false;
        bool RHIIsOwnerThread = false;
        bool OwnershipAligned = false;
        RHI::RHIStateSnapshot RHIState{};
        RHI::RHIType Backend = RHI::RHIType::None;
        RHI::RHIDeviceCapabilities DeviceCapabilities{};
        std::string OwnerDiagnostic;
    };

    // Central rendering coordinator.
    // Orchestrates views, handles renderer selection (modern RHI vs OpenGL compatibility),
    // and returns structured RenderResult.
    class RenderService {
    public:
        static RenderService& Get();

        RenderService();
        ~RenderService();

        RenderService(const RenderService&) = delete;
        RenderService& operator=(const RenderService&) = delete;

        bool Init();
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }
        RenderServiceState GetState() const;
        RenderStateSnapshot GetStateSnapshot() const;
        uint64_t GetStateEpoch() const;
        bool IsOwnerThread() const;
        bool RequireOwner(std::string_view operation) const;
        RenderOwnershipReport GetOwnershipReport() const;
        bool ConfigureProductArguments(int argc, char* const* argv, std::string& error);
        RenderProductRollout GetProductRollout() const;

        // Primary rendering entry points
        RenderResult RenderView(const RenderWorld& world, const ViewRequest& request);
        RenderResult RenderView(Scene& scene, const ViewRequest& request);
        RenderResult RenderView(Scene& scene, const ViewRequest& request,
                                const std::shared_ptr<const MaterialGraphReadyGeneration>& studioPreviewGeneration);
        void PublishMaterialGraph(const std::filesystem::path& assetPath, const MaterialGraphDocument& document);
        void ClearPublishedMaterialGraph(const std::filesystem::path& assetPath);

        const RHI::RHIPipelineLayout* GetVFXSimulationPipelineLayout() const;
        void RegisterVFXCustomGeneration(uint64_t customKey, std::shared_ptr<const VFXReadyGeneration> generation);
        void UnregisterVFXCustomGeneration(uint64_t customKey);

        // Product-facing viewport and interaction seams. Applications do not
        // reach through to a concrete backend renderer for these operations.
        void SetViewportSize(uint32_t width, uint32_t height);
        uint32_t GetPhysicsDebugLineCount() const;
        bool CanPickEntity() const;
        uint32_t PickEntity(const RenderWorld& world, const PerspectiveCamera& camera,
                            uint32_t width, uint32_t height, uint32_t x, uint32_t y) const;
        uint32_t PickEntity(const std::shared_ptr<Scene>& scene, const PerspectiveCamera& camera,
                            uint32_t width, uint32_t height, uint32_t x, uint32_t y) const;
        void SetUseIBL(bool enabled);
        std::optional<PlanarReflectionCaptureStatus> GetPlanarReflectionStatus(uint64_t entityID, UUID stableUUID = 0) const;
        PlanarReflectionCacheStats GetPlanarReflectionCacheStats() const;
        void RequestPlanarReflectionCapture(uint64_t entityID, UUID stableUUID = 0);
        void InvalidatePlanarReflection(uint64_t entityID, UUID stableUUID = 0, const std::string& reason = "manual_invalidation");
        std::optional<DynamicReflectionProbeStatus> GetDynamicReflectionProbeStatus(uint64_t entityID, UUID stableUUID = 0) const;
        DynamicReflectionCaptureCacheStats GetDynamicReflectionCaptureCacheStats() const;
        OctahedralPrefilterStats GetOctahedralPrefilterStats() const;
        void RequestDynamicReflectionCapture(uint64_t entityID, UUID stableUUID = 0);
        void InvalidateDynamicReflectionProbe(uint64_t entityID, UUID stableUUID = 0, const std::string& reason = "manual_invalidation");

        // Capabilities and honest diagnostics
        RendererCapabilities GetActiveCapabilities() const;
        RenderFrameDiagnostics GetLastFrameDiagnostics() const;
        const RenderResult& GetLastRenderResult() const { return m_LastRenderResult; }
        const RenderQualityBudgetReport& GetLastBudgetReport() const { return m_LastBudgetReport; }

        RHI::RHITexture* GetDefaultMainColorTarget() const;

    private:
        RenderResult RenderViewInternal(const RenderWorld* borrowedWorld, RenderWorld* ownedWorld, const ViewRequest& request,
                                        const std::shared_ptr<const void>& materialGraphOverride = {});
        struct ResolvedGLMaterialEntry {
            std::shared_ptr<const Material> Resolved;
        };
        static uint64_t PackState(RenderServiceState state, uint64_t epoch);
        static RenderStateSnapshot UnpackState(uint64_t packed);
        void SetState(RenderServiceState state);
        std::atomic<bool> m_Initialized{false};
        mutable std::atomic<uint64_t> m_StateSnapshot{0};
        uint64_t m_Epoch = 0;
        void* m_GLContext = nullptr;
        mutable std::mutex m_OwnerMutex;
        std::thread::id m_Owner;
        RenderProductRollout m_ProductRollout = EvaluateRenderProductRollout({});
        std::shared_ptr<int> m_Lifetime = std::make_shared<int>(0);
        std::unordered_map<std::string, std::shared_ptr<VertexArray>> m_GLMeshes;
        std::unordered_map<uint64_t, ResolvedGLMaterialEntry> m_ResolvedGLMaterials;
        std::unordered_map<std::string, std::shared_ptr<RHI::RHIMesh>> m_NativeSourceMeshes;
        std::unique_ptr<RHISceneRenderer> m_RHIRenderer;
        std::unique_ptr<SceneRenderer> m_GLRenderer;
        std::shared_ptr<RHI::RHIViewTargets> m_DefaultMainTargets;
        RenderResult m_LastRenderResult{};
        RenderDiagnostics m_GLDiagnostics;
        uint64_t m_GLFrameIndex = 0;
        RenderQualityBudgetReport m_LastBudgetReport{};
    };

}
