#pragma once

#include <Kite/Export.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticlePool.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXRibbonBuilder.hpp>
#include <Kite/VFXScalability.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <vector>

namespace Kite {

    struct VFXSortKey {
        uint32_t Index = 0;
        float ViewDepth = 0.0f;
        uint32_t ParticleUID = 0;
    };

    class VFXRenderPlanner {
    public:
        KITE_API static VFXEmitterHeader BuildEmitterHeader(
            const ParticleEmitterConfig& config,
            const VFXMaterialSettings& material,
            const glm::vec3& emitterWorldPos,
            const glm::quat& emitterWorldRot,
            const glm::vec3& emitterWorldScale);

        // Appends packed 64B VFXRenderParticles directly from const ParticlePool
        // without copying ParticlePool or retaining any simulation state.
        KITE_API static uint32_t PackPoolParticles(
            const ParticlePool& pool,
            const ParticleEmitterConfig& config,
            std::vector<VFXRenderParticle>& outParticles,
            std::vector<glm::vec4>* outCustomData = nullptr);

        // Converts pure-CPU VFXRibbonBuildOutput into 48B VFXRibbonNodes + index spans.
        KITE_API static void PackRibbonOutput(
            const VFXRibbonBuildOutput& ribbonOut,
            std::vector<VFXRibbonNode>& outNodes,
            std::vector<uint32_t>& outIndices,
            uint32_t& outNodeOffset,
            uint32_t& outNodeCount,
            uint32_t& outIndexOffset,
            uint32_t& outIndexCount);

        // Sorts visible particle indices [0..batch.ParticleCount) for one view
        // into outIndices without heap allocations when scratch is reused.
        KITE_API static void BuildSortedIndices(
            const VFXRenderParticle* particles,
            const VFXEmitterHeader& header,
            const RenderVFXEmitterBatch& batch,
            const PerspectiveCamera& camera,
            std::vector<VFXSortKey>& scratchKeys,
            std::vector<uint32_t>& outIndices);

        // Returns true if batch bounds intersect camera frustum and are within MaxRenderDistance.
        KITE_API static bool IsBatchVisibleForCamera(
            const RenderVFXEmitterBatch& batch,
            const PerspectiveCamera& camera);

        // Computes deterministic emitter batch order for two-stage rendering
        // (PreTransparent: SortLayer < 0, PostTransparent: SortLayer >= 0).
        KITE_API static void OrderBatchesForView(
            const RenderVFXSnapshot& snapshot,
            const PerspectiveCamera& camera,
            bool preTransparentOnly,
            std::vector<uint32_t>& outOrderedBatchIndices);
    };

} // namespace Kite
