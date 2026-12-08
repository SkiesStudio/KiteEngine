#include "PhysicalAtmospherePass.hpp"
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>

namespace Kite::Passes {
    using namespace Kite::RHI;

    RenderPassResult PhysicalAtmospherePass::Configure(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return { RenderPassStatus::Disabled, "PhysicalAtmospherePass: disabled" };
        }
        if (!IsInitialized()) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: GPU resources not initialized");
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: compute/storage capability unavailable");
        }
        return {};
    }

    void PhysicalAtmospherePass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        const auto& b = *m_Frame;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Queue = RenderGraph::PassQueue;

        if (m_RunStaticThisFrame) {
            graph.AddPass("AtmoTransmittance", Queue::AsyncCompute, {
                { b.TransmittanceRes, Layout::ShaderResourceStorage, Access::Write }
            });
            graph.AddPass("AtmoMultiScattering", Queue::AsyncCompute, {
                { b.TransmittanceRes, Layout::ShaderResource },
                { b.MultiScatteringRes, Layout::ShaderResourceStorage, Access::Write }
            });
        }
        graph.AddPass("AtmoSkyView", Queue::AsyncCompute, {
            { b.TransmittanceRes, Layout::ShaderResource },
            { b.MultiScatteringRes, Layout::ShaderResource },
            { b.SkyViewRes, Layout::ShaderResourceStorage, Access::Write }
        });
        if (b.RunAerialPerspective && b.AerialPerspectiveRes != UINT32_MAX) {
            std::vector<RenderGraph::Use> aerialUses = {
                { b.TransmittanceRes, Layout::ShaderResource },
                { b.MultiScatteringRes, Layout::ShaderResource },
                { b.AerialPerspectiveRes, Layout::ShaderResourceStorage, Access::Write }
            };
            if (b.AerialTransmittanceRes != UINT32_MAX) {
                aerialUses.push_back({ b.AerialTransmittanceRes, Layout::ShaderResourceStorage, Access::Write });
            }
            graph.AddPass("AtmoAerialPerspective", Queue::AsyncCompute, std::move(aerialUses));
        }
        if (b.RunDynamicIBLCapture && b.DynamicSkyCubeRes != UINT32_MAX) {
            graph.AddPass("AtmoDynamicSkyCapture", Queue::AsyncCompute, {
                { b.TransmittanceRes, Layout::ShaderResource },
                { b.SkyViewRes, Layout::ShaderResource },
                { b.DynamicSkyCubeRes, Layout::ShaderResourceStorage, Access::Write }
            });
        }
        if (b.RunDynamicIBLConvolve && b.DynamicSkyCubeRes != UINT32_MAX &&
            b.DynamicIBLIrradRes != UINT32_MAX && b.DynamicIBLPrefilterRes != UINT32_MAX) {
            graph.AddPass("AtmoDynamicSkyIBL", Queue::AsyncCompute, {
                { b.DynamicSkyCubeRes, Layout::ShaderResource },
                { b.DynamicIBLIrradRes, Layout::ShaderResourceStorage, Access::Write },
                { b.DynamicIBLPrefilterRes, Layout::ShaderResourceStorage, Access::Write }
            });
        }
    }

    RenderPassResult PhysicalAtmospherePass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!EnsureDescriptorSets()) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: descriptor ring exhausted");
        }
        if (m_RunStaticThisFrame) {
            if (!m_Recorder.PrepareUniform("AtmoTransmittance", sizeof(RHIPhysicalAtmosphereConstants)) ||
                !m_Recorder.PrepareUniform("AtmoMultiScattering", sizeof(RHIPhysicalAtmosphereConstants))) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: static pass uniform allocation failed");
            }
            if (context.Graph) {
                if (!context.Graph->DeclareRead("AtmoTransmittance", m_FallbackWhite2D.GetSRV()) ||
                    !context.Graph->DeclareRead("AtmoMultiScattering", m_FallbackWhite2D.GetSRV())) {
                    return RenderPassResult::Failed("PhysicalAtmospherePass: static fallback SRV declaration failed");
                }
            }
        }
        if (!m_Recorder.PrepareUniform("AtmoSkyView", sizeof(RHIPhysicalAtmosphereConstants))) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: sky-view uniform allocation failed");
        }
        if (m_Frame->RunAerialPerspective && m_Frame->AerialPerspectiveRes != UINT32_MAX &&
            !m_Recorder.PrepareUniform("AtmoAerialPerspective", sizeof(RHIPhysicalAtmosphereConstants))) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: aerial perspective uniform allocation failed");
        }
        if (m_Frame->RunDynamicIBLCapture && m_Frame->DynamicSkyCubeRes != UINT32_MAX) {
            if (!m_Recorder.PrepareUniform("AtmoDynamicSkyCapture", sizeof(RHIPhysicalAtmosphereConstants))) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: dynamic sky IBL capture uniform failed");
            }
            if (context.Graph && RHIMaterial::GetDefaultIrradianceCubemap()) {
                if (!context.Graph->DeclareRead("AtmoDynamicSkyCapture",
                                                RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV())) {
                    return RenderPassResult::Failed("PhysicalAtmospherePass: capture fallback cube declaration failed");
                }
            }
        }
        if (m_Frame->RunDynamicIBLConvolve && m_Frame->DynamicSkyCubeRes != UINT32_MAX &&
            m_Frame->DynamicIBLIrradRes != UINT32_MAX && m_Frame->DynamicIBLPrefilterRes != UINT32_MAX) {
            if (!m_Recorder.PrepareUniform("AtmoDynamicSkyIBL", sizeof(RHIPhysicalAtmosphereConstants))) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: dynamic sky IBL uniform failed");
            }
            if (context.Graph && !context.Graph->DeclareRead("AtmoDynamicSkyIBL", m_FallbackWhite2D.GetSRV())) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: dynamic sky IBL fallback declaration failed");
            }
        }
        return {};
    }

    RenderPassResult PhysicalAtmospherePass::Record(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Commands) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!EnsureDescriptorSets()) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: missing descriptor slot");
        }
        auto* poolPtr = m_DescriptorRing.GetActivePool();
        auto& sets = m_DescriptorRing.GetActiveSets();
        if (!poolPtr || sets.size() < 17u) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: invalid descriptor slot sets");
        }
        auto& pool = *poolPtr;
        const auto constants = BuildConstants(*m_Frame);

        auto recordDispatch = [&](const char* passName,
                                  const RHIPipelineLayout& layout,
                                  nri::Pipeline* pipeline,
                                  size_t setPairIndex,
                                  nri::Descriptor* srv0,
                                  nri::Descriptor* srv1,
                                  nri::Descriptor* uav0,
                                  nri::Descriptor* uav1,
                                  uint32_t gx, uint32_t gy, uint32_t gz) -> bool {
            nri::DescriptorSet* texSet = sets[setPairIndex * 2u + 0u];
            nri::DescriptorSet* uavSet = sets[setPairIndex * 2u + 1u];
            if (!texSet || !uavSet || !uav0 || !pipeline) return false;
            if (!m_Recorder.BeginPass(passName) ||
                !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTextureRange(texSet, 0u, 0u, { srv0, srv1 }) ||
                !pool.UpdateStorageTexture(uavSet, 0u, 0u, uav0)) {
                return false;
            }
            if (uav1 && !pool.UpdateStorageTexture(uavSet, 0u, 1u, uav1)) {
                return false;
            }
            auto& cmd = m_Recorder.Commands();
            cmd.SetPipeline(pipeline);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, layout);
            cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool.Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, texSet, nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            cmd.Dispatch(gx, gy, gz);
            if (m_Frame->DispatchCount) {
                ++(*m_Frame->DispatchCount);
            }
            return cmd.IsRecording();
        };

        if (m_RunStaticThisFrame) {
            if (!recordDispatch("AtmoTransmittance", m_PipelineLayout, m_TransmittancePipeline, 0u,
                                m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV(),
                                m_TransmittanceLUT.GetUAV(), nullptr,
                                (kAtmoTransmittanceWidth + 7u) / 8u, (kAtmoTransmittanceHeight + 7u) / 8u, 1u)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoTransmittance failed");
            }
            if (!recordDispatch("AtmoMultiScattering", m_PipelineLayout, m_MultiScatteringPipeline, 1u,
                                m_TransmittanceLUT.GetSRV(), m_FallbackWhite2D.GetSRV(),
                                m_MultiScatteringLUT.GetUAV(), nullptr,
                                (kAtmoMultiScatterSize + 7u) / 8u, (kAtmoMultiScatterSize + 7u) / 8u, 1u)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoMultiScattering failed");
            }
            m_StaticLUTsValid = true;
            m_LastStaticHash = m_PendingStaticHash;
            m_LastDeviceEpoch = RHIDevice::Get().IsInitialized() ? RHIDevice::Get().GetEpoch() : 0ull;
        }

        RHITexture* activeSkyView = GetSkyViewLUT();
        const uint32_t skyViewW = m_UseUltraSkyView ? kAtmoSkyViewUltraWidth : kAtmoSkyViewStandardWidth;
        const uint32_t skyViewH = m_UseUltraSkyView ? kAtmoSkyViewUltraHeight : kAtmoSkyViewStandardHeight;
        if (!recordDispatch("AtmoSkyView", m_PipelineLayout, m_SkyViewPipeline, 2u,
                            m_TransmittanceLUT.GetSRV(), m_MultiScatteringLUT.GetSRV(),
                            activeSkyView->GetUAV(), nullptr,
                            (skyViewW + 7u) / 8u, (skyViewH + 7u) / 8u, 1u)) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoSkyView failed");
        }
        m_SkyViewValid = true;

        if (m_Frame->RunAerialPerspective && m_Frame->AerialPerspectiveRes != UINT32_MAX) {
            if (!recordDispatch("AtmoAerialPerspective", m_AerialPipelineLayout, m_AerialPerspectivePipeline, 3u,
                                m_TransmittanceLUT.GetSRV(), m_MultiScatteringLUT.GetSRV(),
                                m_AerialPerspectiveLUT.GetUAV(), m_AerialTransmittanceLUT.GetUAV(),
                                (kAtmoAerialSize + 3u) / 4u, (kAtmoAerialSize + 3u) / 4u, (kAtmoAerialSize + 3u) / 4u)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoAerialPerspective failed");
            }
            m_AerialValid = true;
        } else {
            m_AerialValid = false;
        }

        if (m_Frame->RunDynamicIBLCapture && m_Frame->DynamicSkyCubeRes != UINT32_MAX) {
            nri::Descriptor* defaultCubeSRV = RHIMaterial::GetDefaultIrradianceCubemap()
                ? RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV() : nullptr;
            if (!defaultCubeSRV || !m_CaptureSkyFacePipeline ||
                !m_Recorder.BeginPass("AtmoDynamicSkyCapture") ||
                !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTextureRange(sets[8], 0u, 0u,
                                         { activeSkyView->GetSRV(), m_TransmittanceLUT.GetSRV(), defaultCubeSRV }) ||
                !pool.UpdateStorageTexture(sets[9], 0u, 0u, m_DynamicSkyCube.GetUAV())) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyCapture setup failed");
            }
            auto& cmd = m_Recorder.Commands();
            cmd.SetPipeline(m_CaptureSkyFacePipeline);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_IBLPipelineLayout);
            cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool.Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, sets[8], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, sets[9], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyCapture bind failed");
            }
            const uint32_t capEnd = (std::min)(m_IBLEndStage, 6u);
            for (uint32_t stage = m_IBLStartStage; stage < capEnd; ++stage) {
                const DynamicSkyIBLPushConstants push{ kAtmoDynamicSkyCubeSize, stage, 0u, 0.0f };
                cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
                cmd.Dispatch((kAtmoDynamicSkyCubeSize + 7u) / 8u, (kAtmoDynamicSkyCubeSize + 7u) / 8u, 1u);
                if (m_Frame->DispatchCount) ++(*m_Frame->DispatchCount);
            }
            if (!cmd.IsRecording()) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyCapture recording failed");
            }
        }

        if (m_Frame->RunDynamicIBLConvolve && m_Frame->DynamicSkyCubeRes != UINT32_MAX &&
            m_Frame->DynamicIBLIrradRes != UINT32_MAX && m_Frame->DynamicIBLPrefilterRes != UINT32_MAX) {
            RHITexture* irradTex = m_DynamicIrradiance[m_IBL.WriteSlot].get();
            RHITexture* prefTex = m_DynamicPrefilter[m_IBL.WriteSlot].get();
            if (!irradTex || !prefTex || !irradTex->GetUAV() || !m_ConvolveIrradiancePipeline || !m_PrefilterSpecularPipeline ||
                !m_Recorder.BeginPass("AtmoDynamicSkyIBL") ||
                !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTextureRange(sets[10], 0u, 0u,
                                         { m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV(), m_DynamicSkyCube.GetSRV() }) ||
                !pool.UpdateStorageTexture(sets[11], 0u, 0u, irradTex->GetUAV())) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL setup failed");
            }
            for (uint32_t mip = 0u; mip < kAtmoDynamicPrefilterMips; ++mip) {
                if (!prefTex->GetMipUAV(mip) ||
                    !pool.UpdateStorageTexture(sets[12u + mip], 0u, 0u, prefTex->GetMipUAV(mip))) {
                    return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL mip UAV update failed");
                }
            }
            auto& cmd = m_Recorder.Commands();
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_IBLPipelineLayout);
            cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool.Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, sets[10], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL texture bind failed");
            }
            const uint32_t convStart = (std::max)(m_IBLStartStage, 6u);
            for (uint32_t stage = convStart; stage < m_IBLEndStage; ++stage) {
                const uint32_t face = stage - 6u;
                cmd.SetPipeline(m_ConvolveIrradiancePipeline);
                if (!m_Recorder.BindDescriptor(1u, sets[11], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL irrad bind failed");
                }
                const DynamicSkyIBLPushConstants irradPush{ kAtmoDynamicIrradSize, face, 0u, 0.0f };
                cmd.SetRootConstants(0u, &irradPush, sizeof(irradPush), nri::BindPoint::COMPUTE);
                cmd.Dispatch((kAtmoDynamicIrradSize + 7u) / 8u, (kAtmoDynamicIrradSize + 7u) / 8u, 1u);
                if (m_Frame->DispatchCount) ++(*m_Frame->DispatchCount);

                cmd.SetPipeline(m_PrefilterSpecularPipeline);
                for (uint32_t mip = 0u; mip < kAtmoDynamicPrefilterMips; ++mip) {
                    if (!m_Recorder.BindDescriptor(1u, sets[12u + mip], nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL prefilter bind failed");
                    }
                    const uint32_t mipSize = (std::max)(1u, kAtmoDynamicPrefilterSize >> mip);
                    const float roughness = static_cast<float>(mip) / static_cast<float>(kAtmoDynamicPrefilterMips - 1u);
                    const DynamicSkyIBLPushConstants prefPush{ mipSize, face, mip, roughness };
                    cmd.SetRootConstants(0u, &prefPush, sizeof(prefPush), nri::BindPoint::COMPUTE);
                    cmd.Dispatch((mipSize + 7u) / 8u, (mipSize + 7u) / 8u, 1u);
                    if (m_Frame->DispatchCount) ++(*m_Frame->DispatchCount);
                }
            }
            if (!cmd.IsRecording()) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL recording failed");
            }
        }

        if (m_Frame->RunDynamicIBLCapture || m_Frame->RunDynamicIBLConvolve) {
            m_IBL.FacesUpdatedLastFrame = (m_IBLEndStage > m_IBLStartStage) ? (m_IBLEndStage - m_IBLStartStage) : 0u;
            m_IBL.StageCursor = m_IBLEndStage;
            if (m_IBL.StageCursor >= 12u) {
                m_IBL.PublishedSlot = m_IBL.WriteSlot;
                m_IBL.HasPublished = true;
                m_IBL.LastPublishedHash = m_IBL.ActiveCycleHash;
                ++m_IBL.Generation;
                ++m_IBL.RefreshCount;
                m_IBL.CycleActive = false;
                m_IBL.StageCursor = 0u;
                m_IBL.PendingHashRestart = false;
            }
        }

        return {};
    }

    void PhysicalAtmospherePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame.reset();
    }

} // namespace Kite::Passes
