#pragma once

#include <Kite/Export.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {
    struct ResolvedSurface;
    enum class SurfaceEvaluation : uint8_t;
    struct MaterialSurfaceDiagnostic {
        uint32_t EntityID = 0;
        uint64_t Generation = 0, ShaderGeneration = 0;
        SurfaceEvaluation Evaluation{};
        uint32_t UnsupportedFeatures = 0;
        bool Valid = false;
        bool Fallback = false;
        std::string Reason;
    };

    enum class DiagnosticStatus : uint8_t { NotRun, Success, Fallback, Failed };
    enum class DiagnosticValidity : uint8_t { Unknown, Valid, Unavailable, Invalid };

    struct PercentileStats {
        double P50 = 0.0;
        double P95 = 0.0;
        double P99 = 0.0;
        double Max = 0.0;
        double Avg = 0.0;
        uint32_t SampleCount = 0;
    };

    KITE_API std::string ClassifyRenderPassGroup(std::string_view passName);

    struct RenderPassDiagnostic {
        std::string Name;
        std::string Group;
        DiagnosticStatus Status = DiagnosticStatus::NotRun;
        DiagnosticValidity GPUValidity = DiagnosticValidity::Unknown;
        double CPUTimeMilliseconds = 0.0;
        double GPUTimeMilliseconds = 0.0;
        uint32_t DrawCalls = 0;
        uint32_t IndirectDrawCalls = 0;
        uint32_t Dispatches = 0;
        uint64_t TrianglesSubmitted = 0;
        uint64_t TrianglesRendered = 0;
        uint64_t PrimitivesSubmitted = 0;
        std::string Reason;
    };

    struct RenderSkinningRTDiagnostic {
        uint32_t TotalVisibleSkins = 0;
        uint32_t VertexShaderSkinnedCount = 0;
        uint32_t ComputePreDeformedCount = 0;
        uint32_t DeferredRTOmittedCount = 0;
        uint32_t SkinnedDrawCount = 0;
        uint32_t PaletteUsedJoints = 0;
        uint32_t PaletteCapacityJoints = 0;
        std::string OmissionReason;
        std::string DDGICapturePolicy;
    };

    struct EffectiveRouteReport {
        std::string EffectiveGeometryRoute;
        std::string EffectiveIndirectCountMode;
        std::string EffectiveLightingRoute;
        std::string EffectiveMaterialRoute;
        std::string EffectiveSkinningRoute;
        std::string EffectiveRayTracingMode;
        std::string EffectiveProbeStorageMode;
        std::string EffectiveDecalRoute;
        std::string EffectiveShadowRoute;
        std::string ProbeStorageSummary;
        std::string Summary;
        std::string GeometryReason;
        std::string IndirectCountReason;
        std::string LightingReason;
        std::string MaterialReason;
        std::string SkinningReason;
        std::string RayTracingReason;
        std::string ProbeStorageReason;
        std::string DecalRouteReason;
        std::string ShadowRouteReason;
    };

    struct RenderDecalDiagnostic {
        uint32_t ActiveDecalCount = 0;
        uint32_t OmittedViewDecalCount = 0;
        uint32_t TileOverflowCount = 0;
        uint32_t MaxTileOccupancy = 0;
        std::string EffectiveDecalRoute = "BypassedIdle";
        std::string ProbeStorageSummary = "Cubemap";
    };

    struct RenderNaniteDiagnostic {
        bool Active = false;
        bool TwoStageResolveActive = false;
        bool SWRasterActive = false;
        bool SWUsesBufferFallback = false;
        bool MeshShaderRouteActive = false;
        bool StreamingActive = false;
        std::string VisualizeMode = "None";
        uint32_t EligibleVisDrawCount = 0;
        uint32_t FallbackForwardDrawCount = 0;
        uint32_t SkeletalForwardDrawCount = 0;
        uint32_t MaterialGraphBindlessDrawCount = 0;
        uint32_t DAGCandidateInstances = 0;
        uint32_t ActiveCullBucketMask = 0;
        uint32_t ActiveWPOPassCount = 0;
        uint64_t VisBufferBytes = 0;
        uint64_t PagePoolUsedBytes = 0;
        uint64_t PagePoolBudgetBytes = 0;
        uint32_t ResidentPages = 0;
        uint32_t TotalPagesEvicted = 0;
        uint32_t WaitingDependencyPages = 0;
        uint64_t TotalPagesRequested = 0;
        uint64_t TotalPagesUploaded = 0;
        uint32_t RegisteredStreamingAssets = 0;
        uint64_t StreamingAsyncCopiesCompleted = 0;
        uint32_t VirtualSplatResidentPages = 0;
        uint32_t VirtualSplatCapacityPages = 0;
        uint64_t VirtualSplatBytes = 0;
        uint64_t VirtualSplatEvictions = 0;
        bool     TessellationActive = false;
        uint32_t TessellatedInstanceCount = 0;
        uint64_t TessellationDiceQueueBytes = 0;
    };

    struct RenderVSMDiagnostic {
        bool Active = false;
        uint32_t ActiveDirectionalClipmaps = 0;
        uint32_t ActiveLocalVSMViews = 0;
        uint32_t RequestedPages = 0;
        uint32_t CachedPagesReused = 0;
        uint32_t DirtyPagesInvalidated = 0;
        uint32_t PhysicalPagesAllocated = 0;
        uint32_t PhysicalPoolCapacityPages = 0;
        uint32_t OverflowDowngradedPages = 0;
        float CacheHitRate = 0.0f;
        uint64_t PhysicalPoolBytes = 0;
        uint64_t PhysicalPoolBudgetBytes = 0;
        std::string EffectiveShadowRoute = "M23CascadedAndLocal";
    };

    struct RenderSkeletalNaniteDiagnostic {
        bool Active = false;
        uint32_t ActiveSkinCount = 0;
        uint32_t DeformedVertexCount = 0;
        uint32_t DeformedClusterCount = 0;
        uint32_t FallbackToSpace6Count = 0;
        uint64_t DeformedArenaUsedBytes = 0;
        uint64_t DeformedArenaCapacityBytes = 0;
        uint64_t DeformedArenaBudgetBytes = 0;
    };

    struct RenderMultiQueueDiagnostic {
        bool AsyncComputeSupported = false;
        bool AsyncCopySupported = false;
        bool AsyncComputeUsed = false;
        uint32_t AsyncComputeBatchCount = 0;
        uint32_t CrossQueueFenceWaits = 0;
        uint32_t AsyncCopySubmissionCount = 0;
        uint64_t AsyncPSOSubmitted = 0;
        uint64_t AsyncPSOCompleted = 0;
        uint64_t AsyncPSOPending = 0;
        uint32_t InternalRenderWidth = 0;
        uint32_t InternalRenderHeight = 0;
        uint32_t OutputDisplayWidth = 0;
        uint32_t OutputDisplayHeight = 0;
        float RenderScale = 1.0f;
        std::string LastBreadcrumbSummary;
    };

    struct RenderDDGIDiagnostic {
        bool Active = false;
        uint32_t CascadeCount = 0;
        uint32_t ProbesPerCascade = 0;
        uint32_t TotalProbeCount = 0;
        uint32_t UpdatedProbeCount = 0;
        uint32_t PendingDirtyCount = 0;
        uint32_t ActiveProbeCount = 0;
        uint32_t RelocatedProbeCount = 0;
        uint32_t InactiveProbeCount = 0;
        uint64_t AtlasBytes = 0;
        bool ProbeRelocationEnabled = false;
        bool ProbeClassificationEnabled = false;
        bool CoarseLODCaptureEnabled = false;
        bool RTRequestedFallbackActive = false;
        std::string EffectiveBackend = "RasterCapture";
        std::string Diagnostic;
    };

    struct RenderDeferredTileBinningDiagnostic {
        bool Active = false;
        bool TelemetryValid = false;
        uint32_t TotalTiles = 0;
        uint32_t SimpleTiles = 0;
        uint32_t ExtendedTiles = 0;
        uint32_t SkippedTiles = 0;
        uint32_t OverflowTiles = 0;
        uint32_t MaxTileCapacity = 0;
        uint32_t Flags = 0;
        bool FallbackToFullExtended = false;
    };

    struct RenderRayTracingDiagnostic {
        bool Active = false;
        bool RayQuerySupported = false;
        bool PipelineSupported = false;
        bool OpacityMicromapSupported = false;
        uint32_t HardwareTier = 0u;
        bool FallbackActive = false;
        std::string EffectiveMode = "OffRasterFallback";
        uint32_t CachedStaticBLASCount = 0u;
        uint32_t ActiveDynamicBLASRefits = 0u;
        uint32_t TLASInstanceCount = 0u;
        uint32_t CulledInstanceCount = 0u;
        uint32_t MaterialLUTEntryCount = 0u;
        uint32_t PendingCompactionCount = 0u;
        uint64_t BLASMemoryBytes = 0u;
        uint64_t TLASMemoryBytes = 0u;
        uint64_t ScratchMemoryBytes = 0u;
        bool ShadowPassActive = false;
        bool ReflectionPassActive = false;
        bool DDGIActive = false;
        std::string Diagnostic;
    };

    struct RenderFrameDiagnostics {
        uint64_t FrameIndex = 0;
        uint64_t ResolvedGPUFrameIndex = 0;
        uint64_t TargetGeneration = 0;
        uint64_t MaterialGeneration = 0;
        DiagnosticValidity GPUValidity = DiagnosticValidity::Unknown;
        double TotalCPUTimeMilliseconds = 0.0;
        double GPUTimeMilliseconds = 0.0;
        uint32_t DrawCalls = 0;
        uint32_t IndirectDrawCalls = 0;
        uint32_t Dispatches = 0;
        uint64_t TotalTrianglesSubmitted = 0;
        uint64_t TotalTrianglesRendered = 0;
        uint64_t TotalPrimitivesSubmitted = 0;
        uint64_t VRAMCommittedBytes = 0;
        uint64_t VRAMBudgetBytes = 0;
        bool VRAMQueryValid = false;
        uint64_t TransientUnaliasedBytes = 0;
        uint64_t TransientAliasedBytes = 0;
        float TransientAliasingRatio = 1.0f;
        PercentileStats CPUPercentiles{};
        PercentileStats GPUPercentiles{};
        std::vector<RenderPassDiagnostic> Passes;
        std::vector<MaterialSurfaceDiagnostic> Materials;
        std::vector<std::string> Fallbacks;
        std::vector<std::string> Errors;
        RenderSkinningRTDiagnostic SkinningRT{};
        EffectiveRouteReport EffectiveRoute{};
        RenderDecalDiagnostic DecalTelemetry{};
        RenderNaniteDiagnostic NaniteTelemetry{};
        RenderVSMDiagnostic VSMTelemetry{};
        RenderSkeletalNaniteDiagnostic SkeletalNaniteTelemetry{};
        RenderMultiQueueDiagnostic MultiQueueTelemetry{};
        RenderDDGIDiagnostic DDGITelemetry{};
        RenderDeferredTileBinningDiagnostic DeferredTileBinningTelemetry{};
        RenderRayTracingDiagnostic RayTracingTelemetry{};
        double SchedulerConfigureMs = 0.0;
        double SchedulerDeclareMs = 0.0;
        double SchedulerPrepareMs = 0.0;
        double SchedulerCompileMs = 0.0;
        double SchedulerRecordMs = 0.0;
        double SchedulerFinalizeMs = 0.0;
        std::string SlowestPreparePass;
        double SlowestPrepareMs = 0.0;
        std::string SlowestRecordPass;
        double SlowestRecordMs = 0.0;
    };

    class RenderDiagnostics {
    public:
        static constexpr size_t PercentileHistoryCapacity = 120;

        KITE_API void BeginFrame(uint64_t frameIndex, uint64_t targetGeneration = 0);
        KITE_API RenderPassDiagnostic& BeginPass(const std::string& name, std::string group = {});
        KITE_API void EndPass(DiagnosticStatus status = DiagnosticStatus::Success,
                              double cpuMilliseconds = 0.0,
                              double gpuMilliseconds = 0.0,
                              DiagnosticValidity gpuValidity = DiagnosticValidity::Unknown,
                              uint32_t drawCalls = 0,
                              uint32_t dispatches = 0,
                              std::string reason = {},
                              uint32_t indirectDrawCalls = 0,
                              uint64_t trianglesSubmitted = 0,
                              uint64_t primitivesSubmitted = 0,
                              uint64_t trianglesRendered = 0);
        KITE_API void SetFrameGPUTime(double milliseconds, DiagnosticValidity validity, uint64_t resolvedGPUFrameIndex = 0);
        KITE_API bool ApplyResolvedPassGPUTime(std::string_view passName, double gpuMilliseconds, DiagnosticValidity validity);
        KITE_API void AddFallback(std::string reason);
        KITE_API void AddError(std::string reason);
        KITE_API void SetCounters(uint32_t drawCalls,
                                  uint32_t dispatches,
                                  uint32_t indirectDrawCalls = 0,
                                  uint64_t trianglesSubmitted = 0,
                                  uint64_t primitivesSubmitted = 0,
                                  uint64_t trianglesRendered = 0);
        KITE_API void SetMemoryTelemetry(uint64_t vramCommitted,
                                         uint64_t vramBudget,
                                         bool vramValid,
                                         uint64_t transientUnaliased,
                                         uint64_t transientAliased);
        KITE_API void RecordFrameTimingHistory(double cpuMilliseconds, double gpuMilliseconds, DiagnosticValidity gpuValidity);
        KITE_API void ResetHistory();
        KITE_API void AddMaterial(uint32_t entityID, const ResolvedSurface& surface);
        void SetMaterialGeneration(uint64_t generation) { m_Frame.MaterialGeneration = generation; }
        void SetFrameIndex(uint64_t frameIndex) { m_Frame.FrameIndex = frameIndex; }
        void SetTargetGeneration(uint64_t generation) { m_Frame.TargetGeneration = generation; }
        void SetSkinningRTDiagnostic(RenderSkinningRTDiagnostic diag) { m_Frame.SkinningRT = std::move(diag); }
        void SetEffectiveRoute(EffectiveRouteReport route) { m_Frame.EffectiveRoute = std::move(route); }
        void SetDecalDiagnostic(RenderDecalDiagnostic diag) { m_Frame.DecalTelemetry = std::move(diag); }
        void SetNaniteDiagnostic(RenderNaniteDiagnostic diag) { m_Frame.NaniteTelemetry = std::move(diag); }
        void SetVSMDiagnostic(RenderVSMDiagnostic diag) { m_Frame.VSMTelemetry = std::move(diag); }
        void SetSkeletalNaniteDiagnostic(RenderSkeletalNaniteDiagnostic diag) { m_Frame.SkeletalNaniteTelemetry = std::move(diag); }
        void SetMultiQueueDiagnostic(RenderMultiQueueDiagnostic diag) { m_Frame.MultiQueueTelemetry = std::move(diag); }
        void SetDDGIDiagnostic(RenderDDGIDiagnostic diag) { m_Frame.DDGITelemetry = std::move(diag); }
        void SetDeferredTileBinningDiagnostic(RenderDeferredTileBinningDiagnostic diag) { m_Frame.DeferredTileBinningTelemetry = std::move(diag); }
        void SetRayTracingDiagnostic(RenderRayTracingDiagnostic diag) { m_Frame.RayTracingTelemetry = std::move(diag); }
        void SetSchedulerTimings(double cfgMs,
                                 double declMs,
                                 double prepMs,
                                 double compMs,
                                 double recMs,
                                 double finMs,
                                 std::string slowestPrep,
                                 double slowestPrepMs,
                                 std::string slowestRec,
                                 double slowestRecMs) {
            m_Frame.SchedulerConfigureMs = cfgMs;
            m_Frame.SchedulerDeclareMs = declMs;
            m_Frame.SchedulerPrepareMs = prepMs;
            m_Frame.SchedulerCompileMs = compMs;
            m_Frame.SchedulerRecordMs = recMs;
            m_Frame.SchedulerFinalizeMs = finMs;
            m_Frame.SlowestPreparePass = std::move(slowestPrep);
            m_Frame.SlowestPrepareMs = slowestPrepMs;
            m_Frame.SlowestRecordPass = std::move(slowestRec);
            m_Frame.SlowestRecordMs = slowestRecMs;
        }

        const RenderFrameDiagnostics& GetFrame() const { return m_Frame; }
        bool IsPassActive() const { return m_ActivePass != static_cast<size_t>(-1); }
        bool HasErrors() const { return !m_Frame.Errors.empty(); }
        bool IsGPUTimeValid() const { return m_Frame.GPUValidity == DiagnosticValidity::Valid; }

    private:
        RenderFrameDiagnostics m_Frame;
        size_t m_ActivePass = static_cast<size_t>(-1);
        std::vector<double> m_CPUHistory;
        std::vector<double> m_GPUHistory;
    };
}
