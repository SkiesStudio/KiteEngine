#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/JobSystem.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {

    VFXEmitterHeader VFXRenderPlanner::BuildEmitterHeader(
        const ParticleEmitterConfig& config,
        const VFXMaterialSettings& material,
        const glm::vec3& emitterWorldPos,
        const glm::quat& emitterWorldRot,
        const glm::vec3& emitterWorldScale)
    {
        VFXEmitterHeader hdr{};
        const glm::mat4 T = glm::translate(glm::mat4(1.0f), emitterWorldPos);
        const glm::mat4 R = glm::mat4_cast(emitterWorldRot);
        const glm::mat4 S = glm::scale(glm::mat4(1.0f), emitterWorldScale);
        hdr.LocalToWorld = T * R * S;

        const float cols = static_cast<float>(std::max(1u, config.TextureCols));
        const float rows = static_cast<float>(std::max(1u, config.TextureRows));
        const float softDist = config.SoftnessDistance;
        const float invSoft = (softDist > 0.0f) ? (1.0f / softDist) : 0.0f;
        hdr.AtlasAndSoftParams = glm::vec4(cols, rows, invSoft, material.AlphaCutoff);

        hdr.FadeParams = glm::vec4(
            config.NearFadeStart,
            config.NearFadeEnd,
            config.FarFadeStart,
            config.FarFadeEnd);

        hdr.LightingAndStretch = glm::vec4(
            material.WrapLighting,
            material.ScatteringFactor,
            material.NormalMapStrength,
            config.VelocityStretch);

        const float nominalLife = std::max(0.001f, 0.5f * (config.Lifetime.Min + config.Lifetime.Max));
        const uint32_t nominalLife16 = static_cast<uint32_t>(VFXFloatToHalf(nominalLife));
        hdr.ModeFlags = glm::uvec4(
            static_cast<uint32_t>(config.Orientation),
            static_cast<uint32_t>(config.SimulationSpace),
            static_cast<uint32_t>(material.BlendMode),
            (static_cast<uint32_t>(material.ShadingModel) & 0xFFFFu) | ((nominalLife16 & 0xFFFFu) << 16u));
        return hdr;
    }

    uint32_t VFXRenderPlanner::PackPoolParticles(
        const ParticlePool& pool,
        const ParticleEmitterConfig& config,
        std::vector<VFXRenderParticle>& outParticles,
        std::vector<glm::vec4>* outCustomData)
    {
        const uint32_t activeCount = pool.GetActiveCount();
        if (activeCount == 0) return 0;

        const auto& positions = pool.GetPositions();
        const auto& velocities = pool.GetVelocities();
        const auto& colors = pool.GetColors();
        const auto& sizes = pool.GetSizes();
        const auto& rotations = pool.GetRotations();
        const auto& ages = pool.GetAges();
        const auto& lifetimes = pool.GetLifetimes();
        const auto& uvOffsetScales = pool.GetUVOffsetScales();
        const auto& uvSubFrames = pool.GetUVSubFrames();
        const auto& particleUIDs = pool.GetParticleUIDs();
        const auto& customData = pool.GetCustomData();
        const auto& scale3D = pool.GetScale3D();
        const auto& orient3D = pool.GetOrientations3D();
        const auto& has3D = pool.GetHas3DTransforms();

        const uint32_t cols = std::max(1u, config.TextureCols);
        const uint32_t rows = std::max(1u, config.TextureRows);
        const uint32_t totalFrames = std::max(1u, config.TotalFrames);

        const size_t base = outParticles.size();
        outParticles.resize(base + activeCount);
        size_t customBase = 0;
        if (outCustomData) {
            customBase = outCustomData->size();
            outCustomData->resize(customBase + activeCount, glm::vec4(0.0f));
        }

        auto packParticle = [&](uint32_t i) {
            VFXRenderParticle& rp = outParticles[base + i];
            rp.Position = positions[i];
            rp.Velocity = velocities[i];
            const bool use3D = (i < has3D.size() && has3D[i] != 0u);
            if (use3D) {
                const float sz = sizes[i];
                rp.ScaleX = scale3D[i].x * sz;
                rp.ScaleY = scale3D[i].y * sz;
                rp.ScaleZ = scale3D[i].z * sz;
                VFXPackQuatSnorm16(orient3D[i], rp.QuatSnorm16_XY, rp.QuatSnorm16_ZW);
            } else {
                const float sz = sizes[i];
                rp.ScaleX = sz;
                rp.ScaleY = sz;
                rp.ScaleZ = sz;
                VFXPackQuatFrom2DRotation(rotations[i], rp.QuatSnorm16_XY, rp.QuatSnorm16_ZW);
            }
            rp.ParticleUID = (i < particleUIDs.size() && particleUIDs[i] != 0) ? particleUIDs[i] : (i + 1u);

            const glm::vec4& c = colors[i];
            rp.ColorRG_Half = VFXPackHalf2(c.r, c.g);
            rp.ColorBA_Half = VFXPackHalf2(c.b, c.a);

            const glm::vec4 uv0 = (i < uvOffsetScales.size()) ? uvOffsetScales[i] : glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
            const glm::vec4 uv1 = (i < uvSubFrames.size()) ? uvSubFrames[i] : glm::vec4(0.0f);

            // Recover cell indices (col + row * cols) cleanly from UVOffsetScales/SubFrames
            uint16_t frame0 = 0;
            uint16_t frame1 = 0;
            if (cols * rows > 1u && uv0.z > 1e-5f && uv0.w > 1e-5f) {
                const uint32_t c0 = static_cast<uint32_t>(std::clamp(std::lround(uv0.x * static_cast<float>(cols)), 0l, static_cast<long>(cols - 1u)));
                const uint32_t r0 = static_cast<uint32_t>(std::clamp(std::lround(uv0.y * static_cast<float>(rows)), 0l, static_cast<long>(rows - 1u)));
                const uint32_t c1 = static_cast<uint32_t>(std::clamp(std::lround(uv1.x * static_cast<float>(cols)), 0l, static_cast<long>(cols - 1u)));
                const uint32_t r1 = static_cast<uint32_t>(std::clamp(std::lround(uv1.y * static_cast<float>(rows)), 0l, static_cast<long>(rows - 1u)));
                frame0 = static_cast<uint16_t>(std::min(r0 * cols + c0, totalFrames - 1u));
                frame1 = static_cast<uint16_t>(std::min(r1 * cols + c1, totalFrames - 1u));
            }
            rp.FlipbookFrames16 = VFXPackFrames16(frame0, frame1);

            const float life = std::max(lifetimes[i], 1e-5f);
            const float normAge = std::clamp(ages[i] / life, 0.0f, 1.0f);
            const float subBlend = std::clamp(uv1.z, 0.0f, 1.0f);
            rp.AgeAndSubBlend_Half2 = VFXPackHalf2(normAge, subBlend);

            if (outCustomData && i < customData.size()) {
                (*outCustomData)[customBase + i] = customData[i];
            }
        };

        if (activeCount >= 512u && JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            JobSystem::ParallelFor(activeCount, packParticle, 256u);
        } else {
            for (uint32_t i = 0u; i < activeCount; ++i) {
                packParticle(i);
            }
        }

        return activeCount;
    }

    void VFXRenderPlanner::PackRibbonOutput(
        const VFXRibbonBuildOutput& ribbonOut,
        std::vector<VFXRibbonNode>& outNodes,
        std::vector<uint32_t>& outIndices,
        uint32_t& outNodeOffset,
        uint32_t& outNodeCount,
        uint32_t& outIndexOffset,
        uint32_t& outIndexCount)
    {
        outNodeOffset = static_cast<uint32_t>(outNodes.size());
        outNodeCount = static_cast<uint32_t>(ribbonOut.Nodes.size());
        outIndexOffset = static_cast<uint32_t>(outIndices.size());
        outIndexCount = static_cast<uint32_t>(ribbonOut.Indices.size());
        if (outNodeCount == 0u || outIndexCount == 0u) {
            outNodeCount = 0u;
            outIndexCount = 0u;
            return;
        }

        outNodes.reserve(outNodes.size() + ribbonOut.Nodes.size());
        for (const auto& src : ribbonOut.Nodes) {
            VFXRibbonNode dst{};
            dst.Position = src.Position;
            dst.HalfWidth = src.HalfWidth;
            dst.Tangent = src.Tangent;
            dst.VCoord = src.VCoord;
            dst.ColorRG_Half = VFXPackHalf2(src.Color.r, src.Color.g);
            dst.ColorBA_Half = VFXPackHalf2(src.Color.b, src.Color.a);
            dst.AgeAndFade_Half2 = VFXPackHalf2(src.AgeNorm, src.TailFade);
            dst.SegmentFlags = src.SegmentFlags;
            outNodes.push_back(dst);
        }
        outIndices.insert(outIndices.end(), ribbonOut.Indices.begin(), ribbonOut.Indices.end());
    }

    void VFXRenderPlanner::BuildSortedIndices(
        const VFXRenderParticle* particles,
        const VFXEmitterHeader& header,
        const RenderVFXEmitterBatch& batch,
        const PerspectiveCamera& camera,
        std::vector<VFXSortKey>& scratchKeys,
        std::vector<uint32_t>& outIndices)
    {
        const uint32_t count = batch.ParticleCount;
        outIndices.clear();
        if (count == 0 || !particles) return;

        outIndices.resize(count);
        const bool needsSort =
            (batch.BlendMode == VFXBlendMode::AlphaBlend ||
             batch.BlendMode == VFXBlendMode::PremultipliedAlpha);

        if (!needsSort) {
            for (uint32_t i = 0; i < count; ++i) {
                outIndices[i] = i;
            }
            return;
        }

        scratchKeys.resize(count);
        const glm::mat4& view = camera.GetViewMatrix();
        const bool isLocal = (batch.SimulationSpace == VFXSimulationSpaceMode::Local);

        auto buildKey = [&](uint32_t i) {
            const VFXRenderParticle& p = particles[i];
            const glm::vec3 worldPos = isLocal
                ? glm::vec3(header.LocalToWorld * glm::vec4(p.Position, 1.0f))
                : p.Position;
            scratchKeys[i].Index = i;
            scratchKeys[i].ViewDepth = -(view * glm::vec4(worldPos, 1.0f)).z;
            scratchKeys[i].ParticleUID = p.ParticleUID;
        };

        if (count >= 2048u && JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            JobSystem::ParallelFor(count, buildKey, 512u);
        } else {
            for (uint32_t i = 0u; i < count; ++i) {
                buildKey(i);
            }
        }

        std::stable_sort(scratchKeys.begin(), scratchKeys.end(),
            [](const VFXSortKey& a, const VFXSortKey& b) {
                // Quantize slightly or compare strictly; identical depth breaks ties by ParticleUID
                if (a.ViewDepth != b.ViewDepth) {
                    return a.ViewDepth > b.ViewDepth; // Back-to-front
                }
                return a.ParticleUID < b.ParticleUID;
            });

        for (uint32_t i = 0; i < count; ++i) {
            outIndices[i] = scratchKeys[i].Index;
        }
    }

    bool VFXRenderPlanner::IsBatchVisibleForCamera(
        const RenderVFXEmitterBatch& batch,
        const PerspectiveCamera& camera)
    {
        if (!batch.HasValidBounds) {
            return true;
        }
        if (batch.MaxRenderDistance > 0.0f && std::isfinite(batch.MaxRenderDistance)) {
            const float dist = VFXBounds::DistancePointToAABB(
                camera.GetPosition(), batch.BoundsMin, batch.BoundsMax);
            if (dist > batch.MaxRenderDistance) {
                return false;
            }
        }
        const VFXFrustumPlanes frustum = VFXFrustumPlanes::FromViewProjection(camera.GetViewProjectionMatrixZO(), true);
        return frustum.IntersectsAABB(batch.BoundsMin, batch.BoundsMax);
    }

    void VFXRenderPlanner::OrderBatchesForView(
        const RenderVFXSnapshot& snapshot,
        const PerspectiveCamera& camera,
        bool preTransparentOnly,
        std::vector<uint32_t>& outOrderedBatchIndices)
    {
        outOrderedBatchIndices.clear();
        struct BatchKey {
            uint32_t BatchIdx = 0;
            int32_t SortLayer = 0;
            int32_t SortOrder = 0;
            int64_t QuantizedDepth = 0;
            uint32_t StableOrder = 0;
        };

        std::vector<BatchKey> keys;
        keys.reserve(snapshot.Batches.size());
        const glm::mat4& view = camera.GetViewMatrix();

        for (uint32_t i = 0; i < static_cast<uint32_t>(snapshot.Batches.size()); ++i) {
            const auto& b = snapshot.Batches[i];
            if (b.IsOpaqueOrCutoutMesh) continue;
            const bool hasGeom = (b.GeometryMode == VFXGeometryMode::Ribbon) ? (b.RibbonIndexCount > 0u) : (b.ParticleCount > 0u);
            if (!hasGeom) continue;
            if (preTransparentOnly && b.SortLayer >= 0) continue;
            if (!preTransparentOnly && b.SortLayer < 0) continue;
            if (!IsBatchVisibleForCamera(b, camera)) continue;

            const float depth = -(view * glm::vec4(b.Position, 1.0f)).z;
            const auto quantized = static_cast<int64_t>(std::llround(depth * 1024.0f));
            keys.push_back({i, b.SortLayer, b.SortOrder, quantized, b.EmitterStableOrder});
        }

        std::sort(keys.begin(), keys.end(), [](const BatchKey& a, const BatchKey& b) {
            if (a.SortLayer != b.SortLayer) return a.SortLayer < b.SortLayer;
            if (a.SortOrder != b.SortOrder) return a.SortOrder < b.SortOrder;
            if (a.QuantizedDepth != b.QuantizedDepth) return a.QuantizedDepth > b.QuantizedDepth; // Back-to-front
            if (a.StableOrder != b.StableOrder) return a.StableOrder < b.StableOrder;
            return a.BatchIdx < b.BatchIdx;
        });

        outOrderedBatchIndices.reserve(keys.size());
        for (const auto& k : keys) {
            outOrderedBatchIndices.push_back(k.BatchIdx);
        }
    }

} // namespace Kite
