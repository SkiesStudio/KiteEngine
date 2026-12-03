#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticlePool.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <glm/glm.hpp>
#include <cstdint>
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

        struct TrailState {
            VFXRibbonTrailKey Key{};
            std::vector<TrailSample> Samples;
            bool OwnerAlive = true;
            bool SeenThisTick = false;
            float DetachedElapsed = 0.0f;
            float DeathFadeDuration = 0.35f;
        };

        std::vector<TrailState> m_Trails;
        VFXRibbonBuildOutput m_Output;
        uint32_t m_ContinuityEpoch = 1u;
    };

} // namespace Kite
