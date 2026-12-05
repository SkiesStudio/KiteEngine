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
        m_FreeSlots.clear();
        m_ActiveSlotOrder.clear();
        m_KeyToSlot.clear();
        m_Output.Clear();
        m_LiveTrailCount = 0u;
        ++m_ContinuityEpoch;
        if (m_ContinuityEpoch == 0u) m_ContinuityEpoch = 1u;
    }

    void VFXRibbonBuilder::NotifyTeleportCut() {
        m_KeyToSlot.clear();
        for (auto& trail : m_Trails) {
            if (trail.SlotActive && trail.OwnerAlive) {
                trail.OwnerAlive = false;
                trail.DetachedElapsed = 0.0f;
            }
        }
        m_LiveTrailCount = 0u;
        ++m_ContinuityEpoch;
        if (m_ContinuityEpoch == 0u) m_ContinuityEpoch = 1u;
    }

    size_t VFXRibbonBuilder::GetActiveTrailCount() const {
        return m_LiveTrailCount;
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
            if (!trail.SlotActive) continue;
            trail.SeenThisTick = false;
            if (safeDt > 0.0f) {
                const uint32_t sampleCount = trail.Samples.Size();
                for (uint32_t k = 0u; k < sampleCount; ++k) {
                    trail.Samples.At(k).Age += safeDt;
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
            const glm::vec3 pos = positions[i];
            const glm::vec4 col = colors[i];
            const float halfWidth = 0.5f * std::max(0.0f, rc.Width) * std::max(0.0f, sizes[i]);
            const float life = std::max(1e-5f, lifetimes[i]);
            const float ageNorm = std::clamp(ages[i] / life, 0.0f, 1.0f);

            const auto foundIt = m_KeyToSlot.find(key);
            if (foundIt == m_KeyToSlot.end()) {
                uint32_t slotIdx = 0u;
                if (!m_FreeSlots.empty()) {
                    slotIdx = m_FreeSlots.back();
                    m_FreeSlots.pop_back();
                } else {
                    slotIdx = static_cast<uint32_t>(m_Trails.size());
                    m_Trails.emplace_back();
                }
                TrailState& fresh = m_Trails[slotIdx];
                fresh.Key = key;
                fresh.SlotActive = true;
                fresh.OwnerAlive = true;
                fresh.SeenThisTick = true;
                fresh.DetachedElapsed = 0.0f;
                fresh.DeathFadeDuration = std::clamp(maxLife * 0.5f, 0.05f, 0.5f);
                fresh.Samples.Clear();
                fresh.Samples.PushBack(TrailSample{pos, col, halfWidth, 0.0f, 0.0f, ageNorm}, maxNodes);
                m_KeyToSlot.emplace(key, slotIdx);
                ++m_LiveTrailCount;
                continue;
            }

            TrailState& trail = m_Trails[foundIt->second];
            trail.SeenThisTick = true;
            trail.Samples.EnsureCapacity(maxNodes);

            const uint32_t curSize = trail.Samples.Size();
            if (curSize == 0u) {
                trail.Samples.PushBack(TrailSample{pos, col, halfWidth, 0.0f, 0.0f, ageNorm}, maxNodes);
            } else if (curSize == 1u) {
                TrailSample& first = trail.Samples.At(0u);
                const float segLen = glm::length(pos - first.Position);
                if (segLen >= 1e-5f) {
                    trail.Samples.PushBack(TrailSample{
                        pos, col, halfWidth,
                        first.CumulativeDist + segLen,
                        0.0f, ageNorm
                    }, maxNodes);
                } else {
                    first.Color = col;
                    first.HalfWidth = halfWidth;
                    first.Age = 0.0f;
                    first.ParticleAgeNorm = ageNorm;
                }
            } else {
                TrailSample& tip = trail.Samples.Back();
                const float stepFromTip = glm::length(pos - tip.Position);
                if (stepFromTip >= minDist) {
                    trail.Samples.PushBack(TrailSample{
                        pos, col, halfWidth,
                        tip.CumulativeDist + stepFromTip,
                        0.0f, ageNorm
                    }, maxNodes);
                } else {
                    const TrailSample& prevCommitted = trail.Samples.At(curSize - 2u);
                    const float stepFromPrev = glm::length(pos - prevCommitted.Position);
                    tip.Position = pos;
                    tip.Color = col;
                    tip.HalfWidth = halfWidth;
                    tip.CumulativeDist = prevCommitted.CumulativeDist + stepFromPrev;
                    tip.Age = 0.0f;
                    tip.ParticleAgeNorm = ageNorm;
                }
            }
        }

        // Detach any live trail whose owning particle died or disappeared; prune expired trails in O(1)
        m_ActiveSlotOrder.clear();
        m_LiveTrailCount = 0u;
        for (uint32_t slotIdx = 0u; slotIdx < static_cast<uint32_t>(m_Trails.size()); ++slotIdx) {
            TrailState& trail = m_Trails[slotIdx];
            if (!trail.SlotActive) continue;

            if (trail.OwnerAlive && !trail.SeenThisTick) {
                m_KeyToSlot.erase(trail.Key);
                trail.OwnerAlive = false;
                trail.DetachedElapsed = 0.0f;
            }
            // Drop expired tail nodes while preserving at least 2 nodes until entire trail expires
            while (trail.Samples.Size() > 2u && trail.Samples.Front().Age > maxLife) {
                trail.Samples.PopFront();
            }

            bool retired = trail.Samples.Empty();
            if (!retired && !trail.OwnerAlive) {
                if (trail.Samples.Size() < 2u || trail.DetachedElapsed >= trail.DeathFadeDuration) {
                    retired = true;
                }
            }
            if (retired) {
                if (trail.OwnerAlive) {
                    m_KeyToSlot.erase(trail.Key);
                }
                trail.Samples.Clear();
                trail.SlotActive = false;
                trail.OwnerAlive = false;
                m_FreeSlots.push_back(slotIdx);
                continue;
            }
            if (trail.OwnerAlive) {
                ++m_LiveTrailCount;
            }
            m_ActiveSlotOrder.push_back(slotIdx);
        }

        std::sort(m_ActiveSlotOrder.begin(), m_ActiveSlotOrder.end(),
            [&](uint32_t a, uint32_t b) {
                const auto& ka = m_Trails[a].Key;
                const auto& kb = m_Trails[b].Key;
                if (ka.ContinuityEpoch != kb.ContinuityEpoch) return ka.ContinuityEpoch < kb.ContinuityEpoch;
                if (ka.InstanceGeneration != kb.InstanceGeneration) return ka.InstanceGeneration < kb.InstanceGeneration;
                return ka.ParticleUID < kb.ParticleUID;
            });

        // Build contiguous output nodes, indices, and conservative bounds
        m_Output.Clear();
        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        bool anyBounds = false;
        const bool isLocal = (config.SimulationSpace == ParticleSimulationSpace::Local);
        const bool isAxial = (rc.Alignment == VFXRibbonAlignment::Axial);

        for (uint32_t slotIdx : m_ActiveSlotOrder) {
            const TrailState& trail = m_Trails[slotIdx];
            const size_t n = trail.Samples.Size();
            if (n < 2u) continue;

            const uint32_t baseNode = static_cast<uint32_t>(m_Output.Nodes.size());
            const float deathFactor = trail.OwnerAlive
                ? 1.0f
                : std::clamp(1.0f - trail.DetachedElapsed / std::max(1e-4f, trail.DeathFadeDuration), 0.0f, 1.0f);

            glm::vec3 prevTangent(0.0f, 1.0f, 0.0f);
            for (size_t k = 0; k < n; ++k) {
                const uint32_t ku = static_cast<uint32_t>(k);
                glm::vec3 tangent(0.0f, 1.0f, 0.0f);
                float miterScale = 1.0f;

                if (k == 0u) {
                    tangent = SafeNormalize(trail.Samples.At(1u).Position - trail.Samples.At(0u).Position, prevTangent);
                } else if (k + 1u == n) {
                    tangent = SafeNormalize(trail.Samples.At(ku).Position - trail.Samples.At(ku - 1u).Position, prevTangent);
                } else {
                    const glm::vec3 tIn = SafeNormalize(trail.Samples.At(ku).Position - trail.Samples.At(ku - 1u).Position, prevTangent);
                    const glm::vec3 tOut = SafeNormalize(trail.Samples.At(ku + 1u).Position - trail.Samples.At(ku).Position, tIn);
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

                const TrailSample& curSample = trail.Samples.At(ku);
                const float uStrip = static_cast<float>(k) / static_cast<float>(n - 1u);
                const float widthTaper = rc.TaperTailWidth ? (0.15f + 0.85f * uStrip) : 1.0f;
                const float ageFade = std::clamp(1.0f - (curSample.Age / maxLife), 0.0f, 1.0f);
                const float tailAlpha = (rc.FadeTailAlpha ? uStrip : 1.0f) * ageFade * deathFactor;
                const float effHalfWidth = curSample.HalfWidth * widthTaper * miterScale;

                const float vCoord = (rc.UVMode == VFXRibbonUVMode::Stretch)
                    ? uStrip
                    : (curSample.CumulativeDist / uvTileLen);

                uint32_t segFlags = 0u;
                if (k == 0u) segFlags |= VFXRibbonSegmentFlag_StripStart;
                if (k + 1u == n) segFlags |= VFXRibbonSegmentFlag_StripEnd;
                if (isAxial) segFlags |= VFXRibbonSegmentFlag_AxialAlign;

                VFXRibbonOutputNode outNode{};
                outNode.Position = curSample.Position;
                outNode.HalfWidth = effHalfWidth;
                outNode.Tangent = tangent;
                outNode.VCoord = vCoord;
                outNode.Color = curSample.Color;
                outNode.AgeNorm = curSample.ParticleAgeNorm;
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
