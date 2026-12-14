#pragma once
#include <Kite/Export.hpp>
#include <Kite/TrackedTempArena.hpp>
#include <Kite/MeshCulling.hpp>
#include <Kite/GPUInstanceTelemetry.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <map>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <array>
#include <cstdint>
#include <vector>
#include <Kite/RHI/RHIFrameContext.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/Types.hpp>
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHICascadedShadows.hpp>
#include <Kite/RHIEnvironment.hpp>
#include <Kite/RHILocalShadows.hpp>

#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIStreamer.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHILight.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHIMorphDeltaArena.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/LightTextureCache.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderFeature.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/GIService.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/VisibilityBufferData.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <glm/glm.hpp>

namespace Kite {

    namespace Passes {
        class EnvironmentCoordinator;
        class CaptureCoordinator;
        class ForwardOpaquePass;
        class TransparentAndRefractionPass;
        class SkyboxAndResolvePass;
        class GTAOPass;
        class HiZGenerationPass;
        class ScreenSpaceReflectionPass;
        class PlanarReflectionPass;
        class FroxelFogPass;
        class PhysicalAtmospherePass;
        class VolumetricCloudPass;
        class WaterCausticsPass;
        class WaterReflectionPass;
        class WaterRenderPass;
        class WaterSimulationPass;
        class UnderwaterPass;
        class TerrainDeformationPass;
        class TerrainHeightfieldPass;
        class TerrainShadowPass;
        class PostProcessPass;
        class ReflectionCapturePass;
        class DDGIPass;
        class RayTracedShadowPass;
        class RayTracedReflectionPass;
        class RTDebugViewPass;
        class SubsurfaceScatteringPass;
        class ShadowPass;
        class SceneDrawListBuilder;
        class GeometrySurfacePass;
        class ClusterLightCullPass;
        class DecalBufferPass;
        class VSMRenderPass;
        class VSMClusterCull;
        class VSMShadowRaster;
        class VisibilityBufferScenePass;
        class VFXSimulationPass;
        class VFXParticleLightPass;
        class VFXViewPreparePass;
        class VFXTranslucentPass;
    }

    struct ClusteredLightRecord;
    class VirtualShadowMapManager;
    class VirtualGeometryStreamer;
    struct VSMRenderTelemetry;
    struct VSMCullTelemetry;

    namespace ReflectionCaptureContract {
        struct ReflectionCapturePolicy;
    }

    namespace PlanarReflectionContract {
        struct PlanarReflectionPolicy;
    }

    class Scene;
    class PhysicsScene;
    class RHIPhysicsDebugRenderer;
    class RHIObjectPicker;
    class UnifiedGeometryArena;
    class GPUInstanceStream;
    class ClusterLightCuller;
    struct VFXReadyGeneration;

    struct DynamicReflectionProbeGeneration {
        std::string ProbeKey;
        uint64_t EntityID = 0;
        UUID StableUUID = 0;
        uint64_t GenerationID = 0;
        uint64_t SceneRevision = 0;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        uint64_t InputStamp = 0;
        ReflectionCaptureDomainStamps DomainStamps{};
        uint64_t DeviceEpoch = 0;
        uint64_t CachedBytes = 0;
        uint64_t LastUsedSequence = 0;
        uint32_t Resolution = 0;
        uint32_t MipCount = 1;
        ReflectionProbeCaptureMode CaptureMode = ReflectionProbeCaptureMode::Automatic;
        ReflectionProbeStorageMode EffectiveStorageMode = ReflectionProbeStorageMode::Cubemap;
        uint32_t OctahedralMip0Size = 0;
        uint64_t ResidentBytes = 0;
        std::string FallbackReason;
        glm::vec3 Position{ 0.0f };
        std::shared_ptr<RHI::RHITexture> Cubemap;    // Mip-capable prefiltered cubemap (mip 0 = mirror, mips 1..N-1 = GGX roughness)
        std::shared_ptr<RHI::RHITexture> Octahedral; // Derived POT Texture2D<float4> octahedral prefilter chain (Cube N -> Oct 2*N)
        std::shared_ptr<RHI::RHITexture> RawCubemap; // Captured unblurred source cubemap (all mips)
        RHI::RHICompletionToken Completion;

        bool IsValidForDevice(uint64_t deviceEpoch) const {
            const auto& activeMap = (EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral)
                ? Octahedral
                : Cubemap;
            if (!activeMap || !activeMap->IsValid()) return false;
            if (deviceEpoch == 0) return true;
            return DeviceEpoch == deviceEpoch && activeMap->GetHandle().Epoch == deviceEpoch;
        }
    };

    struct DynamicReflectionCaptureResult {
        bool Success = false;
        uint32_t CapturedFaces = 0;
        uint64_t PublishedGenerationID = 0;
        bool PreservedPreviousGeneration = false;
        std::string ProbeKey;
        std::string Diagnostic;
    };

    struct PlanarReflectionCaptureResult {
        bool Success = false;
        bool ObliqueClippingApplied = false;
        bool ReverseWindingApplied = false;
        uint32_t TargetWidth = 0;
        uint32_t TargetHeight = 0;
        uint64_t ReflectorEntityID = 0;
        UUID ReflectorUUID = 0;
        glm::vec4 WorldPlane{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 ViewPlane{ 0.0f, 0.0f, -1.0f, 0.0f };
        std::string Diagnostic;
    };

    class RHISceneRenderer {
    public:
        KITE_API RHISceneRenderer();
        KITE_API ~RHISceneRenderer();

        RHISceneRenderer(const RHISceneRenderer&) = delete;
        RHISceneRenderer& operator=(const RHISceneRenderer&) = delete;

        // Initialize shader compilation, pipeline layouts, and graphics pipelines
        using InitProgressCallback = std::function<void(float fraction, std::string_view stageLabel)>;
        KITE_API void SetInitProgressCallback(InitProgressCallback callback) { m_InitProgressCallback = std::move(callback); }
        KITE_API bool Init(RHI::RHIDevice& device = RHI::RHIDevice::Get(), bool enablePhysicsDebug = true);

        // Release GPU pipelines, shaders, and command buffers
        KITE_API void Shutdown();

        // Selectively reload passes and cached PSOs impacted by modified shaders
        KITE_API bool ReloadShaders(const std::vector<std::string>& modifiedShaders);

        bool IsInitialized() const { return m_Initialized; }

        // Render entire 3D scene into offscreen RHITexture color & depth targets
        KITE_API void RenderScene(const std::shared_ptr<Scene>& scene,
                         const PerspectiveCamera& camera,
                         RHI::RHITexture* colorTarget,
                         RHI::RHITexture* depthTarget = nullptr,
                         const SceneRenderSettings& settings = SceneRenderSettings{},
                         PhysicsScene* physicsScene = nullptr,
                         std::shared_ptr<RHI::RHIViewTargets> viewTargets = {});

