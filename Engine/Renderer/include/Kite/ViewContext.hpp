#pragma once

#include <Kite/RHI/RHIFrameContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/TemporalService.hpp>
#include <Kite/UUID.hpp>
#include <Kite/PostProcessService.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Kite {
    class RenderGraph;

    enum class ViewResetReason : uint32_t {
        None = 0,
        Initial = 1u << 0,
        Resize = 1u << 1,
        ViewSwitch = 1u << 2,
        CameraCut = 1u << 3,
        SceneRevision = 1u << 4,
        MaterialGeneration = 1u << 5,
        FeaturePolicy = 1u << 6,
        TargetGeneration = 1u << 7,
        DeviceEpoch = 1u << 8
    };

    inline ViewResetReason operator|(ViewResetReason a, ViewResetReason b) {
        return static_cast<ViewResetReason>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }
    inline ViewResetReason operator&(ViewResetReason a, ViewResetReason b) {
        return static_cast<ViewResetReason>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }
    inline ViewResetReason& operator|=(ViewResetReason& a, ViewResetReason b) {
        a = a | b;
        return a;
    }
    inline bool Any(ViewResetReason value) { return value != ViewResetReason::None; }

    uint64_t HashViewFeaturePolicy(const SceneRenderSettings& settings);

    // Immutable inputs observed at the start of one render view. The context
    // owns the resulting per-view state and never reads ECS state itself.
    struct ViewContextInput {
        RenderViewKind Kind = RenderViewKind::Main;
        uint32_t Width = 1;  // InternalRenderExtent width
        uint32_t Height = 1; // InternalRenderExtent height
        uint32_t OutputWidth = 0;  // OutputDisplayExtent width (0 = matches Width)
        uint32_t OutputHeight = 0; // OutputDisplayExtent height (0 = matches Height)
        float RenderScale = 1.0f;
        PerspectiveCamera Camera;
        SceneRenderSettings Settings;
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        glm::vec2 Jitter{ 0.0f };
        uint64_t SceneRevision = 0;
        uint64_t MaterialGeneration = 0;
        uint64_t FeatureGeneration = 0;
        bool CameraCut = false;
        uint64_t SceneInstanceID = 0;
        uint64_t ViewInstanceKey = 0;
        glm::dvec3 ViewOriginD{ 0.0 };
        float DeltaTime = 1.0f / 60.0f;

        glm::uvec2 InternalRenderExtent() const { return { Width, Height }; }
        glm::uvec2 OutputDisplayExtent() const {
            return { OutputWidth ? OutputWidth : Width, OutputHeight ? OutputHeight : Height };
        }
        bool IsDynamicResolutionScaled() const {
            return InternalRenderExtent() != OutputDisplayExtent();
        }
    };

    struct FroxelHistoryFrame {
        glm::mat4 ViewProjection{1.0f};
        glm::vec4 ViewDepthRow{0.0f};
        glm::dvec3 ViewOriginD{0.0};
        uint64_t MediumKey = 0;
        uint32_t Slot = 0;
        bool Valid = false;
    };

    struct DDGICascadeHistory {
        glm::ivec3 OriginCell{ 0 };
        glm::ivec3 ScrollOffset{ 0 };
        uint32_t RoundRobinCursor = 0;
        bool Initialized = false;
    };

    struct DDGIHistoryFrame {
        uint64_t StateHash = 0;
        uint32_t NextProbeCursor = 0;
        uint32_t ProbeCount = 0;
        uint32_t UpdatedProbeCount = 0;
        uint32_t ProbesPerCascade = 0;
        uint32_t CascadeCount = 1;
        uint32_t PendingDirtyCount = 0;
        uint32_t NextCascadeCursor = 0;
        std::array<DDGICascadeHistory, 3> Cascades{};
        bool Valid = false;
    };

    struct ExposureHistoryFrame {
        bool Valid = false;
        bool AutoExposureEnabled = false;
    };

    struct VFXDepthHistoryFrame {
        bool Valid = false;
        bool UsesTAAHistoryTarget = false;
        glm::mat4 UnjitteredViewProj{ 1.0f };
        glm::mat4 Proj{ 1.0f };
        glm::vec3 CameraPosLocal{ 0.0f };
        glm::dvec3 ViewOriginD{ 0.0 };
        uint32_t Width = 0u;
        uint32_t Height = 0u;
    };

    struct TemporalObjectKey {
        uint64_t ID = 0;
        bool IsStableUUID = false;
        bool operator==(const TemporalObjectKey&) const = default;
    };

    struct TemporalObjectKeyHash {
        size_t operator()(const TemporalObjectKey& k) const noexcept {
            const uint64_t mixed = k.ID ^ (k.IsStableUUID ? 0x9e3779b97f4a7c15ull : 0x517cc1b727220a95ull);
            return std::hash<uint64_t>{}(mixed);
        }
    };

    inline TemporalObjectKey MakeTemporalObjectKey(uint32_t entityID, UUID stableUUID) {
        const uint64_t uuidValue = static_cast<uint64_t>(stableUUID);
        if (uuidValue != 0u) return { uuidValue, true };
        return { static_cast<uint64_t>(entityID), false };
    }

    struct TemporalSkinHistory {
        glm::mat4 WorldTransform{ 1.0f };
        uint32_t InstanceGeneration = 0;
        uint64_t ContinuityEpoch = 0;
        std::vector<RenderPackedBoneMatrix3x4> Palette;
        std::vector<RenderActiveMorphWeight> ActiveMorphWeights;
    };

    struct LODPickSnapshot {
        std::unordered_map<TemporalObjectKey, LODSelectionResult, TemporalObjectKeyHash> Objects;
        float TemporalPhase = 0.0f;
        bool TemporalDitherEnabled = true;
    };

    // Owns one view's frame recording, target generation identity, reset state
    // and completion token. Passes may borrow Frame()/Commands() while active;
    // they never submit or recycle the underlying frame themselves.
    class ViewContext {
    public:
        ViewContext() = default;
        ~ViewContext();

        ViewContext(const ViewContext&) = delete;
        ViewContext& operator=(const ViewContext&) = delete;
        ViewContext(ViewContext&&) noexcept = delete;
        ViewContext& operator=(ViewContext&&) noexcept = delete;

        bool Init(uint32_t uniformBytes = 65536, uint32_t uploadBytes = 1048576, uint32_t framesInFlight = 3);
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        // Observes view identity before recording. The returned reasons are
        // latched until the next Observe call and reset temporal/frame index
        // state where the identity changed.
        ViewResetReason Observe(const ViewContextInput& input, uint64_t deviceEpoch);
        // Adopt final targets after frame acquisition has waited for prior GPU
        // work, but before jitter/history selection or graph resource imports.
        bool ObserveTargets(std::shared_ptr<RHI::RHIViewTargets> targets);
        bool ObserveMaterialGeneration(uint64_t generation);
        void RequestReset(ViewResetReason reason);
        ViewResetReason GetResetReasons() const { return m_ResetReasons; }
        ViewResetReason ConsumeResetReasons();

        bool BeginFrame(uint32_t timeoutMilliseconds = 2000);
        bool EndFrameAndSubmit();
        bool AbandonFrame();
        RHI::RHIBuffer* PreparePassUniform(const std::string& passName, uint64_t bytes);
        bool IsFrameActive() const { return m_FrameActive; }
        void SetJitter(const glm::vec2& jitter) { m_Input.Jitter = jitter; }

        RHI::RHIFrameContext& Frame() { return m_Frame; }
        const RHI::RHIFrameContext& Frame() const { return m_Frame; }
        RHI::RHICommandBuffer* Commands() { return m_Frame.GetCommands(); }
        RHI::RHICommandBuffer* EnsureQueueForGraphPass(RenderGraph& graph, std::string_view passName);
        RHI::RHICommandBuffer* EnsureQueueForGraphPassRange(RenderGraph& graph, uint32_t startPassIndex, uint32_t endPassIndex);
        void SetAllowAsyncCompute(bool enable) { m_AllowAsyncCompute = enable; }
        bool IsAsyncComputeAllowed() const { return m_AllowAsyncCompute; }
        RHI::RHICompletionToken GetCompletion() const { return m_Frame.GetCompletion(); }
        uint64_t GetFrameIndex() const { return m_FrameIndex; }

        const ViewContextInput& GetInput() const { return m_Input; }
        std::shared_ptr<RHI::RHIViewTargets> GetTargets() const { return m_Input.Targets; }
        bool ReferencesTargets(const RHI::RHIViewTargets* targets) const {
            return targets && m_TargetIdentity.lock().get() == targets;
        }
        uint64_t GetDeviceEpoch() const { return m_DeviceEpoch; }

        FroxelHistoryFrame GetFroxelHistory() const;
        void CommitFroxelHistory(const FroxelHistoryFrame& frame);
        DDGIHistoryFrame GetDDGIHistory() const;
        void CommitDDGIHistory(const DDGIHistoryFrame& frame);
        void InvalidateDDGIHistory();
        ExposureHistoryFrame GetExposureHistory() const;
        void CommitExposureHistory(const ExposureHistoryFrame& frame);
        void InvalidateExposureHistory();
        KITE_API VFXDepthHistoryFrame GetVFXDepthHistory() const;
        KITE_API void CommitVFXDepthHistory(const VFXDepthHistoryFrame& frame);
        KITE_API void InvalidateVFXDepthHistory();

        std::optional<glm::mat4> FindPreviousObjectTransform(uint32_t entityID, UUID stableUUID) const;
        const TemporalSkinHistory* FindPreviousSkinState(uint32_t entityID,
                                                         UUID stableUUID,
                                                         uint32_t instanceGeneration,
                                                         uint64_t continuityEpoch,
                                                         size_t jointCount,
                                                         bool allowPrefixSlice = false) const;
        void CommitTemporalObjectTransforms(const std::vector<std::pair<TemporalObjectKey, glm::mat4>>& transforms,
                                            bool valid,
                                            std::vector<std::pair<TemporalObjectKey, TemporalSkinHistory>> skinStates = {});
        std::optional<glm::dvec3> GetPreviousTemporalObjectViewOriginD() const;
        void InvalidateTemporalObjectTransforms();
        size_t GetCachedTemporalObjectCount() const;

        void BeginLODSelectionFrame(const LODSelectionPolicy& policy, bool useTemporalPhase);
        LODSelectionResult EvaluateObjectLOD(
            uint32_t entityID,
            UUID stableUUID,
            const glm::vec3& localMin,
            const glm::vec3& localMax,
            const glm::mat4& worldTransform,
            std::span<const LODLevelMetrics> levels,
            uint64_t geometryGeneration,
            const PerspectiveCamera& camera,
            const glm::mat4& projMatrixZO,
            uint32_t viewportWidth,
            uint32_t viewportHeight,
            float deltaTime);
        void CommitLODSelectionHistory();
        void InvalidateLODSelectionHistory();
        const LODSelectionFrameStats& GetLastLODSelectionStats() const { return m_LastLODStats; }
        std::optional<LODSelectionResult> FindLastLODSelection(uint32_t entityID, UUID stableUUID) const;
        float GetCurrentLODTemporalPhase() const { return m_CurrentLODTemporalPhase; }
        LODPickSnapshot CaptureLODPickSnapshot() const;

        TemporalService& Temporal() { return m_Temporal; }
        const TemporalService& Temporal() const { return m_Temporal; }
        PostProcessService& PostProcess() { return m_PostProcess; }
        const PostProcessService& PostProcess() const { return m_PostProcess; }
        RenderDiagnostics& Diagnostics() { return m_Diagnostics; }
        const RenderDiagnostics& Diagnostics() const { return m_Diagnostics; }

    private:
        bool m_Initialized = false;
        bool m_FrameActive = false;
        bool m_AllowAsyncCompute = true;
        std::vector<uint32_t> m_CurrentBatchPasses;
        std::vector<RHI::RHICompletionToken> m_PassSubmittedTokens;
        RHI::RHICompletionToken m_LastSubmittedFrameCompletion{};
        uint64_t m_WaitedFenceValues[3][3]{};
        uint64_t m_FrameIndex = 0;
        uint64_t m_DeviceEpoch = 0;
        // Snapshot independently: m_Input.Targets may be reconfigured in place.
        // The weak identity survives after submission so a caller can replace
        // its wrapper without this context retaining a retired generation.
        std::weak_ptr<RHI::RHIViewTargets> m_TargetIdentity;
        uint64_t m_TargetGeneration = 0;
        bool m_HasInput = false;
        ViewContextInput m_Input;
        ViewResetReason m_ResetReasons = ViewResetReason::None;
        RHI::RHIFrameContext m_Frame;
        std::unordered_map<std::string, RHI::RHIBufferRing> m_PassUniforms;
        TemporalService m_Temporal;
        struct FroxelHistoryEntry {
            FroxelHistoryFrame Frame;
            uint64_t TargetGeneration, SceneRevision, SceneInstanceID, FeatureGeneration, MaterialGeneration;
            uint32_t Width, Height;
            RenderViewKind Kind;
        };
        struct DDGIHistoryEntry {
            DDGIHistoryFrame Frame;
            uint64_t TargetGeneration, SceneRevision, SceneInstanceID, FeatureGeneration, MaterialGeneration;
            RenderViewKind Kind;
        };
        struct ExposureHistoryEntry {
            ExposureHistoryFrame Frame;
            uint64_t TargetGeneration, SceneInstanceID;
            RenderViewKind Kind;
        };
        struct VFXDepthHistoryEntry {
            VFXDepthHistoryFrame Frame;
            uint64_t TargetGeneration, SceneInstanceID, FeatureGeneration, DeviceEpoch;
            RenderViewKind Kind;
        };
        struct TemporalObjectCacheEntry {
            uint64_t TargetGeneration = 0;
            uint64_t SceneRevision = 0;
            uint64_t SceneInstanceID = 0;
            RenderViewKind Kind = RenderViewKind::Main;
            glm::dvec3 ViewOriginD{ 0.0 };
            std::unordered_map<TemporalObjectKey, glm::mat4, TemporalObjectKeyHash> PrevWorldTransforms;
            std::unordered_map<TemporalObjectKey, TemporalSkinHistory, TemporalObjectKeyHash> PrevSkinStates;
            bool Valid = false;
        };
        struct LODHistoryEntry {
            uint64_t TargetGeneration = 0;
            uint64_t SceneInstanceID = 0;
            uint64_t ViewInstanceKey = 0;
            uint64_t PolicyHash = 0;
            uint32_t Width = 0;
            uint32_t Height = 0;
            uint32_t LODFrameIndex = 0;
            RenderViewKind Kind = RenderViewKind::Main;
            std::unordered_map<TemporalObjectKey, LODObjectHistoryState, TemporalObjectKeyHash> Objects;
            bool Valid = false;
        };
        const TemporalObjectCacheEntry* FindValidTemporalObjectCacheEntry() const;
        // Concurrently live view targets retain their own history without being kept alive here.
        using ViewTargetIdentity = std::weak_ptr<RHI::RHIViewTargets>;
        std::map<ViewTargetIdentity, FroxelHistoryEntry, std::owner_less<ViewTargetIdentity>> m_FroxelHistories;
        std::map<ViewTargetIdentity, DDGIHistoryEntry, std::owner_less<ViewTargetIdentity>> m_DDGIHistories;
        std::map<ViewTargetIdentity, ExposureHistoryEntry, std::owner_less<ViewTargetIdentity>> m_ExposureHistories;
        std::map<ViewTargetIdentity, VFXDepthHistoryEntry, std::owner_less<ViewTargetIdentity>> m_VFXDepthHistories;
        std::map<ViewTargetIdentity, TemporalObjectCacheEntry, std::owner_less<ViewTargetIdentity>> m_TemporalObjectCaches;
        std::map<ViewTargetIdentity, LODHistoryEntry, std::owner_less<ViewTargetIdentity>> m_LODHistories;
        LODSelectionPolicy m_ActiveLODPolicy{};
        LODResetReason m_PendingLODResetReasons = LODResetReason::None;
        LODResetReason m_ActiveLODFrameResetReasons = LODResetReason::None;
        uint32_t m_ActiveLODFrameIndex = 0;
        float m_CurrentLODTemporalPhase = 0.0f;
        bool m_LODFrameBegun = false;
        std::unordered_map<TemporalObjectKey, LODObjectHistoryState, TemporalObjectKeyHash> m_WorkingLODStates;
        std::unordered_map<TemporalObjectKey, LODSelectionResult, TemporalObjectKeyHash> m_LastLODSelections;
        LODSelectionFrameStats m_LastLODStats{};
        PostProcessService m_PostProcess;
        RenderDiagnostics m_Diagnostics;
    };

}
