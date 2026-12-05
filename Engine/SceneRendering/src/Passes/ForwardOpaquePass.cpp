#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "ShadowPass.hpp"
#include "SkyboxAndResolvePass.hpp"
#include "VFXTranslucentPass.hpp"
#include <Kite/GIService.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        struct alignas(16) ForwardIndirectInstanceMaterial {
            glm::vec4 ColorPrimary{ 1.0f, 1.0f, 1.0f, 1.0f };
            glm::vec4 ColorSecondary{ 1.0f, 1.0f, 1.0f, 0.0f };
            glm::vec4 Params{ 1.0f, 3.0f, 0.5f, 0.0f };
            glm::vec4 MaterialExtra{ 0.0f, 0.0f, 0.5f, 0.0f };
        };
        static_assert(sizeof(ForwardIndirectInstanceMaterial) == 64u);
    }

    static constexpr uint32_t kForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;

    static bool InitForwardAreaLightLTC(RHIDevice& device, RHITexture& texture) {
        using namespace AreaLightLTCContract;
        RHITextureDesc desc;
        desc.Width = kTableDim;
        desc.Height = 2 * kTableDim;
        desc.Format = RHITextureFormat::RGBA32_FLOAT;
        desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        desc.DebugName = "AreaLightLTC";
        if (!texture.Init(desc)) return false;

        static_assert(sizeof(glm::vec4) == 4 * sizeof(float));
        static_assert(offsetof(LTCTables, LTC2) == kTableSize * sizeof(glm::vec4));
        const auto tables = BuildValidatedLTCTables();
        nri::TextureSubresourceUploadDesc data{};
        data.slices = &tables;
        data.sliceNum = 1;
        data.rowPitch = desc.Width * sizeof(glm::vec4);
        data.slicePitch = desc.Height * data.rowPitch;
        nri::TextureUploadDesc upload{};
        upload.texture = texture.GetNative();
        upload.subresources = &data;
        upload.planes = nri::PlaneBits::COLOR;
        upload.after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER};
        return device.UploadData(&upload, 1, nullptr, 0) == nri::Result::SUCCESS;
    }

    bool ForwardOpaquePass::Init(RHIDevice& device,
                                 ShadowPass& shadowPass,
                                 EnvironmentCoordinator& envCoordinator) {
        Shutdown();
        m_Device = &device;
        m_ShadowPass = &shadowPass;
        m_Environment = &envCoordinator;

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
            !m_FallbackVSMCB.Init(RHIBufferDesc::Constant(
                sizeof(VSMReceiverConstants), RHIMemoryLocation::HostUpload, "ForwardFallbackVSMCB")) ||
            !m_FallbackVSMBuffer.Init(RHIBufferDesc::Structured(
                4u, 256u, false, RHIMemoryLocation::HostUpload, "ForwardFallbackVSMBuf"))) {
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
            const VSMReceiverConstants zeroVsmCB{};
            std::vector<uint8_t> zerosBuf(1024u, 0u);
            if (!m_FallbackInstanceDataBuffer.UpdateData(&dummyInst, sizeof(dummyInst)) ||
                !m_FallbackIndirectMaterialBuffer.UpdateData(&dummyMat, sizeof(dummyMat)) ||
                !m_FallbackVSMCB.UpdateData(&zeroVsmCB, sizeof(zeroVsmCB)) ||
                !m_FallbackVSMBuffer.UpdateData(zerosBuf.data(), zerosBuf.size())) {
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
            cullerDesc.MaxDrawCount = 16384u;
            cullerDesc.MaxViews = 64u;
            cullerDesc.MaxCandidatesPerView = 16384u;
            cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
            cullerDesc.FrameSlotCount = 3u;
            cullerDesc.DebugName = "CameraGPUIndirectCuller";
            if (!m_CameraIndirectCuller.Init(cullerDesc)) {
                KITE_CORE_WARN("ForwardOpaquePass: CameraGPUIndirectCuller init failed ({}); using CPUForward batching.",
                               m_CameraIndirectCuller.GetDiagnostic());
                m_CameraIndirectCuller.Shutdown();
            }
        }
        return true;
    }

    bool ForwardOpaquePass::InitFrameSlot(ForwardFrameSlot& slot, size_t slotIndex) {
        if (!m_Device || !m_ShadowPass || !m_Environment || !m_PipelineLayout.IsValid() || !m_AreaLightLTC.IsValid()) {
            return false;
        }
        constexpr uint32_t materialSets = 4096 + 24;
        auto materialPoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(materialSets * kForwardTextureCount + 16u, materialSets);
        materialPoolDesc.MaxSamplers = 0;
        materialPoolDesc.DebugName = "ForwardDescriptorPool_Slot" + std::to_string(slotIndex);
        if (!slot.DescriptorPool.Init(materialPoolDesc)) {
            return false;
        }
        if (!slot.SceneConstantBuffer.Init(RHIBufferDesc::Constant(
                sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "SceneConstantsBuffer")) ||
            !slot.LightBuffer.Init(*m_Device) ||
            !slot.WindConstantBuffer.Init(RHIBufferDesc::Constant(
                (sizeof(RenderWindEnvironment) + 255u) & ~255u, RHIMemoryLocation::HostUpload, "ForwardWindCB"))) {
            return false;
        }
        {
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            if (!slot.WindConstantBuffer.UpdateData(paddedWind.data(), paddedWind.size())) {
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

        std::vector<nri::Descriptor*> defaultSRVs = {
            whiteTex->GetSRV(),
            normalTex->GetSRV(),
            roughTex->GetSRV(),
            blackTex->GetSRV(),
            whiteTex->GetSRV(),
            blackTex->GetSRV(),
            irradianceTex->GetSRV(),
            prefilterTex->GetSRV(),
            brdfLUTTex->GetSRV()
        };
        for (uint32_t texSlot = 6; texSlot < static_cast<uint32_t>(RHITextureSlot::Count); ++texSlot) {
            auto fallback = RHIMaterial::GetFallbackTexture(static_cast<RHITextureSlot>(texSlot));
            if (!fallback || !fallback->IsValid()) {
                return false;
            }
            defaultSRVs.push_back(fallback->GetSRV());
        }
        defaultSRVs.push_back(blackTex->GetSRV());
        defaultSRVs.push_back(whiteTex->GetSRV());
        defaultSRVs.push_back(m_ShadowPass->GetCascadedShadows().GetSRV());
        defaultSRVs.push_back(m_ShadowPass->GetLocalShadows().GetSRV());
        if (!slot.DescriptorPool.UpdateTextureRange(slot.DefaultDescriptorSet, 0, 0, defaultSRVs)) {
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
                {transparentBlackTex->GetSRV(), transparentBlackTex->GetSRV(), transparentBlackTex->GetSRV()})) {
            return false;
        }

        slot.ForwardFogFallbackDescriptorSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!slot.ForwardFogFallbackDescriptorSet || !emptyFroxel || !emptyFroxel->GetSRV() ||
            !slot.DescriptorPool.UpdateTexture(slot.ForwardFogFallbackDescriptorSet, 0, 0, emptyFroxel->GetSRV()) ||
            !slot.DescriptorPool.UpdateTexture(slot.ForwardFogFallbackDescriptorSet, 1, 0, emptyFroxel->GetSRV())) {
            return false;
        }
        slot.ForwardFogSets.clear();
        for (int i = 0; i < 4; ++i) {
            auto* set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
            if (!set ||
                !slot.DescriptorPool.UpdateTexture(set, 0, 0, emptyFroxel->GetSRV()) ||
                !slot.DescriptorPool.UpdateTexture(set, 1, 0, emptyFroxel->GetSRV())) {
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
            const std::vector<nri::Descriptor*> srvs(m_ClusterFallbackSRVs.begin(), m_ClusterFallbackSRVs.end());
            if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightFallbackDescriptorSet, 0, 0, srvs) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightDescriptorSet, 0, 0, srvs)) {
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
        if (m_IndirectPipelineLayout.IsValid() && m_FallbackInstanceDataBuffer.IsValid() &&
            m_FallbackIndirectMaterialBuffer.IsValid()) {
            slot.IndirectSpace8Set = slot.DescriptorPool.AllocateDescriptorSet(m_IndirectPipelineLayout, 6);
            if (!slot.IndirectSpace8Set ||
                !slot.DescriptorPool.UpdateBufferRange(
                    slot.IndirectSpace8Set, 0, 0,
                    { m_FallbackInstanceDataBuffer.GetSRV(), m_FallbackIndirectMaterialBuffer.GetSRV() })) {
                return false;
            }
            slot.BoundIndirectInstanceSRV = m_FallbackInstanceDataBuffer.GetHandle();
            slot.BoundIndirectMaterialSRV = m_FallbackIndirectMaterialBuffer.GetHandle();
        }
        slot.BoundLocalAtlas = {};
        slot.BoundCascadeAtlas = {};
        slot.BoundSkinningPaletteSRV = {};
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

    bool ForwardOpaquePass::UpdateActiveSkinningPalette(nri::Descriptor* paletteSRV) {
        if (!m_Initialized || !m_Device || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.SkinningPaletteDescriptorSet || !paletteSRV) {
            return false;
        }
        const auto handle = m_Device->GetResources().AcquireNative(paletteSRV).GetHandle();
        if (!handle) {
            return false;
        }
        if (slot.BoundSkinningPaletteSRV == handle) {
            return true;
        }
        if (!slot.DescriptorPool.UpdateStructuredBuffer(slot.SkinningPaletteDescriptorSet, 0, 0, paletteSRV)) {
            return false;
        }
        slot.BoundSkinningPaletteSRV = handle;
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
        const std::vector<nri::Descriptor*> srvs(m_ClusterFallbackSRVs.begin(), m_ClusterFallbackSRVs.end());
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
            if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightFallbackDescriptorSet, 0, 0, srvs)) {
                return false;
            }
            if (!IsSlotBusy(*m_Device, slot)) {
                if (!slot.DescriptorPool.UpdateBufferRange(slot.ClusteredLightDescriptorSet, 0, 0, srvs)) {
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
        const std::vector<nri::Descriptor*> srvs = { hdr, grid, indices, lights };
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

    void ForwardOpaquePass::Shutdown() {
        m_LightingStage.ClearFrameInputs();
        m_PreOpaqueStage.Finalize({}, {});
        m_ForwardDepthPrepassStage.Finalize({}, {});
        m_CameraIndirectStage.Finalize({}, {});
        m_CameraIndirectCuller.Shutdown();
        m_IndirectBuckets.clear();
        m_CameraIndirectCandidateCount = 0u;
        m_CameraIndirectActive = false;
        m_CameraIndirectPreparedThisFrame = false;
        m_Frame.reset();
        m_Recorder.Reset();

        m_DisabledFogConstantBuffer.Shutdown();
        m_FallbackInstanceDataBuffer.Shutdown();
        m_FallbackIndirectMaterialBuffer.Shutdown();
        m_FallbackVSMCB.Shutdown();
        m_FallbackVSMTexture.Shutdown();
        m_FallbackVSMBuffer.Shutdown();

        m_DDGICapturePipeline = nullptr;
        m_DDGICapturePipelineSkinned = nullptr;
        m_Pipeline = nullptr;
        m_PipelineHDR = nullptr;
        m_VertexShader = {};
        m_VertexShaderSkinned = {};
        m_VertexShaderIndirect = {};
        m_PixelShader = {};
        m_ReflectionPixelShader = {};
        m_SSSPixelShader = {};
        m_ReflectionSSSPixelShader = {};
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
            slot.IndirectSpace8Set = nullptr;
            slot.BoundLocalAtlas = {};
            slot.BoundCascadeAtlas = {};
            slot.BoundSkinningPaletteSRV = {};
            slot.BoundIndirectInstanceSRV = {};
            slot.BoundIndirectMaterialSRV = {};
            slot.BoundClusterLightSRVs = {};
            slot.BoundIBL = {};
            slot.LastUsedToken = {};
            slot.IndirectMaterialBuffer.Shutdown();
            slot.IndirectMaterialCapacity = 0u;
            slot.LightBuffer.Shutdown();
            slot.SceneConstantBuffer.Shutdown();
            slot.WindConstantBuffer.Shutdown();
            slot.DescriptorPool.Shutdown();
        }
        m_Slots.clear();
        m_ActiveSlot = 0;
        m_InFrame = false;
        m_AreaLightLTC.Shutdown();
        m_AnisoSampler.Shutdown();
        m_PipelineLayout.Shutdown();
        m_IndirectPipelineLayout.Shutdown();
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

        const std::vector<RHIShaderMacro> indirectMacros = { { "KITE_INDIRECT_ARENA_FORWARD", "1" } };
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex, m_VertexShader, "ForwardOpaquePass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMainSkinned", RHIShaderStage::Vertex, m_VertexShaderSkinned, "ForwardOpaquePass Skinned VS", { { "KITE_SKINNED_VERTEX", "1" } }) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMainIndirectArena", RHIShaderStage::Vertex, m_VertexShaderIndirect, "ForwardOpaquePass Indirect VS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment, m_PixelShader, "ForwardOpaquePass PS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReflectionMain", RHIShaderStage::Fragment, m_ReflectionPixelShader, "ForwardOpaquePass ReflectionPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSSSSMain", RHIShaderStage::Fragment, m_SSSPixelShader, "ForwardOpaquePass SSSPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReflectionSSSMain", RHIShaderStage::Fragment, m_ReflectionSSSPixelShader, "ForwardOpaquePass ReflectionSSSPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment, m_PixelShaderIndirect, "ForwardOpaquePass Indirect PS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReflectionMain", RHIShaderStage::Fragment, m_ReflectionPixelShaderIndirect, "ForwardOpaquePass Indirect ReflectionPS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSSSSMain", RHIShaderStage::Fragment, m_SSSPixelShaderIndirect, "ForwardOpaquePass Indirect SSSPS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReflectionSSSMain", RHIShaderStage::Fragment, m_ReflectionSSSPixelShaderIndirect, "ForwardOpaquePass Indirect ReflectionSSSPS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReceiverPrepMain", RHIShaderStage::Fragment, m_ReceiverPrepPixelShader, "ForwardOpaquePass ReceiverPrepPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReceiverPrepMain", RHIShaderStage::Fragment, m_ReceiverPrepPixelShaderIndirect, "ForwardOpaquePass Indirect ReceiverPrepPS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSDepthOnlyMain", RHIShaderStage::Fragment, m_DepthOnlyPixelShader, "ForwardOpaquePass DepthOnlyPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSDepthOnlyMain", RHIShaderStage::Fragment, m_DepthOnlyPixelShaderIndirect, "ForwardOpaquePass Indirect DepthOnlyPS", indirectMacros) &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSDDGICapture", RHIShaderStage::Fragment, m_DDGICapturePixelShader, "ForwardOpaquePass DDGICapturePS");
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
        occlusionAndProbeRange.descriptorNum = 16;
        occlusionAndProbeRange.descriptorType = nri::DescriptorType::TEXTURE;
        occlusionAndProbeRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        occlusionAndProbeRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc forwardFogRanges[2]{};
        forwardFogRanges[0].baseRegisterIndex = 0;
        forwardFogRanges[0].descriptorNum = 1;
        forwardFogRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        forwardFogRanges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        forwardFogRanges[1].baseRegisterIndex = 1;
        forwardFogRanges[1].descriptorNum = 1;
        forwardFogRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        forwardFogRanges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorRangeDesc skinningPaletteRange{};
        skinningPaletteRange.baseRegisterIndex = 0;
        skinningPaletteRange.descriptorNum = 1;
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
        indirectInstanceRange.descriptorNum = 2; // t0: g_ForwardInstances (VS), t1: g_ForwardIndirectMaterials (PS)
        indirectInstanceRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        indirectInstanceRange.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        indirectInstanceRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorRangeDesc vsmSpace2Ranges[3]{};
        vsmSpace2Ranges[0] = { 13u, 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        vsmSpace2Ranges[1] = { 14u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        vsmSpace2Ranges[2] = { 15u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorSetDesc descriptorSets[7]{};
        descriptorSets[0].registerSpace = 1;
        descriptorSets[0].ranges = ranges;
        descriptorSets[0].rangeNum = 1;
        descriptorSets[1].registerSpace = 4;
        descriptorSets[1].ranges = &occlusionAndProbeRange;
        descriptorSets[1].rangeNum = 1;
        descriptorSets[2].registerSpace = 5;
        descriptorSets[2].ranges = forwardFogRanges;
        descriptorSets[2].rangeNum = 2;
        descriptorSets[3].registerSpace = 6;
        descriptorSets[3].ranges = &skinningPaletteRange;
        descriptorSets[3].rangeNum = 1;
        descriptorSets[4].registerSpace = 3;
        descriptorSets[4].ranges = &clusteredLightRange;
        descriptorSets[4].rangeNum = 1;
        descriptorSets[5].registerSpace = 2;
        descriptorSets[5].ranges = vsmSpace2Ranges;
        descriptorSets[5].rangeNum = 3;
        descriptorSets[6].registerSpace = 8;
        descriptorSets[6].ranges = &indirectInstanceRange;
        descriptorSets[6].rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1;
        layoutDesc.rootDescriptors = rootDescs;
        layoutDesc.rootDescriptorNum = 9;
        layoutDesc.rootSamplers = samplers;
        layoutDesc.rootSamplerNum = 4;
        layoutDesc.descriptorSets = descriptorSets;
        layoutDesc.descriptorSetNum = includeIndirectSpace8 ? 7u : 6u;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return outLayout.Init(layoutDesc);
    }

    namespace {
        void ConfigureForwardRasterAndVertexInput(RHIGraphicsPipelineDesc& gfxDesc,
                                                  CullMode cullMode,
                                                  bool reverseWinding,
                                                  nri::Format depthFormat,
                                                  uint8_t sampleCount,
                                                  bool skinned,
                                                  bool indirectArena) {
            gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
            if (cullMode == CullMode::Back) gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            else if (cullMode == CullMode::Front) gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
            else gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
            gfxDesc.DepthStencil.DepthTestEnable = true;
            gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
            gfxDesc.SampleCount = sampleCount;
            gfxDesc.VertexInput = skinned
                ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
                : VertexLayoutContract::GetCanonicalVertexInputDesc();
            if (indirectArena) {
                gfxDesc.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
                gfxDesc.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
            }
        }
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreatePipeline(
        nri::Format colorFormat,
        nri::Format depthFormat,
        uint8_t sampleCount,
        SurfaceType surfaceType,
        CullMode cullMode,
        bool depthWrite,
        bool reflectionTerms,
        bool reverseWinding,
        bool sssTerms,
        bool skinned,
        bool depthEqual) {
        return CreateGraphicsPipelineInternal(
            colorFormat, depthFormat, sampleCount, surfaceType, cullMode,
            depthWrite, reflectionTerms, reverseWinding, sssTerms, skinned, false, depthEqual);
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateStage1Pipeline(
        nri::Format depthFormat,
        uint8_t sampleCount,
        CullMode cullMode,
        bool reverseWinding,
        bool skinned,
        bool indirectArena) {
        if (indirectArena) {
            if (!m_IndirectPipelineLayout.IsValid() || !m_VertexShaderIndirect.IsValid() ||
                !m_ReceiverPrepPixelShaderIndirect.IsValid()) {
                return nullptr;
            }
        } else if (!m_PipelineLayout.IsValid() || !m_ReceiverPrepPixelShader.IsValid() ||
                   (!skinned && !m_VertexShader.IsValid()) ||
                   (skinned && !m_VertexShaderSkinned.IsValid())) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = indirectArena ? &m_IndirectPipelineLayout : &m_PipelineLayout;
        gfxDesc.Shaders = {
            indirectArena ? m_VertexShaderIndirect : (skinned ? m_VertexShaderSkinned : m_VertexShader),
            indirectArena ? m_ReceiverPrepPixelShaderIndirect : m_ReceiverPrepPixelShader
        };
        ConfigureForwardRasterAndVertexInput(
            gfxDesc, cullMode, reverseWinding, depthFormat, sampleCount, skinned, indirectArena);
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT, nri::Format::R32_UINT };
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateDepthOnlyPipeline(
        nri::Format depthFormat,
        uint8_t sampleCount,
        CullMode cullMode,
        bool reverseWinding,
        bool skinned,
        bool indirectArena) {
        if (indirectArena) {
            if (!m_IndirectPipelineLayout.IsValid() || !m_VertexShaderIndirect.IsValid() ||
                !m_DepthOnlyPixelShaderIndirect.IsValid()) {
                return nullptr;
            }
        } else if (!m_PipelineLayout.IsValid() || !m_DepthOnlyPixelShader.IsValid() ||
                   (!skinned && !m_VertexShader.IsValid()) ||
                   (skinned && !m_VertexShaderSkinned.IsValid())) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = indirectArena ? &m_IndirectPipelineLayout : &m_PipelineLayout;
        gfxDesc.Shaders = {
            indirectArena ? m_VertexShaderIndirect : (skinned ? m_VertexShaderSkinned : m_VertexShader),
            indirectArena ? m_DepthOnlyPixelShaderIndirect : m_DepthOnlyPixelShader
        };
        ConfigureForwardRasterAndVertexInput(
            gfxDesc, cullMode, reverseWinding, depthFormat, sampleCount, skinned, indirectArena);
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* ForwardOpaquePass::CreateGraphicsPipelineInternal(
        nri::Format colorFormat,
        nri::Format depthFormat,
        uint8_t sampleCount,
        SurfaceType surfaceType,
        CullMode cullMode,
        bool depthWrite,
        bool reflectionTerms,
        bool reverseWinding,
        bool sssTerms,
        bool skinned,
        bool indirectArena,
        bool depthEqual) {
        if (indirectArena) {
            if (!m_IndirectPipelineLayout.IsValid() || !m_VertexShaderIndirect.IsValid()) {
                return nullptr;
            }
        } else if (!m_PipelineLayout.IsValid() ||
                   (!skinned && !m_VertexShader.IsValid()) ||
                   (skinned && !m_VertexShaderSkinned.IsValid())) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = indirectArena ? &m_IndirectPipelineLayout : &m_PipelineLayout;
        const auto& pixelShader = indirectArena
            ? ((sssTerms && reflectionTerms) ? m_ReflectionSSSPixelShaderIndirect :
               sssTerms ? m_SSSPixelShaderIndirect :
               reflectionTerms ? m_ReflectionPixelShaderIndirect : m_PixelShaderIndirect)
            : ((sssTerms && reflectionTerms) ? m_ReflectionSSSPixelShader :
               sssTerms ? m_SSSPixelShader :
               reflectionTerms ? m_ReflectionPixelShader : m_PixelShader);
        const auto& vertexShader = indirectArena
            ? m_VertexShaderIndirect
            : (skinned ? m_VertexShaderSkinned : m_VertexShader);
        if (!vertexShader.IsValid() || !pixelShader.IsValid()) {
            return nullptr;
        }
        gfxDesc.Shaders = { vertexShader, pixelShader };
        ConfigureForwardRasterAndVertexInput(
            gfxDesc, cullMode, reverseWinding, depthFormat, sampleCount, skinned, indirectArena);
        gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
        gfxDesc.DepthStencil.DepthCompareOp = (!depthWrite && depthEqual)
            ? nri::CompareOp::EQUAL
            : (!depthWrite && surfaceType < SurfaceType::Transparent ? nri::CompareOp::LESS_EQUAL : nri::CompareOp::LESS);
        if (surfaceType == SurfaceType::Transparent) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::AlphaBlend() };
        } else if (surfaceType == SurfaceType::Additive) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Additive() };
        } else {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        }
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        if (reflectionTerms) {
            for (int i = 0; i < 2; ++i) {
                gfxDesc.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        if (sssTerms) {
            for (int i = 0; i < 3; ++i) {
                gfxDesc.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateDDGICapturePipeline(bool skinned) {
        auto& cached = skinned ? m_DDGICapturePipelineSkinned : m_DDGICapturePipeline;
        if (cached) return cached;
        const auto& vs = skinned ? m_VertexShaderSkinned : m_VertexShader;
        if (!vs.IsValid() || !m_DDGICapturePixelShader.IsValid()) return nullptr;
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        gfxDesc.Shaders = { vs, m_DDGICapturePixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = DepthClipContract::FrontCounterClockwise;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfxDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = skinned
            ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
            : VertexLayoutContract::GetCanonicalVertexInputDesc();
        cached = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        return cached;
    }

    bool ForwardOpaquePass::CreateGraphicsPipeline() {
        m_Pipeline = GetOrCreatePipeline(nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT);
        m_PipelineHDR = GetOrCreatePipeline(nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT);
        m_DDGICapturePipeline = GetOrCreateDDGICapturePipeline();
        return m_Pipeline != nullptr && m_PipelineHDR != nullptr && m_DDGICapturePipeline != nullptr;
    }

    RenderPassResult ForwardOpaquePass::LightingAndShadowsStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_ShadowPass || !m_Owner->m_Environment ||
            !m_Owner->m_DrawListBuilder || !m_Owner->m_SkyboxPass) {
            return RenderPassResult::Failed("LightingAndShadows: uninitialized pass dependencies");
        }
        if (!m_Binding.has_value() || !m_Binding->FrameState || !m_Binding->MaterialTextures ||
            !m_Binding->LightingSvc || !m_Binding->ReflectionSvc || !m_Binding->Reflection) {
            return RenderPassResult::Failed("LightingAndShadows: missing frame binding");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("LightingAndShadows: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("LightingAndShadows: native RHI unavailable");
        }
        if (auto cfg = m_Owner->m_ShadowPass->Configure(context); !cfg) {
            return cfg;
        }
        auto& fs = *m_Binding->FrameState;
        fs.ReflectionPub = m_Owner->m_Environment->PrepareReflectionProbe(
            *m_Binding->Reflection, *context.World, m_Binding->CaptureSource, *context.Settings);
        ShadowSkinningInputs shadowSkinning{};
        const ShadowSkinningInputs* shadowSkinningPtr = nullptr;
        if (fs.Skinning.HasActiveSkins && fs.Skinning.PaletteSRV && fs.Skinning.DrawConstantsCBV) {
            shadowSkinning.PaletteSRV = fs.Skinning.PaletteSRV;
            shadowSkinning.DrawConstantsCBV = fs.Skinning.DrawConstantsCBV;
            shadowSkinning.SkinAllocations = fs.Skinning.SkinAllocations;
            shadowSkinningPtr = &shadowSkinning;
        }
        ShadowGPUIndirectInputs shadowGPUIndirect{};
        const ShadowGPUIndirectInputs* shadowGPUIndirectPtr = nullptr;
        if (fs.GeometryArena && fs.GeometryArena->IsValid() && fs.InstanceSlice.Valid && fs.InstanceSlice.InstanceCount > 0u) {
            shadowGPUIndirect.Arena = fs.GeometryArena;
            shadowGPUIndirect.InstanceSlice = &fs.InstanceSlice;
            shadowGPUIndirect.EnableGPUIndirect = true;
            shadowGPUIndirectPtr = &shadowGPUIndirect;
        }
        std::string shadowDiag;
        if (!m_Owner->m_ShadowPass->PrepareShadowMaps(
                *context.World, *context.Camera, *context.Settings, *m_Binding->MaterialTextures, &shadowDiag,
                shadowSkinningPtr, shadowGPUIndirectPtr)) {
            return RenderPassResult::Failed(shadowDiag);
        }
        return {};
    }

    void ForwardOpaquePass::LightingAndShadowsStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_ShadowPass || !m_Binding.has_value() || !m_Binding->FrameState) return;
        m_Binding->FrameState->Shadows = m_Owner->m_ShadowPass->DeclareShadowAtlases(graph);
    }

    RenderPassResult ForwardOpaquePass::LightingAndShadowsStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->FrameState) {
            return RenderPassResult::Failed("LightingAndShadows: missing prepare state");
        }
        m_Recorder.Reset(&context);
        auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& env = *m_Owner->m_Environment;
        auto& shadowPass = *m_Owner->m_ShadowPass;
        auto& builder = *m_Owner->m_DrawListBuilder;
        auto& skybox = *m_Owner->m_SkyboxPass;
        auto* device = m_Owner->m_Device;
        const auto& world = *context.World;
        const auto& camera = *context.Camera;
        const auto& settings = *context.Settings;
        auto& viewCtx = *context.View;

        const ShadowPublication shadowPublication{
            shadowPass.GetCascadedShadows().IsActive(),
            shadowPass.GetLocalShadows().IsActive(),
            fs.Shadows.SampledCascadeAtlas ? fs.Shadows.SampledCascadeAtlas->GetHandle() : RHIResourceHandle{},
            fs.Shadows.SampledLocalAtlas ? fs.Shadows.SampledLocalAtlas->GetHandle() : RHIResourceHandle{}};
        fs.Lighting = b.LightingSvc->BuildFrame(world, settings, shadowPublication);
        if (b.OutLightingFrame) *b.OutLightingFrame = fs.Lighting;
        if (fs.Lighting.Status == LightingFrameStatus::Fallback && !fs.Lighting.Diagnostic.empty()) {
            viewCtx.Diagnostics().AddFallback(fs.Lighting.Diagnostic);
        }

        if (!m_Owner->m_InFrame && !m_Owner->EnsureActiveSlotReady(false)) {
            return RenderPassResult::Failed("LightingAndShadows: failed to acquire idle forward descriptor slot");
        }
        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        auto* localShadowSRV = shadowPass.GetLocalShadows().GetSRV();
        const auto localIdentity = device->GetResources().AcquireNative(localShadowSRV).GetHandle();
        if (localIdentity != activeSlot.BoundLocalAtlas) {
            if (!builder.UpdateAllMaterialTexture(activeSlot.DescriptorPool, activeSlot.DefaultDescriptorSet, 0, 16, localShadowSRV)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            activeSlot.BoundLocalAtlas = localIdentity;
        }
        if (!env.GetEnvironment().Prepare(world.Skybox)) {
            return RenderPassResult::Failed("lighting/environment preparation failed");
        }
        const auto& lighting = fs.Lighting.Scene;
        env.SetPreparedManualIBL(env.GetUseIBL() && world.Skybox.Type == 1 && world.Skybox.HDRPath.empty());
        const bool skyIBLAvailable = env.IsIBLAllowed() &&
            (env.GetEnvironment().Ready() || env.IsPreparedManualIBL()) && lighting.EnvironmentLighting;
        const auto resolvedReflection = b.ReflectionSvc->ResolvePublication(*b.Reflection, fs.ReflectionPub, fs.UseSSR, skyIBLAvailable);
        if (b.OutReflectionFrame) *b.OutReflectionFrame = resolvedReflection;
        if (resolvedReflection.State == ReflectionState::Fallback || !resolvedReflection.Diagnostic.empty()) {
            viewCtx.Diagnostics().AddFallback(resolvedReflection.Diagnostic);
        }

        const std::array<std::shared_ptr<RHITexture>, 3> ibl = {
            env.ActiveIrradiance(), env.ActivePrefilter(), env.ActiveBRDF()};
        std::array<RHIResourceHandle, 3> identities{};
        std::vector<nri::Descriptor*> descriptors;
        for (size_t i = 0; i < 3; ++i) {
            if (!ibl[i] || !ibl[i]->GetSRV()) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            identities[i] = ibl[i]->GetHandle();
            descriptors.push_back(ibl[i]->GetSRV());
        }
        if (identities != activeSlot.BoundIBL) {
            if (!builder.UpdateAllMaterialTextures(activeSlot.DescriptorPool, activeSlot.DefaultDescriptorSet, 0, 6, descriptors)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            activeSlot.BoundIBL = identities;
            env.BoundIBL() = identities;
        }

        const auto skyTexture = env.GetEnvironment().Ready()
            ? env.GetEnvironment().Ready()->Radiance
            : RHIMaterial::GetDefaultIrradianceCubemap();
        if (!skyTexture || !skybox.UpdateEnvironmentTexture(activeSlot.DescriptorPool, skyTexture->GetSRV())) {
            return RenderPassResult::Failed("lighting/environment preparation failed");
        }

        auto* cascadeShadowSRV = shadowPass.GetCascadedShadows().GetSRV();
        const auto shadowIdentity = device->GetResources().AcquireNative(cascadeShadowSRV).GetHandle();
        if (shadowIdentity != activeSlot.BoundCascadeAtlas) {
            if (!builder.UpdateAllMaterialTexture(activeSlot.DescriptorPool, activeSlot.DefaultDescriptorSet, 0, 15, cascadeShadowSRV)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            activeSlot.BoundCascadeAtlas = shadowIdentity;
        }

        fs.SceneConstants.ViewProjection = fs.SceneConstants.ViewProjection;
        fs.SceneConstants.View = camera.GetViewMatrix();
        fs.SceneConstants.CameraPosition = glm::vec4(camera.GetPosition(), (settings.EnableToneMapping || fs.CaptureLinearHdr) ? 1.0f : 0.0f);
        fs.SceneConstants.AmbientLight = glm::vec4(0.22f, 0.25f, 0.32f, lighting.AmbientIntensity);
        fs.SceneConstants.SunDirection = glm::vec4(lighting.SunDirection, 0.0f);
        fs.SceneConstants.SunColor = glm::vec4(1.0f, 0.98f, 0.92f, 1.0f);

        RHIMultiLightBufferData lightData{};
        lightData.CameraPosAndExposure = glm::vec4(camera.GetPosition(), 1.0f);
        lightData.ReservedHeader[0].x = settings.EnableStudioLightLobes ? 0.0f : 1.0f;
        lightData.ReservedHeader[1].y = fs.UseGTAO && settings.EnableGTAO ? 1.0f : 0.0f;
        lightData.ReservedHeader[1].z = fs.UseGTAO && settings.EnableContactShadows && world.DirectionalLight ? 1.0f : 0.0f;
        lightData.ReservedHeader[1].w = fs.UseGTAO && settings.EnableGTAO ? std::clamp(settings.GTAOMultiBounce, 0.0f, 1.0f) : 0.0f;

        auto* neutral = RHIMaterial::GetDefaultWhiteTexture().get();
        auto* defaultPrefilter = RHIMaterial::GetDefaultPrefilterCubemap().get();
        auto* fallbackBlack = RHIMaterial::GetDefaultBlackTexture().get();
        auto* fallbackTransparentBlack = RHIMaterial::GetDefaultTransparentBlackTexture().get();
        if (!neutral || !defaultPrefilter || !fallbackBlack || !fallbackTransparentBlack) {
            return RenderPassResult::Failed("LightingAndShadows: default textures unavailable");
        }
        std::vector<nri::Descriptor*> probeSRVs(MaxActiveReflectionProbes, defaultPrefilter->GetSRV());
        std::vector<nri::Descriptor*> probeOctSRVs(MaxActiveReflectionProbes, fallbackBlack->GetSRV());
        std::vector<nri::Descriptor*> fallbackDBufferSRVs = {
            fallbackTransparentBlack->GetSRV(),
            fallbackTransparentBlack->GetSRV(),
            fallbackTransparentBlack->GetSRV()
        };
        std::vector<nri::Descriptor*> dBufferSRVs = fallbackDBufferSRVs;
        if (fs.UseDecals) {
            if (fs.DecalDBufferBaseColor && fs.DecalDBufferBaseColor->IsValid()) {
                dBufferSRVs[0] = fs.DecalDBufferBaseColor->GetSRV();
            }
            if (fs.DecalDBufferNormal && fs.DecalDBufferNormal->IsValid()) {
                dBufferSRVs[1] = fs.DecalDBufferNormal->GetSRV();
            }
            if (fs.DecalDBufferRoughMetal && fs.DecalDBufferRoughMetal->IsValid()) {
                dBufferSRVs[2] = fs.DecalDBufferRoughMetal->GetSRV();
            }
        }
        const auto& activeProbes = env.GetActiveProbePrefilters();
        const auto& activeOctProbes = env.GetActiveProbeOctahedrals();
        const auto& fallbackReasons = env.GetActiveProbeFallbackReasons();
        for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
            const auto& probeTex = activeProbes[slot];
            if (probeTex && probeTex->IsValid() && !env.IsCaptureFeedbackTexture(*probeTex)) {
                probeSRVs[slot] = probeTex->GetSRV();
            }
            const auto& octTex = activeOctProbes[slot];
            if (octTex && octTex->IsValid() && !env.IsCaptureFeedbackTexture(*octTex)) {
                probeOctSRVs[slot] = octTex->GetSRV();
            }
            if (!fallbackReasons[slot].empty()) {
                viewCtx.Diagnostics().AddFallback(fallbackReasons[slot]);
            }
        }
        const auto viewTargets = fs.ViewTargets;
        if (!activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 0,
                {fs.UseGTAO ? viewTargets->GetGTAOResolved()->GetSRV() : neutral->GetSRV(),
                 fs.UseGTAO ? fs.OpaqueSceneDepth->GetSRV() : neutral->GetSRV()}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 2, probeSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 7,
                {neutral->GetSRV(), neutral->GetSRV()}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 9, probeOctSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 13, dBufferSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 2, probeSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 7,
                {neutral->GetSRV(), neutral->GetSRV()}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 9, probeOctSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 13, fallbackDBufferSRVs)) {
            return RenderPassResult::Failed("LightingAndShadows: occlusion/probe descriptor update failed");
        }
        if (!fs.UseGTAO && (settings.EnableGTAO || settings.EnableContactShadows)) {
            viewCtx.Diagnostics().AddFallback("occlusion_unavailable: single-sample depth/normal/storage required; neutral visibility");
        }

        const auto& lightingSun = fs.Lighting.Sun;
        lightData.SunLight.DirectionAndIlluminance = glm::vec4(lightingSun.Direction, lightingSun.Illuminance);
        lightData.SunLight.ColorAndAmbient = glm::vec4(lightingSun.Color, lightingSun.AmbientIntensity);
        lightData.SunLight.AmbientColor = glm::vec4(lightingSun.AmbientColor, 1.0f);
        lightData.SunLight.ShadowParams = glm::vec4(lightingSun.ShadowBias, lightingSun.ShadowFilterRadius,
            lightingSun.SolarAngularRadius, 0.0f);
        lightData.LightCounts.z = 1;

        for (uint32_t i = 0; i < fs.Lighting.PointCount; ++i) {
            const auto& source = fs.Lighting.PointLights[i];
            auto& target = lightData.PointLights[i];
            target.PositionAndRadius = glm::vec4(source.Position, source.Radius);
            target.ColorAndIntensity = glm::vec4(source.Color, source.Intensity);
            target.Params = glm::vec4(source.Falloff, source.MinRadius * source.MinRadius,
                source.Directional ? 1.0f : 0.0f, 0.0f);
        }
        lightData.LightCounts.x = fs.Lighting.PointCount;

        for (uint32_t i = 0; i < fs.Lighting.SpotCount; ++i) {
            const auto& source = fs.Lighting.SpotLights[i];
            auto& target = lightData.SpotLights[i];
            target.PositionAndRange = glm::vec4(source.Position, source.Range);
            target.DirectionAndIntensity = glm::vec4(source.Direction, source.Intensity);
            target.ColorAndInnerAngle = glm::vec4(source.Color, source.CosInnerAngle);
            target.AngleParams = glm::vec4(source.CosOuterAngle, source.Falloff, 0.0f, 0.0f);
        }
        lightData.LightCounts.y = fs.Lighting.SpotCount;

        for (uint32_t i = 0; i < fs.Lighting.RectCount; ++i) {
            const auto& source = fs.Lighting.RectLights[i];
            auto& target = lightData.RectLights[i];
            const float signedHeight = (source.Shape == AreaLightShape::Disk) ? -source.Height : source.Height;
            target.PositionAndWidth = glm::vec4(source.Position, source.Width);
            target.DirectionAndHeight = glm::vec4(source.Direction, signedHeight);
            target.UpAndRange = glm::vec4(source.Up, source.Range);
            target.ColorAndIntensity = glm::vec4(source.Color, source.SignedIntensity);
        }
        lightData.ReservedHeader[1].x = static_cast<float>(fs.Lighting.RectCount);

        const bool useIBL = env.IsIBLAllowed() && (env.GetEnvironment().Ready() || env.IsPreparedManualIBL()) && lighting.EnvironmentLighting;
        lightData.ReservedHeader[0].y = lighting.AmbientIntensity * (lighting.EnvironmentLighting ? env.GetEnvironment().SourceExposure() : 1.0f);
        lightData.ReservedHeader[0].z = lighting.EnvironmentLighting && !useIBL ? 1.f : 0.f;
        lightData.ReservedHeader[0].w = lighting.EnvironmentLighting && useIBL && world.Skybox.Type == 1 && std::isfinite(world.Skybox.EnvironmentRotation)
            ? glm::radians(world.Skybox.EnvironmentRotation) : 0.0f;
        lightData.LightCounts.w = useIBL ? 1u : 0u;

        if (!m_Owner->GetLightBuffer().Update(lightData)) {
            return RenderPassResult::Failed("light uniform update failed");
        }

        {
            const float envIntensity = lighting.AmbientIntensity * (lighting.EnvironmentLighting ? env.GetEnvironment().SourceExposure() : 1.0f);
            const bool diffuseOnlyFlag = lighting.EnvironmentLighting && !useIBL;
            const float skyRotationRad = lightData.ReservedHeader[0].w;
            const auto probeBufferData = env.BuildReflectionProbeBufferData(
                resolvedReflection, useIBL, fs.UseSSR, envIntensity,
                glm::vec3(lightData.SunLight.AmbientColor), diffuseOnlyFlag, skyRotationRad);
            if (!env.GetReflectionProbeBuffer().IsValid() ||
                !env.GetReflectionProbeBuffer().UpdateData(&probeBufferData, sizeof(probeBufferData))) {
                return RenderPassResult::Failed("reflection probe uniform update failed");
            }
        }

        const auto& sun = lightData.SunLight;
        fs.SceneConstants.SunDirection = glm::vec4(sun.DirectionAndIlluminance.x,
                                                   sun.DirectionAndIlluminance.y,
                                                   sun.DirectionAndIlluminance.z,
                                                   sun.DirectionAndIlluminance.w);
        fs.SceneConstants.SunColor = sun.ColorAndAmbient;
        fs.SceneConstants.AmbientLight = glm::vec4(sun.AmbientColor.r, sun.AmbientColor.g, sun.AmbientColor.b, sun.ColorAndAmbient.w);

        if (!m_Owner->GetSceneConstantBuffer().IsValid() ||
            !m_Owner->GetSceneConstantBuffer().UpdateData(&fs.SceneConstants, sizeof(RHISceneConstants))) {
            return RenderPassResult::Failed("scene uniform update failed");
        }

        {
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &world.Wind, sizeof(RenderWindEnvironment));
            if (!m_Owner->GetWindConstantBuffer().IsValid() ||
                !m_Owner->GetWindConstantBuffer().UpdateData(paddedWind.data(), paddedWind.size())) {
                return RenderPassResult::Failed("wind uniform update failed");
            }
        }

        return resolvedReflection.State == ReflectionState::Fallback
            ? RenderPassResult::Fallback(resolvedReflection.Diagnostic)
            : RenderPassResult{};
    }

    RenderPassResult ForwardOpaquePass::LightingAndShadowsStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_ShadowPass || !m_Binding.has_value() ||
            !m_Binding->FrameState || !context.Commands) {
            return RenderPassResult::Failed("LightingAndShadows: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDraws = 0;
        uint32_t& drawRef = m_Binding->FrameState->DrawCallCount ? *m_Binding->FrameState->DrawCallCount : localDraws;
        std::string shadowDiag;
        if (!m_Owner->m_ShadowPass->Record(*context.Commands, m_Recorder, drawRef, &shadowDiag)) {
            return RenderPassResult::Failed(shadowDiag);
        }
        return {};
    }

    void ForwardOpaquePass::LightingAndShadowsStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

    RenderPassResult ForwardOpaquePass::CameraIndirectCullStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner) {
            return RenderPassResult::Failed("CameraIndirectCull: uninitialized owner");
        }
        if (m_Owner->m_CameraIndirectPreparedThisFrame) {
            m_Owner->m_CameraIndirectCuller.StampCompletion({});
            m_Owner->m_CameraIndirectPreparedThisFrame = false;
        }
        m_Owner->m_IndirectBuckets.clear();
        m_Owner->m_CameraIndirectCandidateCount = 0u;
        m_Owner->m_CameraIndirectActive = false;

        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("CameraIndirectCull: missing frame binding");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("CameraIndirectCull: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("CameraIndirectCull: native RHI unavailable");
        }
        const auto& f = *m_Owner->m_Frame;
        if (!f.EnableCameraGPUIndirect || !m_Owner->IsCameraIndirectAvailable()) {
            return { RenderPassStatus::Disabled, "CameraIndirectCull: disabled" };
        }
        return {};
    }

    void ForwardOpaquePass::CameraIndirectCullStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value()) return;
        const auto& f = *m_Owner->m_Frame;
        if (!f.EnableCameraGPUIndirect || !m_Owner->IsCameraIndirectAvailable()) {
            return;
        }
        graph.AddPass("CameraIndirectCull", {});
    }

    RenderPassResult ForwardOpaquePass::CameraIndirectCullStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("CameraIndirectCull: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& f = *m_Owner->m_Frame;
        auto& fs = *f.FrameState;
        if (!f.EnableCameraGPUIndirect || !m_Owner->IsCameraIndirectAvailable()) {
            return {};
        }
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "CameraIndirectCull: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.GeometryArena || !fs.GeometryArena->IsValid() || !fs.InstanceStream ||
            !fs.InstanceSlice.Valid || !fs.InstanceSlice.Buffer || fs.InstanceSlice.InstanceCount == 0u ||
            !m_Owner->m_DrawListBuilder) {
            return {};
        }
        if (!m_Owner->m_InFrame && !m_Owner->EnsureActiveSlotReady(false)) {
            return RenderPassResult::Failed("CameraIndirectCull: failed to acquire idle descriptor slot");
        }
        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (!activeSlot.IndirectSpace8Set) {
            return {};
        }

        // Skip transitioning temporal-dither meshes so incoming/outgoing companion draws stay atomic.
        std::vector<uint8_t> skipWorldMesh(fs.InstanceSlice.WorldMeshToInstanceIndex.size(), 0u);
        for (const auto& item : fs.DrawList.OpaqueQueue) {
            if (item.WorldMeshIndex < skipWorldMesh.size() && std::abs(item.LODDitherParams.x) > 0.5f) {
                skipWorldMesh[item.WorldMeshIndex] = 1u;
            }
        }

        struct IndirectMaterialCompatKey {
            SurfaceType Surface = SurfaceType::Opaque;
            CullMode Cull = CullMode::None;
            bool DepthWrite = true;
            float SubsurfaceObjectKey = 0.0f;
            glm::vec4 UV{ 1.0f, 1.0f, 0.0f, 0.0f };
            glm::vec4 MaterialSurface{ 1.0f };
            glm::vec4 CoatAnisotropy{ 0.0f };
            glm::uvec4 Flags{ 0u };
            glm::vec4 DetailUV{ 1.0f, 1.0f, 0.0f, 0.0f };
            glm::vec4 DetailParameters{ 0.0f };
            glm::vec4 Refraction{ 0.0f };
            glm::vec4 RefractionTint{ 1.0f };
            glm::vec4 Sheen{ 0.0f };
            glm::vec4 Subsurface{ 0.0f };
            glm::vec4 Absorption{ 0.0f };
            std::array<uint64_t, static_cast<size_t>(RHITextureSlot::Count)> TextureHandles{};
            std::array<std::string, static_cast<size_t>(RHITextureSlot::Count)> TexturePaths{};

            bool Matches(const IndirectMaterialCompatKey& o) const {
                if (Surface != o.Surface || Cull != o.Cull || DepthWrite != o.DepthWrite) return false;
                if (std::memcmp(&SubsurfaceObjectKey, &o.SubsurfaceObjectKey, sizeof(float)) != 0) return false;
                if (Flags != o.Flags) return false;
                if (std::memcmp(&UV, &o.UV, sizeof(UV)) != 0 ||
                    std::memcmp(&MaterialSurface, &o.MaterialSurface, sizeof(MaterialSurface)) != 0 ||
                    std::memcmp(&CoatAnisotropy, &o.CoatAnisotropy, sizeof(CoatAnisotropy)) != 0 ||
                    std::memcmp(&DetailUV, &o.DetailUV, sizeof(DetailUV)) != 0 ||
                    std::memcmp(&DetailParameters, &o.DetailParameters, sizeof(DetailParameters)) != 0 ||
                    std::memcmp(&Refraction, &o.Refraction, sizeof(Refraction)) != 0 ||
                    std::memcmp(&RefractionTint, &o.RefractionTint, sizeof(RefractionTint)) != 0 ||
                    std::memcmp(&Sheen, &o.Sheen, sizeof(Sheen)) != 0 ||
                    std::memcmp(&Subsurface, &o.Subsurface, sizeof(Subsurface)) != 0 ||
                    std::memcmp(&Absorption, &o.Absorption, sizeof(Absorption)) != 0) {
                    return false;
                }
                for (size_t s = 0; s < TextureHandles.size(); ++s) {
                    if ((Flags.x & (1u << s)) != 0u) {
                        if (TextureHandles[s] != o.TextureHandles[s] || TexturePaths[s] != o.TexturePaths[s]) {
                            return false;
                        }
                    }
                }
                return true;
            }
        };

        auto makeCompatKey = [](const DrawItem& item) -> IndirectMaterialCompatKey {
            const RHIMaterialConstants mc = item.Surface.ToMaterialConstants();
            IndirectMaterialCompatKey k{};
            k.Surface = item.SurfaceType;
            k.Cull = item.CullMode;
            k.DepthWrite = item.DepthWrite;
            k.SubsurfaceObjectKey = item.SubsurfaceObjectKey;
            k.UV = mc.UVTransform;
            k.MaterialSurface = mc.Surface;
            k.CoatAnisotropy = mc.CoatAnisotropy;
            k.Flags = mc.Flags;
            k.Flags.x = item.Surface.TextureFlags;
            k.DetailUV = mc.DetailUVTransform;
            k.DetailParameters = mc.DetailParameters;
            k.Refraction = mc.Refraction;
            k.RefractionTint = mc.RefractionTint;
            k.Sheen = mc.Sheen;
            k.Subsurface = mc.Subsurface;
            k.Absorption = mc.Absorption;
            for (size_t s = 0; s < k.TextureHandles.size(); ++s) {
                if ((k.Flags.x & (1u << s)) != 0u) {
                    const auto& binding = item.Surface.Textures[s];
                    if (binding.Native) {
                        const auto h = binding.Native->GetHandle();
                        k.TextureHandles[s] = (static_cast<uint64_t>(h.Slot) << 32) | h.Generation;
                    }
                    k.TexturePaths[s] = binding.Path;
                }
            }
            return k;
        };

        struct BucketGroup {
            SurfaceType Surface = SurfaceType::Opaque;
            CullMode Cull = CullMode::None;
            bool DepthWrite = true;
            uint32_t DrawResourceIndex = 0u;
            IndirectMaterialCompatKey CompatKey{};
            RHIObjectPushConstants PushConsts{};
            std::vector<size_t> QueueIndices;
            uint32_t MinInst = UINT32_MAX;
            uint32_t MaxInst = 0u;
        };
        std::vector<BucketGroup> groups;
        std::vector<uint8_t> claimedInstances(fs.InstanceSlice.InstanceCount, 0u);
        std::vector<ForwardIndirectInstanceMaterial> indirectMaterials(fs.InstanceSlice.InstanceCount);
        constexpr size_t kMaxBuckets = 64u;
        constexpr uint32_t kMaxIndirectDraws = 16384u;
        uint32_t totalEligible = 0u;
        const size_t matCount = m_Owner->m_DrawListBuilder->GetMaterialDrawCount();

        for (size_t qi = 0u; qi < fs.DrawList.OpaqueQueue.size() && totalEligible < kMaxIndirectDraws; ++qi) {
            const auto& item = fs.DrawList.OpaqueQueue[qi];
            if (item.IsSkinned || item.UseCustomShader || item.HandledByVisibilityBuffer) continue;
            if (item.SurfaceType != SurfaceType::Opaque && item.SurfaceType != SurfaceType::Cutout) continue;
            if (item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshToInstanceIndex.size() ||
                item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshArenaHandles.size() ||
                skipWorldMesh[item.WorldMeshIndex] != 0u) {
                continue;
            }
            const uint32_t instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
            if (instIdx == UINT32_MAX || instIdx >= fs.InstanceSlice.InstanceCount || claimedInstances[instIdx] != 0u) {
                continue;
            }
            if (!fs.InstanceSlice.WorldMeshArenaHandles[item.WorldMeshIndex].Valid) continue;
            if (item.DrawResourceIndex >= matCount || !m_Owner->m_DrawListBuilder->GetMaterialDraw(item.DrawResourceIndex)) continue;

            // Per-instance ColorPrimary/Secondary/Params/MaterialExtra travel via t1/space8
            // so instances sharing fixed-slot b3/space1 material bindings merge into one indirect draw.
            IndirectMaterialCompatKey itemKey = makeCompatKey(item);
            size_t foundGroup = groups.size();
            for (size_t gi = 0u; gi < groups.size(); ++gi) {
                if (groups[gi].CompatKey.Matches(itemKey)) {
                    foundGroup = gi;
                    break;
                }
            }
            if (foundGroup == groups.size()) {
                if (groups.size() >= kMaxBuckets) continue;
                BucketGroup ng{};
                ng.Surface = item.SurfaceType;
                ng.Cull = item.CullMode;
                ng.DepthWrite = item.DepthWrite;
                ng.DrawResourceIndex = item.DrawResourceIndex;
                ng.CompatKey = std::move(itemKey);
                ng.PushConsts = item.PushConsts;
                groups.push_back(std::move(ng));
            }
            auto& g = groups[foundGroup];
            g.QueueIndices.push_back(qi);
            g.MinInst = std::min(g.MinInst, instIdx);
            g.MaxInst = std::max(g.MaxInst, instIdx);
            claimedInstances[instIdx] = 1u;
            indirectMaterials[instIdx] = {
                item.PushConsts.ColorPrimary,
                item.PushConsts.ColorSecondary,
                item.PushConsts.Params,
                item.PushConsts.MaterialExtra
            };
            ++totalEligible;
        }
        if (groups.empty()) {
            return {};
        }

        const bool reflectionMRT = f.UseSSR || f.UsePlanarResolve;
        const bool sssMRT = f.UseSSS;
        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{ 0u, 0u, f.Width, f.Height }
            : f.ViewportPixelRect;
        const LODSelectionPolicy lodPolicy = LODSelectionPolicy::FromSettings(*context.Settings);
        const glm::mat4& viewMat = context.Camera->GetViewMatrix();
        const glm::mat4& projZO = fs.SceneConstants.Projection;
        const float nearClip = context.Camera->GetNearClip();

        std::vector<uint32_t> instanceTags(fs.InstanceSlice.InstanceCount, 0u);
        std::vector<GPUCullViewDesc> cullViews;
        std::vector<IndirectDrawBucket> preparedBuckets;
        std::vector<size_t> markedQueueIndices;
        cullViews.reserve(groups.size());
        preparedBuckets.reserve(groups.size());
        markedQueueIndices.reserve(totalEligible);

        uint32_t argCursor = 0u;
        uint32_t decCursor = 0u;
        for (size_t gi = 0u; gi < groups.size(); ++gi) {
            const auto& g = groups[gi];
            if (g.QueueIndices.empty()) continue;
            const bool useStage1Bucket = fs.UseDecals && g.DepthWrite;
            const bool useDepthPrepassBucket = !fs.UseDecals && fs.UseForwardDepthPrepass && g.DepthWrite;
            const bool prepassEqual = useStage1Bucket || useDepthPrepassBucket;
            nri::Pipeline* pipe = m_Owner->CreateGraphicsPipelineInternal(
                f.SceneTargetFormat, f.DepthFormat, f.SampleCount,
                g.Surface, g.Cull, prepassEqual ? false : g.DepthWrite,
                reflectionMRT, fs.ReverseWinding, sssMRT, false, true, prepassEqual);
            nri::Pipeline* stage1Pipe = useStage1Bucket
                ? m_Owner->GetOrCreateStage1Pipeline(
                      f.DepthFormat, f.SampleCount, g.Cull, fs.ReverseWinding, false, true)
                : nullptr;
            nri::Pipeline* depthOnlyPipe = useDepthPrepassBucket
                ? m_Owner->GetOrCreateDepthOnlyPipeline(
                      f.DepthFormat, f.SampleCount, g.Cull, fs.ReverseWinding, false, true)
                : nullptr;
            const auto* matRes = m_Owner->m_DrawListBuilder->GetMaterialDraw(g.DrawResourceIndex);
            if (!pipe || (useStage1Bucket && !stage1Pipe) || (useDepthPrepassBucket && !depthOnlyPipe) ||
                !matRes || !matRes->Constants.IsValid() || !matRes->Set) {
                continue;
            }
            const uint32_t tag = static_cast<uint32_t>(gi + 1u);
            for (const size_t qi : g.QueueIndices) {
                const auto& item = fs.DrawList.OpaqueQueue[qi];
                const uint32_t instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
                instanceTags[instIdx] = tag;
                markedQueueIndices.push_back(qi);
            }
            const uint32_t candBase = g.MinInst;
            const uint32_t candCount = g.MaxInst - g.MinInst + 1u;
            const uint32_t argCap = static_cast<uint32_t>(g.QueueIndices.size());
            const uint32_t slotId = static_cast<uint32_t>(cullViews.size());
            GPUCullViewDesc cv = GPUIndirectCuller::BuildCameraCullView(
                viewMat, projZO, nearClip,
                std::max(1u, vpRect.Width), std::max(1u, vpRect.Height),
                lodPolicy,
                candBase, candCount,
                argCursor, argCap,
                argCursor, slotId, slotId, decCursor,
                kGPUPipelineBucketWildcard,
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                kGPUInstanceFlagIsSkinned,
                kGPUCullModeEnableFrustum | kGPUCullModeEnableGPUDiscreteLOD);
            cv.Reserved0.x = tag;
            cullViews.push_back(cv);
            preparedBuckets.push_back({
                slotId, argCap, pipe, stage1Pipe, depthOnlyPipe, g.DepthWrite, matRes->Constants.GetCBV(), matRes->Set, g.PushConsts
            });
            argCursor += argCap;
            decCursor += candCount;
        }
        if (cullViews.empty()) {
            return {};
        }

        if (!activeSlot.IndirectMaterialBuffer.IsValid() ||
            activeSlot.IndirectMaterialCapacity < fs.InstanceSlice.InstanceCount) {
            uint32_t newCap = std::max(256u, activeSlot.IndirectMaterialCapacity);
            while (newCap < fs.InstanceSlice.InstanceCount) {
                newCap *= 2u;
            }
            activeSlot.IndirectMaterialBuffer.Shutdown();
            if (!activeSlot.IndirectMaterialBuffer.Init(RHIBufferDesc::Structured(
                    newCap, sizeof(ForwardIndirectInstanceMaterial), false,
                    RHIMemoryLocation::HostUpload, "ForwardIndirectMaterials"))) {
                m_Owner->m_CameraIndirectCuller.StampCompletion({});
                return RenderPassResult::Failed("CameraIndirectCull: failed to allocate indirect material buffer");
            }
            activeSlot.IndirectMaterialCapacity = newCap;
            activeSlot.BoundIndirectMaterialSRV = {};
        }
        if (!activeSlot.IndirectMaterialBuffer.UpdateData(
                indirectMaterials.data(),
                indirectMaterials.size() * sizeof(ForwardIndirectInstanceMaterial))) {
            m_Owner->m_CameraIndirectCuller.StampCompletion({});
            return RenderPassResult::Failed("CameraIndirectCull: failed to upload indirect materials");
        }

        if (!fs.InstanceStream->PatchReservedTags(fs.InstanceSlice, instanceTags) ||
            !m_Owner->m_CameraIndirectCuller.Prepare(fs.InstanceSlice, *fs.GeometryArena, cullViews)) {
            return {};
        }

        const auto instHandle = fs.InstanceSlice.Buffer->GetHandle();
        const auto matHandle = activeSlot.IndirectMaterialBuffer.GetHandle();
        if (activeSlot.BoundIndirectInstanceSRV != instHandle ||
            activeSlot.BoundIndirectMaterialSRV != matHandle) {
            if (!activeSlot.DescriptorPool.UpdateBufferRange(
                    activeSlot.IndirectSpace8Set, 0, 0,
                    { fs.InstanceSlice.Buffer->GetSRV(), activeSlot.IndirectMaterialBuffer.GetSRV() })) {
                m_Owner->m_CameraIndirectCuller.StampCompletion({});
                return RenderPassResult::Failed("CameraIndirectCull: failed to update instance space8 descriptors");
            }
            activeSlot.BoundIndirectInstanceSRV = instHandle;
            activeSlot.BoundIndirectMaterialSRV = matHandle;
        }

        auto& graph = *context.Graph;
        if (!m_Owner->m_CameraIndirectCuller.DeclareCullPass(graph, "CameraIndirectCull") ||
            !m_Owner->m_CameraIndirectCuller.DeclareDrawPassReads(graph, "OpaqueAndSky") ||
            !graph.DeclareRead("OpaqueAndSky", activeSlot.IndirectSpace8Set) ||
            (fs.UseDecals &&
             (!m_Owner->m_CameraIndirectCuller.DeclareDrawPassReads(graph, "PreOpaqueReceiverPrep") ||
              !graph.DeclareRead("PreOpaqueReceiverPrep", activeSlot.IndirectSpace8Set))) ||
            (fs.UseForwardDepthPrepass &&
             (!m_Owner->m_CameraIndirectCuller.DeclareDrawPassReads(graph, "ForwardDepthPrepass") ||
              !graph.DeclareRead("ForwardDepthPrepass", activeSlot.IndirectSpace8Set)))) {
            m_Owner->m_CameraIndirectCuller.StampCompletion({});
            return RenderPassResult::Failed("CameraIndirectCull: RenderGraph declaration failed");
        }

        for (const size_t qi : markedQueueIndices) {
            fs.DrawList.OpaqueQueue[qi].HandledByGPUIndirect = true;
        }
        m_Owner->m_IndirectBuckets = std::move(preparedBuckets);
        m_Owner->m_CameraIndirectCandidateCount = static_cast<uint32_t>(markedQueueIndices.size());
        m_Owner->m_CameraIndirectActive = true;
        m_Owner->m_CameraIndirectPreparedThisFrame = true;
        return {};
    }

    RenderPassResult ForwardOpaquePass::CameraIndirectCullStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("CameraIndirectCull: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("CameraIndirectCull")) {
            return RenderPassResult::Failed("CameraIndirectCull: begin pass failed");
        }
        if (!m_Owner->m_CameraIndirectActive) {
            return {};
        }
        if (!m_Owner->m_CameraIndirectCuller.RecordCull(*context.Commands)) {
            return RenderPassResult::Failed(m_Owner->m_CameraIndirectCuller.GetDiagnostic().empty()
                ? "CameraIndirectCull: compute cull dispatch failed"
                : m_Owner->m_CameraIndirectCuller.GetDiagnostic());
        }
        m_Owner->m_Frame->FrameState->DispatchCount += 3u;
        return {};
    }

    void ForwardOpaquePass::CameraIndirectCullStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    RenderPassResult ForwardOpaquePass::Configure(const RenderPassContext& context) {
        if (!IsInitialized() || !m_DrawListBuilder || !m_ShadowPass || !m_Environment || !m_SkyboxPass) {
            return RenderPassResult::Failed("OpaqueAndSky: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->FrameState) {
            return RenderPassResult::Failed("OpaqueAndSky: missing frame binding");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("OpaqueAndSky: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("OpaqueAndSky: native RHI unavailable");
        }
        return {};
    }

    bool ForwardOpaquePass::DeclareForwardSceneReads(RenderGraph& graph, const char* passName, const SceneFrameState& fs) {
        auto& activeSlot = m_Slots[m_ActiveSlot];
        const bool isPreOpaque = (std::string_view(passName) == "PreOpaqueReceiverPrep") ||
                                 (std::string_view(passName) == "ForwardDepthPrepass");
        const bool batchesOk = isPreOpaque
            ? m_DrawListBuilder->DeclarePreOpaqueBatches(graph, passName, fs.DrawList)
            : m_DrawListBuilder->DeclareOpaqueBatches(graph, passName, fs.DrawList);
        if (!isPreOpaque) {
            if (!UpdateActiveVSMDescriptors(fs.UseVSM ? fs.ActiveVSMManager : nullptr)) {
                return false;
            }
        }
        nri::DescriptorSet* activeVsmSet = (!isPreOpaque && fs.UseVSM && fs.ActiveVSMManager)
            ? activeSlot.VSMDescriptorSet
            : activeSlot.VSMFallbackDescriptorSet;
        return fs.DeclareForwardPassReads(graph, passName) &&
               batchesOk &&
               graph.DeclareRead(passName, m_DefaultInstanceBuffer.GetCBV()) &&
               graph.DeclareRead(passName, activeSlot.ForwardFogFallbackDescriptorSet) &&
               graph.DeclareRead(passName, m_DisabledFogConstantBuffer.GetCBV()) &&
               graph.DeclareRead(passName, activeSlot.DefaultDescriptorSet) &&
               (!activeVsmSet || graph.DeclareRead(passName, activeVsmSet));
    }

    bool ForwardOpaquePass::BindCameraIndirectAndDraw(RHICommandBuffer& commands,
                                                      PassRecorder& recorder,
                                                      const SceneFrameState& fs,
                                                      bool stage1PreOpaque,
                                                      bool depthOnlyPrepass,
                                                      uint32_t& drawRef,
                                                      uint32_t& entityRef,
                                                      uint64_t& byteRef,
                                                      std::string& outError) {
        auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!m_CameraIndirectActive || m_IndirectBuckets.empty() ||
            !fs.GeometryArena || !fs.GeometryArena->IsValid() || !activeSlot.IndirectSpace8Set) {
            return true;
        }
        const bool prepassMode = stage1PreOpaque || depthOnlyPrepass;
        bool anyBucket = false;
        for (const auto& bucket : m_IndirectBuckets) {
            nri::Pipeline* targetPipe = depthOnlyPrepass ? bucket.DepthOnlyPipeline
                                                         : (stage1PreOpaque ? bucket.Stage1Pipeline : bucket.Pipeline);
            if (prepassMode ? (bucket.DepthWrite && targetPipe != nullptr) : (targetPipe != nullptr)) {
                anyBucket = true;
                break;
            }
        }
        if (!anyBucket) return true;

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_IndirectPipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());
        nri::DescriptorSet* indirectVsmSet = (prepassMode || !fs.UseVSM || !fs.ActiveVSMManager)
            ? activeSlot.VSMFallbackDescriptorSet
            : activeSlot.VSMDescriptorSet;
        if (!recorder.BindDescriptor(1, prepassMode ? activeSlot.DDGICaptureOcclusionSet : activeSlot.ForwardOcclusionDescriptorSet) ||
            !recorder.BindDescriptor(2, activeSlot.ForwardFogFallbackDescriptorSet) ||
            ((fs.ActiveClusteredLightSet || activeSlot.ClusteredLightFallbackDescriptorSet) &&
             !recorder.BindDescriptor(4, fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet)) ||
            (indirectVsmSet && !recorder.BindDescriptor(5, indirectVsmSet)) ||
            !recorder.BindDescriptor(6, activeSlot.IndirectSpace8Set)) {
            outError = "camera GPU indirect descriptor bind failed";
            return false;
        }
        if (!fs.GeometryArena->BindVertexAndIndexBuffers(commands) ||
            !m_CameraIndirectCuller.BindInstanceLookupVertexStream(commands, 1u)) {
            outError = "camera GPU indirect geometry stream bind failed";
            return false;
        }
        for (const auto& bucket : m_IndirectBuckets) {
            nri::Pipeline* bucketPipe = depthOnlyPrepass ? bucket.DepthOnlyPipeline
                                                         : (stage1PreOpaque ? bucket.Stage1Pipeline : bucket.Pipeline);
            if (!bucketPipe || (prepassMode && !bucket.DepthWrite)) continue;
            commands.SetPipeline(bucketPipe);
            commands.SetRootDescriptor(2, bucket.MaterialCBV);
            if (!recorder.BindDescriptor(0, bucket.MaterialSet)) {
                outError = "camera GPU indirect material bind failed";
                return false;
            }
            commands.SetRootConstants(0, &bucket.PushConsts, sizeof(bucket.PushConsts));
            byteRef += sizeof(bucket.PushConsts);
            if (!m_CameraIndirectCuller.RecordDrawIndexed(commands, bucket.CullViewSlot)) {
                outError = "camera GPU indirect draw failed";
                return false;
            }
            ++drawRef;
            entityRef += bucket.CandidateCount;
        }

        // Restore baseline Forward pipeline layout & global root descriptors before remaining CPU batches/skybox.
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());
        if (activeSlot.DefaultDescriptorSet && !recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
            outError = "forward default descriptor restore failed";
            return false;
        }
        return true;
    }

    RenderPassResult ForwardOpaquePass::PreOpaqueStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing frame binding");
        }
        const auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseDecals) {
            return { RenderPassStatus::Disabled, "PreOpaqueReceiverPrep: disabled" };
        }
        if (!m_Owner->IsInitialized() || !m_Owner->m_ShadowPass || !m_Owner->m_Environment ||
            !m_Owner->m_DrawListBuilder || !fs.Stage1ReceiverGeomNormal || !fs.Stage1ReceiverLayerMask ||
            fs.Stage1ReceiverGeomNormalRes == UINT32_MAX || fs.Stage1ReceiverLayerMaskRes == UINT32_MAX) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing Stage 1 targets or pass dependencies");
        }
        return {};
    }

    void ForwardOpaquePass::PreOpaqueStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) return;
        const auto& f = *m_Owner->m_Frame;
        const auto& fs = *f.FrameState;
        if (!fs.UseDecals) return;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const Load rtLoad = fs.ClearStage1Targets ? Load::Clear : Load::Load;
        const Load depthLoad = f.PreserveDepth ? Load::Load : Load::Clear;
        std::vector<RenderGraph::Use> uses{
            {fs.Stage1ReceiverGeomNormalRes, Layout::ColorAttachment, Access::Write, rtLoad},
            {fs.Stage1ReceiverLayerMaskRes, Layout::ColorAttachment, Access::Write, rtLoad}
        };
        if (f.SceneDepthDSV) {
            uses.push_back({f.SceneDepth, Layout::DepthStencilWrite, Access::Write, depthLoad});
        }
        if (fs.Shadows.SampledLocalAtlas) uses.push_back({fs.Shadows.LocalShadowAtlas, Layout::ShaderResource});
        if (fs.Shadows.SampledCascadeAtlas) uses.push_back({fs.Shadows.CascadeAtlas, Layout::ShaderResource});
        graph.AddPass("PreOpaqueReceiverPrep", std::move(uses));
    }

    RenderPassResult ForwardOpaquePass::PreOpaqueStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing frame binding");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseDecals) return {};
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "PreOpaqueReceiverPrep: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.OpaqueBatchesPrepared && fs.DrawListBuilder && context.View) {
            SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("PreOpaqueReceiverPrep: opaque batch preparation failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }
        if (!m_Owner->DeclareForwardSceneReads(*context.Graph, "PreOpaqueReceiverPrep", fs)) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: forward resource declaration failed");
        }
        if (context.Settings->EnableParticles && fs.VFXPass && context.World->VFX.HasOpaqueMeshes()) {
            std::string vfxErr;
            if (!fs.VFXPass->PrepareSharedGeometryAndDraws(
                    fs, false, false, nullptr, fs.Width, fs.Height, *context.View, vfxErr) ||
                !fs.VFXPass->DeclareOpaqueMeshReads(*context.Graph, "PreOpaqueReceiverPrep", fs, true, false)) {
                return RenderPassResult::Failed(vfxErr.empty()
                    ? "PreOpaqueReceiverPrep: opaque mesh VFX prepare/declare failed"
                    : vfxErr);
            }
        }
        return {};
    }

    RenderPassResult ForwardOpaquePass::PreOpaqueStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing record inputs");
        }
        const auto& f = *m_Owner->m_Frame;
        auto& fs = *f.FrameState;
        if (!fs.UseDecals) return {};
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("PreOpaqueReceiverPrep")) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: begin pass failed");
        }
        auto& commands = *context.Commands;
        nri::AttachmentDesc attachments[2]{};
        attachments[0].descriptor = fs.Stage1ReceiverGeomNormal->GetRTV();
        attachments[0].loadOp = fs.ClearStage1Targets ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
        attachments[0].storeOp = nri::StoreOp::STORE;
        attachments[0].clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };
        attachments[1].descriptor = fs.Stage1ReceiverLayerMask->GetRTV();
        attachments[1].loadOp = fs.ClearStage1Targets ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
        attachments[1].storeOp = nri::StoreOp::STORE;
        attachments[1].clearValue.color.ui = { 0u, 0u, 0u, 0u };

        nri::AttachmentDesc depthAttachment{};
        if (f.SceneDepthDSV) {
            depthAttachment.descriptor = f.SceneDepthDSV;
            depthAttachment.loadOp = f.PreserveDepth ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
            depthAttachment.storeOp = nri::StoreOp::STORE;
            depthAttachment.clearValue.depthStencil.depth = 1.0f;
            depthAttachment.clearValue.depthStencil.stencil = 0;
        }
        nri::RenderingDesc rendering{};
        rendering.colors = attachments;
        rendering.colorNum = 2u;
        if (f.SceneDepthDSV) {
            rendering.depth = depthAttachment;
        }
        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{ 0u, 0u, f.Width, f.Height }
            : f.ViewportPixelRect;
        const nri::Rect scissorRect{
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)
        };
        m_Recorder.BeginRendering(rendering);
        if (f.ClearDepthSubRect && f.SceneDepthDSV) {
            std::vector<nri::ClearAttachmentDesc> subClears;
            if (fs.ClearStage1Targets) {
                nri::ClearAttachmentDesc clearNorm{};
                clearNorm.planes = nri::PlaneBits::COLOR;
                clearNorm.colorAttachmentIndex = 0u;
                clearNorm.value.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };
                nri::ClearAttachmentDesc clearMask{};
                clearMask.planes = nri::PlaneBits::COLOR;
                clearMask.colorAttachmentIndex = 1u;
                clearMask.value.color.ui = { 0u, 0u, 0u, 0u };
                subClears.push_back(clearNorm);
                subClears.push_back(clearMask);
            }
            nri::ClearAttachmentDesc clearDepth{};
            clearDepth.planes = nri::PlaneBits::DEPTH;
            clearDepth.value.depthStencil.depth = 1.0f;
            clearDepth.value.depthStencil.stencil = 0;
            subClears.push_back(clearDepth);
            commands.ClearAttachments(subClears.data(), static_cast<uint32_t>(subClears.size()), &scissorRect, 1u);
        }
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f });
        commands.SetScissor(scissorRect);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_Owner->m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_Owner->m_DefaultInstanceBuffer.GetCBV());
        if (activeSlot.DescriptorPool.IsValid()) {
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            if (activeSlot.DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("PreOpaqueReceiverPrep: default descriptor set bind failed");
            }
        }

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;
        std::string indirectErr;
        if (!m_Owner->BindCameraIndirectAndDraw(commands, m_Recorder, fs, true, false, drawRef, entityRef, byteRef, indirectErr)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: " + indirectErr);
        }

        const ForwardDrawBindState drawBindState{
            &m_Owner->m_PipelineLayout,
            &activeSlot.DescriptorPool,
            activeSlot.SceneConstantBuffer.GetCBV(),
            activeSlot.LightBuffer.GetCBV(),
            m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV(),
            m_Owner->m_DisabledFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_Owner->m_DefaultInstanceBuffer.GetCBV(),
            activeSlot.DDGICaptureOcclusionSet,
            activeSlot.ForwardFogFallbackDescriptorSet,
            fs.Skinning.ForwardSkinningSet,
            fs.Skinning.DrawConstantsCBV,
            fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet,
            activeSlot.VSMFallbackDescriptorSet};

        if (!m_Owner->m_DrawListBuilder->RenderPreOpaqueBatches(
                commands, fs.DrawList, drawBindState, m_Recorder, drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: draw recording failed");
        }
        if (context.Settings->EnableParticles && fs.VFXPass && fs.VFXPass->HasOpaqueMeshDraws()) {
            if (!fs.VFXPass->RecordOpaqueMeshReceiverPrepDraws(
                    commands, m_Recorder, fs, f.DepthFormat, f.SampleCount, fs.ReverseWinding, drawRef)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("PreOpaqueReceiverPrep: opaque mesh VFX recording failed");
            }
        }
        m_Recorder.EndRendering();
        return {};
    }

    void ForwardOpaquePass::PreOpaqueStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    RenderPassResult ForwardOpaquePass::ForwardDepthPrepassStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing frame binding");
        }
        const auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseForwardDepthPrepass) {
            return { RenderPassStatus::Disabled, "ForwardDepthPrepass: disabled" };
        }
        if (!m_Owner->IsInitialized() || !m_Owner->m_ShadowPass || !m_Owner->m_Environment ||
            !m_Owner->m_DrawListBuilder || !m_Owner->m_Frame->SceneDepthDSV) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing depth target or pass dependencies");
        }
        return {};
    }

    void ForwardOpaquePass::ForwardDepthPrepassStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) return;
        const auto& f = *m_Owner->m_Frame;
        const auto& fs = *f.FrameState;
        if (!fs.UseForwardDepthPrepass || !f.SceneDepthDSV) return;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const Load depthLoad = f.PreserveDepth ? Load::Load : Load::Clear;
        std::vector<RenderGraph::Use> uses{
            { f.SceneDepth, Layout::DepthStencilWrite, Access::Write, depthLoad }
        };
        if (fs.Shadows.SampledLocalAtlas) uses.push_back({ fs.Shadows.LocalShadowAtlas, Layout::ShaderResource });
        if (fs.Shadows.SampledCascadeAtlas) uses.push_back({ fs.Shadows.CascadeAtlas, Layout::ShaderResource });
        graph.AddPass("ForwardDepthPrepass", std::move(uses));
    }

    RenderPassResult ForwardOpaquePass::ForwardDepthPrepassStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseForwardDepthPrepass) return {};
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "ForwardDepthPrepass: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.OpaqueBatchesPrepared && fs.DrawListBuilder && context.View) {
            SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("ForwardDepthPrepass: opaque batch preparation failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }
        if (!m_Owner->DeclareForwardSceneReads(*context.Graph, "ForwardDepthPrepass", fs)) {
            return RenderPassResult::Failed("ForwardDepthPrepass: forward resource declaration failed");
        }
        return {};
    }

    RenderPassResult ForwardOpaquePass::ForwardDepthPrepassStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing record inputs");
        }
        const auto& f = *m_Owner->m_Frame;
        auto& fs = *f.FrameState;
        if (!fs.UseForwardDepthPrepass || !f.SceneDepthDSV) return {};
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("ForwardDepthPrepass")) {
            return RenderPassResult::Failed("ForwardDepthPrepass: begin pass failed");
        }
        auto& commands = *context.Commands;

        nri::AttachmentDesc depthAttachment{};
        depthAttachment.descriptor = f.SceneDepthDSV;
        depthAttachment.loadOp = f.PreserveDepth ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
        depthAttachment.storeOp = nri::StoreOp::STORE;
        depthAttachment.clearValue.depthStencil.depth = 1.0f;
        depthAttachment.clearValue.depthStencil.stencil = 0;

        nri::RenderingDesc rendering{};
        rendering.colors = nullptr;
        rendering.colorNum = 0u;
        rendering.depth = depthAttachment;

        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{ 0u, 0u, f.Width, f.Height }
            : f.ViewportPixelRect;
        const nri::Rect scissorRect{
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)
        };
        m_Recorder.BeginRendering(rendering);
        if (f.ClearDepthSubRect) {
            nri::ClearAttachmentDesc clearDepth{};
            clearDepth.planes = nri::PlaneBits::DEPTH;
            clearDepth.value.depthStencil.depth = 1.0f;
            clearDepth.value.depthStencil.stencil = 0;
            commands.ClearAttachments(&clearDepth, 1u, &scissorRect, 1u);
        }
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f });
        commands.SetScissor(scissorRect);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_Owner->m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_Owner->m_DefaultInstanceBuffer.GetCBV());
        if (activeSlot.DescriptorPool.IsValid()) {
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            if (activeSlot.DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("ForwardDepthPrepass: default descriptor set bind failed");
            }
        }

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;
        std::string indirectErr;
        if (!m_Owner->BindCameraIndirectAndDraw(commands, m_Recorder, fs, false, true, drawRef, entityRef, byteRef, indirectErr)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("ForwardDepthPrepass: " + indirectErr);
        }

        const ForwardDrawBindState drawBindState{
            &m_Owner->m_PipelineLayout,
            &activeSlot.DescriptorPool,
            activeSlot.SceneConstantBuffer.GetCBV(),
            activeSlot.LightBuffer.GetCBV(),
            m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV(),
            m_Owner->m_DisabledFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_Owner->m_DefaultInstanceBuffer.GetCBV(),
            activeSlot.DDGICaptureOcclusionSet,
            activeSlot.ForwardFogFallbackDescriptorSet,
            fs.Skinning.ForwardSkinningSet,
            fs.Skinning.DrawConstantsCBV,
            fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet,
            activeSlot.VSMFallbackDescriptorSet};

        if (!m_Owner->m_DrawListBuilder->RenderDepthPrepassBatches(
                commands, fs.DrawList, drawBindState, m_Recorder, drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("ForwardDepthPrepass: draw recording failed");
        }
        m_Recorder.EndRendering();
        return {};
    }

    void ForwardOpaquePass::ForwardDepthPrepassStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    void ForwardOpaquePass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->FrameState) return;
        const auto& f = *m_Frame;
        const auto& fs = *f.FrameState;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const Load colorLoad = f.PreserveColor ? Load::Load : Load::Clear;
        const bool preDepthRan = f.Stage1PreOpaqueRan || f.ForwardDepthPrepassRan;
        const Load depthLoad = (f.PreserveDepth || preDepthRan) ? Load::Load : Load::Clear;
        std::vector<RenderGraph::Use> opaqueUses{{f.SceneColor, Layout::ColorAttachment, Access::Write, colorLoad}};
        if (f.SceneDepthDSV) {
            opaqueUses.push_back({f.SceneDepth, Layout::DepthStencilWrite, Access::Write, depthLoad});
        }
        if (f.UseSSR || f.UsePlanarResolve) {
            opaqueUses.push_back({f.ReflectionEnvironment, Layout::ColorAttachment, Access::Write, Load::Clear});
            opaqueUses.push_back({f.ReflectionResponse, Layout::ColorAttachment, Access::Write, Load::Clear});
        }
        if (f.UseSSS) {
            opaqueUses.push_back({f.SSSDiffuse, Layout::ColorAttachment, Access::Write, Load::Clear});
            opaqueUses.push_back({f.SSSControl, Layout::ColorAttachment, Access::Write, Load::Clear});
            opaqueUses.push_back({f.SSSCrisp, Layout::ColorAttachment, Access::Write, Load::Clear});
        }
        if (fs.Shadows.SampledLocalAtlas) opaqueUses.push_back({fs.Shadows.LocalShadowAtlas, Layout::ShaderResource});
        if (fs.Shadows.SampledCascadeAtlas) opaqueUses.push_back({fs.Shadows.CascadeAtlas, Layout::ShaderResource});
        if (f.UseDDGI) {
            opaqueUses.push_back({f.DDGIOutput, Layout::ShaderResource});
            opaqueUses.push_back({f.DDGIDistanceOutput, Layout::ShaderResource});
        }
        if (fs.UseDecals && fs.DecalDBufferBaseColorRes != UINT32_MAX &&
            fs.DecalDBufferNormalRes != UINT32_MAX && fs.DecalDBufferRoughMetalRes != UINT32_MAX) {
            opaqueUses.push_back({fs.DecalDBufferBaseColorRes, Layout::ShaderResource});
            opaqueUses.push_back({fs.DecalDBufferNormalRes, Layout::ShaderResource});
            opaqueUses.push_back({fs.DecalDBufferRoughMetalRes, Layout::ShaderResource});
        }
        std::vector<std::string> afterPasses;
        if (fs.UseVSM) {
            afterPasses.emplace_back("VSMMarkPages");
            if (fs.ActiveVSMManager && fs.ActiveVSMManager->IsInitialized() &&
                fs.ActiveVSMManager->GetPhysicalPagePoolTexture().IsValid()) {
                const auto vsmRes = graph.Import("VSMPhysicalPagePool", fs.ActiveVSMManager->GetPhysicalPagePoolTexture().GetNative(), true);
                opaqueUses.push_back({vsmRes, Layout::ShaderResource, Access::Read});
            }
        }
        graph.AddPass("OpaqueAndSky", std::move(opaqueUses), std::move(afterPasses));
    }

    RenderPassResult ForwardOpaquePass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->FrameState) {
            return RenderPassResult::Failed("OpaqueAndSky: missing frame binding");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Frame->FrameState;
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "OpaqueAndSky: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.OpaqueBatchesPrepared && fs.DrawListBuilder && context.View) {
            SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("OpaqueAndSky: opaque batch preparation failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }
        auto& graph = *context.Graph;
        if (!DeclareForwardSceneReads(graph, "OpaqueAndSky", fs)) {
            return RenderPassResult::Failed("OpaqueAndSky: forward resource declaration failed");
        }
        if (context.Settings->EnableSkybox && m_SkyboxPass->GetSkyboxPipeline() && fs.Lighting.Scene.Environment &&
            (!graph.DeclareRead("OpaqueAndSky", m_SkyboxPass->GetSkyboxDescriptorSet()) ||
             !graph.DeclareRead("OpaqueAndSky", m_SkyboxPass->GetSkyboxConstantBuffer().GetCBV()))) {
            return RenderPassResult::Failed("OpaqueAndSky: skybox resource declaration failed");
        }
        if (context.Settings->EnableParticles && fs.VFXPass && context.World->VFX.HasOpaqueMeshes()) {
            std::string vfxErr;
            if (!fs.VFXPass->PrepareSharedGeometryAndDraws(
                    fs, false, false, nullptr, fs.Width, fs.Height, *context.View, vfxErr)) {
                return RenderPassResult::Failed(vfxErr.empty()
                    ? "OpaqueAndSky: opaque mesh VFX prepare failed"
                    : vfxErr);
            }
            if (!fs.VFXPass->DeclareOpaqueMeshReads(graph, "OpaqueAndSky", fs, true, false)) {
                return RenderPassResult::Failed("OpaqueAndSky: opaque mesh VFX read declaration failed");
            }
        }
        return {};
    }

    RenderPassResult ForwardOpaquePass::Record(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("OpaqueAndSky: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        auto& fs = *f.FrameState;
        auto& commands = *context.Commands;

        if (!m_Recorder.BeginPass("OpaqueAndSky")) {
            return RenderPassResult::Failed("OpaqueAndSky: begin pass failed");
        }

        const auto viewTargets = fs.ViewTargets;
        nri::AttachmentDesc colorAttachment{};
        colorAttachment.descriptor = f.SceneTargetRTV;
        colorAttachment.loadOp = f.PreserveColor ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        colorAttachment.clearValue.color.f = {
            context.Settings->ClearColor.r,
            context.Settings->ClearColor.g,
            context.Settings->ClearColor.b,
            context.Settings->ClearColor.a};

        const bool preDepthRan = f.Stage1PreOpaqueRan || f.ForwardDepthPrepassRan;
        nri::AttachmentDesc depthAttachment{};
        if (f.SceneDepthDSV) {
            depthAttachment.descriptor = f.SceneDepthDSV;
            depthAttachment.loadOp = (f.PreserveDepth || preDepthRan) ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
            depthAttachment.storeOp = nri::StoreOp::STORE;
            depthAttachment.clearValue.depthStencil.depth = 1.0f;
            depthAttachment.clearValue.depthStencil.stencil = 0;
        }

        nri::RenderingDesc opaqueRendering{};
        nri::AttachmentDesc opaqueAttachments[6]{colorAttachment};
        const bool reflectionMRT = f.UseSSR || f.UsePlanarResolve;
        const bool sssMRT = f.UseSSS;
        uint32_t attCount = 1;
        if (reflectionMRT) {
            opaqueAttachments[attCount].descriptor = viewTargets->Get(RHIViewTarget::ReflectionEnvironment)->GetRTV();
            opaqueAttachments[attCount].loadOp = nri::LoadOp::CLEAR;
            opaqueAttachments[attCount].storeOp = nri::StoreOp::STORE;
            opaqueAttachments[attCount].clearValue.color.f = {0.0f, 0.0f, 0.0f, -1.0f};
            ++attCount;
            opaqueAttachments[attCount].descriptor = viewTargets->Get(RHIViewTarget::ReflectionResponse)->GetRTV();
            opaqueAttachments[attCount].loadOp = nri::LoadOp::CLEAR;
            opaqueAttachments[attCount].storeOp = nri::StoreOp::STORE;
            opaqueAttachments[attCount].clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            ++attCount;
        }
        if (sssMRT) {
            for (const auto* target : {viewTargets->GetSubsurfaceDiffuse(),
                                       viewTargets->GetSubsurfaceControl(),
                                       viewTargets->GetSubsurfaceCrisp()}) {
                auto& att = opaqueAttachments[attCount++];
                att.descriptor = target->GetRTV();
                att.loadOp = nri::LoadOp::CLEAR;
                att.storeOp = nri::StoreOp::STORE;
                att.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
            }
        }
        opaqueRendering.colors = opaqueAttachments;
        opaqueRendering.colorNum = attCount;
        if (f.SceneDepthDSV) {
            opaqueRendering.depth = depthAttachment;
        }

        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, f.Width, f.Height}
            : f.ViewportPixelRect;
        const nri::Rect scissorRect{
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)
        };

        m_Recorder.BeginRendering(opaqueRendering);
        if (!preDepthRan && f.ClearDepthSubRect && f.SceneDepthDSV) {
            nri::ClearAttachmentDesc clearDepth{};
            clearDepth.planes = nri::PlaneBits::DEPTH;
            clearDepth.value.depthStencil.depth = 1.0f;
            clearDepth.value.depthStencil.stencil = 0;
            commands.ClearAttachments(&clearDepth, 1, &scissorRect, 1);
        }
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        commands.SetScissor(scissorRect);
        if (!reflectionMRT && !sssMRT && !preDepthRan) commands.SetPipeline(f.ActivePipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);

        auto& activeSlot = m_Slots[m_ActiveSlot];
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());

        if (activeSlot.DescriptorPool.IsValid()) {
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            if (activeSlot.DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("OpaqueAndSky: default descriptor set bind failed");
            }
        }

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;

        std::string indirectErr;
        if (!BindCameraIndirectAndDraw(commands, m_Recorder, fs, false, false, drawRef, entityRef, byteRef, indirectErr)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: " + indirectErr);
        }

        const ForwardDrawBindState drawBindState{
            &m_PipelineLayout,
            &activeSlot.DescriptorPool,
            activeSlot.SceneConstantBuffer.GetCBV(),
            activeSlot.LightBuffer.GetCBV(),
            m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Environment->GetReflectionProbeBuffer().GetCBV(),
            m_DisabledFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_DefaultInstanceBuffer.GetCBV(),
            activeSlot.ForwardOcclusionDescriptorSet,
            activeSlot.ForwardFogFallbackDescriptorSet,
            fs.Skinning.ForwardSkinningSet,
            fs.Skinning.DrawConstantsCBV,
            fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet,
            (fs.UseVSM && fs.ActiveVSMManager) ? activeSlot.VSMDescriptorSet : activeSlot.VSMFallbackDescriptorSet};

        if (!m_DrawListBuilder->RenderOpaqueBatches(commands, fs.DrawList, drawBindState, m_Recorder,
                                                    drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: opaque draw recording failed");
        }

        if (context.Settings->EnableParticles && fs.VFXPass && fs.VFXPass->HasOpaqueMeshDraws()) {
            if (!fs.VFXPass->RecordOpaqueMeshDraws(
                    commands, m_Recorder, fs,
                    f.SceneTargetFormat, f.DepthFormat, f.SampleCount,
                    reflectionMRT, sssMRT, fs.ReverseWinding, drawRef, f.Stage1PreOpaqueRan)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("OpaqueAndSky: opaque mesh VFX recording failed");
            }
        }

        const bool linearHdrOutput = context.Settings->EnableToneMapping || fs.CaptureLinearHdr;
        if (!m_SkyboxPass->RecordSkybox(
                commands, activeSlot.DescriptorPool, m_Recorder,
                *context.World, *context.Camera, *context.Settings,
                fs.Lighting.Scene, *m_Environment, fs.SceneConstants.CameraPosition,
                fs.JitterX, fs.JitterY, linearHdrOutput, reflectionMRT, sssMRT,
                f.SceneTargetFormat, f.DepthFormat, f.SampleCount, drawRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: skybox recording failed");
        }

        m_Recorder.EndRendering();
        return {};
    }

    void ForwardOpaquePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
        m_InFrame = false;
    }
}