        // Render entire 3D scene into specific render targets (Headless tests / custom FBO)
        KITE_API void RenderScene(const std::shared_ptr<Scene>& scene,
                         const PerspectiveCamera& camera,
                         nri::Texture* colorTarget,
                         nri::Descriptor* colorRTV,
                         nri::Texture* depthTarget,
                         nri::Descriptor* depthDSV,
                         uint32_t width, uint32_t height,
                         const SceneRenderSettings& settings = SceneRenderSettings{},
                         PhysicsScene* physicsScene = nullptr,
                         std::shared_ptr<RHI::RHIViewTargets> viewTargets = {});

        // Render an immutable RenderWorld snapshot into offscreen RHITexture targets
        KITE_API void RenderWorldView(const RenderWorld& world,
                             const PerspectiveCamera& camera,
                             RHI::RHITexture* colorTarget,
                             RHI::RHITexture* depthTarget = nullptr,
                             const SceneRenderSettings& settings = SceneRenderSettings{},
                             PhysicsScene* physicsScene = nullptr,
                             std::shared_ptr<RHI::RHIViewTargets> viewTargets = {},
                             bool cameraCut = false,
                             RenderViewKind viewKind = RenderViewKind::Main,
                             float deltaTime = 1.0f / 60.0f,
                             const RenderViewOverrides* overrides = nullptr);

        // Render an immutable RenderWorld snapshot into specific native render targets
        KITE_API void RenderWorldView(const RenderWorld& world,
                             const PerspectiveCamera& camera,
                             nri::Texture* colorTarget,
                             nri::Descriptor* colorRTV,
                             nri::Texture* depthTarget,
                             nri::Descriptor* depthDSV,
                             uint32_t width, uint32_t height,
                             const SceneRenderSettings& settings = SceneRenderSettings{},
                             PhysicsScene* physicsScene = nullptr,
                             std::shared_ptr<RHI::RHIViewTargets> viewTargets = {},
                             bool cameraCut = false,
                             RenderViewKind viewKind = RenderViewKind::Main,
                             float deltaTime = 1.0f / 60.0f,
                             const RenderViewOverrides* overrides = nullptr);

        // Performance & Telemetry metrics
        uint32_t GetDrawCallCount() const { return m_LastDrawCallCount; }
        uint32_t GetRenderedEntityCount() const { return m_LastRenderedEntityCount; }
        const class RayTracingASManager* GetRayTracingASManager() const { return m_RayTracingASManager.get(); }
        struct DrawBatchStats {
            uint32_t TotalOpaqueCandidates = 0;
            uint32_t CulledOpaqueCount = 0;
            uint32_t TotalTransparentCandidates = 0;
            uint32_t CulledTransparentCount = 0;
            uint32_t OpaqueBatchCount = 0;
            uint32_t OpaqueInstancedDrawsSaved = 0;
            uint32_t BindlessCustomSpace0Updates = 0;
            uint32_t BindlessCustomBatchedDrawCalls = 0;
            uint32_t BindlessCustomCollapsedDraws = 0;
            MeshCullStats MeshCulling;
            GPUInstanceTelemetry GPUInstances{};
        };
        const DrawBatchStats& GetLastDrawBatchStats() const { return m_LastDrawBatchStats; }
        struct GPUTimingPass {
            std::string Name;
            double Milliseconds = 0.0;
            DiagnosticValidity Validity = DiagnosticValidity::Unknown;
        };
        struct GPUTimingFrame {
            uint64_t ProfilerFrameIndex = 0;
            RHI::RHICompletionToken Completion;
            double Milliseconds = 0.0;
            DiagnosticValidity Validity = DiagnosticValidity::Unknown;
            std::vector<GPUTimingPass> Passes;
        };
        double GetLastGPUTimestampMilliseconds() const { return m_LastGPUTimestampMilliseconds; }
        bool IsLastGPUTimestampValid() const { return m_LastGPUTimingFrame.Validity == DiagnosticValidity::Valid; }
        const GPUTimingFrame& GetLastGPUTimingFrame() const { return m_LastGPUTimingFrame; }
        // For offscreen measurements after WaitIdle. Never stall a product frame for telemetry.
        KITE_API void ConsumeReadyGPUTimestamps();
        const RenderDiagnostics& GetDiagnostics() const { return m_ProductViewContext->Diagnostics(); }
        uint64_t GetStreamedTransformBytes() const { return m_LastStreamedTransformBytes; }

        RHI::RHIPipelineLayout& GetPipelineLayout();
        nri::Pipeline* GetPipeline() const;
        nri::Pipeline* GetHDRPipeline() const;
        const RHICascadedShadows& GetCascadedShadows() const;
        RHICascadedShadows& GetCascadedShadows();
        const RHI::RHIBuffer& GetReflectionProbeBuffer() const;
        const RHI::RHITexture& GetAreaLightLTC() const;
        bool WasLastRenderSuccessful() const { return m_LastRenderSucceeded; }
        RHI::RHICompletionToken GetLastCompletion() const { return m_LastCompletion; }
        const ViewContext& GetMainViewContext() const { return m_ViewContext; }
        const ViewContext& GetLastProductViewContext() const { return *m_ProductViewContext; }
        const ViewContext& GetPlanarViewContext() const { return m_PlanarViewContext; }
        bool WasLastPlanarCaptureSuccessful() const;
        RHI::RHICompletionToken GetLastPlanarCaptureCompletion() const;
        const PlanarReflectionCaptureResult& GetLastPlanarCaptureResult() const;
        const std::unordered_map<uint32_t, std::string>& GetMaterialDiagnostics() const;
        // Apply reflected CPU schema/status on the scene owner after extraction
        // and rendering. Entity IDs are checked against the snapshot's UUIDs.
        void PublishMaterialFeedback(Scene& scene, const RenderWorld& world) const;
        RHI::RHISampler& GetSampler();
        RHI::RHIDescriptorPool& GetDescriptorPool();
        nri::DescriptorSet* GetDefaultDescriptorSet() const;
        nri::DescriptorSet* GetForwardFogFallbackDescriptorSet() const;
        const RHI::RHIBuffer& GetDisabledFogConstantBuffer() const;
        const RHI::RHIBuffer& GetDisabledDDGIConstantBuffer() const;
        const RHI::RHIBuffer& GetDefaultInstanceBuffer() const;
        const RHI::RHITexture& GetDDGICaptureColor() const;
        const RHI::RHITexture& GetDDGICaptureDepth() const;
        RHI::RHIMultiLightBuffer& GetLightBuffer();
        const RHI::RHIMultiLightBuffer& GetLightBuffer() const;

        // Render target format & HDR configuration
        void SetRenderTargetFormat(RHI::RHITextureFormat colorFormat, RHI::RHITextureFormat depthFormat = RHI::RHITextureFormat::D32_FLOAT);
        RHI::RHITextureFormat GetRenderTargetColorFormat() const;
        RHI::RHITextureFormat GetRenderTargetDepthFormat() const;
        bool IsHDR() const { return m_CurrentColorFormat == nri::Format::RGBA16_SFLOAT; }

