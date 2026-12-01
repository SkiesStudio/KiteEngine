#include <Kite/VFXRibbonBuilder.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {

    namespace {
        glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
            const float lenSq = glm::dot(v, v);
            if (lenSq > 1e-10f && std::isfinite(lenSq)) {
                return v * glm::inversesqrt(lenSq);
            }
            return fallback;
        }
    } // namespace

    void VFXRibbonBuilder::Reset() {
        m_Trails.clear();
        m_Output.Clear();
        ++m_ContinuityEpoch;
        if (m_ContinuityEpoch == 0u) m_ContinuityEpoch = 1u;
    }

    void VFXRibbonBuilder::NotifyTeleportCut() {
        for (auto& trail : m_Trails) {
            if (trail.OwnerAlive) {
                trail.OwnerAlive = false;
                trail.DetachedElapsed = 0.0f;
            }
        }
        ++m_ContinuityEpoch;
        if (m_ContinuityEpoch == 0u) m_ContinuityEpoch = 1u;
    }

    size_t VFXRibbonBuilder::GetActiveTrailCount() const {
        size_t count = 0;
        for (const auto& t : m_Trails) {
            if (t.OwnerAlive) ++count;
        }
        return count;
    }

    void VFXRibbonBuilder::Update(const ParticlePool& pool,
                                  const ParticleEmitterConfig& config,
                                  uint32_t instanceGeneration,
                                  float dt,
                                  bool teleportCut,
                                  const glm::mat4& localToWorld)
    {
        if (teleportCut) {
            NotifyTeleportCut();
        }

        const VFXRibbonConfig& rc = config.Ribbon;
        const float minDist = std::max(0.0001f, rc.MinVertexDistance);
        const uint32_t maxNodes = std::clamp(rc.MaxNodesPerTrail, 2u, 2048u);
        const float maxLife = std::max(0.01f, rc.MaxLifetime);
        const float maxMiter = std::max(1.0f, rc.MaxMiterRatio);
        const float uvTileLen = std::max(0.0001f, rc.UVTileLength);
        const float safeDt = (std::isfinite(dt) && dt > 0.0f) ? dt : 0.0f;

        for (auto& trail : m_Trails) {
            trail.SeenThisTick = false;
        }

        // Advance sample ages on existing trails before pruning
        if (safeDt > 0.0f) {
            for (auto& trail : m_Trails) {
                for (auto& sample : trail.Samples) {
                    sample.Age += safeDt;
                }
                if (!trail.OwnerAlive) {
                    trail.DetachedElapsed += safeDt;
                }
            }
        }

        const uint32_t activeCount = pool.GetActiveCount();
        const auto& positions = pool.GetPositions();
        const auto& colors = pool.GetColors();
        const auto& sizes = pool.GetSizes();
        const auto& ages = pool.GetAges();
        const auto& lifetimes = pool.GetLifetimes();
        const auto& uids = pool.GetParticleUIDs();

        for (uint32_t i = 0; i < activeCount; ++i) {
            const uint32_t uid = (i < uids.size()) ? uids[i] : 0u;
            if (uid == 0u) continue;

            const VFXRibbonTrailKey key{uid, instanceGeneration, m_ContinuityEpoch};
            auto it = std::find_if(m_Trails.begin(), m_Trails.end(),
                [&](const TrailState& t) { return t.OwnerAlive && t.Key == key; });

            const glm::vec3 pos = positions[i];
            const glm::vec4 col = colors[i];
            const float halfWidth = 0.5f * std::max(0.0f, rc.Width) * std::max(0.0f, sizes[i]);
            const float life = std::max(1e-5f, lifetimes[i]);
            const float ageNorm = std::clamp(ages[i] / life, 0.0f, 1.0f);

            if (it == m_Trails.end()) {
                TrailState fresh;
                fresh.Key = key;
                fresh.OwnerAlive = true;
                fresh.SeenThisTick = true;
                fresh.DeathFadeDuration = std::clamp(maxLife * 0.5f, 0.05f, 0.5f);
                fresh.Samples.reserve(std::min<uint32_t>(maxNodes, 32u));
                fresh.Samples.push_back(TrailSample{pos, col, halfWidth, 0.0f, 0.0f, ageNorm});
                m_Trails.push_back(std::move(fresh));
                continue;
            }

            TrailState& trail = *it;
            trail.SeenThisTick = true;

            if (trail.Samples.empty()) {
                trail.Samples.push_back(TrailSample{pos, col, halfWidth, 0.0f, 0.0f, ageNorm});
            } else if (trail.Samples.size() == 1u) {
                const float segLen = glm::length(pos - trail.Samples[0].Position);
                if (segLen >= 1e-5f) {
                    trail.Samples.push_back(TrailSample{
                        pos, col, halfWidth,
                        trail.Samples[0].CumulativeDist + segLen,
                        0.0f, ageNorm
                    });
                } else {
                    trail.Samples[0].Color = col;
                    trail.Samples[0].HalfWidth = halfWidth;
                    trail.Samples[0].Age = 0.0f;
                    trail.Samples[0].ParticleAgeNorm = ageNorm;
                }
            } else {
                TrailSample& tip = trail.Samples.back();
                const float stepFromTip = glm::length(pos - tip.Position);
                if (stepFromTip >= minDist) {
                    trail.Samples.push_back(TrailSample{
                        pos, col, halfWidth,
                        tip.CumulativeDist + stepFromTip,
                        0.0f, ageNorm
                    });
                } else {
                    const TrailSample& prevCommitted = trail.Samples[trail.Samples.size() - 2u];
                    const float stepFromPrev = glm::length(pos - prevCommitted.Position);
                    tip.Position = pos;
                    tip.Color = col;
                    tip.HalfWidth = halfWidth;
                    tip.CumulativeDist = prevCommitted.CumulativeDist + stepFromPrev;
                    tip.Age = 0.0f;
                    tip.ParticleAgeNorm = ageNorm;
                }
            }

            while (trail.Samples.size() > maxNodes) {
                trail.Samples.erase(trail.Samples.begin());
            }
        }

        // Detach any live trail whose owning particle died or disappeared; prune expired trails
        for (auto& trail : m_Trails) {
            if (trail.OwnerAlive && !trail.SeenThisTick) {
                trail.OwnerAlive = false;
                trail.DetachedElapsed = 0.0f;
            }
            // Drop expired tail nodes while preserving at least 2 nodes until entire trail expires
            while (trail.Samples.size() > 2u && trail.Samples.front().Age > maxLife) {
                trail.Samples.erase(trail.Samples.begin());
            }
        }
        std::erase_if(m_Trails, [&](const TrailState& t) {
            if (t.Samples.empty()) return true;
            if (!t.OwnerAlive) {
                if (t.Samples.size() < 2u) return true;
                if (t.DetachedElapsed >= t.DeathFadeDuration) return true;
            }
            return false;
        });

        // Build contiguous output nodes, indices, and conservative bounds
        m_Output.Clear();
        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        bool anyBounds = false;
        const bool isLocal = (config.SimulationSpace == ParticleSimulationSpace::Local);
        const bool isAxial = (rc.Alignment == VFXRibbonAlignment::Axial);

        for (const auto& trail : m_Trails) {
            const size_t n = trail.Samples.size();
            if (n < 2u) continue;

            const uint32_t baseNode = static_cast<uint32_t>(m_Output.Nodes.size());
            const float deathFactor = trail.OwnerAlive
                ? 1.0f
                : std::clamp(1.0f - trail.DetachedElapsed / std::max(1e-4f, trail.DeathFadeDuration), 0.0f, 1.0f);

            glm::vec3 prevTangent(0.0f, 1.0f, 0.0f);
            for (size_t k = 0; k < n; ++k) {
                glm::vec3 tangent(0.0f, 1.0f, 0.0f);
                float miterScale = 1.0f;

                if (k == 0u) {
                    tangent = SafeNormalize(trail.Samples[1].Position - trail.Samples[0].Position, prevTangent);
                } else if (k + 1u == n) {
                    tangent = SafeNormalize(trail.Samples[k].Position - trail.Samples[k - 1u].Position, prevTangent);
                } else {
                    const glm::vec3 tIn = SafeNormalize(trail.Samples[k].Position - trail.Samples[k - 1u].Position, prevTangent);
                    const glm::vec3 tOut = SafeNormalize(trail.Samples[k + 1u].Position - trail.Samples[k].Position, tIn);
                    const glm::vec3 avg = tIn + tOut;
                    const float avgLenSq = glm::dot(avg, avg);
                    if (avgLenSq > 1e-8f) {
                        tangent = avg * glm::inversesqrt(avgLenSq);
                        const float halfCosSq = std::clamp(0.5f * (1.0f + glm::dot(tIn, tOut)), 0.05f, 1.0f);
                        miterScale = std::clamp(glm::inversesqrt(halfCosSq), 1.0f, maxMiter);
                    } else {
                        // 180-degree foldback: avoid zero-area collapse while respecting maxMiter
                        tangent = tIn;
                        miterScale = maxMiter;
                    }
                }
                prevTangent = tangent;

                const float uStrip = static_cast<float>(k) / static_cast<float>(n - 1u);
                const float widthTaper = rc.TaperTailWidth ? (0.15f + 0.85f * uStrip) : 1.0f;
                const float ageFade = std::clamp(1.0f - (trail.Samples[k].Age / maxLife), 0.0f, 1.0f);
                const float tailAlpha = (rc.FadeTailAlpha ? uStrip : 1.0f) * ageFade * deathFactor;
                const float effHalfWidth = trail.Samples[k].HalfWidth * widthTaper * miterScale;

                const float vCoord = (rc.UVMode == VFXRibbonUVMode::Stretch)
                    ? uStrip
                    : (trail.Samples[k].CumulativeDist / uvTileLen);

                uint32_t segFlags = 0u;
                if (k == 0u) segFlags |= VFXRibbonSegmentFlag_StripStart;
                if (k + 1u == n) segFlags |= VFXRibbonSegmentFlag_StripEnd;
                if (isAxial) segFlags |= VFXRibbonSegmentFlag_AxialAlign;

                VFXRibbonOutputNode outNode{};
                outNode.Position = trail.Samples[k].Position;
                outNode.HalfWidth = effHalfWidth;
                outNode.Tangent = tangent;
                outNode.VCoord = vCoord;
                outNode.Color = trail.Samples[k].Color;
                outNode.AgeNorm = trail.Samples[k].ParticleAgeNorm;
                outNode.TailFade = tailAlpha;
                outNode.SegmentFlags = segFlags;
                m_Output.Nodes.push_back(outNode);

                const glm::vec3 worldPt = isLocal
                    ? glm::vec3(localToWorld * glm::vec4(outNode.Position, 1.0f))
                    : outNode.Position;
                const float pad = std::max(0.01f, effHalfWidth);
                bMin = glm::min(bMin, worldPt - glm::vec3(pad));
                bMax = glm::max(bMax, worldPt + glm::vec3(pad));
                anyBounds = true;
            }

            // Emit continuous quad-strip indices ONLY inside this trail
            for (uint32_t k = 0; k + 1u < static_cast<uint32_t>(n); ++k) {
                const uint32_t v00 = (baseNode + k) * 2u + 0u;
                const uint32_t v01 = (baseNode + k) * 2u + 1u;
                const uint32_t v10 = (baseNode + k + 1u) * 2u + 0u;
                const uint32_t v11 = (baseNode + k + 1u) * 2u + 1u;
                m_Output.Indices.push_back(v00);
                m_Output.Indices.push_back(v01);
                m_Output.Indices.push_back(v11);
                m_Output.Indices.push_back(v11);
                m_Output.Indices.push_back(v10);
                m_Output.Indices.push_back(v00);
            }
        }

        if (anyBounds) {
            m_Output.BoundsMin = bMin;
            m_Output.BoundsMax = bMax;
            m_Output.HasBounds = true;
        }
    }

} // namespace Kite
