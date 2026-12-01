#include <Kite/GLVFXCompatibilityAdapter.hpp>
#include <Kite/Log.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <cmath>
#include <vector>

namespace Kite {

    GLVFXRenderDiagnostics GLVFXCompatibilityAdapter::RenderSnapshot(
        ParticleRenderer& glRenderer,
        const RenderVFXSnapshot& snapshot,
        const PerspectiveCamera& camera,
        const ParticleLightEnvironment& lightEnv,
        const std::shared_ptr<Framebuffer>& targetFBO)
    {
        GLVFXRenderDiagnostics diag;
        if (snapshot.IsEmpty()) return diag;

        glRenderer.SetLightEnvironment(lightEnv);
        glRenderer.Begin(camera, targetFBO, camera.GetNearClip(), camera.GetFarClip());

        std::vector<uint32_t> batchOrder;
        VFXRenderPlanner::OrderBatchesForView(snapshot, camera, true, batchOrder);
        std::vector<uint32_t> postOrder;
        VFXRenderPlanner::OrderBatchesForView(snapshot, camera, false, postOrder);
        batchOrder.insert(batchOrder.end(), postOrder.begin(), postOrder.end());

        std::vector<VFXSortKey> sortKeys;
        std::vector<uint32_t> sortedIndices;
        std::vector<ParticleInstanceVertex> instances;

        for (uint32_t batchIdx : batchOrder) {
            const auto& batch = snapshot.Batches[batchIdx];
            if (batch.ParticleCount == 0 || batch.HeaderIndex >= snapshot.EmitterHeaders.size()) continue;
            if (batch.GeometryMode != VFXGeometryMode::Billboard) {
                diag.Warnings.push_back("VFX_ROUTE_UNSUPPORTED_OPENGL: Geometry mode (" +
                    batch.EmitterName + ") requires D3D12/Vulkan SM 6.0 backend.");
                continue;
            }
            if (batch.Material.UseMaterialGraph) {
                diag.Warnings.push_back("VFX_ROUTE_UNSUPPORTED_OPENGL: MaterialGraph (" +
                    batch.EmitterName + ") uses fallback flat shading on OpenGL compatibility tier.");
            }
            if (batch.ParticleOffset + batch.ParticleCount > snapshot.Particles.size()) continue;

            const VFXRenderParticle* particles = snapshot.Particles.data() + batch.ParticleOffset;
            const VFXEmitterHeader& hdr = snapshot.EmitterHeaders[batch.HeaderIndex];

            VFXRenderPlanner::BuildSortedIndices(particles, hdr, batch, camera, sortKeys, sortedIndices);

            instances.resize(sortedIndices.size());
            const bool isLocal = (batch.SimulationSpace == VFXSimulationSpaceMode::Local);
            const float cols = std::max(1.0f, hdr.AtlasAndSoftParams.x);
            const float rows = std::max(1.0f, hdr.AtlasAndSoftParams.y);
            const float cellW = 1.0f / cols;
            const float cellH = 1.0f / rows;
            const float maxScale = isLocal
                ? std::max({std::abs(batch.Scale.x), std::abs(batch.Scale.y), std::abs(batch.Scale.z)})
                : 1.0f;

            for (size_t i = 0; i < sortedIndices.size(); ++i) {
                const VFXRenderParticle& rp = particles[sortedIndices[i]];
                auto& v = instances[i];
                if (isLocal) {
                    v.Position = batch.Position + (batch.Rotation * (rp.Position * batch.Scale));
                    v.Velocity = batch.Rotation * (rp.Velocity * batch.Scale);
                } else {
                    v.Position = rp.Position;
                    v.Velocity = rp.Velocity;
                }
                v.Size = rp.ScaleX * maxScale;

                const glm::vec2 rg = VFXUnpackHalf2(rp.ColorRG_Half);
                const glm::vec2 ba = VFXUnpackHalf2(rp.ColorBA_Half);
                v.Color = glm::vec4(rg.x, rg.y, ba.x, ba.y);

                const glm::quat q = VFXUnpackQuatSnorm16(rp.QuatSnorm16_XY, rp.QuatSnorm16_ZW);
                v.Rotation = 2.0f * std::atan2(q.z, q.w);
                v.Orientation = static_cast<int>(batch.Orientation);

                const uint32_t uCols = static_cast<uint32_t>(cols);
                const uint32_t uRows = static_cast<uint32_t>(rows);
                const uint32_t f0 = rp.FlipbookFrames16 & 0xFFFFu;
                const uint32_t f1 = (rp.FlipbookFrames16 >> 16u) & 0xFFFFu;
                const uint32_t col0 = f0 % uCols;
                const uint32_t row0 = (uRows - 1u) - std::min(f0 / uCols, uRows - 1u);
                const uint32_t col1 = f1 % uCols;
                const uint32_t row1 = (uRows - 1u) - std::min(f1 / uCols, uRows - 1u);
                const glm::vec2 ageBlend = VFXUnpackHalf2(rp.AgeAndSubBlend_Half2);

                v.UVOffsetScale = glm::vec4(col0 * cellW, row0 * cellH, cellW, cellH);
                v.UVSubFrame = glm::vec4(col1 * cellW, row1 * cellH, ageBlend.y, batch.LightingEnabled ? 1.0f : 0.0f);
            }

            glRenderer.RenderPreparedBatch(batch, instances, batch.GLTexture, batch.GLNormal);
        }

        for (const auto& batch : snapshot.Batches) {
            if (batch.IsOpaqueOrCutoutMesh && batch.ParticleCount > 0) {
                diag.Warnings.push_back("VFX_ROUTE_UNSUPPORTED_OPENGL: Opaque/Cutout Mesh geometry mode (" +
                    batch.EmitterName + ") requires D3D12/Vulkan SM 6.0 backend.");
            }
        }

        glRenderer.End();
        diag.DrawCalls = glRenderer.GetDrawCallCount();
        diag.RenderedParticles = glRenderer.GetRenderedParticleCount();
        return diag;
    }

} // namespace Kite