        nri::Pipeline* GetOrCreatePipeline(nri::Format colorFormat, nri::Format depthFormat = nri::Format::D32_SFLOAT, uint8_t sampleCount = 1,
                                           Kite::SurfaceType surfaceType = Kite::SurfaceType::Opaque,
                                           Kite::CullMode cullMode = Kite::CullMode::None,
                                           bool depthWrite = true, bool reflectionTerms = false,
                                           bool reverseWinding = false, bool sssTerms = false,
                                           bool skinned = false);
        nri::Pipeline* GetOrCreateSkyboxPipeline(nri::Format colorFormat, nri::Format depthFormat = nri::Format::D32_SFLOAT, uint8_t sampleCount = 1, bool reflectionTerms = false, bool sssTerms = false);

        // Image-Based Lighting (IBL) configuration
        void SetIBLMaps(const std::shared_ptr<RHI::RHITexture>& irradiance,
                        const std::shared_ptr<RHI::RHITexture>& prefilter,
                        const std::shared_ptr<RHI::RHITexture>& brdfLUT);
        void SetUseIBL(bool useIBL);
        bool IsIBLEnabled() const;
        RHILocalShadows& GetLocalShadows();
        RHIEnvironment& GetEnvironment();
        const RHIEnvironment& GetEnvironment() const;
        std::shared_ptr<RHI::RHITexture> GetIrradianceMap() const;
        std::shared_ptr<RHI::RHITexture> GetPrefilterMap() const;
        std::shared_ptr<RHI::RHITexture> GetBRDFLUT() const;

        // Dynamic six-face reflection probe capture, invalidation & scheduling (M15-U5-B/C/D)
        KITE_API static std::string ResolveDynamicProbeKey(const RenderReflectionProbe& probe);
        KITE_API static std::string ResolveDynamicProbeKey(uint64_t entityID, UUID stableUUID = 0);
        KITE_API ReflectionCaptureDomainStamps ComputeDynamicCaptureDomainStamps(
            const RenderWorld& world,
            const RenderReflectionProbe& probe,
            const SceneRenderSettings& settings = SceneRenderSettings{}) const;
        KITE_API DynamicReflectionCaptureResult CaptureDynamicReflectionProbe(
            const RenderWorld& world,
            const RenderReflectionProbe& probe,
            const SceneRenderSettings& settings = SceneRenderSettings{},
            const ReflectionCaptureContract::ReflectionCapturePolicy* policyOverride = nullptr);
        KITE_API void RequestDynamicReflectionCapture(const std::string& probeKey);
        KITE_API void RequestDynamicReflectionCapture(uint64_t entityID, UUID stableUUID = 0);
        KITE_API void RequestDynamicReflectionCapture(const RenderReflectionProbe& probe);
        KITE_API void InvalidateDynamicReflectionProbe(const std::string& probeKey, const std::string& reason = "manual_invalidation");
        KITE_API void InvalidateDynamicReflectionProbe(uint64_t entityID, UUID stableUUID = 0, const std::string& reason = "manual_invalidation");
        KITE_API void InvalidateDynamicReflectionProbe(const RenderReflectionProbe& probe, const std::string& reason = "manual_invalidation");
        KITE_API std::shared_ptr<const DynamicReflectionProbeGeneration> GetDynamicReflectionProbe(const std::string& probeKey) const;
        KITE_API std::shared_ptr<const DynamicReflectionProbeGeneration> GetDynamicReflectionProbe(uint64_t entityID, UUID stableUUID = 0) const;
        KITE_API std::shared_ptr<const DynamicReflectionProbeGeneration> GetDynamicReflectionProbe(const RenderReflectionProbe& probe) const;
        KITE_API std::optional<DynamicReflectionProbeStatus> GetDynamicReflectionProbeStatus(const std::string& probeKey) const;
        KITE_API std::optional<DynamicReflectionProbeStatus> GetDynamicReflectionProbeStatus(uint64_t entityID, UUID stableUUID = 0) const;
        KITE_API std::optional<DynamicReflectionProbeStatus> GetDynamicReflectionProbeStatus(const RenderReflectionProbe& probe) const;
        KITE_API DynamicReflectionCaptureCacheStats GetDynamicReflectionCaptureCacheStats() const;
        KITE_API OctahedralPrefilterStats GetOctahedralPrefilterStats() const;
        KITE_API std::string GetActiveProbeStorageSummary(ReflectionProbeStorageMode policyDefault) const;
        KITE_API void SetDynamicReflectionCaptureCacheBudget(uint64_t budgetBytes);
        KITE_API void ClearDynamicCaptureBudgetOverride();
        KITE_API void ClearDynamicReflectionProbes();
        const ReflectionFrame& GetLastReflectionFrame() const { return m_LastReflectionFrame; }
        KITE_API const DynamicReflectionCaptureResult& GetLastDynamicCaptureResult() const;

        // Independent mirrored planar reflection capture (M15-U5-46.1..46.3, 46.6)
        KITE_API PlanarReflectionCaptureResult CapturePlanarReflection(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            RHI::RHITexture* targetColor,
            RHI::RHITexture* targetDepth,
            const SceneRenderSettings& settings = SceneRenderSettings{},
            const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride = nullptr);
        KITE_API PlanarReflectionCaptureResult CapturePlanarReflectionToTargets(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            RHI::RHIViewTargets& viewTargets,
            const SceneRenderSettings& settings = SceneRenderSettings{},
            const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride = nullptr);
        static std::string ResolvePlanarReflectorKey(const RenderPlanarReflector& reflector);
        static std::string ResolvePlanarReflectorKey(uint64_t entityID, UUID stableUUID = 0);
        void RequestPlanarReflectionCapture(const std::string& reflectorKey);
        void RequestPlanarReflectionCapture(uint64_t entityID, UUID stableUUID = 0);
        void RequestPlanarReflectionCapture(const RenderPlanarReflector& reflector);
        KITE_API void InvalidatePlanarReflection(const std::string& reflectorKey, const std::string& reason = "manual_invalidation");
        KITE_API void InvalidatePlanarReflection(uint64_t entityID, UUID stableUUID = 0, const std::string& reason = "manual_invalidation");
        KITE_API void InvalidatePlanarReflection(const RenderPlanarReflector& reflector, const std::string& reason = "manual_invalidation");
        KITE_API std::optional<PlanarReflectionCaptureStatus> GetPlanarReflectionStatus(const std::string& reflectorKey) const;
        KITE_API std::optional<PlanarReflectionCaptureStatus> GetPlanarReflectionStatus(uint64_t entityID, UUID stableUUID = 0) const;
        KITE_API std::optional<PlanarReflectionCaptureStatus> GetPlanarReflectionStatus(const RenderPlanarReflector& reflector) const;
        KITE_API PlanarReflectionCacheStats GetPlanarReflectionCacheStats() const;
        KITE_API void ClearPlanarReflectionCaptures();
        KITE_API PlanarReflectionDomainStamps ComputePlanarCaptureDomainStamps(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            uint32_t targetWidth,
            uint32_t targetHeight,
            const SceneRenderSettings& settings) const;

