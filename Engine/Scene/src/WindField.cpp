#include <Kite/WindField.hpp>
#include <Kite/Components.hpp>
#include <Kite/Scene.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {

    namespace {

        constexpr float kTwoPi = 6.2831853071795864769f;

        [[nodiscard]] bool IsWindEntityActive(const entt::registry& reg, entt::entity e, bool isRuntime) noexcept {
            entt::entity cur = e;
            for (int depth = 0; depth < 128 && cur != entt::null && reg.valid(cur); ++depth) {
                if (const auto* st = reg.try_get<EntityStateComponent>(cur)) {
                    if (!st->EnabledSelf || !st->EnabledInHierarchy) {
                        return false;
                    }
                    if (isRuntime && st->EditorOnly) {
                        return false;
                    }
                }
                const auto* hc = reg.try_get<HierarchyComponent>(cur);
                if (!hc) {
                    break;
                }
                cur = hc->Parent;
            }
            return true;
        }

        [[nodiscard]] glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) noexcept {
            const float lenSq = glm::dot(v, v);
            if (!std::isfinite(lenSq) || lenSq <= 1e-8f) {
                return fallback;
            }
            return v * (1.0f / std::sqrt(lenSq));
        }

        [[nodiscard]] glm::vec3 TransformDirection(const glm::mat4& world, const glm::vec3& localDir) noexcept {
            const glm::vec3 rotated = glm::mat3(world) * localDir;
            return SafeNormalize(rotated, glm::vec3{1.0f, 0.0f, 0.0f});
        }

        [[nodiscard]] float ComputeAnalyticGust(float tSec, float gustFreq) noexcept {
            if (!std::isfinite(gustFreq) || gustFreq <= 0.0f) {
                return 0.0f;
            }
            const float phase = tSec * gustFreq * kTwoPi;
            const float envelope = std::sin(phase + std::sin(phase * 0.37f) * 0.5f);
            return 0.5f + 0.5f * envelope;
        }

        [[nodiscard]] glm::vec3 ComputeAnalyticTurbulence(const glm::vec3& worldPos,
                                                          const glm::vec3& dir,
                                                          float tSec,
                                                          float freq) noexcept {
            if (!std::isfinite(freq) || freq <= 0.0f) {
                return glm::vec3{0.0f};
            }
            const float t = tSec * freq;
            const glm::vec3 p = worldPos * 0.35f + dir * (t * 1.7f);
            return glm::vec3{
                std::sin(p.y * 1.9f + p.z * 1.3f + t * 2.1f),
                std::sin(p.z * 2.3f - p.x * 1.1f + t * 1.7f) * 0.25f,
                std::cos(p.x * 1.7f + p.y * 1.5f - t * 2.3f)
            };
        }

        [[nodiscard]] float ComputeZoneWeight(const WindZoneSnapshot& zone, const glm::vec3& worldPos) noexcept {
            const glm::vec3 delta = worldPos - zone.WorldPos;
            const auto shape = static_cast<WindZoneShape>(zone.Shape);
            const auto falloff = static_cast<WindFalloff>(zone.Falloff);

            float normalizedDist = 0.0f;
            if (shape == WindZoneShape::Directional) {
                normalizedDist = 0.0f;
            } else if (shape == WindZoneShape::Spherical) {
                const float r = std::max(zone.Radius, 1e-3f);
                const float d = glm::length(delta);
                if (d > r) {
                    return 0.0f;
                }
                normalizedDist = d / r;
            } else { // Box
                const glm::vec3 he = glm::max(glm::abs(zone.HalfExtents), glm::vec3{1e-3f});
                const glm::vec3 ad = glm::abs(delta) / he;
                const float m = std::max(ad.x, std::max(ad.y, ad.z));
                if (m > 1.0f) {
                    return 0.0f;
                }
                normalizedDist = m;
            }

            if (falloff == WindFalloff::None) {
                return 1.0f;
            }
            if (falloff == WindFalloff::Linear) {
                return std::clamp(1.0f - normalizedDist, 0.0f, 1.0f);
            }
            // InverseSquare smooth clamped inside volume
            const float inv = 1.0f / (1.0f + normalizedDist * normalizedDist * 8.0f);
            const float edgeTaper = std::clamp(1.0f - normalizedDist * normalizedDist, 0.0f, 1.0f);
            return inv * edgeTaper;
        }

    } // namespace

    void WindField::Reset() {
        m_GlobalWind = {};
        m_HasSceneGlobalWind = false;
        m_Zones.clear();
        m_WeatherOverrides.clear();
    }

    void WindField::SyncFromScene(const Scene& scene) {
        const auto& reg = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();

        m_HasSceneGlobalWind = false;
        m_GlobalWind = {};
        m_GlobalWind.Enabled = false;

        uint64_t bestGlobalUuid = std::numeric_limits<uint64_t>::max();
        for (entt::entity e : reg.view<GlobalWindComponent>()) {
            if (!IsWindEntityActive(reg, e, isRuntime)) {
                continue;
            }
            const auto& gw = reg.get<GlobalWindComponent>(e);
            if (!gw.Enabled) {
                continue;
            }
            const uint64_t uuid = reg.all_of<IDComponent>(e) ? static_cast<uint64_t>(reg.get<IDComponent>(e).ID) : static_cast<uint64_t>(e);
            if (!m_HasSceneGlobalWind || uuid < bestGlobalUuid) {
                m_HasSceneGlobalWind = true;
                bestGlobalUuid = uuid;
                m_GlobalWind = gw;
                m_GlobalWind.Direction = SafeNormalize(gw.Direction, glm::vec3{1.0f, 0.0f, 0.0f});
                if (const auto* tr = reg.try_get<TransformComponent>(e)) {
                    (void)tr;
                }
            }
        }

        m_Zones.clear();
        for (entt::entity e : reg.view<WindZoneComponent, TransformComponent>()) {
            if (!IsWindEntityActive(reg, e, isRuntime)) {
                continue;
            }
            const auto& wz = reg.get<WindZoneComponent>(e);
            if (!wz.Enabled) {
                continue;
            }
            const glm::mat4 world = scene.GetWorldTransform(e);
            WindZoneSnapshot snap{};
            snap.EntityUUID = reg.all_of<IDComponent>(e) ? static_cast<uint64_t>(reg.get<IDComponent>(e).ID) : static_cast<uint64_t>(e);
            snap.WorldPos = glm::vec3{world[3][0], world[3][1], world[3][2]};
            snap.WorldDir = TransformDirection(world, SafeNormalize(wz.Direction, glm::vec3{1.0f, 0.0f, 0.0f}));
            snap.HalfExtents = glm::abs(wz.HalfExtents);
            snap.Radius = std::max(wz.Radius, 0.001f);
            snap.Strength = wz.Strength;
            snap.Turbulence = wz.Turbulence;
            snap.GustFrequency = wz.GustFrequency;
            snap.GustAmplitude = wz.GustAmplitude;
            snap.Priority = wz.Priority;
            snap.AffectLayerMask = wz.AffectLayerMask;
            snap.Shape = wz.Shape;
            snap.Mode = wz.Mode;
            snap.Falloff = wz.Falloff;
            m_Zones.push_back(snap);
        }

        // Deterministic sort: ascending Priority so higher priority overrides later; tie-break by UUID.
        std::sort(m_Zones.begin(), m_Zones.end(), [](const WindZoneSnapshot& a, const WindZoneSnapshot& b) {
            if (a.Priority != b.Priority) return a.Priority < b.Priority;
            return a.EntityUUID < b.EntityUUID;
        });
    }

    void WindField::SetWeatherOverride(const WeatherWindOverride& desc) {
        if (desc.OwnerId == 0u) {
            return;
        }
        WeatherWindOverride sanitized = desc;
        sanitized.Direction = SafeNormalize(desc.Direction, glm::vec3{1.0f, 0.0f, 0.0f});
        for (auto& existing : m_WeatherOverrides) {
            if (existing.OwnerId == desc.OwnerId) {
                existing = sanitized;
                return;
            }
        }
        m_WeatherOverrides.push_back(sanitized);
        std::sort(m_WeatherOverrides.begin(), m_WeatherOverrides.end(),
                  [](const WeatherWindOverride& a, const WeatherWindOverride& b) { return a.OwnerId < b.OwnerId; });
    }

    bool WindField::ClearWeatherOverride(uint64_t ownerId) {
        const size_t before = m_WeatherOverrides.size();
        m_WeatherOverrides.erase(
            std::remove_if(m_WeatherOverrides.begin(), m_WeatherOverrides.end(),
                           [ownerId](const WeatherWindOverride& e) { return e.OwnerId == ownerId; }),
            m_WeatherOverrides.end());
        return m_WeatherOverrides.size() != before;
    }

    void WindField::ClearAllWeatherOverrides() {
        m_WeatherOverrides.clear();
    }

    GlobalWindComponent WindField::GetEffectiveGlobalWind() const noexcept {
        if (!m_WeatherOverrides.empty()) {
            const auto& ov = m_WeatherOverrides.back();
            GlobalWindComponent res{};
            res.Direction = ov.Direction;
            res.BaseSpeed = ov.BaseSpeed;
            res.GustStrength = ov.GustStrength;
            res.GustFrequency = ov.GustFrequency;
            res.TurbulenceStrength = ov.TurbulenceStrength;
            res.TurbulenceFrequency = ov.TurbulenceFrequency;
            res.Enabled = ov.Enabled;
            return res;
        }
        return m_GlobalWind;
    }

    WindSample WindField::Sample(const glm::vec3& worldPos,
                                 double simTimeSeconds,
                                 uint32_t layerMask) const noexcept {
        if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z) ||
            !std::isfinite(simTimeSeconds)) {
            return {};
        }
        const float tSec = static_cast<float>(simTimeSeconds);
        glm::vec3 totalVel{0.0f};

        const GlobalWindComponent global = GetEffectiveGlobalWind();
        if (global.Enabled) {
            const glm::vec3 dir = SafeNormalize(global.Direction, glm::vec3{1.0f, 0.0f, 0.0f});
            const float gust = ComputeAnalyticGust(tSec, global.GustFrequency) * global.GustStrength;
            const glm::vec3 turb = ComputeAnalyticTurbulence(worldPos, dir, tSec, global.TurbulenceFrequency) * global.TurbulenceStrength;
            totalVel += dir * (global.BaseSpeed + gust) + turb;
        }

        for (const auto& zone : m_Zones) {
            if ((zone.AffectLayerMask & layerMask) == 0u) {
                continue;
            }
            const float weight = ComputeZoneWeight(zone, worldPos);
            if (weight <= 1e-5f) {
                continue;
            }

            const float gust = 1.0f + ComputeAnalyticGust(tSec, zone.GustFrequency) * zone.GustAmplitude;
            const glm::vec3 turb = ComputeAnalyticTurbulence(worldPos, zone.WorldDir, tSec, 1.0f) * zone.Turbulence;
            const auto mode = static_cast<WindZoneMode>(zone.Mode);

            if (mode == WindZoneMode::Vortex) {
                const glm::vec3 axis = SafeNormalize(zone.WorldDir, glm::vec3{0.0f, 1.0f, 0.0f});
                const glm::vec3 radial = worldPos - zone.WorldPos;
                const glm::vec3 axialProj = axis * glm::dot(radial, axis);
                const glm::vec3 planar = radial - axialProj;
                const glm::vec3 tangent = SafeNormalize(glm::cross(axis, planar), glm::vec3{1.0f, 0.0f, 0.0f});
                const glm::vec3 zoneVel = (tangent * (zone.Strength * gust) + turb) * weight;
                totalVel += zoneVel;
            } else {
                const glm::vec3 zoneVel = (zone.WorldDir * (zone.Strength * gust) + turb) * weight;
                if (mode == WindZoneMode::Override) {
                    totalVel = glm::mix(totalVel, zoneVel, weight);
                } else {
                    totalVel += zoneVel;
                }
            }
        }

        WindSample out{};
        out.Velocity = totalVel;
        out.Speed = glm::length(totalVel);
        out.Direction = (out.Speed > 1e-5f) ? (totalVel / out.Speed) : glm::vec3{1.0f, 0.0f, 0.0f};
        return out;
    }

    void WindField::BatchSample(const float* positionsXYZ,
                                float* outVelocitiesXYZ,
                                uint32_t count,
                                double simTimeSeconds,
                                uint32_t layerMask) const noexcept {
        if (!positionsXYZ || !outVelocitiesXYZ || count == 0u) {
            return;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            const glm::vec3 pos{
                positionsXYZ[i * 3u + 0u],
                positionsXYZ[i * 3u + 1u],
                positionsXYZ[i * 3u + 2u]
            };
            const WindSample s = Sample(pos, simTimeSeconds, layerMask);
            outVelocitiesXYZ[i * 3u + 0u] = s.Velocity.x;
            outVelocitiesXYZ[i * 3u + 1u] = s.Velocity.y;
            outVelocitiesXYZ[i * 3u + 2u] = s.Velocity.z;
        }
    }

} // namespace Kite
