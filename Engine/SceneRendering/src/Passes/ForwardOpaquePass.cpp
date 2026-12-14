#include "ForwardOpaquePassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    bool ForwardOpaquePass::Init(RHIDevice& device,
                                 ShadowPass& shadowPass,
                                 EnvironmentCoordinator& envCoordinator) {
        Shutdown();
        m_Device = &device;
        m_ShadowPass = &shadowPass;
        m_Environment = &envCoordinator;

        auto& bindless = RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxTextures2DArray = 16u;
            m_Space9Budget.MaxSamplers = kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }

        if (!CompileShaders(device) || !CreatePipelineLayout()) {
            Shutdown();
            return false;
        }
        if (!m_AnisoSampler.Init(RHISamplerDesc::Anisotropic16x())) {
            Shutdown();
            return false;
        }
        if (!InitForwardAreaLightLTC(device, m_AreaLightLTC)) {
            Shutdown();
            return false;
        }
        if (!m_FallbackInstanceDataBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "ForwardIndirectFallbackInst")) ||
            !m_FallbackIndirectMaterialBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(ForwardIndirectInstanceMaterial), false, RHIMemoryLocation::HostUpload, "ForwardIndirectFallbackMat")) ||
            !m_FallbackFoliageMetaBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(GPUFoliageInstanceMeta), false, RHIMemoryLocation::HostUpload, "ForwardIndirectFallbackFoliageMeta")) ||
            !m_FallbackVSMCB.Init(RHIBufferDesc::Constant(
                sizeof(VSMReceiverConstants), RHIMemoryLocation::HostUpload, "ForwardFallbackVSMCB")) ||
            !m_FallbackVSMBuffer.Init(RHIBufferDesc::Structured(
                4u, 256u, false, RHIMemoryLocation::HostUpload, "ForwardFallbackVSMBuf")) ||
            !m_FallbackMorphDeltaBuffer.Init(RHIBufferDesc::Structured(
                1u, 32u, false, RHIMemoryLocation::HostUpload, "ForwardFallbackMorphDelta")) ||
            !m_FallbackMorphWeightsBuffer.Init(RHIBufferDesc::Structured(
                1u, 16u, false, RHIMemoryLocation::HostUpload, "ForwardFallbackMorphWeights"))) {
            Shutdown();
            return false;
        }
        {
            RHITextureDesc vsmFallbackTexDesc{};
            vsmFallbackTexDesc.Width = 1u;
            vsmFallbackTexDesc.Height = 1u;
            vsmFallbackTexDesc.Format = RHITextureFormat::R32_UINT;
            vsmFallbackTexDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            vsmFallbackTexDesc.DebugName = "ForwardFallbackVSMTex";
            if (!m_FallbackVSMTexture.Init(vsmFallbackTexDesc)) {
                Shutdown();
                return false;
            }
            uint32_t zeroTexel = 0u;
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = &zeroTexel;
            sub.sliceNum = 1u;
            sub.rowPitch = sizeof(uint32_t);
            sub.slicePitch = sizeof(uint32_t);
            nri::TextureUploadDesc up{};
            up.texture = m_FallbackVSMTexture.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
            if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                Shutdown();
                return false;
            }
        }
        {
            const GPUInstanceData dummyInst{};
            const ForwardIndirectInstanceMaterial dummyMat{};
            const GPUFoliageInstanceMeta dummyMeta{};
            const VSMReceiverConstants zeroVsmCB{};
            std::vector<uint8_t> zerosBuf(1024u, 0u);
            if (!m_FallbackInstanceDataBuffer.UpdateData(&dummyInst, sizeof(dummyInst)) ||
                !m_FallbackIndirectMaterialBuffer.UpdateData(&dummyMat, sizeof(dummyMat)) ||
                !m_FallbackFoliageMetaBuffer.UpdateData(&dummyMeta, sizeof(dummyMeta)) ||
                !m_FallbackVSMCB.UpdateData(&zeroVsmCB, sizeof(zeroVsmCB)) ||
                !m_FallbackVSMBuffer.UpdateData(zerosBuf.data(), zerosBuf.size()) ||
                !m_FallbackMorphDeltaBuffer.UpdateData(zerosBuf.data(), 32u) ||
                !m_FallbackMorphWeightsBuffer.UpdateData(zerosBuf.data(), 16u)) {
                Shutdown();
                return false;
            }
        }

        m_Slots.resize(kMinForwardSlots);
        for (size_t idx = 0; idx < m_Slots.size(); ++idx) {
            if (!InitFrameSlot(m_Slots[idx], idx)) {
                Shutdown();
                return false;
            }
        }
        m_ActiveSlot = 0;
        m_InFrame = false;

        if (!m_DisabledFogConstantBuffer.Init(RHIBufferDesc::Constant(
                sizeof(RHIVolumetricFogConstants), RHIMemoryLocation::HostUpload, "DisabledFogConstantsBuffer"))) {
            Shutdown();
            return false;
        }
        {
            const RHIVolumetricFogConstants disabledFog{};
            if (!m_DisabledFogConstantBuffer.UpdateData(&disabledFog, sizeof(disabledFog))) {
                Shutdown();
                return false;
            }
        }

        if (!CreateGraphicsPipeline()) {
            Shutdown();
            return false;
        }
        if (!m_DefaultInstanceBuffer.Init(RHIBufferDesc::Constant(
                sizeof(RHIBatchInstanceConstants), RHIMemoryLocation::HostUpload, "DefaultBatchInstanceConstants"))) {
            Shutdown();
            return false;
        }
        {
            const RHIBatchInstanceConstants defaultInstances{};
            if (!m_DefaultInstanceBuffer.UpdateData(&defaultInstances, sizeof(defaultInstances))) {
                Shutdown();
                return false;
            }
        }

        m_Initialized = true;
        if (device.GetCapabilities().SupportsComputeShaders) {
            GPUIndirectCullerDesc cullerDesc{};
            cullerDesc.MaxDrawCount = 131072u;
            cullerDesc.MaxViews = 64u;
            cullerDesc.MaxCandidatesPerView = 65536u;
            cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
            cullerDesc.FrameSlotCount = 3u;
            cullerDesc.DebugName = "CameraGPUIndirectCuller";
            if (!m_CameraIndirectCuller.Init(cullerDesc)) {
                KITE_CORE_WARN("ForwardOpaquePass: CameraGPUIndirectCuller init failed ({}); using CPUForward batching.",
                               m_CameraIndirectCuller.GetDiagnostic());
                m_CameraIndirectCuller.Shutdown();
            }
        }
        m_FoliageImpostorPass = std::make_unique<FoliageImpostorPass>();
        if (!m_FoliageImpostorPass->Init(device)) {
            KITE_CORE_WARN("ForwardOpaquePass: FoliageImpostorPass init failed; octahedral impostors disabled.");
            m_FoliageImpostorPass.reset();
        }
        return true;
    }

    bool ForwardOpaquePass::InitFrameSlot(ForwardFrameSlot& slot, size_t slotIndex) {
        if (!m_Device || !m_ShadowPass || !m_Environment || !m_PipelineLayout.IsValid() || !m_AreaLightLTC.IsValid()) {
            return false;
        }
        constexpr uint32_t materialSets = 4096 + 24;
        auto materialPoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(
            materialSets * kForwardTextureCount + 32u + ComputeSpace9TextureDescriptorCount(m_Space9Budget),
            materialSets);
        materialPoolDesc.MaxSamplers = std::max(16u, m_Space9Budget.MaxSamplers) + 32u;
        materialPoolDesc.MaxStructuredBuffers = std::max(materialPoolDesc.MaxStructuredBuffers, 64u);
        materialPoolDesc.DebugName = "ForwardDescriptorPool_Slot" + std::to_string(slotIndex);
        if (!slot.DescriptorPool.Init(materialPoolDesc)) {
            return false;
        }
        if (!slot.SceneConstantBuffer.Init(RHIBufferDesc::Constant(
                sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "SceneConstantsBuffer")) ||
            !slot.LightBuffer.Init(*m_Device) ||
            !slot.WindConstantBuffer.Init(RHIBufferDesc::Constant(
                (sizeof(RenderWindEnvironment) + 255u) & ~255u, RHIMemoryLocation::HostUpload, "ForwardWindCB")) ||
            !slot.OpaqueFogConstantBuffer.Init(RHIBufferDesc::Constant(
                sizeof(RHIVolumetricFogConstants), RHIMemoryLocation::HostUpload, "ForwardOpaqueFogCB"))) {
            return false;
        }
        {
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            const RHIVolumetricFogConstants defaultOpaqueFog{};
            if (!slot.WindConstantBuffer.UpdateData(paddedWind.data(), paddedWind.size()) ||
                !slot.OpaqueFogConstantBuffer.UpdateData(&defaultOpaqueFog, sizeof(defaultOpaqueFog))) {
                return false;
            }
        }

        slot.DefaultDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        if (!slot.DefaultDescriptorSet) {
            return false;
        }

        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto normalTex = RHIMaterial::GetDefaultFlatNormalTexture();
        auto roughTex = RHIMaterial::GetDefaultRoughnessTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto irradianceTex = m_Environment->GetIrradianceMap() ? m_Environment->GetIrradianceMap() : RHIMaterial::GetDefaultIrradianceCubemap();
        auto prefilterTex = m_Environment->GetPrefilterMap() ? m_Environment->GetPrefilterMap() : RHIMaterial::GetDefaultPrefilterCubemap();
        auto brdfLUTTex = m_Environment->GetBRDFLUT() ? m_Environment->GetBRDFLUT() : RHIMaterial::GetDefaultBRDFLUT();
        if (!whiteTex || !normalTex || !roughTex || !blackTex || !irradianceTex || !prefilterTex || !brdfLUTTex) {
            return false;
        }

        std::array<nri::Descriptor*, static_cast<size_t>(RHITextureSlot::Count) + 7> defaultSRVs{};
        size_t srvIdx = 0;
        defaultSRVs[srvIdx++] = whiteTex->GetSRV();
        defaultSRVs[srvIdx++] = normalTex->GetSRV();
        defaultSRVs[srvIdx++] = roughTex->GetSRV();
        defaultSRVs[srvIdx++] = blackTex->GetSRV();
        defaultSRVs[srvIdx++] = whiteTex->GetSRV();
        defaultSRVs[srvIdx++] = blackTex->GetSRV();
        defaultSRVs[srvIdx++] = irradianceTex->GetSRV();
        defaultSRVs[srvIdx++] = prefilterTex->GetSRV();
        defaultSRVs[srvIdx++] = brdfLUTTex->GetSRV();
        for (uint32_t texSlot = 6; texSlot < 10u && texSlot < static_cast<uint32_t>(RHITextureSlot::Count); ++texSlot) {
            auto fallback = RHIMaterial::GetFallbackTexture(static_cast<RHITextureSlot>(texSlot));
            if (!fallback || !fallback->IsValid()) {
                return false;
            }
            defaultSRVs[srvIdx++] = fallback->GetSRV();
        }
        defaultSRVs[srvIdx++] = blackTex->GetSRV();
        defaultSRVs[srvIdx++] = whiteTex->GetSRV();
        defaultSRVs[srvIdx++] = m_ShadowPass->GetCascadedShadows().GetSRV();
        defaultSRVs[srvIdx++] = m_ShadowPass->GetLocalShadows().GetSRV();
        {
            auto heightFallback = RHIMaterial::GetFallbackTexture(RHITextureSlot::Height);
            if (!heightFallback || !heightFallback->IsValid()) {
                return false;
            }
            defaultSRVs[srvIdx++] = heightFallback->GetSRV();
        }
        if (!slot.DescriptorPool.UpdateTextureRange(slot.DefaultDescriptorSet, 0, 0,
                std::span<nri::Descriptor* const>(defaultSRVs.data(), srvIdx))) {
            return false;
        }

        slot.ForwardOcclusionDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
        slot.DDGICaptureOcclusionSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
        auto defaultProbePrefilter = RHIMaterial::GetDefaultPrefilterCubemap();
        auto transparentBlackTex = RHIMaterial::GetDefaultTransparentBlackTexture();
        if (!slot.ForwardOcclusionDescriptorSet || !slot.DDGICaptureOcclusionSet ||
            !defaultProbePrefilter || !transparentBlackTex ||
            !slot.DescriptorPool.UpdateTexture(slot.ForwardOcclusionDescriptorSet, 0, 6, m_AreaLightLTC.GetSRV()) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.ForwardOcclusionDescriptorSet, 0, 0,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.ForwardOcclusionDescriptorSet, 0, 2,
                {defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV(),
                 defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.ForwardOcclusionDescriptorSet, 0, 7,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.ForwardOcclusionDescriptorSet, 0, 9,
                {blackTex->GetSRV(), blackTex->GetSRV(), blackTex->GetSRV(), blackTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.ForwardOcclusionDescriptorSet, 0, 13,
                {transparentBlackTex->GetSRV(), transparentBlackTex->GetSRV(), transparentBlackTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTexture(slot.ForwardOcclusionDescriptorSet, 0, 16, transparentBlackTex->GetSRV()) ||
            !slot.DescriptorPool.UpdateTexture(slot.DDGICaptureOcclusionSet, 0, 6, m_AreaLightLTC.GetSRV()) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.DDGICaptureOcclusionSet, 0, 0,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.DDGICaptureOcclusionSet, 0, 2,
                {defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV(),
                 defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.DDGICaptureOcclusionSet, 0, 7,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.DDGICaptureOcclusionSet, 0, 9,
                {blackTex->GetSRV(), blackTex->GetSRV(), blackTex->GetSRV(), blackTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTextureRange(slot.DDGICaptureOcclusionSet, 0, 13,
                {transparentBlackTex->GetSRV(), transparentBlackTex->GetSRV(), transparentBlackTex->GetSRV()}) ||
            !slot.DescriptorPool.UpdateTexture(slot.DDGICaptureOcclusionSet, 0, 16, transparentBlackTex->GetSRV())) {
            return false;
        }

        slot.ForwardFogFallbackDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!slot.ForwardFogFallbackDescriptorSet || !emptyFroxel || !emptyFroxel->GetSRV() ||
            !slot.DescriptorPool.UpdateTextureRange(slot.ForwardFogFallbackDescriptorSet, 0, 0,
                { emptyFroxel->GetSRV(), emptyFroxel->GetSRV(), whiteTex->GetSRV(), emptyFroxel->GetSRV(), emptyFroxel->GetSRV() })) {
            return false;
        }
        slot.ForwardFogSets.clear();
        for (int i = 0; i < 4; ++i) {
            auto* set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
            if (!set ||
                !slot.DescriptorPool.UpdateTextureRange(set, 0, 0,
                    { emptyFroxel->GetSRV(), emptyFroxel->GetSRV(), whiteTex->GetSRV(), emptyFroxel->GetSRV(), emptyFroxel->GetSRV() })) {
                return false;
            }
            slot.ForwardFogSets.push_back(set);
        }
        slot.SkinningPaletteDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 3);
        if (!slot.SkinningPaletteDescriptorSet) {
            return false;
        }
        slot.ClusteredLightDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 4);
        slot.ClusteredLightFallbackDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 4);
        if (!slot.ClusteredLightDescriptorSet || !slot.ClusteredLightFallbackDescriptorSet) {
            return false;
        }
        if (m_ClusterFallbackSRVs[0] && m_ClusterFallbackSRVs[1] &&
            m_ClusterFallbackSRVs[2] && m_ClusterFallbackSRVs[3]) {
            if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightFallbackDescriptorSet, 0, 0, m_ClusterFallbackSRVs) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightDescriptorSet, 0, 0, m_ClusterFallbackSRVs)) {
                return false;
            }
        }
        slot.VSMDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 5);
        slot.VSMFallbackDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 5);
        if (!slot.VSMDescriptorSet || !slot.VSMFallbackDescriptorSet ||
            !slot.DescriptorPool.UpdateBufferRange(slot.VSMFallbackDescriptorSet, 0, 0, { m_FallbackVSMCB.GetCBV() }) ||
            !slot.DescriptorPool.UpdateTexture(slot.VSMFallbackDescriptorSet, 1, 0, m_FallbackVSMTexture.GetSRV()) ||
            !slot.DescriptorPool.UpdateBufferRange(slot.VSMFallbackDescriptorSet, 2, 0, { m_FallbackVSMBuffer.GetSRV(), m_FallbackVSMBuffer.GetSRV() }) ||
            !slot.DescriptorPool.UpdateBufferRange(slot.VSMDescriptorSet, 0, 0, { m_FallbackVSMCB.GetCBV() }) ||
            !slot.DescriptorPool.UpdateTexture(slot.VSMDescriptorSet, 1, 0, m_FallbackVSMTexture.GetSRV()) ||
            !slot.DescriptorPool.UpdateBufferRange(slot.VSMDescriptorSet, 2, 0, { m_FallbackVSMBuffer.GetSRV(), m_FallbackVSMBuffer.GetSRV() })) {
            return false;
        }
        slot.BindlessSpace9Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 6);
        if (!slot.BindlessSpace9Set) {
            return false;
        }
        {
            const uint32_t tex2DCount = std::max(16u, m_Space9Budget.MaxTextures2D);
            const uint32_t cubeCount = std::max(4u, m_Space9Budget.MaxTexturesCube);
            const uint32_t tex2DArrayCount = std::max(4u, m_Space9Budget.MaxTextures2DArray);
            const uint32_t sampCount = std::max(4u, m_Space9Budget.MaxSamplers);
            auto whiteArrayTex = RHIMaterial::GetDefaultWhiteTexture2DArray();
            if (!whiteArrayTex || !whiteArrayTex->IsValid()) {
                return false;
            }
            std::vector<nri::Descriptor*> fbTex2Ds(tex2DCount, blackTex->GetSRV());
            std::vector<nri::Descriptor*> fbCubes(cubeCount, defaultProbePrefilter->GetSRV());
            std::vector<nri::Descriptor*> fbTex2DArrays(tex2DArrayCount, whiteArrayTex->GetSRV());
            std::vector<nri::Descriptor*> fbSamplers(sampCount, m_AnisoSampler.GetNative());
            const std::array<nri::Descriptor*, 3> fbHeaps = { m_FallbackVSMBuffer.GetSRV(), m_FallbackVSMBuffer.GetSRV(), m_FallbackVSMBuffer.GetSRV() };
            if (!slot.DescriptorPool.UpdateTextureRange(slot.BindlessSpace9Set, 0u, 0u, fbTex2Ds) ||
                !slot.DescriptorPool.UpdateTextureRange(slot.BindlessSpace9Set, 1u, 0u, fbCubes) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.BindlessSpace9Set, 2u, 0u, fbHeaps) ||
                !slot.DescriptorPool.UpdateSamplerRange(slot.BindlessSpace9Set, 3u, 0u, fbSamplers) ||
                !slot.DescriptorPool.UpdateTextureRange(slot.BindlessSpace9Set, 4u, 0u, fbTex2DArrays)) {
                return false;
            }
        }
        if (m_IndirectPipelineLayout.IsValid() && m_FallbackInstanceDataBuffer.IsValid() &&
            m_FallbackIndirectMaterialBuffer.IsValid() && m_FallbackFoliageMetaBuffer.IsValid()) {
            slot.IndirectSpace8Set = slot.DescriptorPool.AllocateDescriptorSet(m_IndirectPipelineLayout, 7);
            if (!slot.IndirectSpace8Set ||
                !slot.DescriptorPool.UpdateBufferRange(
                    slot.IndirectSpace8Set, 0, 0,
                    { m_FallbackInstanceDataBuffer.GetSRV(),
                      m_FallbackIndirectMaterialBuffer.GetSRV(),
                      m_FallbackFoliageMetaBuffer.GetSRV() })) {
                return false;
            }
            slot.BoundIndirectInstanceSRV = m_FallbackInstanceDataBuffer.GetHandle();
            slot.BoundIndirectMaterialSRV = m_FallbackIndirectMaterialBuffer.GetHandle();
            slot.BoundIndirectFoliageMetaSRV = m_FallbackFoliageMetaBuffer.GetHandle();
        }
        slot.BoundLocalAtlas = {};
        slot.BoundCascadeAtlas = {};
        slot.BoundSkinningSRVs = {};
        slot.BoundClusterLightSRVs = {};
        slot.BoundIBL = {};
        slot.LastUsedToken = {};
        return true;
    }

    bool ForwardOpaquePass::IsSlotBusy(RHIDevice& device, const ForwardFrameSlot& slot) {
        if (!slot.DescriptorPool.IsValid()) return true;
        if (slot.LastUsedToken && !device.IsCompleted(slot.LastUsedToken)) return true;
        return slot.DescriptorPool.IsInUse();
    }

    bool ForwardOpaquePass::EnsureActiveSlotReady(bool advanceEvenIfCurrentIdle) {
        if (m_Slots.empty()) return false;
        auto& device = RHIDevice::Get();
        device.PollCompletedSubmissions();

        if (!advanceEvenIfCurrentIdle && m_ActiveSlot < m_Slots.size() &&
            !IsSlotBusy(device, m_Slots[m_ActiveSlot])) {
            if (m_DrawListBuilder) {
                m_DrawListBuilder->SelectForwardSlot(m_ActiveSlot, m_Slots.size());
            }
            return true;
        }

        const size_t count = m_Slots.size();
        for (size_t offset = 1; offset <= count; ++offset) {
            const size_t idx = (m_ActiveSlot + offset) % count;
            if (!IsSlotBusy(device, m_Slots[idx])) {
                m_ActiveSlot = idx;
                if (m_DrawListBuilder) {
                    m_DrawListBuilder->SelectForwardSlot(m_ActiveSlot, m_Slots.size());
                }
                return true;
            }
        }

        if (m_Slots.size() < kMaxForwardSlots) {
            const size_t newIndex = m_Slots.size();
            m_Slots.emplace_back();
            if (InitFrameSlot(m_Slots.back(), newIndex)) {
                m_ActiveSlot = newIndex;
                if (m_DrawListBuilder) {
                    m_DrawListBuilder->SelectForwardSlot(m_ActiveSlot, m_Slots.size());
                }
                return true;
            }
            m_Slots.pop_back();
        }

        size_t oldestIdx = m_Slots.size();
        uint64_t oldestValue = UINT64_MAX;
        const uint64_t epoch = device.GetEpoch();
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            const auto& token = m_Slots[i].LastUsedToken;
            if (token && token.Epoch == epoch && !device.IsCompleted(token) && token.Value < oldestValue) {
                oldestValue = token.Value;
                oldestIdx = i;
            }
        }
        if (oldestIdx < m_Slots.size() &&
            device.WaitForCompletion(m_Slots[oldestIdx].LastUsedToken) &&
            !IsSlotBusy(device, m_Slots[oldestIdx])) {
            m_ActiveSlot = oldestIdx;
            if (m_DrawListBuilder) {
                m_DrawListBuilder->SelectForwardSlot(m_ActiveSlot, m_Slots.size());
            }
            return true;
        }

        return false;
    }

    bool ForwardOpaquePass::BeginFrame() {
        if (!EnsureActiveSlotReady(true)) {
            return false;
        }
        if (m_FoliageImpostorPass) {
            m_FoliageImpostorPass->BeginFrame();
        }
        m_InFrame = true;
        return true;
    }

    void ForwardOpaquePass::MarkFrameSubmitted(RHICompletionToken token) {
        if (m_CameraIndirectPreparedThisFrame) {
            m_CameraIndirectCuller.StampCompletion(token);
            m_CameraIndirectPreparedThisFrame = false;
        }
        if (m_ActiveSlot < m_Slots.size() && token) {
            m_Slots[m_ActiveSlot].LastUsedToken = token;
        }
        m_InFrame = false;
    }

    void ForwardOpaquePass::InvalidateBoundIBL() {
        for (auto& slot : m_Slots) {
            slot.BoundIBL = {};
        }
    }

    bool ForwardOpaquePass::UpdateActiveSkinningPalette(nri::Descriptor* paletteSRV,
                                                        nri::Descriptor* morphDeltaSRV,
                                                        nri::Descriptor* morphWeightsSRV) {
        if (!m_Initialized || !m_Device || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        nri::Descriptor* resolvedMorphDeltaSRV = morphDeltaSRV ? morphDeltaSRV : m_FallbackMorphDeltaBuffer.GetSRV();
        nri::Descriptor* resolvedMorphWeightsSRV = morphWeightsSRV ? morphWeightsSRV : m_FallbackMorphWeightsBuffer.GetSRV();
        if (!slot.SkinningPaletteDescriptorSet || !paletteSRV ||
            !resolvedMorphDeltaSRV || !resolvedMorphWeightsSRV) {
            return false;
        }
        const auto& resources = m_Device->GetResources();
        const auto paletteHandle = resources.AcquireNative(paletteSRV).GetHandle();
        const auto deltaHandle = resources.AcquireNative(resolvedMorphDeltaSRV).GetHandle();
        const auto weightsHandle = resources.AcquireNative(resolvedMorphWeightsSRV).GetHandle();
        if (!paletteHandle || !deltaHandle || !weightsHandle) {
            return false;
        }
        if (slot.BoundSkinningSRVs[0] == paletteHandle &&
            slot.BoundSkinningSRVs[1] == deltaHandle &&
            slot.BoundSkinningSRVs[2] == weightsHandle) {
            return true;
        }
        if (!slot.DescriptorPool.UpdateStructuredBuffer(slot.SkinningPaletteDescriptorSet, 0, 0, paletteSRV) ||
            !slot.DescriptorPool.UpdateStructuredBuffer(slot.SkinningPaletteDescriptorSet, 0, 1, resolvedMorphDeltaSRV) ||
            !slot.DescriptorPool.UpdateStructuredBuffer(slot.SkinningPaletteDescriptorSet, 0, 2, resolvedMorphWeightsSRV)) {
            return false;
        }
        slot.BoundSkinningSRVs = { paletteHandle, deltaHandle, weightsHandle };
        return true;
    }

    bool ForwardOpaquePass::SetClusteredLightFallbackSRVs(nri::Descriptor* hdr,
                                                          nri::Descriptor* grid,
                                                          nri::Descriptor* indices,
                                                          nri::Descriptor* lights) {
        if (!m_Initialized || !m_Device || !hdr || !grid || !indices || !lights) {
            return false;
        }
        m_ClusterFallbackSRVs = { hdr, grid, indices, lights };
        const std::array<RHIResourceHandle, 4> handles = {
            m_Device->GetResources().AcquireNative(hdr).GetHandle(),
            m_Device->GetResources().AcquireNative(grid).GetHandle(),
            m_Device->GetResources().AcquireNative(indices).GetHandle(),
            m_Device->GetResources().AcquireNative(lights).GetHandle()
        };
        if (!handles[0] || !handles[1] || !handles[2] || !handles[3]) {
            return false;
        }
        for (auto& slot : m_Slots) {
            if (!slot.DescriptorPool.IsValid() || !slot.ClusteredLightFallbackDescriptorSet ||
                !slot.ClusteredLightDescriptorSet) {
                continue;
            }
            if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightFallbackDescriptorSet, 0, 0, m_ClusterFallbackSRVs)) {
                return false;
            }
            if (!IsSlotBusy(*m_Device, slot)) {
                if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightDescriptorSet, 0, 0, m_ClusterFallbackSRVs)) {
                    return false;
                }
                slot.BoundClusterLightSRVs = handles;
            }
        }
        return true;
    }

    bool ForwardOpaquePass::UpdateActiveClusteredLights(nri::Descriptor* hdr,
                                                        nri::Descriptor* grid,
                                                        nri::Descriptor* indices,
                                                        nri::Descriptor* lights) {
        if (!m_Initialized || !m_Device || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.ClusteredLightDescriptorSet || !hdr || !grid || !indices || !lights) {
            return false;
        }
        const std::array<RHIResourceHandle, 4> handles = {
            m_Device->GetResources().AcquireNative(hdr).GetHandle(),
            m_Device->GetResources().AcquireNative(grid).GetHandle(),
            m_Device->GetResources().AcquireNative(indices).GetHandle(),
            m_Device->GetResources().AcquireNative(lights).GetHandle()
        };
        if (!handles[0] || !handles[1] || !handles[2] || !handles[3]) {
            return false;
        }
        if (slot.BoundClusterLightSRVs == handles) {
            return true;
        }
        const std::array<nri::Descriptor*, 4> srvs = { hdr, grid, indices, lights };
        if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightDescriptorSet, 0, 0, srvs)) {
            return false;
        }
        slot.BoundClusterLightSRVs = handles;
        return true;
    }

    bool ForwardOpaquePass::UpdateActiveVSMDescriptors(const VirtualShadowMapManager* vsm) {
        if (!m_Initialized || !m_Device || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.VSMDescriptorSet) {
            return false;
        }
        const bool live = vsm && vsm->IsInitialized();
        nri::Descriptor* cbv = live ? vsm->GetActiveSlot().ReceiverConstantsBuffer.GetCBV() : m_FallbackVSMCB.GetCBV();
        nri::Descriptor* pagesSRV = live ? vsm->GetPhysicalPagePoolTexture().GetSRV() : m_FallbackVSMTexture.GetSRV();
        nri::Descriptor* ptSRV = live ? vsm->GetVirtualPageTableBuffer().GetSRV() : m_FallbackVSMBuffer.GetSRV();
        nri::Descriptor* viewsSRV = live ? vsm->GetActiveSlot().ViewDescUploadBuffer.GetSRV() : m_FallbackVSMBuffer.GetSRV();
        if (!cbv || !pagesSRV || !ptSRV || !viewsSRV) {
            return false;
        }
        return slot.DescriptorPool.UpdateBufferRange(slot.VSMDescriptorSet, 0, 0, { cbv }) &&
               slot.DescriptorPool.UpdateTexture(slot.VSMDescriptorSet, 1, 0, pagesSRV) &&
               slot.DescriptorPool.UpdateBufferRange(slot.VSMDescriptorSet, 2, 0, { ptSRV, viewsSRV });
    }

    bool ForwardOpaquePass::UpdateActiveBindlessDescriptors() {
        if (!m_Initialized || !m_Device || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BindlessSpace9Set) {
            return false;
        }
        auto& bindless = RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            return true;
        }
        const auto& activeBudget = bindless.GetTierBudget();
        if (activeBudget.MaxTextures2D > m_Space9Budget.MaxTextures2D ||
            activeBudget.MaxTexturesCube > m_Space9Budget.MaxTexturesCube ||
            activeBudget.MaxTextures2DArray > m_Space9Budget.MaxTextures2DArray ||
            activeBudget.MaxSamplers > m_Space9Budget.MaxSamplers) {
            return true;
        }
        return bindless.PopulateSpace9DescriptorSet(slot.DescriptorPool, slot.BindlessSpace9Set);
    }

    uint32_t ForwardOpaquePass::SyncGrassBendBindlessTexture(const RenderGrassBendMapState& bendMap) {
        if (!bendMap.Texture || !bendMap.Texture->IsValid() || bendMap.CoverageMeters <= 0.0f) {
            return UINT32_MAX;
        }
        auto& bindless = RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            return UINT32_MAX;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : RHIDevice::Get().GetEpoch();
        if (m_GrassBendBindlessEpoch != epoch) {
            m_GrassBendBindlessHandle = {};
            m_GrassBendBoundTexPtr = nullptr;
            m_GrassBendBoundSRV = nullptr;
            m_GrassBendSpace9TexIndex = UINT32_MAX;
            m_GrassBendBindlessEpoch = epoch;
        }
        nri::Descriptor* srv = bendMap.Texture->GetSRV();
        if (!srv) {
            return UINT32_MAX;
        }
        if (!m_GrassBendBindlessHandle.IsValid()) {
            m_GrassBendBindlessHandle = bindless.RegisterTextureHandle(srv);
            m_GrassBendBoundTexPtr = bendMap.Texture.get();
            m_GrassBendBoundSRV = srv;
            m_GrassBendSpace9TexIndex = bindless.ResolveTexture2DIndex(m_GrassBendBindlessHandle);
        } else if (m_GrassBendBoundTexPtr != bendMap.Texture.get() || m_GrassBendBoundSRV != srv) {
            if (bindless.UpdateTextureSRV(m_GrassBendBindlessHandle, srv)) {
                m_GrassBendBoundTexPtr = bendMap.Texture.get();
                m_GrassBendBoundSRV = srv;
                m_GrassBendSpace9TexIndex = bindless.ResolveTexture2DIndex(m_GrassBendBindlessHandle);
            }
        }
        return m_GrassBendSpace9TexIndex;
    }

    void ForwardOpaquePass::Shutdown() {
        m_LightingStage.ClearFrameInputs();
        m_PreOpaqueStage.Finalize({}, {});
        m_ForwardDepthPrepassStage.Finalize({}, {});
        m_CameraIndirectStage.Finalize({}, {});
        m_CameraIndirectCuller.Shutdown();
        if (m_FoliageImpostorPass) {
            m_FoliageImpostorPass->Shutdown();
            m_FoliageImpostorPass.reset();
        }
        m_IndirectBuckets.clear();
        m_CameraIndirectCandidateCount = 0u;
        m_CameraIndirectActive = false;
        m_CameraIndirectPreparedThisFrame = false;
        m_Frame.reset();
        m_Recorder.Reset();

        m_DisabledFogConstantBuffer.Shutdown();
        m_FallbackInstanceDataBuffer.Shutdown();
        m_FallbackIndirectMaterialBuffer.Shutdown();
        m_FallbackFoliageMetaBuffer.Shutdown();
        if (m_GrassBendBindlessHandle.IsValid() && RHIBindlessRegistry::Get().IsInitialized()) {
            (void)RHIBindlessRegistry::Get().UnregisterTextureDeferred(m_GrassBendBindlessHandle);
        }
        m_GrassBendBindlessHandle = {};
        m_GrassBendBoundTexPtr = nullptr;
        m_GrassBendBoundSRV = nullptr;
        m_GrassBendSpace9TexIndex = UINT32_MAX;
        m_GrassBendBindlessEpoch = 0ull;
        m_FallbackVSMCB.Shutdown();
        m_FallbackVSMTexture.Shutdown();
        m_FallbackVSMBuffer.Shutdown();
        m_FallbackMorphDeltaBuffer.Shutdown();
        m_FallbackMorphWeightsBuffer.Shutdown();

        m_DDGICapturePipeline = nullptr;
        m_DDGICapturePipelineSkinned = nullptr;
        m_Pipeline = nullptr;
        m_PipelineHDR = nullptr;
        m_LocalPipelineCache.clear();
        m_LocalPipelineCacheEpoch = 0;
        m_VertexShader = {};
        m_VertexShaderSkinned = {};
        m_VertexShaderIndirect = {};
        m_PixelShader = {};
        m_ReflectionPixelShader = {};
        m_SSSPixelShader = {};
        m_ReflectionSSSPixelShader = {};
        m_PixelShaderPDO = {};
        m_ReflectionPixelShaderPDO = {};
        m_SSSPixelShaderPDO = {};
        m_ReflectionSSSPixelShaderPDO = {};
        m_PixelShaderIndirect = {};
        m_ReflectionPixelShaderIndirect = {};
        m_SSSPixelShaderIndirect = {};
        m_ReflectionSSSPixelShaderIndirect = {};
        m_ReceiverPrepPixelShader = {};
        m_ReceiverPrepPixelShaderIndirect = {};
        m_DepthOnlyPixelShader = {};
        m_DepthOnlyPixelShaderIndirect = {};
        m_DDGICapturePixelShader = {};

        m_DefaultInstanceBuffer.Shutdown();
        for (auto& slot : m_Slots) {
            slot.ForwardFogSets.clear();
            slot.ForwardFogFallbackDescriptorSet = nullptr;
            slot.DDGICaptureOcclusionSet = nullptr;
            slot.SkinningPaletteDescriptorSet = nullptr;
            slot.ClusteredLightDescriptorSet = nullptr;
            slot.ClusteredLightFallbackDescriptorSet = nullptr;
            slot.DefaultDescriptorSet = nullptr;
            slot.ForwardOcclusionDescriptorSet = nullptr;
            slot.VSMDescriptorSet = nullptr;
            slot.VSMFallbackDescriptorSet = nullptr;
            slot.BindlessSpace9Set = nullptr;
            slot.IndirectSpace8Set = nullptr;
            slot.BoundLocalAtlas = {};
            slot.BoundCascadeAtlas = {};
            slot.BoundSkinningSRVs = {};
            slot.BoundIndirectInstanceSRV = {};
            slot.BoundIndirectMaterialSRV = {};
            slot.BoundIndirectFoliageMetaSRV = {};
            slot.BoundClusterLightSRVs = {};
            slot.BoundIBL = {};
            slot.LastUsedToken = {};
            slot.IndirectMaterialBuffer.Shutdown();
            slot.IndirectMaterialCapacity = 0u;
            slot.LightBuffer.Shutdown();
            slot.SceneConstantBuffer.Shutdown();
            slot.WindConstantBuffer.Shutdown();
            slot.OpaqueFogConstantBuffer.Shutdown();
            slot.DescriptorPool.Shutdown();
        }
        m_Slots.clear();
        m_ActiveSlot = 0;
        m_InFrame = false;
        m_AreaLightLTC.Shutdown();
        m_AnisoSampler.Shutdown();
        m_PipelineLayout.Shutdown();
        m_IndirectPipelineLayout.Shutdown();
        m_Space9Budget = {};
        m_ClusterFallbackSRVs = {};

        m_Device = nullptr;
        m_Initialized = false;
    }

    bool ForwardOpaquePass::CompileShaders(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("ForwardPBR.hlsl", shaderPath, shaderSource, "ForwardOpaquePass") &&
            !LoadSceneShaderSource("ForwardScene.hlsl", shaderPath, shaderSource, "ForwardOpaquePass")) {
            return false;
        }

        const std::vector<RHIShaderMacro> skinnedMacros = { { "KITE_SKINNED_VERTEX", "1" } };
        const std::vector<RHIShaderMacro> indirectMacros = { { "KITE_INDIRECT_ARENA_FORWARD", "1" } };
        const std::vector<RHIShaderMacro> pdoMacros = { { "KITE_ENABLE_POM_PDO", "1" } };

        std::vector<SceneShaderBatchItem> batch;
        batch.reserve(20);
        const std::string cubeCapacityStr = std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube));
        auto addItem = [&](const char* entry,
                           RHIShaderStage stage,
                           RHIShaderBytecode& target,
                           const char* label,
                           const std::vector<RHIShaderMacro>& macros = {}) {
            SceneShaderBatchItem item;
            item.Source = &shaderSource;
            item.SourcePath = shaderPath;
            item.EntryPoint = entry;
            item.Stage = stage;
            item.Macros = macros;
            item.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCapacityStr });
            item.TargetBytecode = &target;
            item.DiagnosticLabel = label;
            batch.push_back(std::move(item));
        };

        addItem("VSMain", RHIShaderStage::Vertex, m_VertexShader, "ForwardOpaquePass VS");
        addItem("VSMainSkinned", RHIShaderStage::Vertex, m_VertexShaderSkinned, "ForwardOpaquePass Skinned VS", skinnedMacros);
        addItem("VSMainIndirectArena", RHIShaderStage::Vertex, m_VertexShaderIndirect, "ForwardOpaquePass Indirect VS", indirectMacros);
        addItem("PSMain", RHIShaderStage::Fragment, m_PixelShader, "ForwardOpaquePass PS");
        addItem("PSReflectionMain", RHIShaderStage::Fragment, m_ReflectionPixelShader, "ForwardOpaquePass ReflectionPS");
        addItem("PSSSSMain", RHIShaderStage::Fragment, m_SSSPixelShader, "ForwardOpaquePass SSSPS");
        addItem("PSReflectionSSSMain", RHIShaderStage::Fragment, m_ReflectionSSSPixelShader, "ForwardOpaquePass ReflectionSSSPS");
        addItem("PSMain", RHIShaderStage::Fragment, m_PixelShaderPDO, "ForwardOpaquePass PDO PS", pdoMacros);
        addItem("PSReflectionMain", RHIShaderStage::Fragment, m_ReflectionPixelShaderPDO, "ForwardOpaquePass PDO ReflectionPS", pdoMacros);
        addItem("PSSSSMain", RHIShaderStage::Fragment, m_SSSPixelShaderPDO, "ForwardOpaquePass PDO SSSPS", pdoMacros);
        addItem("PSReflectionSSSMain", RHIShaderStage::Fragment, m_ReflectionSSSPixelShaderPDO, "ForwardOpaquePass PDO ReflectionSSSPS", pdoMacros);
        addItem("PSMain", RHIShaderStage::Fragment, m_PixelShaderIndirect, "ForwardOpaquePass Indirect PS", indirectMacros);
        addItem("PSReflectionMain", RHIShaderStage::Fragment, m_ReflectionPixelShaderIndirect, "ForwardOpaquePass Indirect ReflectionPS", indirectMacros);
        addItem("PSSSSMain", RHIShaderStage::Fragment, m_SSSPixelShaderIndirect, "ForwardOpaquePass Indirect SSSPS", indirectMacros);
        addItem("PSReflectionSSSMain", RHIShaderStage::Fragment, m_ReflectionSSSPixelShaderIndirect, "ForwardOpaquePass Indirect ReflectionSSSPS", indirectMacros);
        addItem("PSReceiverPrepMain", RHIShaderStage::Fragment, m_ReceiverPrepPixelShader, "ForwardOpaquePass ReceiverPrepPS");
        addItem("PSReceiverPrepMain", RHIShaderStage::Fragment, m_ReceiverPrepPixelShaderIndirect, "ForwardOpaquePass Indirect ReceiverPrepPS", indirectMacros);
        addItem("PSDepthOnlyMain", RHIShaderStage::Fragment, m_DepthOnlyPixelShader, "ForwardOpaquePass DepthOnlyPS");
        addItem("PSDepthOnlyMain", RHIShaderStage::Fragment, m_DepthOnlyPixelShaderIndirect, "ForwardOpaquePass Indirect DepthOnlyPS", indirectMacros);
        addItem("PSDDGICapture", RHIShaderStage::Fragment, m_DDGICapturePixelShader, "ForwardOpaquePass DDGICapturePS");

        return CompileSceneShaderBatch(device, batch);
    }

    bool ForwardOpaquePass::CreatePipelineLayout() {
        return CreatePipelineLayoutVariant(m_PipelineLayout, false) &&
               CreatePipelineLayoutVariant(m_IndirectPipelineLayout, true);
    }

    bool ForwardOpaquePass::CreatePipelineLayoutVariant(RHIPipelineLayout& outLayout, bool includeIndirectSpace8) {
        nri::RootConstantDesc rootConst{};
        rootConst.registerIndex = 0;
        rootConst.size = sizeof(RHIObjectPushConstants);
        rootConst.shaderStages = nri::StageBits::ALL;

        nri::RootDescriptorDesc rootDescs[9]{};
        rootDescs[0].registerIndex = ConstantBufferContract::FrameConstantsRegister;
        rootDescs[0].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[0].shaderStages = nri::StageBits::ALL;
        rootDescs[1].registerIndex = ConstantBufferContract::LightConstantsRegister;
        rootDescs[1].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[1].shaderStages = nri::StageBits::ALL;
        rootDescs[2].registerIndex = ConstantBufferContract::MaterialConstantsRegister;
        rootDescs[2].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[2].shaderStages = nri::StageBits::ALL;
        rootDescs[3].registerIndex = 4;
        rootDescs[3].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[3].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootDescs[4].registerIndex = 5;
        rootDescs[4].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[4].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootDescs[5].registerIndex = 6;
        rootDescs[5].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[5].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootDescs[6].registerIndex = 7;
        rootDescs[6].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[6].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootDescs[7].registerIndex = 8;
        rootDescs[7].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[7].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootDescs[8].registerIndex = 9;
        rootDescs[8].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDescs[8].shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorRangeDesc ranges[2]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = kForwardTextureCount;
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::RootSamplerDesc samplers[4]{};
        samplers[0].registerIndex = 0;
        samplers[0].desc = RHISamplerDesc::Anisotropic16x().ToNRIDesc();
        samplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        samplers[1].registerIndex = 1;
        samplers[1].desc = RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();
        samplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        samplers[2].registerIndex = 2;
        samplers[2].desc = RHISamplerDesc::ShadowPCF().ToNRIDesc();
        samplers[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        samplers[3].registerIndex = 3;
        samplers[3].desc = RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();
        samplers[3].shaderStages = nri::StageBits::FRAGMENT_SHADER;

        static_assert(MaxActiveReflectionProbes == 4u, "space4 occlusion/probe single range assumes 4 reflection probes");
        nri::DescriptorRangeDesc occlusionAndProbeRange{};
        occlusionAndProbeRange.baseRegisterIndex = 0;
        occlusionAndProbeRange.descriptorNum = 17;
        occlusionAndProbeRange.descriptorType = nri::DescriptorType::TEXTURE;
        occlusionAndProbeRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        occlusionAndProbeRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc forwardFogRange{};
        forwardFogRange.baseRegisterIndex = 0;
        forwardFogRange.descriptorNum = 5;
        forwardFogRange.descriptorType = nri::DescriptorType::TEXTURE;
        forwardFogRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        forwardFogRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorRangeDesc skinningPaletteRange{};
        skinningPaletteRange.baseRegisterIndex = 0;
        skinningPaletteRange.descriptorNum = 3;
        skinningPaletteRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        skinningPaletteRange.shaderStages = nri::StageBits::VERTEX_SHADER;
        skinningPaletteRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorRangeDesc clusteredLightRange{};
        clusteredLightRange.baseRegisterIndex = 1;
        clusteredLightRange.descriptorNum = 4;
        clusteredLightRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        clusteredLightRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        clusteredLightRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorRangeDesc indirectInstanceRange{};
        indirectInstanceRange.baseRegisterIndex = 0;
        indirectInstanceRange.descriptorNum = 3; // t0: g_ForwardInstances (VS/PS), t1: g_ForwardIndirectMaterials (PS), t2: g_ForwardFoliageMeta (VS/PS)
        indirectInstanceRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        indirectInstanceRange.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        indirectInstanceRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorRangeDesc vsmSpace2Ranges[3]{};
        vsmSpace2Ranges[0] = { 13u, 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        vsmSpace2Ranges[1] = { 14u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        vsmSpace2Ranges[2] = { 15u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };

        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
        RHIBindlessRegistry::FillSpace9DescriptorRanges(
            m_Space9Budget, s9Ranges, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER);

        nri::DescriptorSetDesc descriptorSets[8]{};
        descriptorSets[0].registerSpace = 1;
        descriptorSets[0].ranges = ranges;
        descriptorSets[0].rangeNum = 1;
        descriptorSets[1].registerSpace = 4;
        descriptorSets[1].ranges = &occlusionAndProbeRange;
        descriptorSets[1].rangeNum = 1;
        descriptorSets[2].registerSpace = 5;
        descriptorSets[2].ranges = &forwardFogRange;
        descriptorSets[2].rangeNum = 1;
        descriptorSets[3].registerSpace = 6;
        descriptorSets[3].ranges = &skinningPaletteRange;
        descriptorSets[3].rangeNum = 1;
        descriptorSets[4].registerSpace = 3;
        descriptorSets[4].ranges = &clusteredLightRange;
        descriptorSets[4].rangeNum = 1;
        descriptorSets[5].registerSpace = 2;
        descriptorSets[5].ranges = vsmSpace2Ranges;
        descriptorSets[5].rangeNum = 3;
        descriptorSets[6].registerSpace = 9;
        descriptorSets[6].ranges = s9Ranges.data();
        descriptorSets[6].rangeNum = static_cast<uint32_t>(s9Ranges.size());
        descriptorSets[7].registerSpace = 8;
        descriptorSets[7].ranges = &indirectInstanceRange;
        descriptorSets[7].rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1;
        layoutDesc.rootDescriptors = rootDescs;
        layoutDesc.rootDescriptorNum = 9;
        layoutDesc.rootSamplers = samplers;
        layoutDesc.rootSamplerNum = 4;
        layoutDesc.descriptorSets = descriptorSets;
        layoutDesc.descriptorSetNum = includeIndirectSpace8 ? 8u : 7u;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return outLayout.Init(layoutDesc);
    }

} // namespace Kite::Passes