        // Procedural Atmospheric Skybox pass configuration
        void SetSkyboxParameters(const SkyboxComponent& skybox);
        const SkyboxComponent& GetSkyboxParameters() const;
        const ClusterLightCuller* GetClusterLightCuller() const { return m_ClusterLightCuller.get(); }
        const EffectiveViewRouteDecision& GetLastEffectiveViewRoute() const { return m_LastEffectiveViewRoute; }
        const ReceiverSurfaceStats& GetLastReceiverSurfaceStats() const { return m_LastReceiverSurfaceStats; }
        KITE_API uint32_t GetLastCameraGPUIndirectBatchCount() const;
        KITE_API uint32_t GetLastCameraGPUIndirectCandidateCount() const;
        KITE_API bool WasLastVisibilityBinnedResolveUsed() const;
        KITE_API bool WasLastVisibilityTwoPhaseHiZUsed() const;
        KITE_API uint32_t GetLastVisibilityDAGCandidateCount() const;
        KITE_API bool ReadbackLastTessellation(struct VisBufferTessStats& stats) const;
        KITE_API bool ReadbackLastVisibilityBinnedTelemetry(struct VisBinTelemetry& outTelemetry) const;
        KITE_API bool ReadbackLastDeferredTileTelemetry(struct VisDeferredTileTelemetry& outTelemetry) const;
        KITE_API bool ReadbackLastVisibilityWaveTelemetry(std::array<uint32_t, 4>& outCounters) const;
        KITE_API const RHI::RHITexture* GetLastVisBufferTexture() const;
        KITE_API const RHI::RHITexture* GetLastReceiverNormalTexture() const;
        KITE_API const RHI::RHITexture* GetLastReceiverMaterialTexture() const;
        KITE_API const RHI::RHITexture* GetLastReceiverMotionValidityTexture() const;
        KITE_API const RHI::RHITexture* GetLastCorrespondenceTexture() const;
        KITE_API const RHI::RHITexture* GetLastStage1ReceiverNormalTexture() const;
        KITE_API const RHI::RHITexture* GetLastStage1ReceiverLayerMaskTexture() const;
        KITE_API const RHI::RHITexture* GetLastDecalDBufferBaseColorTexture() const;
        KITE_API const RHI::RHITexture* GetLastDecalDBufferNormalTexture() const;
        KITE_API const RHI::RHITexture* GetLastDecalDBufferRoughMetalTexture() const;
        KITE_API const RHI::RHITexture* GetLastDecalCorrespondenceTexture() const;
        KITE_API const RHI::RHITexture* GetLastPrevDecalCorrespondenceTexture() const;
        KITE_API uint32_t GetDecalCachedMaterialGenerationForTest(const std::string& materialPath) const;
        KITE_API size_t GetDecalPendingRetiredLeaseCountForTest() const;
        KITE_API RHI::RHIResourceLayout GetLastDecalDBufferResourceLayout() const;
        KITE_API DecalOverflowTelemetry GetLastDecalOverflowTelemetry() const;
        KITE_API VSMRenderTelemetry GetVSMTelemetryForView(uint64_t viewKey = 0ull) const;
        KITE_API VSMCullTelemetry GetVSMCullTelemetry() const;
        KITE_API bool ReadbackLastVSMCullTelemetryForTest(VSMCullTelemetry& outTelemetry) const;
        KITE_API struct ComputeSkinningTelemetry GetComputeSkinningTelemetry() const;
        KITE_API VirtualShadowMapManager* GetVSMManagerForTest(uint64_t viewKey = 0ull);
        KITE_API size_t GetVSMViewManagerCountForTest() const;
        KITE_API bool ReadbackLastDecalTileCullForTest(std::vector<uint32_t>& outTileCounts,
                                                       std::vector<uint32_t>& outTileIndices,
                                                       DecalOverflowTelemetry& outTelemetry,
                                                       uint32_t* outTileCountX = nullptr,
                                                       uint32_t* outTileCountY = nullptr) const;
        void SetSimulateBindlessTierZeroForTest(bool enabled) { m_SimulateBindlessTierZeroForTest = enabled; }
        void SetForceVSMHWIndexedFallbackForTest(bool force) { m_ForceVSMHWIndexedFallbackForTest = force; }
        KITE_API void RetireView(uint64_t viewKey);
        KITE_API size_t GetDecalViewHistoryCountForTest() const;
        KITE_API uint64_t GetLastProductViewKeyForTest() const { return m_LastViewKey; }
        KITE_API uint32_t GetForwardPoolAllocatedSetsTotalForTest() const;
        KITE_API const RHI::RHITexture* GetLastOpaqueSceneNormalTexture() const;
        KITE_API Passes::RayTracedShadowPass* GetRayTracedShadowPass() const { return m_RayTracedShadowPass.get(); }
        KITE_API Passes::RayTracedReflectionPass* GetRayTracedReflectionPass() const { return m_RayTracedReflectionPass.get(); }
        SkyboxComponent& GetSkyboxParameters();
        nri::Pipeline* GetSkyboxPipeline() const;
        nri::Pipeline* GetHDRSkyboxPipeline() const;
        RHI::RHIPipelineLayout& GetSkyboxPipelineLayout();
        RHI::RHIBuffer& GetSkyboxConstantBuffer();

        // Film-Grade Tone Mapping & Post-Processing Pass
        bool RenderToneMapping(RHI::RHICommandBuffer& cmd,
                               RHI::RHITexture* inputHDR,
                               RHI::RHITexture* outputTarget,
                               const RHIToneMappingConstants& constants);

        bool RenderToneMapping(RHI::RHICommandBuffer& cmd,
                               RHI::RHITexture* inputHDR,
                               RHI::RHITexture* outputTarget,
                               const SceneRenderSettings& settings = SceneRenderSettings{});

        bool RenderToneMapping(RHI::RHICommandBuffer& cmd,
                               nri::Descriptor* inputHDR_SRV,
                               nri::Texture* outputTarget,
                               nri::Descriptor* outputRTV,
                               uint32_t width, uint32_t height,
                               nri::Format outFormat,
                               const RHIToneMappingConstants& constants, RHI::RHIBuffer* frameConstants = nullptr,
                               nri::Descriptor* exposureSRV = nullptr);

        KITE_API bool SetColorGradingLUTFromCubeText(std::string_view cubeText, std::string* outError = nullptr);
        KITE_API bool LoadColorGradingLUTFile(const std::filesystem::path& path, std::string* outError = nullptr);
        KITE_API void ClearColorGradingLUT();
        KITE_API bool HasCustomColorGradingLUT() const;
        KITE_API std::string GetLastColorLUTDiagnostic() const;

        nri::Pipeline* GetToneMappingPipeline() const;
        nri::Pipeline* GetHDRToneMappingPipeline() const;
        nri::Pipeline* GetOrCreateToneMappingPipeline(nri::Format colorFormat);
        RHI::RHIPipelineLayout& GetToneMappingPipelineLayout();
        RHI::RHIBuffer& GetToneMappingConstantBuffer();
        RHI::RHITexture* GetIntermediateHDRTarget() const { return GetActiveTarget(RHI::RHIViewTarget::HDR); }

