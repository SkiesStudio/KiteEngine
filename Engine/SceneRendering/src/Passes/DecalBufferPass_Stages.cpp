#include "DecalBufferPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::Passes::Detail;


    // -------------------------------------------------------------------------
    // TileCullStagePass
    // -------------------------------------------------------------------------
    RenderPassResult DecalBufferPass::TileCullStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner.m_Frame.has_value() || !m_Owner.m_Frame->Enabled ||
            m_Owner.m_Frame->ActiveDecalIndices.empty() || !m_Owner.m_Frame->World || !m_Owner.m_Frame->Camera) {
            return { RenderPassStatus::Disabled, "DecalTileCull: disabled or zero active decals" };
        }
        if (!m_Owner.m_Initialized || !m_Owner.m_ComputeReady || !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "DecalTileCull: compute decal pipeline unavailable" };
        }
        const auto& f = *m_Owner.m_Frame;
        if (!f.SceneDepthTex || !f.SceneDepthTex->IsValid() || !f.SceneDepthTex->GetSRV() ||
            !f.Stage1GeomNormalTex || !f.Stage1GeomNormalTex->IsValid() || !f.Stage1GeomNormalTex->GetSRV() ||
            !f.Stage1LayerMaskTex || !f.Stage1LayerMaskTex->IsValid() || !f.Stage1LayerMaskTex->GetSRV() ||
            !f.DBufferBaseColorTex || !f.DBufferBaseColorTex->IsValid() || !f.DBufferBaseColorTex->GetUAV() ||
            !f.DBufferNormalTex || !f.DBufferNormalTex->IsValid() || !f.DBufferNormalTex->GetUAV() ||
            !f.DBufferRoughMetalTex || !f.DBufferRoughMetalTex->IsValid() || !f.DBufferRoughMetalTex->GetUAV() ||
            !f.CorrespondenceHashTex || !f.CorrespondenceHashTex->IsValid() || !f.CorrespondenceHashTex->GetUAV()) {
            return RenderPassResult::Failed("DecalTileCull: missing Stage 1 inputs or Stage 2 DBuffer targets");
        }

        const uint32_t w = std::max(1u, f.Width);
        const uint32_t h = std::max(1u, f.Height);
        m_Owner.m_TileCountX = std::max(1u, (w + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        m_Owner.m_TileCountY = std::max(1u, (h + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        const uint32_t totalTiles = m_Owner.m_TileCountX * m_Owner.m_TileCountY;

        if (!m_Owner.AcquireActiveSlot(totalTiles)) {
            return RenderPassResult::Failed("DecalTileCull: failed acquiring slot resources");
        }

        // Order active view decals by ascending retention priority so DecalTileCullCS's
        // highest-index bitmap filter deterministically retains the top 32 highest-priority decals.
        struct OrderedDecalCandidate {
            uint32_t SrcIdx = 0u;
            int32_t PriorityRank = 0;
            float DistanceSq = 0.0f;
            uint32_t StableKey = 0u;
        };
        const glm::vec3 camPos = f.Camera->GetPosition();
        std::vector<OrderedDecalCandidate> orderedCandidates;
        orderedCandidates.reserve(f.ActiveDecalIndices.size());
        for (const uint32_t srcIdx : f.ActiveDecalIndices) {
            if (srcIdx >= f.World->Decals.size()) {
                continue;
            }
            const RenderDecalVolume& d = f.World->Decals[srcIdx];
            if (!d.AffectStaticMeshes && !d.AffectSkeletalMeshes) {
                continue;
            }
            const glm::vec3 diff = d.BoundsCenter - camPos;
            const uint32_t stableKey = d.StableUUID != 0
                ? static_cast<uint32_t>((d.StableUUID ^ (d.StableUUID >> 32)) & 0xFFFFFFFFu)
                : (d.EntityID != 0 ? d.EntityID : srcIdx);
            const int32_t priorityRank = ComputeEffectiveDecalSortOrder(d.Priority, d.SortOrder);
            orderedCandidates.push_back({ srcIdx, priorityRank, glm::dot(diff, diff), stableKey });
        }
        std::sort(orderedCandidates.begin(), orderedCandidates.end(),
            [](const OrderedDecalCandidate& a, const OrderedDecalCandidate& b) {
                if (a.PriorityRank != b.PriorityRank) return a.PriorityRank < b.PriorityRank;
                if (a.DistanceSq != b.DistanceSq) return a.DistanceSq > b.DistanceSq;
                if (a.StableKey != b.StableKey) return a.StableKey > b.StableKey;
                return a.SrcIdx > b.SrcIdx;
            });

        // Resolve decal materials and build CPU staging arrays before Declare() so space9 textures enter RenderGraph cleanly.
        m_Owner.m_PreparedVolumes.clear();
        m_Owner.m_PreparedFadeParams.clear();
        const uint32_t cap = std::min<uint32_t>(static_cast<uint32_t>(orderedCandidates.size()), kMaxDecalsPerView);
        m_Owner.m_PreparedVolumes.reserve(cap);
        m_Owner.m_PreparedFadeParams.reserve(cap);

        for (uint32_t i = 0u; i < cap; ++i) {
            const uint32_t srcIdx = orderedCandidates[i].SrcIdx;
            const RenderDecalVolume& d = f.World->Decals[srcIdx];

            glm::vec2 matUVScale{ 1.0f, 1.0f };
            glm::vec2 matUVOffset{ 0.0f, 0.0f };
            uint32_t matGen = 0u;
            std::string matDiag;
            const uint32_t matIdx = m_Owner.ResolveDecalMaterialIndex(d, matUVScale, matUVOffset, matGen, matDiag);
            if (!matDiag.empty() && m_Owner.m_ReportedDiagnostics.insert(matDiag).second) {
                if (f.Diagnostics) {
                    f.Diagnostics->AddFallback(matDiag);
                } else {
                    context.View->Diagnostics().AddFallback(matDiag);
                }
            }

            // WorldToLocalRow0..3 store transposed columns = matrix rows matching dot(Row, worldPos) in HLSL.
            const glm::mat4 w2lT = glm::transpose(d.WorldToLocal);
            GPUDecalVolume gpu{};
            gpu.WorldToLocalRow0 = w2lT[0];
            gpu.WorldToLocalRow1 = w2lT[1];
            gpu.WorldToLocalRow2 = w2lT[2];
            gpu.WorldToLocalRow3 = w2lT[3];
            gpu.BoundsSphere = glm::vec4(d.BoundsCenter, d.BoundsRadius);
            gpu.AlbedoTintAndOpacity = glm::vec4(
                d.TintColor.r, d.TintColor.g, d.TintColor.b,
                std::clamp(d.Opacity * d.TintColor.a, 0.0f, 1.0f));
            gpu.MaterialAndFadeParams = glm::vec4(
                std::clamp(d.RoughnessOverride, 0.04f, 1.0f),
                std::clamp(d.MetallicOverride, 0.0f, 1.0f),
                std::max(d.NormalStrength, 0.0f),
                std::clamp(d.AngleFadeEnd, 0.0f, 1.0f));
            gpu.TextureHandlesAndFlags = glm::uvec4(
                matIdx,
                (matIdx != kInvalidDecalMaterialIndex) ? std::max(1u, matGen) : 0u,
                kInvalidDecalMaterialIndex,
                PackDecalGPUFlags(
                    d.ChannelMask,
                    d.NormalBlendMode,
                    ComputeEffectiveDecalSortOrder(d.Priority, d.SortOrder),
                    d.AffectStaticMeshes,
                    d.AffectSkeletalMeshes,
                    d.OverrideRoughness,
                    d.OverrideMetallic));
            gpu.MaskAndCorrespondence = glm::uvec4(
                d.LayerMask,
                HashDecalCorrespondenceSeed(d, orderedCandidates[i].StableKey),
                matIdx,
                d.EntityID);
            gpu.UVScaleOffset = glm::vec4(
                matUVScale.x * d.UVScale.x,
                matUVScale.y * d.UVScale.y,
                matUVOffset.x + d.UVOffset.x,
                matUVOffset.y + d.UVOffset.y);

            m_Owner.m_PreparedVolumes.push_back(gpu);
            m_Owner.m_PreparedFadeParams.emplace_back(
                std::clamp(d.AngleFadeStart, 0.0f, 1.0f),
                std::clamp(d.AngleFadeEnd, 0.0f, 1.0f),
                std::max(d.FadeDistance, 0.0f),
                std::max(d.FadeRange, 0.0f));
        }

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            (void)bindless.FlushMaterialHeap();
        }

        m_Owner.m_ActiveDecalCount = static_cast<uint32_t>(m_Owner.m_PreparedVolumes.size());
        m_Owner.m_LatestTelemetry.ActiveViewDecals = m_Owner.m_ActiveDecalCount;
        m_Owner.m_LatestTelemetry.OmittedViewDecals = f.OmittedViewDecalCount;

        m_Owner.m_PreparedConstants = {};
        m_Owner.m_PreparedConstants.InvViewProjection = f.InvViewProjectionZO;
        m_Owner.m_PreparedConstants.ViewProjection = f.ViewProjectionZO;
        m_Owner.m_PreparedConstants.CameraPosAndFade = glm::vec4(f.Camera->GetPosition(), 1.0f);
        m_Owner.m_PreparedConstants.ViewportAndTileParams = glm::vec4(
            static_cast<float>(w),
            static_cast<float>(h),
            1.0f / static_cast<float>(w),
            1.0f / static_cast<float>(h));
        m_Owner.m_PreparedConstants.TileGridAndCounts = glm::uvec4(
            m_Owner.m_TileCountX,
            m_Owner.m_TileCountY,
            m_Owner.m_ActiveDecalCount,
            0u);
        const glm::mat4& camView = f.Camera->GetViewMatrix();
        const glm::vec3 camForward(-camView[0][2], -camView[1][2], -camView[2][2]);
        m_Owner.m_PreparedConstants.ViewForwardAndBias = glm::vec4(camForward, 0.0005f);
        m_Owner.m_PreparedConstants.Reserved0 = glm::vec4(f.Jitter.x, f.Jitter.y, 0.0f, 0.0f);

        m_Owner.m_ActivePrepared = true;
        return {};
    }

    void DecalBufferPass::TileCullStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner.m_ActivePrepared || !m_Owner.m_Frame.has_value() || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return;
        }
        const auto& f = *m_Owner.m_Frame;
        const auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        graph.AddPass(GetName(), {
            { f.SceneDepthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read }
        });
        (void)graph.DeclareBuffer(GetName(), slot.PassConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        (void)graph.DeclareBuffer(GetName(), slot.DecalVolumesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalCountsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalIndicesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), slot.OverflowTelemetryBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
    }

    RenderPassResult DecalBufferPass::TileCullStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        if (!m_Owner.m_ActivePrepared || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return {};
        }
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        if (!slot.PassConstantsCB.UpdateData(&m_Owner.m_PreparedConstants, sizeof(DecalPassConstants))) {
            return RenderPassResult::Failed("DecalTileCull: failed updating DecalPassConstants CB");
        }
        if (!m_Owner.m_PreparedVolumes.empty()) {
            if (!slot.DecalVolumesBuf.UpdateData(
                    m_Owner.m_PreparedVolumes.data(),
                    m_Owner.m_PreparedVolumes.size() * sizeof(GPUDecalVolume)) ||
                !slot.DecalFadeParamsBuf.UpdateData(
                    m_Owner.m_PreparedFadeParams.data(),
                    m_Owner.m_PreparedFadeParams.size() * sizeof(glm::vec4))) {
                return RenderPassResult::Failed("DecalTileCull: failed uploading GPUDecalVolume buffers");
            }
        }
        const auto& f = *m_Owner.m_Frame;
        const std::array<nri::Descriptor*, 3> space2UAVs = {
            slot.TileDecalCountsBuf.GetUAV(),
            slot.TileDecalIndicesBuf.GetUAV(),
            slot.OverflowTelemetryBuf.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> space2SRVs = { f.SceneDepthTex->GetSRV() };
        const std::array<nri::Descriptor*, 1> space8SRVs = { slot.DecalVolumesBuf.GetSRV() };
        if (!slot.Pool.UpdateBufferRange(slot.CullSpace2Set, 0u, 0u, space2UAVs) ||
            !slot.Pool.UpdateTextureRange(slot.CullSpace2Set, 1u, 0u, space2SRVs) ||
            !slot.Pool.UpdateBufferRange(slot.CullSpace8Set, 0u, 0u, space8SRVs)) {
            return RenderPassResult::Failed("DecalTileCull: failed updating descriptor sets");
        }
        return {};
    }

    RenderPassResult DecalBufferPass::TileCullStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner.m_ActivePrepared || !context.Commands || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return RenderPassResult::Failed("DecalTileCull: missing prepared inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("DecalTileCull: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        slot.InFlight = true;
        slot.Completion = {};
        if (std::find(m_Owner.m_PendingSlotIndices.begin(), m_Owner.m_PendingSlotIndices.end(), m_Owner.m_ActiveSlot) ==
            m_Owner.m_PendingSlotIndices.end()) {
            m_Owner.m_PendingSlotIndices.push_back(m_Owner.m_ActiveSlot);
        }

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.PassConstantsCB.AcquireLease());
        cmd.KeepAlive(slot.DecalVolumesBuf.AcquireLease());
        cmd.KeepAlive(slot.TileDecalCountsBuf.AcquireLease());
        cmd.KeepAlive(slot.TileDecalIndicesBuf.AcquireLease());
        cmd.KeepAlive(slot.OverflowTelemetryBuf.AcquireLease());

        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner.m_TileCullLayout);
        slot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.CullSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.CullSpace8Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, slot.PassConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // Zero atomic overflow telemetry counters cleanly in-pass via UAV clear compute shader.
        cmd.SetPipeline(m_Owner.m_ClearTelemetryPSO);
        cmd.Dispatch(1u, 1u, 1u);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });
        cmd.PipelineBarrier(uavBarrier);

        cmd.SetPipeline(m_Owner.m_TileCullPSO);
        cmd.Dispatch(m_Owner.m_TileCountX, m_Owner.m_TileCountY, 1u);

        if (m_Owner.m_Frame->DispatchCount) {
            ++(*m_Owner.m_Frame->DispatchCount);
        }
        return {};
    }

    void DecalBufferPass::TileCullStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // ProjectStagePass
    // -------------------------------------------------------------------------
    RenderPassResult DecalBufferPass::ProjectStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner.m_ActivePrepared || !m_Owner.m_Frame.has_value() || !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "DecalProject: disabled or DecalTileCull skipped" };
        }
        return {};
    }

    void DecalBufferPass::ProjectStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner.m_ActivePrepared || !m_Owner.m_Frame.has_value() || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return;
        }
        const auto& f = *m_Owner.m_Frame;
        const auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];

        graph.AddPass(GetName(), {
            { f.SceneDepthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.Stage1GeomNormalRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.Stage1LayerMaskRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.DBufferBaseColorRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve },
            { f.DBufferNormalRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve },
            { f.DBufferRoughMetalRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve },
            { f.CorrespondenceHashRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve }
        }, { "DecalTileCull" });

        (void)graph.DeclareBuffer(GetName(), slot.PassConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        (void)graph.DeclareBuffer(GetName(), slot.DecalVolumesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), slot.DecalFadeParamsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalCountsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalIndicesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.OverflowTelemetryBuf.AcquireLease(), RHI::RHIAccess::CopySource, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.OverflowTelemetryReadbackBuf.AcquireLease(), RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false);
        (void)graph.DeclareRead(GetName(), m_Owner.m_FallbackFloatTex.GetSRV());
        if (auto black = RHI::RHIMaterial::GetDefaultBlackTexture(); black && black->IsValid()) {
            (void)graph.DeclareRead(GetName(), black->GetSRV());
        }
        if (auto white = RHI::RHIMaterial::GetDefaultWhiteTexture(); white && white->IsValid()) {
            (void)graph.DeclareRead(GetName(), white->GetSRV());
        }
        if (auto flatNrm = RHI::RHIMaterial::GetDefaultFlatNormalTexture(); flatNrm && flatNrm->IsValid()) {
            (void)graph.DeclareRead(GetName(), flatNrm->GetSRV());
        }
        if (auto halfR = RHI::RHIMaterial::GetDefaultRoughnessTexture(); halfR && halfR->IsValid()) {
            (void)graph.DeclareRead(GetName(), halfR->GetSRV());
        }
        if (auto cubePref = RHI::RHIMaterial::GetDefaultPrefilterCubemap(); cubePref && cubePref->IsValid()) {
            (void)graph.DeclareRead(GetName(), cubePref->GetSRV());
        }
    }

    RenderPassResult DecalBufferPass::ProjectStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        if (!m_Owner.m_ActivePrepared || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return {};
        }
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        const auto& f = *m_Owner.m_Frame;

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            return RenderPassResult::Failed("DecalProject: RHIBindlessRegistry uninitialized");
        }
        if (!context.Graph) {
            return RenderPassResult::Failed("DecalProject: missing RenderGraph");
        }
        if (!context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
            return RenderPassResult::Failed("DecalProject: failed declaring bindless material heap");
        }
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
            !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
            return RenderPassResult::Failed("DecalProject: failed declaring bindless material graph param heap");
        }
        if (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
            !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
            return RenderPassResult::Failed("DecalProject: failed declaring bindless material relief heap");
        }
        for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
            if (srv && !context.Graph->DeclareRead(GetName(), srv)) {
                return RenderPassResult::Failed("DecalProject: failed declaring bindless texture read");
            }
        }

        const std::array<nri::Descriptor*, 4> space2UAVs = {
            f.DBufferBaseColorTex->GetUAV(),
            f.DBufferNormalTex->GetUAV(),
            f.DBufferRoughMetalTex->GetUAV(),
            f.CorrespondenceHashTex->GetUAV()
        };
        const std::array<nri::Descriptor*, 4> space2SRVs = {
            f.SceneDepthTex->GetSRV(),
            f.Stage1GeomNormalTex->GetSRV(),
            f.Stage1LayerMaskTex->GetSRV(),
            m_Owner.m_FallbackFloatTex.GetSRV()
        };
        const std::array<nri::Descriptor*, 4> space8SRVs = {
            slot.DecalVolumesBuf.GetSRV(),
            slot.TileDecalCountsBuf.GetSRV(),
            slot.TileDecalIndicesBuf.GetSRV(),
            slot.DecalFadeParamsBuf.GetSRV()
        };

        if (!slot.Pool.UpdateTextureRange(slot.ProjectSpace2Set, 0u, 0u, space2UAVs) ||
            !slot.Pool.UpdateTextureRange(slot.ProjectSpace2Set, 1u, 0u, space2SRVs) ||
            !slot.Pool.UpdateBufferRange(slot.ProjectSpace8Set, 0u, 0u, space8SRVs) ||
            !bindless.PopulateSpace9DescriptorSet(slot.Pool, slot.ProjectSpace9Set)) {
            return RenderPassResult::Failed("DecalProject: failed updating descriptor sets");
        }
        return {};
    }

    RenderPassResult DecalBufferPass::ProjectStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner.m_ActivePrepared || !context.Commands || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return RenderPassResult::Failed("DecalProject: missing prepared inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("DecalProject: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.DecalFadeParamsBuf.AcquireLease());
        cmd.KeepAlive(slot.OverflowTelemetryReadbackBuf.AcquireLease());
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            cmd.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                cmd.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
            }
            if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                cmd.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
            }
        }

        // Copy tile cull overflow telemetry into host readback for non-blocking next-frame diagnostics.
        cmd.CopyBuffer(*slot.OverflowTelemetryReadbackBuf.GetNative(), 0ull, *slot.OverflowTelemetryBuf.GetNative(), 0ull, 16ull);
        slot.HasSubmittedReadback = true;

        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner.m_ProjectLayout);
        slot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.ProjectSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.ProjectSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 2u, slot.ProjectSpace9Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, slot.PassConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner.m_ProjectPSO);
        cmd.Dispatch(m_Owner.m_TileCountX, m_Owner.m_TileCountY, 1u);
        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed(context.Graph && !context.Graph->GetError().empty()
                ? context.Graph->GetError()
                : "DecalProject: GPU command validation failed");
        }

        m_Owner.m_LastRecordedSlot = m_Owner.m_ActiveSlot;
        if (m_Owner.m_Frame->DispatchCount) {
            ++(*m_Owner.m_Frame->DispatchCount);
        }
        return {};
    }

    void DecalBufferPass::ProjectStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Owner.ClearFrameInputs();
    }

    // -------------------------------------------------------------------------
    // ClearCorrespondenceStagePass (1-frame 0u clear on >0 -> 0 decal transition)
    // -------------------------------------------------------------------------
    RenderPassResult DecalBufferPass::ClearCorrespondenceStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner.m_ClearCorrFrame.has_value() || !m_Owner.m_ClearCorrReady || !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "DecalCorrClear: not requested or compute unavailable" };
        }
        if (!m_Owner.AcquireActiveSlot(1u)) {
            return RenderPassResult::Failed("DecalCorrClear: failed acquiring slot resources");
        }
        return {};
    }

    void DecalBufferPass::ClearCorrespondenceStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner.m_ClearCorrFrame.has_value() || !m_Owner.m_ClearCorrReady ||
            m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return;
        }
        const auto& c = *m_Owner.m_ClearCorrFrame;
        const auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        graph.AddPass(GetName(), {
            { c.Res, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve }
        });
        (void)graph.DeclareBuffer(GetName(), slot.PassConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
    }

    RenderPassResult DecalBufferPass::ClearCorrespondenceStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        if (!m_Owner.m_ClearCorrFrame.has_value() || !m_Owner.m_ClearCorrReady ||
            m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return {};
        }
        const auto& c = *m_Owner.m_ClearCorrFrame;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        std::array<uint32_t, 64> sizeWords{};
        sizeWords[0] = c.Width;
        sizeWords[1] = c.Height;
        if (!slot.PassConstantsCB.UpdateData(sizeWords.data(), sizeof(sizeWords))) {
            return RenderPassResult::Failed("DecalCorrClear: failed updating ClearCorrConstants CB");
        }
        const std::array<nri::Descriptor*, 1> space2UAVs{ c.Tex->GetUAV() };
        if (!slot.ClearCorrSpace2Set ||
            !slot.Pool.UpdateTextureRange(slot.ClearCorrSpace2Set, 0u, 0u, space2UAVs)) {
            return RenderPassResult::Failed("DecalCorrClear: failed updating space2 UAV descriptor");
        }
        return {};
    }

    RenderPassResult DecalBufferPass::ClearCorrespondenceStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner.m_ClearCorrFrame.has_value() || !context.Commands ||
            m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return RenderPassResult::Failed("DecalCorrClear: missing clear inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("DecalCorrClear: RenderGraph BeginPass failed");
        }
        const auto& c = *m_Owner.m_ClearCorrFrame;
        auto& cmd = *context.Commands;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        slot.InFlight = true;
        slot.Completion = {};
        if (std::find(m_Owner.m_PendingSlotIndices.begin(), m_Owner.m_PendingSlotIndices.end(), m_Owner.m_ActiveSlot) ==
            m_Owner.m_PendingSlotIndices.end()) {
            m_Owner.m_PendingSlotIndices.push_back(m_Owner.m_ActiveSlot);
        }

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.PassConstantsCB.AcquireLease());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner.m_ClearCorrLayout);
        slot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.ClearCorrSpace2Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, slot.PassConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner.m_ClearCorrPSO);
        const uint32_t gx = (c.Width + kDecalTileSizePx - 1u) / kDecalTileSizePx;
        const uint32_t gy = (c.Height + kDecalTileSizePx - 1u) / kDecalTileSizePx;
        cmd.Dispatch(std::max(1u, gx), std::max(1u, gy), 1u);
        if (c.DispatchCount) {
            ++(*c.DispatchCount);
        }
        return {};
    }

    void DecalBufferPass::ClearCorrespondenceStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Owner.ClearClearCorrespondenceTarget();
    }

} // namespace Kite::Passes
