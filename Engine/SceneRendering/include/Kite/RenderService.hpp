#pragma once
#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderRollout.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace Kite {

    class RHISceneRenderer;
    struct MaterialGraphDocument;
    struct MaterialGraphReadyGeneration;
    struct VFXReadyGeneration;

    namespace RHI {
        class RHIPipelineLayout;
        class RHIMesh;
        class RHITexture;
    }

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
    // Orchestrates RHI views and returns structured RenderResult.
    class RenderService {
    public:
        KITE_API static RenderService& Get();

        KITE_API RenderService();
        KITE_API ~RenderService();

        RenderService(const RenderService&) = delete;
        RenderService& operator=(const RenderService&) = delete;

        KITE_API bool Init();
        KITE_API void Shutdown();
        using InitProgressCallback = std::function<void(float fraction, std::string_view stageLabel)>;
        KITE_API void SetInitProgressCallback(InitProgressCallback callback);
        bool IsInitialized() const { return m_Initialized; }
        KITE_API RenderServiceState GetState() const;
        KITE_API RenderStateSnapshot GetStateSnapshot() const;
        KITE_API uint64_t GetStateEpoch() const;
        KITE_API bool IsOwnerThread() const;
        KITE_API bool TransferOwnerThread(std::thread::id newOwner);
        KITE_API bool RequireOwner(std::string_view operation) const;
        KITE_API RenderOwnershipReport GetOwnershipReport() const;
        KITE_API bool ConfigureProductArguments(int argc, char* const* argv, std::string& error);
        KITE_API RenderProductRollout GetProductRollout() const;

        // Primary rendering entry points
        KITE_API static SceneExtractionOptions BuildViewExtractionOptions(const ViewRequest& request,
                                                                          bool resolveResources = false);
        KITE_API static bool ExtractViewWorld(Scene& scene, const ViewRequest& request, RenderWorld& outWorld,
                                              bool resolveResources = false);
        KITE_API RenderResult RenderView(const RenderWorld& world, const ViewRequest& request);
        KITE_API RenderResult RenderView(RenderWorld&& world, const ViewRequest& request);
        KITE_API RenderResult RenderView(RenderWorld&& world, const ViewRequest& request,
                                         const std::shared_ptr<const MaterialGraphReadyGeneration>& studioPreviewGeneration);
        KITE_API RenderResult RenderView(Scene& scene, const ViewRequest& request);
        KITE_API RenderResult RenderView(Scene& scene, const ViewRequest& request,
                                const std::shared_ptr<const MaterialGraphReadyGeneration>& studioPreviewGeneration);
        KITE_API void PublishMaterialGraph(const std::filesystem::path& assetPath, const MaterialGraphDocument& document);
        RHISceneRenderer* GetSceneRendererForTest() { return m_RHIRenderer.get(); }
        KITE_API void ClearPublishedMaterialGraph(const std::filesystem::path& assetPath);

        KITE_API const RHI::RHIPipelineLayout* GetVFXSimulationPipelineLayout() const;
        KITE_API void RegisterVFXCustomGeneration(uint64_t customKey, std::shared_ptr<const VFXReadyGeneration> generation);
        KITE_API void UnregisterVFXCustomGeneration(uint64_t customKey);

        // Product-facing viewport and interaction seams. Applications do not
        // reach through to a concrete backend renderer for these operations.
        KITE_API void SetViewportSize(uint32_t width, uint32_t height);
        KITE_API void RetireView(uint64_t viewKey);
        KITE_API uint32_t GetPhysicsDebugLineCount() const;
        KITE_API bool CanPickEntity() const;
        KITE_API uint32_t PickEntity(const RenderWorld& world, const PerspectiveCamera& camera,
                            uint32_t width, uint32_t height, uint32_t x, uint32_t y) const;
        KITE_API uint32_t PickEntity(const std::shared_ptr<Scene>& scene, const PerspectiveCamera& camera,
                            uint32_t width, uint32_t height, uint32_t x, uint32_t y) const;
        KITE_API void SetUseIBL(bool enabled);
        KITE_API std::optional<PlanarReflectionCaptureStatus> GetPlanarReflectionStatus(uint64_t entityID, UUID stableUUID = 0) const;
        KITE_API PlanarReflectionCacheStats GetPlanarReflectionCacheStats() const;
        KITE_API void RequestPlanarReflectionCapture(uint64_t entityID, UUID stableUUID = 0);
        KITE_API void InvalidatePlanarReflection(uint64_t entityID, UUID stableUUID = 0, const std::string& reason = "manual_invalidation");
        KITE_API std::optional<DynamicReflectionProbeStatus> GetDynamicReflectionProbeStatus(uint64_t entityID, UUID stableUUID = 0) const;
        KITE_API DynamicReflectionCaptureCacheStats GetDynamicReflectionCaptureCacheStats() const;
        KITE_API OctahedralPrefilterStats GetOctahedralPrefilterStats() const;
        KITE_API void RequestDynamicReflectionCapture(uint64_t entityID, UUID stableUUID = 0);
        KITE_API void InvalidateDynamicReflectionProbe(uint64_t entityID, UUID stableUUID = 0, const std::string& reason = "manual_invalidation");

        // Capabilities and honest diagnostics
        KITE_API RendererCapabilities GetActiveCapabilities() const;
        KITE_API RenderFrameDiagnostics GetLastFrameDiagnostics() const;
        KITE_API size_t ReloadModifiedShaders();
        const RenderResult& GetLastRenderResult() const { return m_LastRenderResult; }
        const RenderQualityBudgetReport& GetLastBudgetReport() const { return m_LastBudgetReport; }

        KITE_API RHI::RHITexture* GetDefaultMainColorTarget() const;

    private:
        KITE_API RenderResult RenderViewInternal(const RenderWorld* borrowedWorld, RenderWorld* ownedWorld, const ViewRequest& request,
                                        const std::shared_ptr<const void>& materialGraphOverride = {});
        RenderResult RenderViewSceneInternal(Scene& scene, const ViewRequest& request,
                                             const std::shared_ptr<const void>& materialGraphOverride);
        KITE_API static uint64_t PackState(RenderServiceState state, uint64_t epoch);
        KITE_API static RenderStateSnapshot UnpackState(uint64_t packed);
        KITE_API void SetState(RenderServiceState state);
        std::atomic<bool> m_Initialized{false};
        mutable std::atomic<uint64_t> m_StateSnapshot{0};
        uint64_t m_Epoch = 0;
        mutable std::mutex m_OwnerMutex;
        std::thread::id m_Owner;
        RenderProductRollout m_ProductRollout = EvaluateRenderProductRollout({});
        std::shared_ptr<int> m_Lifetime = std::make_shared<int>(0);
        std::unordered_map<std::string, std::shared_ptr<RHI::RHIMesh>> m_NativeSourceMeshes;
        std::unique_ptr<RHISceneRenderer> m_RHIRenderer;
        std::shared_ptr<RHI::RHIViewTargets> m_DefaultMainTargets;
        mutable std::mutex m_DiagnosticsMutex;
        InitProgressCallback m_InitProgressCallback;
        RenderFrameDiagnostics m_PublishedMainDiagnostics{};
        RenderResult m_LastRenderResult{};
        RenderQualityBudgetReport m_LastBudgetReport{};
        RenderWorld m_ScratchWorld{};
        bool m_ScratchWorldInUse = false;
        std::atomic<uint32_t> m_LastPhysicsDebugLineCount{0};
    };

}