        // Fast Approximate Anti-Aliasing (FXAA 3.11 Quality) Post-Processing Pass
        bool RenderFXAA(RHI::RHICommandBuffer& cmd,
                        RHI::RHITexture* inputTexture,
                        RHI::RHITexture* outputTarget,
                        const RHIFXAAConstants& constants);

        bool RenderFXAA(RHI::RHICommandBuffer& cmd,
                        RHI::RHITexture* inputTexture,
                        RHI::RHITexture* outputTarget,
                        const SceneRenderSettings& settings = SceneRenderSettings{});

        bool RenderFXAA(RHI::RHICommandBuffer& cmd,
                        nri::Descriptor* inputSRV,
                        nri::Texture* outputTarget,
                        nri::Descriptor* outputRTV,
                        uint32_t width, uint32_t height,
                        nri::Format outFormat,
                        const RHIFXAAConstants& constants,
                        nri::Descriptor* depthSRV = nullptr, RHI::RHIBuffer* frameConstants = nullptr);

        nri::Pipeline* GetFXAAPipeline() const;
        nri::Pipeline* GetHDRFXAAPipeline() const;
        nri::Pipeline* GetOrCreateFXAAPipeline(nri::Format colorFormat);
        RHI::RHIPipelineLayout& GetFXAAPipelineLayout();
        RHI::RHIBuffer& GetFXAAConstantBuffer();

        // Hardware MSAA & Intermediate AA targets
        RHI::RHITexture* GetMSAAColorTarget() const { return GetActiveTarget(RHI::RHIViewTarget::MSAAColor); }
        RHI::RHITexture* GetMSAADepthTarget() const { return GetActiveTarget(RHI::RHIViewTarget::MSAADepth); }
        RHI::RHITexture* GetIntermediateFXAATarget() const {
            return m_IntermediateFXAATarget ? m_IntermediateFXAATarget : GetActiveTarget(RHI::RHIViewTarget::FXAA);
        }
        RHI::RHITexture* GetOpaqueNormalTarget() const { return GetActiveTarget(RHI::RHIViewTarget::ScreenNormal); }
        RHI::RHITexture* GetScreenStorageTarget() const {
            return m_ScreenStorageTarget ? m_ScreenStorageTarget : GetActiveTarget(RHI::RHIViewTarget::ScreenStorage);
        }
        RHI::RHITexture* GetReflectionEnvironmentTarget() const { return GetActiveTarget(RHI::RHIViewTarget::ReflectionEnvironment); }
        RHI::RHITexture* GetReflectionResponseTarget() const { return GetActiveTarget(RHI::RHIViewTarget::ReflectionResponse); }
        RHI::RHITexture* GetSubsurfaceDiffuseTarget() const { return GetActiveTarget(RHI::RHIViewTarget::SubsurfaceDiffuse); }
        RHI::RHITexture* GetSubsurfaceControlTarget() const { return GetActiveTarget(RHI::RHIViewTarget::SubsurfaceControl); }
        RHI::RHITexture* GetSubsurfaceTempTarget() const {
            return m_SubsurfaceTempTarget ? m_SubsurfaceTempTarget : GetActiveTarget(RHI::RHIViewTarget::SubsurfaceTemp);
        }
        RenderTransientCache::CacheStats GetTransientCacheStats() const { return m_TransientCache.GetStats(); }
        RenderTransientBorrowScope::Diagnostics GetTransientDiagnostics() const { return m_TransientScope.GetDiagnostics(); }
        uint32_t GetLastFullResCopyCount() const { return m_LastFullResCopyCount; }
        uint32_t GetLastAsyncComputeBatchCount() const {
            return m_ProductViewContext ? m_ProductViewContext->Frame().GetAsyncComputeBatchCount() : 0u;
        }
        uint32_t GetLastCrossQueueFenceWaits() const {
            return m_ProductViewContext ? m_ProductViewContext->Frame().GetCrossQueueFenceWaits() : 0u;
        }

        RHI::RHITexture* GetHiZTarget(uint32_t level) const {
            auto targets = m_ActiveViewTargets.lock(); return targets ? targets->GetHiZ(level) : nullptr;
        }
        RHI::RHITexture* GetHistoryTarget(size_t slot) const { return GetActiveTarget(slot ? RHI::RHIViewTarget::History1 : RHI::RHIViewTarget::History0); }
        uint8_t GetCurrentMSAASamples() const { return m_CurrentMSAASamples; }

        nri::Pipeline* GetOrCreateDDGICapturePipeline(bool skinned = false);

        // Unified SM 6.0 space7 VFX Passes
        Passes::VFXSimulationPass* GetVFXSimulationPass() const { return m_VFXSimulationPass.get(); }
        Passes::VFXViewPreparePass* GetVFXViewPreparePass() const { return m_VFXViewPreparePass.get(); }
        Passes::VFXTranslucentPass* GetVFXTranslucentPass() const { return m_VFXTranslucentPass.get(); }
        KITE_API bool InspectVFXGpuPoolCountersForTest(uint64_t poolKey, VFXGpuPoolCountersReadback& out) const;
        KITE_API bool InspectVFXRenderParticlesForTest(uint64_t poolKey, std::vector<VFXRenderParticle>& outParticles) const;
        KITE_API bool InspectVFXRibbonForTest(uint64_t poolKey, VFXGpuRibbonDiagnosticsReadback& out) const;
        KITE_API bool InspectVFXViewSortForTest(uint64_t viewKey, uint64_t poolKey, VFXGpuViewSortReadback& out) const;
        uint64_t GetLastProductVFXViewKey() const { return m_LastVFXViewKey; }
        KITE_API uint32_t GetLastVFXSimulationBarrierCount() const;
        KITE_API uint32_t GetLastVFXSimulationDispatchCount() const;
        KITE_API uint32_t GetLastVFXOffscreenDrawCount() const;
        KITE_API uint32_t GetLastVFXFullResDrawCount() const;
        KITE_API bool InspectActiveClusterLightsForTest(uint32_t& outLightCount,
                                                       std::vector<ClusteredLightRecord>* outLights = nullptr) const;
        KITE_API const RHI::RHIPipelineLayout* GetVFXSimulationPipelineLayout() const;
        KITE_API void RegisterVFXCustomGeneration(uint64_t customKey, std::shared_ptr<const VFXReadyGeneration> generation);
        KITE_API void UnregisterVFXCustomGeneration(uint64_t customKey);
        KITE_API void SetClusterLimitsOverrideForTest(std::optional<uint32_t> maxPerCluster,
                                                      std::optional<uint32_t> maxTotalIndices = std::nullopt);
        KITE_API bool GetVFXRootSignatureAuditForTest(uint32_t& outRootConstants,
                                                      uint32_t& outRootDescriptors,
                                                      uint32_t& outDescriptorSets,
                                                      uint32_t& outTotalDwords) const;

        // RHI Physics Debug Wireframe Renderer
        RHIPhysicsDebugRenderer* GetPhysicsDebugRenderer() const { return m_PhysicsDebugRenderer.get(); }
        uint32_t GetPhysicsDebugLineCount() const;

