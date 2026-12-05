#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticlePool.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct VFXRibbonTrailKey {
        uint32_t ParticleUID = 0;
        uint32_t InstanceGeneration = 0;
        uint32_t ContinuityEpoch = 0;

        bool operator==(const VFXRibbonTrailKey&) const = default;
    };

    enum VFXRibbonSegmentFlags : uint32_t {
        VFXRibbonSegmentFlag_StripStart = 1u << 0,
        VFXRibbonSegmentFlag_StripEnd   = 1u << 1,
        VFXRibbonSegmentFlag_AxialAlign = 1u << 2
    };

    // Pure-CPU ribbon vertex stream element (converted into 48B VFXRibbonNode in Scene/VFXRenderPlanner)
    struct VFXRibbonOutputNode {
        glm::vec3 Position{0.0f};
        float HalfWidth = 0.25f;
        glm::vec3 Tangent{0.0f, 1.0f, 0.0f};
        float VCoord = 0.0f;
        glm::vec4 Color{1.0f};
        float AgeNorm = 0.0f;
        float TailFade = 1.0f;
        uint32_t SegmentFlags = 0u;
    };

    struct VFXRibbonBuildOutput {
        std::vector<VFXRibbonOutputNode> Nodes;
        std::vector<uint32_t> Indices;
        glm::vec3 BoundsMin{0.0f};
        glm::vec3 BoundsMax{0.0f};
        bool HasBounds = false;

        void Clear() {
            Nodes.clear();
            Indices.clear();
            BoundsMin = glm::vec3(0.0f);
            BoundsMax = glm::vec3(0.0f);
            HasBounds = false;
        }
    };

    // Builds continuous triangle-strip ribbons from particle histories keyed strictly by
    // (ParticleUID, InstanceGeneration, ContinuityEpoch) — never by dense pool slot indices.
    class VFXRibbonBuilder {
    public:
        KITE_API void Reset();
        KITE_API void NotifyTeleportCut();

        KITE_API void Update(const ParticlePool& pool,
                    const ParticleEmitterConfig& config,
                    uint32_t instanceGeneration,
                    float dt,
                    bool teleportCut = false,
                    const glm::mat4& localToWorld = glm::mat4(1.0f));

        const VFXRibbonBuildOutput& GetOutput() const { return m_Output; }
        uint32_t GetContinuityEpoch() const { return m_ContinuityEpoch; }
        KITE_API size_t GetActiveTrailCount() const;

    private:
        struct TrailSample {
            glm::vec3 Position{0.0f};
            glm::vec4 Color{1.0f};
            float HalfWidth = 0.25f;
            float CumulativeDist = 0.0f;
            float Age = 0.0f;
            float ParticleAgeNorm = 0.0f;
        };

        struct TrailKeyHash {
            size_t operator()(const VFXRibbonTrailKey& k) const noexcept {
                uint64_t h = static_cast<uint64_t>(k.ParticleUID) * 11400714819323198485ull;
                h ^= static_cast<uint64_t>(k.InstanceGeneration) * 14029467366897019727ull;
                h ^= static_cast<uint64_t>(k.ContinuityEpoch) * 1609587929392839161ull;
                return static_cast<size_t>(h ^ (h >> 32u));
            }
        };

        struct TrailRingBuffer {
            std::vector<TrailSample> Storage;
            uint32_t Head = 0u;
            uint32_t Count = 0u;

            bool Empty() const { return Count == 0u; }
            uint32_t Size() const { return Count; }

            void EnsureCapacity(uint32_t capacity) {
                if (Storage.size() >= capacity) return;
                std::vector<TrailSample> next(capacity);
                for (uint32_t i = 0u; i < Count; ++i) {
                    next[i] = Storage[(Head + i) % Storage.size()];
                }
                Storage.swap(next);
                Head = 0u;
            }

            void PushBack(const TrailSample& s, uint32_t maxNodes) {
                EnsureCapacity(maxNodes);
                const uint32_t cap = static_cast<uint32_t>(Storage.size());
                if (Count >= maxNodes) {
                    if (Count > 0u) {
                        Storage[Head] = s;
                        Head = (Head + 1u) % cap;
                    }
                    return;
                }
                if (Count == cap) {
                    Storage[Head] = s;
                    Head = (Head + 1u) % cap;
                    return;
                }
                Storage[(Head + Count) % cap] = s;
                ++Count;
            }

            void PopFront() {
                if (Count == 0u) return;
                Head = (Head + 1u) % static_cast<uint32_t>(Storage.size());
                --Count;
            }

            TrailSample& At(uint32_t idx) {
                return Storage[(Head + idx) % static_cast<uint32_t>(Storage.size())];
            }
            const TrailSample& At(uint32_t idx) const {
                return Storage[(Head + idx) % static_cast<uint32_t>(Storage.size())];
            }
            TrailSample& Front() { return Storage[Head]; }
            const TrailSample& Front() const { return Storage[Head]; }
            TrailSample& Back() { return At(Count - 1u); }
            const TrailSample& Back() const { return At(Count - 1u); }
            void Clear() { Head = 0u; Count = 0u; }
        };

        struct TrailState {
            VFXRibbonTrailKey Key{};
            TrailRingBuffer Samples;
            bool SlotActive = false;
            bool OwnerAlive = true;
            bool SeenThisTick = false;
            float DetachedElapsed = 0.0f;
            float DeathFadeDuration = 0.35f;
        };

        std::vector<TrailState> m_Trails;
        std::vector<uint32_t> m_FreeSlots;
        std::vector<uint32_t> m_ActiveSlotOrder;
        std::unordered_map<VFXRibbonTrailKey, uint32_t, TrailKeyHash> m_KeyToSlot;
        VFXRibbonBuildOutput m_Output;
        uint32_t m_ContinuityEpoch = 1u;
        size_t m_LiveTrailCount = 0u;
    };

} // namespace Kite
