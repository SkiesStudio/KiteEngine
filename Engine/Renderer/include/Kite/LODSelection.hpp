#pragma once

#include <Kite/SceneRenderSettings.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace Kite {

    struct ShadowDepthView;

    inline constexpr uint32_t kMaxDiscreteLODLevels = 4u;

    enum class LODResetReason : uint32_t {
        None             = 0u,
        Initial          = 1u << 0,
        CameraCut        = 1u << 1,
        ViewportResize   = 1u << 2,
        ViewSwitch       = 1u << 3,
        TargetGeneration = 1u << 4,
        DeviceEpoch      = 1u << 5,
        GeometryChanged  = 1u << 6,
        ScaleJump        = 1u << 7,
        PolicyChanged    = 1u << 8
    };

    inline LODResetReason operator|(LODResetReason a, LODResetReason b) {
        return static_cast<LODResetReason>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }
    inline LODResetReason operator&(LODResetReason a, LODResetReason b) {
        return static_cast<LODResetReason>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }
    inline LODResetReason& operator|=(LODResetReason& a, LODResetReason b) {
        a = a | b;
        return a;
    }
    inline bool Any(LODResetReason reason) {
        return reason != LODResetReason::None;
    }

    enum class BlendedLODTransitionPolicy : uint8_t {
        ComplementaryScreenDither = 0,
        MidpointCut = 1
    };

    struct LODLevelMetrics {
        uint32_t IndexCount = 0u;
        float RelativeError = 0.0f;
        float ObjectSpaceError = 0.0f;
    };

    struct ConservativeWorldSphere {
        glm::vec3 Center{ 0.0f };
        float Radius = 0.0f;
        float MaxAxisScale = 1.0f;
        bool Valid = false;
    };

    struct LODSelectionPolicy {
        std::array<float, kMaxDiscreteLODLevels> CoverageThresholds = { 1.0f, 0.35f, 0.16f, 0.06f };
        float ReferenceViewportHeight = 720.0f;
        float MinResolutionScale = 0.5f;
        float MaxResolutionScale = 2.0f;
        float LODBias = 0.0f;
        float HysteresisFraction = 0.10f;
        float TransitionDurationSeconds = 0.15f;
        float MaxProjectedPixelError = 2.5f;
        float ScaleJumpResetRatio = 1.5f;
        BlendedLODTransitionPolicy BlendedPolicy = BlendedLODTransitionPolicy::ComplementaryScreenDither;
        bool Enabled = true;
        bool EnableTemporalDither = true;

        static LODSelectionPolicy FromSettings(const SceneRenderSettings& settings);
        uint64_t ComputePolicyHash() const;
    };

    struct LODCoverageMetrics {
        float ScreenHeightFraction = 1.0f;
        float EffectiveCoverage = 1.0f;
        float ProjectedPixelHeight = 0.0f;
        bool NearPlaneIntersected = false;
    };

    struct LODObjectHistoryState {
        uint32_t ActiveLOD = 0u;
        uint32_t TransitionFromLOD = 0u;
        float TransitionProgress = 1.0f;
        float LastWorldRadius = 0.0f;
        uint64_t GeometryGeneration = 0ull;
        uint32_t Seed = 0u;
        bool Valid = false;
    };

    struct LODSelectionResult {
        uint32_t PrimaryLOD = 0u;
        uint32_t OutgoingLOD = 0u;
        float TransitionProgress = 1.0f;
        float ScreenHeightFraction = 1.0f;
        float EffectiveCoverage = 1.0f;
        float ProjectedPixelHeight = 0.0f;
        uint32_t TransitionSeed = 0u;
        LODResetReason ResetReasons = LODResetReason::None;
        bool IsTransitioning = false;
        bool NearPlaneIntersected = false;
    };

    struct LODSelectionFrameStats {
        uint32_t EvaluatedObjects = 0u;
        uint32_t TransitioningObjects = 0u;
        uint32_t NearPlaneForcedObjects = 0u;
        uint32_t ResetObjects = 0u;
        std::array<uint32_t, kMaxDiscreteLODLevels> PerLODCounts{};
    };

    struct ShadowLODSelectionPolicy {
        bool Enabled = true;
        float MaxTexelError = 1.5f;
        float CutoutErrorScale = 0.5f;
        float CutoutCoverageBoost = 1.5f;
        uint32_t CutoutMaxLOD = 2u;
        float FarCascadeCoverageScale = 0.85f;
        std::array<float, kMaxDiscreteLODLevels> TexelDiameterThresholds = { 1e9f, 96.0f, 40.0f, 18.0f };

        static ShadowLODSelectionPolicy FromSettings(const SceneRenderSettings& settings);
    };

    struct ShadowCasterMaterialPolicy {
        bool IsCutout = false;
        bool ForceLOD0 = false;
    };

    struct ShadowLODSelectionResult {
        uint32_t SelectedLOD = 0u;
        float TexelWorldSize = 0.0f;
        float ShadowTexelDiameter = 0.0f;
        float ProjectedTexelError = 0.0f;
        bool NearPlaneForced = false;
        bool CutoutConstrained = false;
        bool ErrorConstrained = false;
    };

    struct ShadowLODFrameStats {
        uint32_t EvaluatedCasters = 0u;
        uint64_t SubmittedTriangles = 0ull;
        uint64_t LOD0BaselineTriangles = 0ull;
        std::array<uint32_t, kMaxDiscreteLODLevels> PerLODDrawCounts{};
        std::array<uint64_t, 16> PerViewTriangles{};
        uint32_t GPUIndirectBatchCount = 0u;
        uint32_t GPUIndirectStaticCasters = 0u;
    };

    ConservativeWorldSphere ComputeConservativeWorldSphere(
        const glm::vec3& localMin,
        const glm::vec3& localMax,
        const glm::mat4& worldTransform);

    LODCoverageMetrics ComputeProjectedLODCoverage(
        const ConservativeWorldSphere& sphere,
        const glm::mat4& viewMatrix,
        const glm::mat4& projMatrixZO,
        float nearClip,
        uint32_t viewportWidth,
        uint32_t viewportHeight,
        const LODSelectionPolicy& policy);

    uint32_t SelectLODTargetWithHysteresis(
        const LODCoverageMetrics& coverage,
        const ConservativeWorldSphere& sphere,
        std::span<const LODLevelMetrics> levels,
        const glm::mat4& projMatrixZO,
        uint32_t viewportHeight,
        std::optional<uint32_t> previousLOD,
        const LODSelectionPolicy& policy);

    LODSelectionResult StepObjectLODSelection(
        uint32_t seed,
        const ConservativeWorldSphere& sphere,
        std::span<const LODLevelMetrics> levels,
        uint64_t geometryGeneration,
        const glm::mat4& viewMatrix,
        const glm::mat4& projMatrixZO,
        float nearClip,
        uint32_t viewportWidth,
        uint32_t viewportHeight,
        float deltaTime,
        const LODSelectionPolicy& policy,
        LODResetReason viewResetReasons,
        LODObjectHistoryState& ioState);

    ShadowLODSelectionResult SelectShadowCasterLOD(
        const ConservativeWorldSphere& sphere,
        std::span<const LODLevelMetrics> levels,
        const ShadowDepthView& shadowView,
        const ShadowCasterMaterialPolicy& materialPolicy,
        const ShadowLODSelectionPolicy& policy);

    /// CPU mirror of `KiteLODDitherNoise` in `LODDitherCommon.hlsli`.
    float EvaluateLODDitherNoiseCPU(uint32_t px, uint32_t py, uint32_t seed, uint32_t temporalPhase);

} // namespace Kite