        // GPU Integer Object ID Picker
        RHIObjectPicker* GetObjectPicker() const { return m_ObjectPicker.get(); }
        UnifiedGeometryArena* GetGeometryArena() const { return m_GeometryArena.get(); }
        GPUInstanceStream* GetInstanceStream() const { return m_InstanceStream.get(); }
        VirtualGeometryStreamer* GetVirtualGeometryStreamer() const { return m_VirtualGeometryStreamer.get(); }
        KITE_API bool RegisterVirtualGeometryAsset(const std::filesystem::path& kitebinPath,
                                                 uint32_t& outAssetID,
                                                 std::string* outError = nullptr);
        uint32_t PickEntity(const RenderWorld& world, const PerspectiveCamera& camera,
                            uint32_t width, uint32_t height, uint32_t x, uint32_t y);
        uint32_t PickEntity(const std::shared_ptr<Scene>& scene, const PerspectiveCamera& camera,
                            uint32_t width, uint32_t height, uint32_t x, uint32_t y);

        // Custom Material Program Cache
        CustomProgramCache& GetCustomProgramCache() { return m_CustomProgramCache; }
        const CustomProgramCache& GetCustomProgramCache() const { return m_CustomProgramCache; }
        LightTextureCache& GetLightTextureCache() { return m_LightTextures; }
        const LightTextureCache& GetLightTextureCache() const { return m_LightTextures; }
        MaterialTextureCache& GetMaterialTextureCache() { return m_MaterialTextures; }
        const MaterialTextureCache& GetMaterialTextureCache() const { return m_MaterialTextures; }
        KITE_API uint32_t GetPhysicalAtmosphereRootSignatureDwords() const;
        KITE_API uint32_t GetVolumetricCloudsRootSignatureDwords() const;
        KITE_API const RHI::RHITexture* GetAtmosphereSkyViewLUT() const;
        KITE_API const RHI::RHITexture* GetAtmosphereTransmittanceLUT() const;
        KITE_API bool HasPublishedDynamicSkyIBL() const;
        KITE_API uint32_t GetDynamicSkyIBLGeneration() const;
        KITE_API uint32_t GetDynamicSkyIBLRefreshCount() const;
        KITE_API uint32_t GetDynamicSkyIBLFacesUpdatedLastFrame() const;
        KITE_API void SetAsyncMaterialGraphCompilation(bool enabled);
        KITE_API bool IsAsyncMaterialGraphCompilationEnabled() const;
        KITE_API AsyncMaterialCompileStats GetAsyncMaterialCompileStats() const;
        KITE_API void WaitForPendingMaterialGraphCompiles();
        const RenderPassScheduler& GetPassScheduler() const { return m_PassScheduler; }
        const LightingFrame& GetLightingFrame() const { return m_LastLightingFrame; }
        const ReflectionFrame& GetReflectionFrame() const { return m_LastReflectionFrame; }
        const GIFrame& GetGIFrame() const { return m_LastGIFrame; }
        const RenderFeatureRegistry& GetFeatureRegistry() const { return m_FeatureRegistry; }

        using CustomPipelineKey = Kite::CustomPipelineKey;
        using CustomPipelineKeyHash = Kite::CustomPipelineKeyHash;

    private:
        struct FramePassInputs;
        struct FrameRecordState;
        bool RecordFramePasses(const FramePassInputs& inputs);
        bool PrepareFrameRouteAndPolicies(FrameRecordState& state);
        bool PlanFrameTransientIntermediates(FrameRecordState& state);
        bool ScheduleTransientLifetimes(FrameRecordState& state, RenderTransientGraph& tgraph);
        bool PrepareFrameSlotsAndSkinning(FrameRecordState& state);
        void SyncVirtualGeometryStreaming(FrameRecordState& state);
        void ResetVirtualGeometryStreaming();
        bool BindFramePasses(FrameRecordState& state);
        void PopulateSceneBindings(FrameRecordState& state);
        void BindPostProcessAndFeatures(FrameRecordState& state);
        bool ExecuteAndFinalizeFrame(FrameRecordState& state);
        bool FinalizeSubmittedFrame(FrameRecordState& state);

        const std::optional<RenderWorld::SceneIdentity>& EffectiveReflectionCaptureSource(const RenderWorld& world) const {
            return (m_ActiveViewOverrides && m_ActiveViewOverrides->OverrideReflectionCaptureSource)
                ? m_ActiveViewOverrides->ReflectionCaptureSource
                : world.ReflectionCaptureSource;
        }
        bool HasAnyDebugLines(const RenderWorld& world) const {
            return !world.DebugLines.empty() ||
                (m_ActiveViewOverrides && m_ActiveViewOverrides->ExtraDebugLines && !m_ActiveViewOverrides->ExtraDebugLines->empty());
        }
        template<typename Fn>
        void ForEachDebugLine(const RenderWorld& world, Fn&& fn) const {
            for (const auto& line : world.DebugLines) fn(line);
            if (m_ActiveViewOverrides && m_ActiveViewOverrides->ExtraDebugLines) {
                for (const auto& line : *m_ActiveViewOverrides->ExtraDebugLines) fn(line);
            }
        }

        void BeginGPUTimestampFrame(uint64_t profilerFrameIndex = 0);
        void BeginGPUTimestampPass(std::string_view name);
        void EndGPUTimestampPass(double cpuMs = 0.0,
                                 uint32_t drawCalls = 0,
                                 uint32_t indirectDrawCalls = 0,
                                 uint32_t dispatches = 0,
                                 uint64_t trianglesSubmitted = 0,
                                 uint64_t primitivesSubmitted = 0);
        void RecordNonGraphicsPassTiming(std::string_view name,
                                         std::string_view queueName,
                                         double cpuMs = 0.0,
                                         uint32_t dispatches = 0);

        ViewContext& ActiveViewContext();
        const ViewContext& ActiveViewContext() const;
        RHI::RHICommandBuffer& Commands() { return *ActiveViewContext().Commands(); }

        static constexpr size_t SecondaryViewCount = static_cast<size_t>(RenderViewKind::Count) - 1;
        static constexpr uint32_t MaxGPUTimestampQueries = 512;

        RHI::RHIDevice* m_Device = nullptr;
        const RenderViewOverrides* m_ActiveViewOverrides = nullptr;

        nri::Format m_CurrentColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format m_CurrentDepthFormat = nri::Format::D32_SFLOAT;

        CustomProgramCache m_CustomProgramCache;
        MaterialTextureCache m_MaterialTextures;

