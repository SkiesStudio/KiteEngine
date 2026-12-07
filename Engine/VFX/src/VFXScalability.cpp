#include <Kite/VFXScalability.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite {

    namespace {
        glm::vec4 NormalizePlane(const glm::vec4& p) {
            const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
            if (!std::isfinite(len) || len <= 1e-8f) {
                return glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            }
            return p / len;
        }

        bool FiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }
    } // namespace

    VFXFrustumPlanes VFXFrustumPlanes::FromViewProjection(const glm::mat4& m, bool zeroToOneDepth) {
        const glm::vec4 row0(m[0][0], m[1][0], m[2][0], m[3][0]);
        const glm::vec4 row1(m[0][1], m[1][1], m[2][1], m[3][1]);
        const glm::vec4 row2(m[0][2], m[1][2], m[2][2], m[3][2]);
        const glm::vec4 row3(m[0][3], m[1][3], m[2][3], m[3][3]);

        VFXFrustumPlanes out{};
        out.Planes[0] = NormalizePlane(row3 + row0); // Left
        out.Planes[1] = NormalizePlane(row3 - row0); // Right
        out.Planes[2] = NormalizePlane(row3 + row1); // Bottom
        out.Planes[3] = NormalizePlane(row3 - row1); // Top
        out.Planes[4] = NormalizePlane(zeroToOneDepth ? row2 : (row3 + row2)); // Near
        out.Planes[5] = NormalizePlane(row3 - row2); // Far
        return out;
    }

    bool VFXFrustumPlanes::IntersectsAABB(const glm::vec3& minB, const glm::vec3& maxB) const {
        if (!FiniteVec3(minB) || !FiniteVec3(maxB)) {
            return false;
        }
        const glm::vec3 lo = glm::min(minB, maxB);
        const glm::vec3 hi = glm::max(minB, maxB);
        for (const auto& plane : Planes) {
            if (!std::isfinite(plane.x) || !std::isfinite(plane.y) ||
                !std::isfinite(plane.z) || !std::isfinite(plane.w)) {
                return false;
            }
            const glm::vec3 posVertex(
                (plane.x >= 0.0f) ? hi.x : lo.x,
                (plane.y >= 0.0f) ? hi.y : lo.y,
                (plane.z >= 0.0f) ? hi.z : lo.z);
            if (glm::dot(glm::vec3(plane), posVertex) + plane.w < -1e-4f) {
                return false;
            }
        }
        return true;
    }

    namespace VFXBounds {

        bool ValidateLocalBounds(const glm::vec3& minB, const glm::vec3& maxB) {
            return FiniteVec3(minB) && FiniteVec3(maxB) &&
                   minB.x <= maxB.x && minB.y <= maxB.y && minB.z <= maxB.z;
        }

        VFXBoundsResult ComputeConservativeLocalBounds(const ParticleEffectDefinition& def) {
            VFXBoundsResult out{};
            if (!ValidateLocalBounds(def.BoundsMin, def.BoundsMax)) {
                return out;
            }
            glm::vec3 lo = def.BoundsMin;
            glm::vec3 hi = def.BoundsMax;
            float maxExtentPad = 0.0f;
            for (const auto& em : def.Emitters) {
                if (!em.Enabled) continue;
                const float sizeMax = std::max({
                    std::isfinite(em.Config.StartSize.Max) ? em.Config.StartSize.Max : 0.0f,
                    std::isfinite(em.Config.EndSize.Max) ? em.Config.EndSize.Max : 0.0f,
                    0.0f
                });
                const float scale3Max = std::max({
                    std::abs(std::isfinite(em.Config.StartScale3D.x) ? em.Config.StartScale3D.x : 1.0f),
                    std::abs(std::isfinite(em.Config.StartScale3D.y) ? em.Config.StartScale3D.y : 1.0f),
                    std::abs(std::isfinite(em.Config.StartScale3D.z) ? em.Config.StartScale3D.z : 1.0f)
                });
                const float ribbonPad = (em.OutputKind == VFXOutputKind::Ribbon)
                    ? std::max(0.0f, std::isfinite(em.Config.Ribbon.Width) ? em.Config.Ribbon.Width : 0.0f)
                    : 0.0f;
                const float beamPad = (em.OutputKind == VFXOutputKind::Beam)
                    ? (glm::length(em.Config.Beam.EndOffset - em.Config.Beam.StartOffset) +
                       std::max(0.0f, std::isfinite(em.Config.Beam.Width) ? em.Config.Beam.Width : 0.0f) +
                       std::max(0.0f, std::isfinite(em.Config.Beam.NoiseAmplitude) ? em.Config.Beam.NoiseAmplitude : 0.0f))
                    : 0.0f;
                const float decalPad = (em.OutputKind == VFXOutputKind::Decal && FiniteVec3(em.Config.Decal.BoxExtents))
                    ? glm::length(em.Config.Decal.BoxExtents)
                    : 0.0f;
                const float emitterPad = 0.5f * std::max({sizeMax * scale3Max, ribbonPad, beamPad, decalPad});
                if (std::isfinite(emitterPad)) {
                    maxExtentPad = std::max(maxExtentPad, emitterPad);
                }
                const glm::vec3 lt = FiniteVec3(em.LocalTransform.Translation) ? em.LocalTransform.Translation : glm::vec3(0.0f);
                lo = glm::min(lo, def.BoundsMin + lt);
                hi = glm::max(hi, def.BoundsMax + lt);
            }
            out.Min = lo - glm::vec3(maxExtentPad);
            out.Max = hi + glm::vec3(maxExtentPad);
            out.Valid = ValidateLocalBounds(out.Min, out.Max);
            return out;
        }

        VFXBoundsResult TransformAABBToWorld(
            const glm::vec3& localMin,
            const glm::vec3& localMax,
            const glm::vec3& pos,
            const glm::quat& rot,
            const glm::vec3& scale)
        {
            VFXBoundsResult out{};
            if (!ValidateLocalBounds(localMin, localMax) || !FiniteVec3(pos) || !FiniteVec3(scale)) {
                return out;
            }
            const glm::quat safeRot = (glm::dot(rot, rot) > 1e-8f) ? glm::normalize(rot) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            glm::vec3 wMin(std::numeric_limits<float>::infinity());
            glm::vec3 wMax(-std::numeric_limits<float>::infinity());
            for (int c = 0; c < 8; ++c) {
                const glm::vec3 corner(
                    (c & 1) ? localMax.x : localMin.x,
                    (c & 2) ? localMax.y : localMin.y,
                    (c & 4) ? localMax.z : localMin.z);
                const glm::vec3 transformed = pos + (safeRot * (corner * scale));
                if (!FiniteVec3(transformed)) {
                    return VFXBoundsResult{};
                }
                wMin = glm::min(wMin, transformed);
                wMax = glm::max(wMax, transformed);
            }
            out.Min = wMin;
            out.Max = wMax;
            out.Valid = ValidateLocalBounds(out.Min, out.Max);
            return out;
        }

        float DistancePointToAABB(const glm::vec3& point, const glm::vec3& minB, const glm::vec3& maxB) {
            if (!FiniteVec3(point) || !FiniteVec3(minB) || !FiniteVec3(maxB)) {
                return 0.0f;
            }
            const glm::vec3 lo = glm::min(minB, maxB);
            const glm::vec3 hi = glm::max(minB, maxB);
            const glm::vec3 clamped = glm::clamp(point, lo, hi);
            return glm::length(point - clamped);
        }

    } // namespace VFXBounds

    namespace VFXScalability {

        float ResolveQualityMultiplier(const VFXQualityScaling& scaling, VFXQualityLevel level) {
            auto clampFinite = [](float v, float fallback) {
                return (std::isfinite(v) && v >= 0.0f) ? v : fallback;
            };
            switch (level) {
                case VFXQualityLevel::Low:    return clampFinite(scaling.LowMultiplier, 0.35f);
                case VFXQualityLevel::Medium: return clampFinite(scaling.MediumMultiplier, 0.65f);
                case VFXQualityLevel::High:   return clampFinite(scaling.HighMultiplier, 1.0f);
                case VFXQualityLevel::Ultra:  return clampFinite(scaling.UltraMultiplier, 1.25f);
                default:                      return 1.0f;
            }
        }

        VFXSignificanceDecision EvaluateSignificance(
            VFXSignificancePolicy policy,
            VFXOffscreenPolicy offscreenPolicy,
            const VFXQualityScaling& qualityScaling,
            VFXQualityLevel qualityLevel,
            const VFXSignificanceThresholds& thresholds,
            const VFXSignificanceObserver& observer,
            const glm::vec3& worldMin,
            const glm::vec3& worldMax,
            float componentMaxRenderDistance,
            uint32_t currentAliveParticles)
        {
            VFXSignificanceDecision out{};
            const float qualityMult = ResolveQualityMultiplier(qualityScaling, qualityLevel);
            const bool validBounds = VFXBounds::ValidateLocalBounds(worldMin, worldMax);

            float effectiveMaxDist = thresholds.MaxDistance;
            if (componentMaxRenderDistance > 0.0f && std::isfinite(componentMaxRenderDistance)) {
                effectiveMaxDist = (effectiveMaxDist > 0.0f)
                    ? std::min(effectiveMaxDist, componentMaxRenderDistance)
                    : componentMaxRenderDistance;
            }

            float dist = 0.0f;
            if (observer.Valid && validBounds) {
                dist = VFXBounds::DistancePointToAABB(observer.CameraPosition, worldMin, worldMax);
                if (effectiveMaxDist > 0.0f && dist > effectiveMaxDist) {
                    out.DistanceCulled = true;
                }
                if (observer.HasFrustum && !observer.Frustum.IntersectsAABB(worldMin, worldMax)) {
                    out.FrustumCulled = true;
                }
            }

            const bool culled = out.DistanceCulled || out.FrustumCulled;
            out.ShouldRender = !culled;

            if (policy == VFXSignificancePolicy::AuthoritativeGameplay) {
                // Invariant: gameplay-authoritative VFX never throttle, decimate, stop emitting, or change spawn counts offscreen.
                out.Tier = VFXSignificanceTier::High;
                out.TickDivisor = 1u;
                out.EffectiveSpawnScale = 1.0f;
                out.ShouldSimulate = true;
                out.ShouldEmit = true;
                return out;
            }

            if (culled) {
                out.Tier = VFXSignificanceTier::CulledOffscreen;
                out.TickDivisor = 1u;
                out.EffectiveSpawnScale = 0.0f;
                out.ShouldEmit = false;
                out.ShouldSimulate = (offscreenPolicy == VFXOffscreenPolicy::SleepAfterDrain && currentAliveParticles > 0u);
                return out;
            }

            if (observer.Valid && dist > thresholds.LowDistance) {
                out.Tier = VFXSignificanceTier::Low;
                out.TickDivisor = std::max(1u, thresholds.LowTickDivisor);
                out.EffectiveSpawnScale = std::max(0.0f, thresholds.LowSpawnScale * qualityMult);
            } else if (observer.Valid && dist > thresholds.MediumDistance) {
                out.Tier = VFXSignificanceTier::Medium;
                out.TickDivisor = std::max(1u, thresholds.MediumTickDivisor);
                out.EffectiveSpawnScale = std::max(0.0f, thresholds.MediumSpawnScale * qualityMult);
            } else {
                out.Tier = VFXSignificanceTier::High;
                out.TickDivisor = std::max(1u, thresholds.HighTickDivisor);
                out.EffectiveSpawnScale = std::max(0.0f, thresholds.HighSpawnScale * qualityMult);
            }
            out.ShouldSimulate = true;
            out.ShouldEmit = true;
            return out;
        }

    } // namespace VFXScalability

} // namespace Kite
