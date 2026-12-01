#include <Kite/LODSelection.hpp>
#include <Kite/LocalShadowMap.hpp>

#include <algorithm>
#include <bit>
#include <cmath>

namespace Kite {
    namespace {
        uint64_t MixHash(uint64_t h, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
            return h;
        }

        template <typename T>
        uint64_t MixValue(uint64_t h, const T& v) {
            return MixHash(h, &v, sizeof(T));
        }

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteMat4(const glm::mat4& m) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
            return true;
        }

        float ComputeProjectedPixelError(const ConservativeWorldSphere& sphere,
                                         const LODLevelMetrics& level,
                                         const LODCoverageMetrics& coverage,
                                         const glm::mat4& projMatrixZO,
                                         uint32_t viewportHeight) {
            if (!sphere.Valid || sphere.Radius <= 1e-6f || viewportHeight == 0u) {
                return 0.0f;
            }
            const float worldError = (level.ObjectSpaceError > 0.0f)
                ? (level.ObjectSpaceError * sphere.MaxAxisScale)
                : (level.RelativeError * sphere.Radius);
            if (!(worldError > 0.0f)) {
                return 0.0f;
            }
            const float diameter = 2.0f * sphere.Radius;
            (void)projMatrixZO;
            return (worldError / diameter) * coverage.ProjectedPixelHeight;
        }
    } // namespace

    LODSelectionPolicy LODSelectionPolicy::FromSettings(const SceneRenderSettings& settings) {
        LODSelectionPolicy policy;
        policy.Enabled = settings.EnableMeshLOD;
        policy.EnableTemporalDither = settings.EnableLODTemporalDither;
        policy.LODBias = std::isfinite(settings.LODBias)
            ? std::clamp(settings.LODBias, -8.0f, 8.0f)
            : 0.0f;
        policy.HysteresisFraction = std::isfinite(settings.LODHysteresisFraction)
            ? std::clamp(settings.LODHysteresisFraction, 0.0f, 0.45f)
            : 0.10f;
        policy.TransitionDurationSeconds = std::isfinite(settings.LODTransitionDuration)
            ? std::clamp(settings.LODTransitionDuration, 0.0f, 2.0f)
            : 0.15f;
        policy.MaxProjectedPixelError = std::isfinite(settings.LODMaxProjectedPixelError)
            ? std::max(0.1f, settings.LODMaxProjectedPixelError)
            : 2.5f;
        return policy;
    }

    uint64_t LODSelectionPolicy::ComputePolicyHash() const {
        uint64_t h = 1469598103934665603ull;
        for (float t : CoverageThresholds) {
            h = MixValue(h, t);
        }
        h = MixValue(h, ReferenceViewportHeight);
        h = MixValue(h, MinResolutionScale);
        h = MixValue(h, MaxResolutionScale);
        h = MixValue(h, LODBias);
        h = MixValue(h, HysteresisFraction);
        h = MixValue(h, TransitionDurationSeconds);
        h = MixValue(h, MaxProjectedPixelError);
        h = MixValue(h, ScaleJumpResetRatio);
        const uint8_t blended = static_cast<uint8_t>(BlendedPolicy);
        const uint8_t en = Enabled ? 1u : 0u;
        const uint8_t td = EnableTemporalDither ? 1u : 0u;
        h = MixValue(h, blended);
        h = MixValue(h, en);
        h = MixValue(h, td);
        return h;
    }

    ShadowLODSelectionPolicy ShadowLODSelectionPolicy::FromSettings(const SceneRenderSettings& settings) {
        ShadowLODSelectionPolicy policy;
        policy.Enabled = settings.EnableShadowLOD;
        policy.MaxTexelError = std::isfinite(settings.ShadowLODMaxTexelError)
            ? std::max(0.1f, settings.ShadowLODMaxTexelError)
            : 1.5f;
        return policy;
    }

    ConservativeWorldSphere ComputeConservativeWorldSphere(
        const glm::vec3& localMin,
        const glm::vec3& localMax,
        const glm::mat4& worldTransform) {
        ConservativeWorldSphere out{};
        if (!IsFiniteVec3(localMin) || !IsFiniteVec3(localMax) || !IsFiniteMat4(worldTransform)) {
            return out;
        }
        if (localMin.x > localMax.x || localMin.y > localMax.y || localMin.z > localMax.z) {
            return out;
        }

        const glm::vec3 localCenter = 0.5f * (localMin + localMax);
        const glm::vec3 localExtent = 0.5f * (localMax - localMin);
        out.Center = glm::vec3(worldTransform * glm::vec4(localCenter, 1.0f));
        if (!IsFiniteVec3(out.Center)) {
            return out;
        }

        const glm::vec3 axis0 = glm::vec3(worldTransform[0]);
        const glm::vec3 axis1 = glm::vec3(worldTransform[1]);
        const glm::vec3 axis2 = glm::vec3(worldTransform[2]);
        const float sx = glm::length(axis0);
        const float sy = glm::length(axis1);
        const float sz = glm::length(axis2);
        out.MaxAxisScale = std::max({ sx, sy, sz, 1e-6f });

        const glm::vec3 e0 = axis0 * localExtent.x;
        const glm::vec3 e1 = axis1 * localExtent.y;
        const glm::vec3 e2 = axis2 * localExtent.z;

        // Corner offsets come in antipodal pairs; four unique +/- combinations suffice.
        float maxRadiusSq = 0.0f;
        for (int s1 : { -1, 1 }) {
            for (int s2 : { -1, 1 }) {
                const glm::vec3 corner = e0 + static_cast<float>(s1) * e1 + static_cast<float>(s2) * e2;
                maxRadiusSq = std::max(maxRadiusSq, glm::dot(corner, corner));
            }
        }
        out.Radius = std::sqrt(maxRadiusSq);
        out.Valid = std::isfinite(out.Radius) && std::isfinite(out.MaxAxisScale);
        return out;
    }

    LODCoverageMetrics ComputeProjectedLODCoverage(
        const ConservativeWorldSphere& sphere,
        const glm::mat4& viewMatrix,
        const glm::mat4& projMatrixZO,
        float nearClip,
        uint32_t viewportWidth,
        uint32_t viewportHeight,
        const LODSelectionPolicy& policy) {
        LODCoverageMetrics out{};
        if (!sphere.Valid || !IsFiniteMat4(viewMatrix) || !IsFiniteMat4(projMatrixZO) ||
            viewportWidth == 0u || viewportHeight == 0u) {
            out.NearPlaneIntersected = true;
            out.ScreenHeightFraction = 1.0f;
            out.EffectiveCoverage = 1.0f;
            out.ProjectedPixelHeight = static_cast<float>(std::max(1u, viewportHeight));
            return out;
        }

        const float safeNear = (std::isfinite(nearClip) && nearClip > 0.0f) ? nearClip : 0.01f;
        const float safeRadius = std::max(sphere.Radius, 0.0f);
        const glm::vec3 viewPos = glm::vec3(viewMatrix * glm::vec4(sphere.Center, 1.0f));
        const float depth = -viewPos.z;
        const float eyeDist = glm::length(viewPos);
        const float projY = std::abs(projMatrixZO[1][1]);

        if ((depth - safeRadius) <= safeNear || eyeDist <= (safeRadius + safeNear) || projY <= 1e-6f) {
            out.NearPlaneIntersected = true;
            out.ScreenHeightFraction = 1.0f;
            out.EffectiveCoverage = 1.0f;
            out.ProjectedPixelHeight = static_cast<float>(viewportHeight);
            return out;
        }

        const bool isPerspective = std::abs(projMatrixZO[2][3]) > 0.5f;
        float screenHeightFraction = 1.0f;
        if (isPerspective) {
            const float denomSq = std::max(eyeDist * eyeDist - safeRadius * safeRadius, 1e-6f);
            screenHeightFraction = (safeRadius * projY) / std::sqrt(denomSq);
        } else {
            screenHeightFraction = safeRadius * projY;
        }
        screenHeightFraction = std::clamp(screenHeightFraction, 0.0f, 4.0f);

        const float refHeight = std::max(1.0f, policy.ReferenceViewportHeight);
        const float resScale = std::clamp(
            static_cast<float>(viewportHeight) / refHeight,
            policy.MinResolutionScale,
            policy.MaxResolutionScale);
        const float biasFactor = std::exp2(std::clamp(policy.LODBias, -8.0f, 8.0f));

        out.NearPlaneIntersected = false;
        out.ScreenHeightFraction = screenHeightFraction;
        out.EffectiveCoverage = std::max(0.0f, screenHeightFraction * resScale * biasFactor);
        out.ProjectedPixelHeight = screenHeightFraction * static_cast<float>(viewportHeight);
        return out;
    }

    uint32_t SelectLODTargetWithHysteresis(
        const LODCoverageMetrics& coverage,
        const ConservativeWorldSphere& sphere,
        std::span<const LODLevelMetrics> levels,
        const glm::mat4& projMatrixZO,
        uint32_t viewportHeight,
        std::optional<uint32_t> previousLOD,
        const LODSelectionPolicy& policy) {
        if (!policy.Enabled || levels.size() <= 1u || !sphere.Valid || coverage.NearPlaneIntersected) {
            return 0u;
        }

        const uint32_t maxLOD = static_cast<uint32_t>(std::min<size_t>(levels.size(), kMaxDiscreteLODLevels) - 1u);
        const float h = std::clamp(policy.HysteresisFraction, 0.0f, 0.45f);
        const float maxPixelErr = std::max(0.1f, policy.MaxProjectedPixelError);

        auto levelValid = [&](uint32_t idx) {
            return idx <= maxLOD && levels[idx].IndexCount > 0u;
        };

        if (!previousLOD.has_value()) {
            uint32_t chosen = 0u;
            for (uint32_t k = 1u; k <= maxLOD; ++k) {
                if (!levelValid(k)) break;
                if (coverage.EffectiveCoverage < policy.CoverageThresholds[k]) {
                    chosen = k;
                } else {
                    break;
                }
            }
            while (chosen > 0u &&
                   ComputeProjectedPixelError(sphere, levels[chosen], coverage, projMatrixZO, viewportHeight) > maxPixelErr) {
                --chosen;
            }
            return chosen;
        }

        uint32_t cur = std::min(*previousLOD, maxLOD);
        while (cur > 0u && !levelValid(cur)) {
            --cur;
        }

        // Check promotion toward finer LOD (0).
        while (cur > 0u) {
            const float promoteCoverage = policy.CoverageThresholds[cur] * (1.0f + h);
            const float curErr = ComputeProjectedPixelError(sphere, levels[cur], coverage, projMatrixZO, viewportHeight);
            const float promoteErr = maxPixelErr * (1.0f + h);
            if (coverage.EffectiveCoverage > promoteCoverage || curErr > promoteErr) {
                --cur;
            } else {
                break;
            }
        }

        // Check demotion toward coarser LOD (maxLOD). Only if promotion didn't already occur,
        // so hysteresis never flips back and forth across a single step.
        if (cur == std::min(*previousLOD, maxLOD)) {
            while (cur < maxLOD) {
                const uint32_t next = cur + 1u;
                if (!levelValid(next)) break;
                const float demoteCoverage = policy.CoverageThresholds[next] * (1.0f - h);
                const float nextErr = ComputeProjectedPixelError(sphere, levels[next], coverage, projMatrixZO, viewportHeight);
                const float demoteErr = maxPixelErr * (1.0f - h);
                if (coverage.EffectiveCoverage < demoteCoverage && nextErr <= demoteErr) {
                    cur = next;
                } else {
                    break;
                }
            }
        }

        return cur;
    }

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
        LODObjectHistoryState& ioState) {
        LODSelectionResult result{};
        result.TransitionSeed = seed;
        result.NearPlaneIntersected = !sphere.Valid;

        const LODCoverageMetrics cov = ComputeProjectedLODCoverage(
            sphere, viewMatrix, projMatrixZO, nearClip, viewportWidth, viewportHeight, policy);
        result.ScreenHeightFraction = cov.ScreenHeightFraction;
        result.EffectiveCoverage = cov.EffectiveCoverage;
        result.ProjectedPixelHeight = cov.ProjectedPixelHeight;
        result.NearPlaneIntersected = cov.NearPlaneIntersected;

        LODResetReason resets = viewResetReasons;
        if (!ioState.Valid) {
            resets |= LODResetReason::Initial;
        } else {
            if (ioState.GeometryGeneration != geometryGeneration) {
                resets |= LODResetReason::GeometryChanged;
            }
            if (sphere.Valid && ioState.LastWorldRadius > 1e-6f) {
                const float ratio = sphere.Radius / ioState.LastWorldRadius;
                const float maxJump = std::max(1.05f, policy.ScaleJumpResetRatio);
                if (ratio > maxJump || ratio < (1.0f / maxJump)) {
                    resets |= LODResetReason::ScaleJump;
                }
            }
        }

        const bool forceSnap = Any(resets) ||
                               !policy.Enabled ||
                               levels.size() <= 1u ||
                               cov.NearPlaneIntersected;

        const std::optional<uint32_t> priorLOD = forceSnap ? std::nullopt : std::optional<uint32_t>(ioState.ActiveLOD);
        const uint32_t targetLOD = SelectLODTargetWithHysteresis(
            cov, sphere, levels, projMatrixZO, viewportHeight, priorLOD, policy);

        if (forceSnap || !policy.EnableTemporalDither || policy.TransitionDurationSeconds <= 1e-5f) {
            ioState.ActiveLOD = targetLOD;
            ioState.TransitionFromLOD = targetLOD;
            ioState.TransitionProgress = 1.0f;
            ioState.LastWorldRadius = sphere.Valid ? sphere.Radius : 0.0f;
            ioState.GeometryGeneration = geometryGeneration;
            ioState.Seed = seed;
            ioState.Valid = true;

            result.PrimaryLOD = targetLOD;
            result.OutgoingLOD = targetLOD;
            result.TransitionProgress = 1.0f;
            result.ResetReasons = resets;
            result.IsTransitioning = false;
            return result;
        }

        const float dt = std::isfinite(deltaTime) ? std::clamp(deltaTime, 0.0f, 0.1f) : (1.0f / 60.0f);
        const float step = dt / std::max(policy.TransitionDurationSeconds, 1e-5f);

        if (ioState.TransitionProgress < 1.0f) {
            if (targetLOD == ioState.TransitionFromLOD && targetLOD != ioState.ActiveLOD) {
                // Reverse smoothly if camera pulls back into prior LOD during active fade.
                const uint32_t prevActive = ioState.ActiveLOD;
                ioState.ActiveLOD = ioState.TransitionFromLOD;
                ioState.TransitionFromLOD = prevActive;
                ioState.TransitionProgress = std::clamp(1.0f - ioState.TransitionProgress + step, 0.0f, 1.0f);
            } else if (targetLOD != ioState.ActiveLOD) {
                // Redirect transition from the currently dominant LOD.
                ioState.TransitionFromLOD = (ioState.TransitionProgress >= 0.5f) ? ioState.ActiveLOD : ioState.TransitionFromLOD;
                ioState.ActiveLOD = targetLOD;
                ioState.TransitionProgress = std::clamp(step, 0.01f, 1.0f);
            } else {
                ioState.TransitionProgress = std::clamp(ioState.TransitionProgress + step, 0.0f, 1.0f);
            }
        } else if (targetLOD != ioState.ActiveLOD) {
            ioState.TransitionFromLOD = ioState.ActiveLOD;
            ioState.ActiveLOD = targetLOD;
            ioState.TransitionProgress = std::clamp(step, 0.01f, 1.0f);
        } else {
            ioState.TransitionFromLOD = targetLOD;
            ioState.TransitionProgress = 1.0f;
        }

        if (ioState.TransitionProgress >= 1.0f || ioState.ActiveLOD == ioState.TransitionFromLOD) {
            ioState.TransitionProgress = 1.0f;
            ioState.TransitionFromLOD = ioState.ActiveLOD;
        }

        ioState.LastWorldRadius = sphere.Valid ? sphere.Radius : 0.0f;
        ioState.GeometryGeneration = geometryGeneration;
        ioState.Seed = seed;
        ioState.Valid = true;

        result.PrimaryLOD = ioState.ActiveLOD;
        result.OutgoingLOD = ioState.TransitionFromLOD;
        result.TransitionProgress = ioState.TransitionProgress;
        result.ResetReasons = LODResetReason::None;
        result.IsTransitioning = (ioState.TransitionProgress < 1.0f) && (ioState.ActiveLOD != ioState.TransitionFromLOD);
        return result;
    }

    ShadowLODSelectionResult SelectShadowCasterLOD(
        const ConservativeWorldSphere& sphere,
        std::span<const LODLevelMetrics> levels,
        const ShadowDepthView& shadowView,
        const ShadowCasterMaterialPolicy& materialPolicy,
        const ShadowLODSelectionPolicy& policy) {
        ShadowLODSelectionResult out{};
        if (!policy.Enabled || materialPolicy.ForceLOD0 || levels.size() <= 1u ||
            !sphere.Valid || shadowView.Size == 0u) {
            return out;
        }

        float texelWorld = 0.0f;
        if (shadowView.ProjectionKind == ShadowViewProjectionKind::OrthographicCascade) {
            texelWorld = shadowView.TexelWorldSize;
            if (!(texelWorld > 0.0f)) {
                const float col0Len = glm::length(glm::vec3(shadowView.Matrix[0][0], shadowView.Matrix[1][0], shadowView.Matrix[2][0]));
                if (col0Len > 1e-6f) {
                    const float worldWidth = 2.0f / col0Len;
                    texelWorld = worldWidth / static_cast<float>(shadowView.Size);
                }
            }
        } else {
            const float dist = glm::length(sphere.Center - shadowView.LightPosition);
            const float safeNear = std::max(0.01f, shadowView.NearPlane);
            if ((dist - sphere.Radius) <= safeNear) {
                out.NearPlaneForced = true;
                out.SelectedLOD = 0u;
                return out;
            }
            const float projScaleY = (shadowView.ProjScaleY > 1e-6f) ? shadowView.ProjScaleY : 1.0f;
            texelWorld = (2.0f * dist) / (projScaleY * static_cast<float>(shadowView.Size));
        }

        if (!(texelWorld > 1e-7f) || !std::isfinite(texelWorld)) {
            out.SelectedLOD = 0u;
            return out;
        }

        out.TexelWorldSize = texelWorld;
        out.ShadowTexelDiameter = (2.0f * sphere.Radius) / texelWorld;

        float effectiveDiameter = out.ShadowTexelDiameter;
        if (materialPolicy.IsCutout) {
            effectiveDiameter *= std::max(1.0f, policy.CutoutCoverageBoost);
        } else if (shadowView.ProjectionKind == ShadowViewProjectionKind::OrthographicCascade &&
                   shadowView.CascadeIndex >= 2u) {
            effectiveDiameter *= std::clamp(policy.FarCascadeCoverageScale, 0.1f, 1.0f);
        }

        uint32_t maxLOD = static_cast<uint32_t>(std::min<size_t>(levels.size(), kMaxDiscreteLODLevels) - 1u);
        if (materialPolicy.IsCutout && maxLOD > policy.CutoutMaxLOD) {
            maxLOD = policy.CutoutMaxLOD;
            out.CutoutConstrained = true;
        }

        uint32_t selected = 0u;
        for (uint32_t k = 1u; k <= maxLOD; ++k) {
            if (levels[k].IndexCount == 0u) break;
            if (effectiveDiameter < policy.TexelDiameterThresholds[k]) {
                selected = k;
            } else {
                break;
            }
        }

        const float maxTexelError = materialPolicy.IsCutout
            ? (policy.MaxTexelError * policy.CutoutErrorScale)
            : policy.MaxTexelError;
        while (selected > 0u) {
            const auto& lvl = levels[selected];
            const float worldError = (lvl.ObjectSpaceError > 0.0f)
                ? (lvl.ObjectSpaceError * sphere.MaxAxisScale)
                : (lvl.RelativeError * sphere.Radius);
            const float texelErr = worldError / texelWorld;
            if (texelErr > maxTexelError) {
                --selected;
                out.ErrorConstrained = true;
            } else {
                out.ProjectedTexelError = texelErr;
                break;
            }
        }

        if (selected == 0u) {
            out.ProjectedTexelError = 0.0f;
        }
        out.SelectedLOD = selected;
        return out;
    }

    float EvaluateLODDitherNoiseCPU(uint32_t px, uint32_t py, uint32_t seed, uint32_t temporalPhase) {
        const float seedMod = static_cast<float>(seed & 255u);
        const float sx = std::fmod(seedMod, 16.0f);
        const float sy = std::floor(seedMod * (1.0f / 16.0f));
        const float phase = static_cast<float>(temporalPhase & 15u);
        const float x = static_cast<float>(px) + 0.5f + sx * 1.6180339f + phase * 5.588238f;
        const float y = static_cast<float>(py) + 0.5f + sy * 1.6180339f + phase * 5.588238f;
        const float d = x * 0.06711056f + y * 0.00583715f;
        const float f = 52.9829189f * (d - std::floor(d));
        return f - std::floor(f);
    }

} // namespace Kite