        RHI::RHITexture* m_OpaqueSceneColor = nullptr;
        RHI::RHITexture* m_OpaqueSceneDepth = nullptr;
        RHI::RHITexture* m_ParticleSceneDepth = nullptr;
        RHI::RHITexture* m_OpaqueSceneNormal = nullptr;
        RHI::RHITexture* m_ScreenStorageTarget = nullptr;
        RHI::RHITexture* m_SubsurfaceTempTarget = nullptr;
        RHI::RHITexture* m_ExternalDepthTarget = nullptr;
        RHI::RHITexture m_Stage1ReceiverNormalFallback;
        RHI::RHITexture m_Stage1ReceiverMaskFallback;
        RHI::RHITexture m_DecalDBufferBaseColorFallback;
        RHI::RHITexture m_DecalDBufferNormalFallback;
        RHI::RHITexture m_DecalDBufferRoughMetalFallback;
        RHI::RHITexture m_DecalCorrespondenceFallback;
        const RHI::RHITexture* m_LastStage1ReceiverNormal = nullptr;
        const RHI::RHITexture* m_LastStage1ReceiverMask = nullptr;
        const RHI::RHITexture* m_LastDecalDBufferBaseColor = nullptr;
        const RHI::RHITexture* m_LastDecalDBufferNormal = nullptr;
        const RHI::RHITexture* m_LastDecalDBufferRoughMetal = nullptr;
        const RHI::RHITexture* m_LastDecalCorrespondence = nullptr;
        const RHI::RHITexture* m_LastPrevDecalCorrespondence = nullptr;
        RHI::RHIResourceLayout m_LastDecalDBufferLayout = RHI::RHIResourceLayout::ShaderResourceStorage;
        struct DecalViewHistoryKey {
            uint64_t ViewKey = 0ull;
            uint32_t Width = 0u;
            uint32_t Height = 0u;

            bool operator==(const DecalViewHistoryKey&) const = default;
        };
        struct DecalViewHistoryKeyHash {
            size_t operator()(const DecalViewHistoryKey& k) const {
                uint64_t h = k.ViewKey ^ (static_cast<uint64_t>(k.Width) << 32u) ^ static_cast<uint64_t>(k.Height);
                h ^= (h >> 33u);
                h *= 0xff51afd7ed558ccduLL;
                h ^= (h >> 33u);
                return static_cast<size_t>(h);
            }
        };
        struct ViewDecalCorrespondenceHistory {
            std::array<RHI::RHITexture, 2> Hashes;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            uint64_t DeviceEpoch = 0ull;
            uint32_t CurrSlot = 0u;
            bool HasPrevValid = false;
            bool PrevHadActiveDecals = false;
        };
        std::unordered_map<DecalViewHistoryKey, ViewDecalCorrespondenceHistory, DecalViewHistoryKeyHash> m_DecalViewHistories;
        RHI::RHITexture m_SubCaptureDecalHash;
        uint64_t m_LastViewKey = 0ull;
        uint32_t m_LastDecalDispatchWidth = 0u;
        uint32_t m_LastDecalDispatchHeight = 0u;
        const RHI::RHITexture* m_LastOpaqueSceneNormal = nullptr;
        RenderTransientCache m_TransientCache;
        RenderTransientBorrowScope m_TransientScope;
        std::array<uint64_t, static_cast<size_t>(RenderViewKind::Count)> m_TransientGenerationByView{};
        uint32_t m_LastFullResCopyCount = 0;

        std::unique_ptr<Passes::EnvironmentCoordinator> m_EnvironmentCoordinator;
        std::unique_ptr<Passes::CaptureCoordinator> m_CaptureCoordinator;
        std::unique_ptr<Passes::ForwardOpaquePass> m_ForwardOpaquePass;
        std::unique_ptr<Passes::TransparentAndRefractionPass> m_TransparentAndRefractionPass;
        std::unique_ptr<Passes::SkyboxAndResolvePass> m_SkyboxAndResolvePass;

        std::unique_ptr<Passes::GTAOPass> m_GTAOPass;
        std::unique_ptr<Passes::HiZGenerationPass> m_HiZPass;
        std::unique_ptr<Passes::ScreenSpaceReflectionPass> m_SSRPass;
        std::unique_ptr<Passes::PlanarReflectionPass> m_PlanarReflectionPass;
        std::unique_ptr<Passes::ReflectionCapturePass> m_ReflectionCapturePass;
        std::unique_ptr<Passes::SubsurfaceScatteringPass> m_SubsurfaceScatteringPass;
        std::unique_ptr<Passes::FroxelFogPass> m_FroxelFogPass;
        std::unique_ptr<Passes::PhysicalAtmospherePass> m_PhysicalAtmospherePass;
        std::unique_ptr<Passes::VolumetricCloudPass> m_VolumetricCloudPass;
        std::unique_ptr<Passes::WaterSimulationPass> m_WaterSimulationPass;
        std::unique_ptr<Passes::WaterCausticsPass> m_WaterCausticsPass;
        std::unique_ptr<Passes::WaterReflectionPass> m_WaterReflectionPass;
        std::unique_ptr<Passes::WaterRenderPass> m_WaterRenderPass;
        std::unique_ptr<Passes::UnderwaterPass> m_UnderwaterPass;
        std::unique_ptr<Passes::TerrainDeformationPass> m_TerrainDeformationPass;
        std::unique_ptr<Passes::TerrainHeightfieldPass> m_TerrainHeightfieldPass;
        std::unique_ptr<Passes::TerrainShadowPass> m_TerrainShadowPass;
        std::unique_ptr<Passes::DDGIPass> m_DDGIPass;
        std::unique_ptr<Passes::PostProcessPass> m_PostProcessPass;
        std::unique_ptr<Passes::ShadowPass> m_ShadowPass;
        std::unique_ptr<Passes::SceneDrawListBuilder> m_DrawListBuilder;
        std::unique_ptr<Passes::GeometrySurfacePass> m_GeometrySurfacePass;
        std::unique_ptr<Passes::ClusterLightCullPass> m_ClusterLightCullPass;
        std::unique_ptr<ClusterLightCuller> m_ClusterLightCuller;
        std::unique_ptr<Passes::DecalBufferPass> m_DecalBufferPass;
        std::unique_ptr<Passes::VSMRenderPass> m_VSMRenderPass;
        std::unique_ptr<Passes::VSMClusterCull> m_VSMClusterCull;
        std::unique_ptr<Passes::VSMShadowRaster> m_VSMShadowRaster;
        std::unordered_map<uint64_t, std::unique_ptr<VirtualShadowMapManager>> m_VSMManagersByView;
        std::unique_ptr<class ComputeSkinningArena> m_ComputeSkinningArena;
        std::unique_ptr<class RayTracingASManager> m_RayTracingASManager;
        std::unique_ptr<Passes::RayTracedShadowPass> m_RayTracedShadowPass;
        std::unique_ptr<Passes::RayTracedReflectionPass> m_RayTracedReflectionPass;
        std::unique_ptr<Passes::RTDebugViewPass> m_RTDebugViewPass;
        std::unique_ptr<Passes::VisibilityBufferScenePass> m_VisibilityBufferScenePass;
        EffectiveViewRouteDecision m_LastEffectiveViewRoute{};
        ReceiverSurfaceStats m_LastReceiverSurfaceStats{};
        bool m_SimulateBindlessTierZeroForTest = false;
        bool m_ForceVSMHWIndexedFallbackForTest = false;
        RHI::RHISkinningPalettePool m_SkinningPalettePool;
        RHI::RHIMorphDeltaArena m_MorphDeltaArena;

