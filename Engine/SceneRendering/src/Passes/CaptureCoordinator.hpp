#pragma once

#include <Kite/RHISceneRenderer.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite::Passes {
    struct ReflectionCaptureTargets;
    class PlanarReflectionPass;
    class ReflectionCapturePass;
    class EnvironmentCoordinator;
    class ForwardOpaquePass;
    class SkyboxAndResolvePass;
    class SceneDrawListBuilder;

    struct CaptureHostFrameRefs {
        nri::Format* CurrentColorFormat = nullptr;
        nri::Format* CurrentDepthFormat = nullptr;
        uint8_t* CurrentMSAASamples = nullptr;
        std::weak_ptr<RHI::RHIViewTargets>* ActiveViewTargets = nullptr;
        RHI::RHITexture** MSAAColorTarget = nullptr;
        RHI::RHITexture** MSAADepthTarget = nullptr;
        RHI::RHITexture** IntermediateHDRTarget = nullptr;
        RHI::RHITexture** IntermediateFXAATarget = nullptr;
        RHI::RHITexture** OpaqueSceneColor = nullptr;
        RHI::RHITexture** OpaqueSceneDepth = nullptr;
        RHI::RHITexture** ParticleSceneDepth = nullptr;
        RHI::RHITexture** OpaqueSceneNormal = nullptr;
        RHI::RHITexture** ScreenStorageTarget = nullptr;
        const RHI::RHITexture** LastStage1ReceiverNormal = nullptr;
        const RHI::RHITexture** LastStage1ReceiverMask = nullptr;
        const RHI::RHITexture** LastDecalDBufferBaseColor = nullptr;
        const RHI::RHITexture** LastDecalDBufferNormal = nullptr;
        const RHI::RHITexture** LastDecalDBufferRoughMetal = nullptr;
        const RHI::RHITexture** LastDecalCorrespondence = nullptr;
        const RHI::RHITexture** LastPrevDecalCorrespondence = nullptr;
        RHI::RHIResourceLayout* LastDecalDBufferLayout = nullptr;
        uint32_t* LastDecalDispatchWidth = nullptr;
        uint32_t* LastDecalDispatchHeight = nullptr;
        EffectiveViewRouteDecision* LastEffectiveViewRoute = nullptr;
        LightingFrame* LastLightingFrame = nullptr;
        ReflectionFrame* LastReflectionFrame = nullptr;
        GIFrame* LastGIFrame = nullptr;
        uint32_t* LastDrawCallCount = nullptr;
        uint32_t* LastRenderedEntityCount = nullptr;
        uint64_t* LastStreamedTransformBytes = nullptr;
        bool* LastRenderSucceeded = nullptr;
        RHI::RHICompletionToken* LastCompletion = nullptr;
        const RHI::RHICompletionToken* LastProductViewCompletion = nullptr;
        const bool* Initialized = nullptr;
    };

    class CaptureCoordinator {
    private:
        struct PendingCaptureJob;
        struct CachedWorldMeshStamps;
        struct CaptureMaterialSummary;
        struct CaptureFrameMemo;
        struct DynamicCaptureViewCache;
        struct PublishedPlanarEntry;
        struct PlanarCaptureViewCache;
        friend struct FrameCacheScope;

    public:
        struct CaptureSessionState {
            bool Active = false;
            uint32_t FaceIndex = 0;
            uint32_t Resolution = 0;
            bool FlipHorizontal = true;
            bool IncludeTransparent = false;
            bool IncludeParticles = false;
            bool IncludeEditorOverlays = false;
            std::shared_ptr<RHI::RHITexture> CandidateCubemap;
            RHI::RHITexture* SourceFace = nullptr;
            RHI::RHITexture* OrientedFace = nullptr;
        };

        struct PlanarCaptureSessionState {
            bool Active = false;
            bool ReverseWinding = false;
            bool IncludeTransparent = false;
            bool IncludeParticles = false;
            bool IncludeEditorOverlays = false;
            uint64_t ExcludeEntityID = 0;
            RHI::RHITexture* TargetColor = nullptr;
            RHI::RHITexture* TargetDepth = nullptr;
            glm::vec4 WorldPlane{ 0.0f, 1.0f, 0.0f, 0.0f };
        };

        struct ActivePlanarResolveState {
            bool ValidForResolve = false;
            bool WaterOnlyCapture = false;
            std::string ReflectorKey;
            RenderPlanarReflector Reflector{};
            glm::mat4 ReflectedViewProj{ 1.0f };
            RHI::RHIResourceHandle PublishedColorHandle{};
        };

        CaptureCoordinator();
        ~CaptureCoordinator();

        CaptureCoordinator(const CaptureCoordinator&) = delete;
        CaptureCoordinator& operator=(const CaptureCoordinator&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();

        void BindHost(RHISceneRenderer& renderer,
                      RHI::RHIDevice* device,
                      EnvironmentCoordinator& envCoordinator,
                      ForwardOpaquePass& forwardPass,
                      SkyboxAndResolvePass& skyboxPass,
                      SceneDrawListBuilder& drawListBuilder,
                      ReflectionCapturePass* reflectionCapturePass,
                      PlanarReflectionPass* planarReflectionPass,
                      ReflectionService* reflectionService,
                      CustomProgramCache* customProgramCache,
                      const CaptureHostFrameRefs& hostRefs);

        void BindDevice(RHI::RHIDevice* device) { m_Device = device; }

        struct FrameCacheScope {
            explicit FrameCacheScope(CaptureCoordinator& owner);
            ~FrameCacheScope();
            FrameCacheScope(const FrameCacheScope&) = delete;
            FrameCacheScope& operator=(const FrameCacheScope&) = delete;
            void SelectSecondaryView(size_t viewIndex, bool overrideDynamicCache);
        private:
            CaptureCoordinator& m_Owner;
            DynamicCaptureViewCache* m_PreviousDynamic = nullptr;
            PlanarCaptureViewCache* m_PreviousPlanar = nullptr;
            CaptureFrameMemo* m_PreviousMemo = nullptr;
            std::unique_ptr<CaptureFrameMemo> m_Memo;
        };

        static std::string ResolveDynamicProbeKey(const RenderReflectionProbe& probe);
        static std::string ResolveDynamicProbeKey(uint64_t entityID, UUID stableUUID = 0);
        static std::string ResolvePlanarReflectorKey(const RenderPlanarReflector& reflector);
        static std::string ResolvePlanarReflectorKey(uint64_t entityID, UUID stableUUID = 0);

        ReflectionCaptureDomainStamps ComputeDynamicCaptureDomainStamps(
            const RenderWorld& world,
            const RenderReflectionProbe& probe,
            const SceneRenderSettings& settings) const;

        uint64_t ComputeDynamicCaptureStamp(
            const RenderWorld& world,
            const RenderReflectionProbe& probe,
            const SceneRenderSettings& settings) const;

        PlanarReflectionDomainStamps ComputePlanarCaptureDomainStamps(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            uint32_t targetWidth,
            uint32_t targetHeight,
            const SceneRenderSettings& settings) const;

        DynamicReflectionCaptureResult CaptureDynamicReflectionProbe(
            const RenderWorld& world,
            const RenderReflectionProbe& probe,
            const SceneRenderSettings& settings,
            const ReflectionCaptureContract::ReflectionCapturePolicy* policyOverride);

        PlanarReflectionCaptureResult CapturePlanarReflection(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            RHI::RHITexture* targetColor,
            RHI::RHITexture* targetDepth,
            const SceneRenderSettings& settings,
            const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride);

        PlanarReflectionCaptureResult CapturePlanarReflectionToTargets(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            RHI::RHIViewTargets& viewTargets,
            const SceneRenderSettings& settings,
            const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride);

        void ScheduleDynamicReflectionCaptures(
            const RenderWorld& world,
            const glm::vec3& cameraPosition,
            const SceneRenderSettings& requestedSettings);

        void SchedulePlanarReflectionCaptures(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const SceneRenderSettings& requestedSettings,
            RHI::RHIViewTargets* viewTargets);

        void RequestDynamicReflectionCapture(const std::string& probeKey);
        void InvalidateDynamicReflectionProbe(const std::string& probeKey, const std::string& reason);
        std::shared_ptr<const DynamicReflectionProbeGeneration> GetDynamicReflectionProbe(const std::string& probeKey) const;
        std::optional<DynamicReflectionProbeStatus> GetDynamicReflectionProbeStatus(const std::string& probeKey) const;
        DynamicReflectionCaptureCacheStats GetDynamicReflectionCaptureCacheStats() const;
        void SetDynamicReflectionCaptureCacheBudget(uint64_t budgetBytes);
        void ClearDynamicCaptureBudgetOverride();
        void ClearDynamicReflectionProbes();
        const DynamicReflectionCaptureResult& GetLastDynamicCaptureResult() const;

        void RequestPlanarReflectionCapture(const std::string& reflectorKey);
        void InvalidatePlanarReflection(const std::string& reflectorKey, const std::string& reason);
        std::optional<PlanarReflectionCaptureStatus> GetPlanarReflectionStatus(const std::string& reflectorKey) const;
        PlanarReflectionCacheStats GetPlanarReflectionCacheStats() const;
        void ClearPlanarReflectionCaptures();
        const PlanarReflectionCaptureResult& GetLastPlanarCaptureResult() const;

        bool IsCaptureFeedbackTexture(const RHI::RHITexture& texture) const;
        void FillCaptureFeedbackHandles(const nri::Texture*& outPlanarTargetColor,
                                        const nri::Texture*& outCaptureCandidateCubemap,
                                        std::span<const RHI::RHIResourceHandle>& outDynamicHandles) const;

        bool IsAnySessionActive() const { return m_CaptureSession.Active || m_PlanarSession.Active; }
        CaptureSessionState& GetCaptureSession() { return m_CaptureSession; }
        const CaptureSessionState& GetCaptureSession() const { return m_CaptureSession; }
        PlanarCaptureSessionState& GetPlanarSession() { return m_PlanarSession; }
        const PlanarCaptureSessionState& GetPlanarSession() const { return m_PlanarSession; }
        const ActivePlanarResolveState& GetPlanarResolveState() const;

        bool& GetCaptureRenderSucceeded() { return m_CaptureRenderSucceeded; }
        bool GetCaptureRenderSucceeded() const { return m_CaptureRenderSucceeded; }
        RHI::RHICompletionToken& GetCaptureLastCompletion() { return m_CaptureLastCompletion; }
        const RHI::RHICompletionToken& GetCaptureLastCompletion() const { return m_CaptureLastCompletion; }

        bool& GetPlanarRenderSucceeded() { return m_PlanarRenderSucceeded; }
        bool GetPlanarRenderSucceeded() const { return m_PlanarRenderSucceeded; }
        RHI::RHICompletionToken& GetPlanarLastCompletion() { return m_PlanarLastCompletion; }
        const RHI::RHICompletionToken& GetPlanarLastCompletion() const { return m_PlanarLastCompletion; }

        ReflectionPublication LookupDynamicProbeForPublication(
            const std::string& probeKey,
            const RenderReflectionProbe& cand,
            uint64_t currentEpoch,
            bool canReadDynamicProbes,
            const std::optional<RenderWorld::SceneIdentity>& probeSource,
            std::shared_ptr<RHI::RHITexture>& outResolvedTexture,
            ReflectionProbePublication& outEntryPub);
        void MarkDynamicProbeUsed(const std::string& probeKey);
        std::shared_ptr<RHI::RHITexture> GetDynamicProbeCubemapForSlot(const std::string& probeKey, uint64_t currentEpoch) const;
        std::shared_ptr<RHI::RHITexture> GetDynamicProbeTextureForSlot(
            const std::string& probeKey,
            uint64_t currentEpoch,
            ReflectionProbeStorageMode* outMode = nullptr,
            uint32_t* outOctMip0Size = nullptr,
            uint64_t* outResidentBytes = nullptr,
            uint64_t* outEquivalentCubeBytes = nullptr,
            std::string* outFallbackReason = nullptr) const;
        OctahedralPrefilterStats GetOctahedralPrefilterStats() const;
        bool PrefilterCubemapToOctahedral(
            RHI::RHITexture& sourceCubemap,
            RHI::RHITexture& dstOctahedral,
            uint32_t srcResolution,
            uint32_t srcMipCount,
            uint32_t octMip0FullSize,
            uint32_t octMipCount,
            bool isAlreadyPrefiltered,
            std::string* outDiagnostic = nullptr);
        bool HasDynamicSceneMatch(const RenderWorld::SceneIdentity& probeSource) const;

        struct CaptureViewStateGuard;

    private:
        bool WaitForDeviceToken(RHI::RHICompletionToken& token);
        void PreparePrefilterTimestampSlot(size_t kindIndex);
        void RecordPrefilterTimestampStart(RHI::RHICommandBuffer& cmd, size_t kindIndex);
        void RecordPrefilterTimestampEnd(RHI::RHICommandBuffer& cmd, size_t kindIndex);
        void MarkPrefilterTimestampSubmitted(size_t kindIndex, const RHI::RHICompletionToken& token);
        void ResolvePrefilterTimestampSlot(size_t kindIndex) const;
        uint64_t EffectiveDynamicCaptureBudgetBytes(const SceneRenderSettings& settings) const;
        bool CompileCubemapPrefilterShaders(RHI::RHIDevice& device);
        bool CompileOctahedralPrefilterShaders(RHI::RHIDevice& device);
        bool CreateCubemapPrefilterPipelineLayout();
        bool CreateCubemapPrefilterPipelines();
        bool CreateOctahedralPrefilterPipelines();
        bool RecordDownsampleCubeMips(
            RHI::RHICommandBuffer& commands,
            RenderGraph& graph,
            RHI::RHIDescriptorPool& pool,
            const std::vector<nri::DescriptorSet*>& sets,
            std::array<RHI::RHIBuffer, 5u * 2>& slotConstants,
            RHI::RHITexture& rawCubemap,
            uint32_t resolution,
            uint32_t mipCount,
            std::string* outDiagnostic);
        bool PrefilterCapturedCubemap(
            RHI::RHITexture& rawCubemap,
            RHI::RHITexture& prefilteredCubemap,
            uint32_t resolution,
            uint32_t mipCount,
            std::string* outDiagnostic = nullptr);

        bool SynchronizeDynamicCaptureCacheState(const RenderWorld& world);
        void EvictDynamicProbeEntry(const std::string& probeKey, const std::string& reason);
        bool EnforceDynamicCaptureCacheBudget(const std::string& incomingKey,
                                              uint64_t incomingBytes,
                                              uint64_t budgetBytes,
                                              std::string* outReason);
        bool ValidateDynamicCaptureSetup(const RenderReflectionProbe& probe,
                                         const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
                                         uint32_t* outPrefilterMips,
                                         std::string* outDiagnostic) const;
        DynamicReflectionCaptureResult RecordDynamicCaptureFailure(const std::string& probeKey,
                                                                   const RenderReflectionProbe& probe,
                                                                   uint64_t targetInputStamp,
                                                                   const std::string& diagnostic,
                                                                   uint32_t capturedFaces,
                                                                   bool suppressAutoRetry);
        DynamicReflectionCaptureResult PublishDynamicProbeGeneration(const std::string& probeKey,
                                                                     const RenderReflectionProbe& probe,
                                                                     const ReflectionCaptureDomainStamps& domainStamps,
                                                                     uint64_t inputStampValue,
                                                                     uint32_t resolution,
                                                                     uint32_t prefilterMips,
                                                                     uint64_t cachedBytes,
                                                                     uint64_t residentBytes,
                                                                     ReflectionProbeStorageMode effectiveMode,
                                                                     uint32_t octMip0Size,
                                                                     const std::string& fallbackReason,
                                                                     const std::shared_ptr<RHI::RHITexture>& rawCubemap,
                                                                     const std::shared_ptr<RHI::RHITexture>& prefilteredCubemap,
                                                                     const std::shared_ptr<RHI::RHITexture>& prefilteredOctahedral);
        bool FinalizeAndPublishDynamicProbe(
            const std::string& probeKey,
            const RenderReflectionProbe& probe,
            const ReflectionCaptureDomainStamps& domainStamps,
            uint64_t inputStampValue,
            const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
            const SceneRenderSettings& settings,
            uint32_t prefilterMips,
            uint64_t effectiveBudget,
            const std::shared_ptr<RHI::RHITexture>& rawCubemap,
            DynamicReflectionCaptureResult* outResult,
            std::string* outFailureDiagnostic);
        bool CaptureSingleProbeFace(const RenderWorld& filteredWorld,
                                    const RenderReflectionProbe& probe,
                                    const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
                                    const SceneRenderSettings& captureSettings,
                                    const std::shared_ptr<RHI::RHITexture>& candidateRawCubemap,
                                    uint32_t faceIndex,
                                    std::string* outDiagnostic);

        bool SynchronizePlanarCaptureCacheState(const RenderWorld& world);
        bool EnsureCapturePrefilterSlotBuffers(size_t slotIndex);
        PlanarReflectionCaptureResult CapturePlanarReflectionInternal(
            const RenderWorld& world,
            const PerspectiveCamera& mainCamera,
            const RenderPlanarReflector& reflector,
            RHI::RHITexture* targetColor,
            RHI::RHITexture* targetDepth,
            const SceneRenderSettings& settings,
            const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride,
            bool waitForCompletion);
        bool AcquirePlanarScratchSlot(uint32_t targetW,
                                      uint32_t targetH,
                                      RHI::RHITextureFormat colorFormat,
                                      RHI::RHITextureFormat depthFormat,
                                      std::string* outDiagnostic);
        bool PublishPlanarScratchCopy(RHI::RHITexture& srcColor, RHI::RHITexture& dstColor, std::string* outDiagnostic);

        RHISceneRenderer* m_Renderer = nullptr;
        RHI::RHIDevice* m_Device = nullptr;
        EnvironmentCoordinator* m_Env = nullptr;
        ForwardOpaquePass* m_ForwardPass = nullptr;
        SkyboxAndResolvePass* m_SkyboxPass = nullptr;
        SceneDrawListBuilder* m_DrawListBuilder = nullptr;
        ReflectionCapturePass* m_ReflectionCapturePass = nullptr;
        PlanarReflectionPass* m_PlanarReflectionPass = nullptr;
        ReflectionService* m_ReflectionService = nullptr;
        CustomProgramCache* m_CustomProgramCache = nullptr;

        static constexpr uint32_t MaxCapturePrefilterMips = 5u;
        static constexpr size_t SecondaryViewCount = static_cast<size_t>(RenderViewKind::Count) - 1;
        static constexpr size_t kPlanarScratchSlots = 3u;
        CaptureHostFrameRefs m_HostRefs{};
        bool m_Initialized = false;
        std::unique_ptr<ReflectionCaptureTargets> m_CaptureTargets;
        RHI::RHIPipelineLayout m_CapturePrefilterPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_CaptureDownsamplePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_CapturePrefilterPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_OctahedralPrefilterPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_OctahedralBorderPipeline;
        RHI::RHIShaderBytecode m_CaptureDownsampleComputeShader;
        RHI::RHIShaderBytecode m_CapturePrefilterComputeShader;
        RHI::RHIShaderBytecode m_OctahedralPrefilterComputeShader;
        RHI::RHIShaderBytecode m_OctahedralBorderComputeShader;
        RHI::RHISampler m_CapturePrefilterSampler;
        RHI::RHIDescriptorRing m_CapturePrefilterRing;
        RHI::RHIDescriptorRing m_PlanarCopyRing;
        RHI::RHIBufferRing m_PlanarCopyConstantRing;
        std::vector<std::array<RHI::RHIBuffer, MaxCapturePrefilterMips * 2>> m_CapturePrefilterConstantSlots;

        CaptureSessionState m_CaptureSession{};
        PlanarCaptureSessionState m_PlanarSession{};
        std::shared_ptr<RHI::RHIViewTargets> m_PlanarScratchViewTargets;
        bool m_CaptureRenderSucceeded = false;
        RHI::RHICompletionToken m_CaptureLastCompletion;
        bool m_PlanarRenderSucceeded = false;
        RHI::RHICompletionToken m_PlanarLastCompletion;

        mutable CaptureFrameMemo* m_ActiveCaptureMemo = nullptr;
        std::unique_ptr<DynamicCaptureViewCache> m_MainDynamicCache;
        std::array<std::unique_ptr<DynamicCaptureViewCache>, SecondaryViewCount> m_SecondaryDynamicCaches;
        DynamicCaptureViewCache* m_DynamicViewCache = nullptr;

        std::unique_ptr<PlanarCaptureViewCache> m_MainPlanarCache;
        std::array<std::unique_ptr<PlanarCaptureViewCache>, SecondaryViewCount> m_SecondaryPlanarCaches;
        PlanarCaptureViewCache* m_PlanarViewCache = nullptr;

        struct PlanarScratchSlot {
            RHI::RHITexture Color;
            RHI::RHITexture Depth;
            RHI::RHICompletionToken LastCompletion{};
        };
        struct PrefilterTimestampSlot {
            nri::QueryPool* Pool = nullptr;
            RHI::RHIBuffer Readback;
            RHI::RHICompletionToken PendingCompletion{};
            mutable bool Pending = false;
        };
        mutable std::array<PrefilterTimestampSlot, 2> m_PrefilterTimestampSlots;
        mutable std::array<double, 2> m_LastPrefilterGpuMs{ 0.0, 0.0 };
        std::array<PlanarScratchSlot, kPlanarScratchSlots> m_PlanarScratchSlots;
        size_t m_ActivePlanarScratchSlot = 0;
        uint64_t m_NextPlanarGenerationID = 1;
        uint64_t m_NextDynamicCaptureGenerationID = 1;
        uint64_t m_CaptureLRUClock = 0;
        uint64_t m_DynamicCaptureBudgetOverrideBytes = 0;
        bool m_HasDynamicCaptureBudgetOverride = false;
        std::vector<std::string> m_ScheduledReflectionProbeKeys;
        bool m_CaptureInProgress = false;
        std::vector<RHI::RHIResourceHandle> m_DynamicCaptureTextures;
    };
}