        struct GPUTimestampPassMeta {
            std::string Name;
            std::string Group;
            std::string Queue = "Graphics";
            double CPUTimeMs = 0.0;
            uint32_t DrawCalls = 0;
            uint32_t IndirectDrawCalls = 0;
            uint32_t Dispatches = 0;
            uint64_t TrianglesSubmitted = 0;
            uint64_t PrimitivesSubmitted = 0;
            bool HasQuery = false;
            uint32_t StartQuery = 0;
            uint32_t EndQuery = 0;
        };

        struct GPUTimestampSlot {
            nri::QueryPool* Pool = nullptr;
            RHI::RHIBuffer Readback;
            uint64_t ProfilerFrameIndex = 0;
            RHI::RHICompletionToken Completion;
            ViewContext* Context = nullptr;
            std::vector<GPUTimestampPassMeta> Passes;
            uint64_t VRAMCommittedBytes = 0;
            uint64_t VRAMBudgetBytes = 0;
            float TransientAliasingRatio = 1.0f;
            uint64_t TransientUnaliasedBytes = 0;
            uint64_t TransientAliasedBytes = 0;
            double AsyncQueueOverlapRatio = 0.0;
            double CommandRecordMs = 0.0;
            RenderDeferredTileBinningDiagnostic DeferredTileBinning{};
            uint32_t QueryCount = 0;
            bool Pending = false;
        };
        std::array<GPUTimestampSlot, 3> m_GPUTimestampSlots;
        size_t m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        uint32_t m_ActivePassEndQuery = UINT32_MAX;
        size_t m_NextGPUTimestampSlot = 0;
        GPUTimingFrame m_LastGPUTimingFrame;
        double m_LastGPUTimestampMilliseconds = 0.0;

        RHI::RHITexture* m_IntermediateHDRTarget = nullptr;
        std::weak_ptr<RHI::RHIViewTargets> m_ActiveViewTargets;
        struct ImplicitViewTarget {
            std::shared_ptr<RHI::RHIViewTargets> Targets;
            RHI::RHIResourceHandle Color;
        };
        std::array<ImplicitViewTarget, SecondaryViewCount + 1> m_ImplicitViews;
        RHI::RHITexture* GetActiveTarget(RHI::RHIViewTarget slot) const {
            auto targets = m_ActiveViewTargets.lock(); return targets ? targets->Get(slot) : nullptr;
        }

        RHI::RHITexture* m_IntermediateFXAATarget = nullptr;
        RHI::RHITexture* m_MSAAColorTarget = nullptr;
        RHI::RHITexture* m_MSAADepthTarget = nullptr;
        uint8_t m_CurrentMSAASamples = 1;

        std::unique_ptr<Passes::VFXSimulationPass> m_VFXSimulationPass;
        std::unique_ptr<Passes::VFXParticleLightPass> m_VFXParticleLightPass;
        std::unique_ptr<Passes::VFXViewPreparePass> m_VFXViewPreparePass;
        std::unique_ptr<Passes::VFXTranslucentPass> m_VFXTranslucentPass;
        uint64_t m_LastVFXViewKey = 0ull;
        std::optional<uint32_t> m_TestClusterMaxPerClusterOverride;
        std::optional<uint32_t> m_TestClusterMaxTotalIndicesOverride;
        std::unique_ptr<RHIPhysicsDebugRenderer> m_PhysicsDebugRenderer;
        std::unique_ptr<RHIObjectPicker> m_ObjectPicker;
        std::unique_ptr<UnifiedGeometryArena> m_GeometryArena;
        std::unique_ptr<GPUInstanceStream> m_InstanceStream;
        struct CachedInMemoryVPAG {
            uint64_t Revision = 0ull;
            uint32_t AssetID = 0u;
        };
        std::unique_ptr<VirtualGeometryStreamer> m_VirtualGeometryStreamer;
        std::unordered_map<std::string, uint32_t> m_VPAGPathCache;
        std::unordered_map<uint64_t, CachedInMemoryVPAG> m_InMemoryVPAGCache;
        std::unique_ptr<IRenderPass> m_VGUpdatePass;
        std::unique_ptr<IRenderPass> m_VGFeedbackPass;
        uint32_t m_VGFrameCounter = 0u;

        ViewContext m_ViewContext;
        std::array<ViewContext, SecondaryViewCount> m_SecondaryViewContexts;
        std::unordered_map<uint64_t, std::unique_ptr<ViewContext>> m_KeyedViewContexts;
        std::unordered_map<uint64_t, ImplicitViewTarget> m_KeyedImplicitViews;
        struct SubRectScratch {
            std::shared_ptr<RHI::RHITexture> Color;
            std::shared_ptr<RHI::RHITexture> Depth;
            uint64_t DeviceEpoch = 0;
        };
        std::unordered_map<uint64_t, SubRectScratch> m_SubRectScratches;
        RHI::RHIFrameContext m_SubRectCopyFrame;
        ViewContext* m_ProductViewContext = &m_ViewContext;
        RHI::RHICompletionToken m_LastProductViewCompletion;
        ViewContext m_CaptureViewContext;
        ViewContext m_PlanarViewContext;
        RenderPassScheduler m_PassScheduler;
        RenderFeatureRegistry m_FeatureRegistry;
        TrackedTempArena m_FrameBlackboardArena{ 256ull * 1024ull, MemoryDomain::RenderExtractionScratch };
        bool m_BlackboardArenaInUse = false;
        RenderGraph m_FrameGraph;
        bool m_FrameGraphInUse = false;

        LightingService m_LightingService;
        LightTextureCache m_LightTextures;
        ReflectionService m_ReflectionService;
        GIService m_GIService;
        LightingFrame m_LastLightingFrame;
        ReflectionFrame m_LastReflectionFrame;
        GIFrame m_LastGIFrame;

        bool m_LastRenderSucceeded = false;
        RHI::RHICompletionToken m_LastCompletion;

        uint32_t m_LastDrawCallCount = 0;
        uint32_t m_LastRenderedEntityCount = 0;
        uint64_t m_LastStreamedTransformBytes = 0;
        DrawBatchStats m_LastDrawBatchStats{};

        RenderWorld m_LastPresentedPickWorld;
        PerspectiveCamera m_LastPresentedPickCamera;
        LODPickSnapshot m_LastPresentedPickLODs;
        uint32_t m_LastPresentedPickWidth = 0;
        uint32_t m_LastPresentedPickHeight = 0;
        uint32_t m_LastPresentedOutputWidth = 0;
        uint32_t m_LastPresentedOutputHeight = 0;
        float m_LastPresentedRenderScale = 1.0f;
        uint64_t m_LastPresentedPickDeviceEpoch = 0;
        bool m_HasLastPresentedPickWorld = false;

        RHI::RHIVideoMemoryInfo m_CachedMainVRAMInfo{};
        uint64_t m_CachedMainVRAMDeviceEpoch = 0;
        int64_t m_CachedMainVRAMTimestampNs = 0;
        bool m_HasCachedMainVRAMInfo = false;

        uint64_t m_LastLoggedSkinningRTEpoch = 0;
        uint64_t m_LastLoggedSkinningRTRevision = UINT64_MAX;

        InitProgressCallback m_InitProgressCallback;
        bool m_Initialized = false;
    };

}
