#include "VSMShadowRaster.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace Kite::Passes {

    namespace {

        struct alignas(16) VSMSWRasterPushConstants {
            uint32_t PoolDim = kVSMPhysicalPoolDim;
            uint32_t PageSizeTexels = kVSMPageSizeTexels;
            uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
            uint32_t MaxSWBins = kVSMMaxTileBins;
        };
        static_assert(sizeof(VSMSWRasterPushConstants) == 16u, "VSMSWRasterPushConstants must be 16 bytes");

    } // namespace

    VSMShadowRaster::VSMShadowRaster()
        : m_StagePass(*this) {}

    bool VSMShadowRaster::Init(RHI::RHIDevice& device) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        const auto policy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        if (!device.CanCreateResources() || !policy.Supports(BackendFeature::VirtualShadowMaps)) {
            m_Diagnostic = "VSMShadowRaster: R32_UINT storage atomics unavailable; bypassed.";
            m_RasterReady = false;
            m_Initialized = true;
            return true;
        }

        if (!m_FallbackSpace8Buffer.Init(RHI::RHIBufferDesc::Structured(
                1u, 256u, false, RHI::RHIMemoryLocation::Device, "VSMSWRasterFallbackS8"))) {
            Shutdown();
            return false;
        }
        if (!CreateSWPipeline(device) || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_RasterReady = true;
        m_Initialized = true;
        m_Diagnostic.clear();
        return true;
    }

    void VSMShadowRaster::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.Pool.Shutdown();
            slot.SWSpace2Set = nullptr;
            slot.SWSpace8Set = nullptr;
            slot.Completion = {};
            slot.InFlight = false;
        }
        m_FallbackSpace8Buffer.Shutdown();
        m_RasterSWPSO = nullptr;
        m_SWLayout.Shutdown();
        m_RasterSWCS = {};
        m_Frame.reset();
        m_ActiveSlot = 0u;
        m_RecordedThisFrame = false;
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_RasterReady = false;
        m_Initialized = false;
    }

    bool VSMShadowRaster::ReloadShaders(RHI::RHIDevice& device) {
        Shutdown();
        return Init(device);
    }

    bool VSMShadowRaster::CreateSWPipeline(RHI::RHIDevice& device) {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootConstantDesc rootConst{ 0u, sizeof(VSMSWRasterPushConstants), cs };

        std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
        s2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
        s2Ranges[1] = { 1u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

        nri::DescriptorRangeDesc s8Range{ 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

        std::array<nri::DescriptorSetDesc, 2> sets{};
        sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()), nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
        sets[1] = { 8u, &s8Range, 1u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootConstants = &rootConst;
        pl.rootConstantNum = 1u;
        pl.descriptorSets = sets.data();
        pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
        pl.shaderStages = cs;

        RHI::RHIAutoPipelineLayout autoCheck{};
        autoCheck.ShaderStages = cs;
        autoCheck.RootConstants.push_back(rootConst);
        for (const auto& ds : sets) {
            RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
            storage.RegisterSpace = ds.registerSpace;
            storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
            autoCheck.DescriptorSets.push_back(std::move(storage));
        }
        const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VSMShadowRasterSW);
        if (!val.Valid || !m_SWLayout.Init(pl)) {
            m_Diagnostic = std::string("VSMShadowRasterSW layout invalid: ") + val.Diagnostic;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VSMClusterRasterSW.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VSMClusterRasterSW.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        RHI::RHIShaderCompileDesc cd{};
        cd.Source = loaded.Source;
        cd.SourcePath = loaded.VirtualPath;
        cd.IncludeDirs = loaded.IncludeDirs;
        cd.EntryPoint = "CSRasterSW";
        cd.Stage = RHI::RHIShaderStage::Compute;
        cd.Format = fmt;
        cd.ShaderModel = "6_0";
        const auto res = RHI::RHIShaderCompiler::Get().Compile(cd);
        if (!res.Success) {
            m_Diagnostic = "VSMClusterRasterSW CSRasterSW compile failed: " + res.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_RasterSWCS = res.Bytecode;

        RHI::RHIComputePipelineDesc pdesc{};
        pdesc.Layout = &m_SWLayout;
        pdesc.ComputeShader = m_RasterSWCS;
        m_RasterSWPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
        if (!m_RasterSWPSO) {
            m_Diagnostic = "VSMClusterRasterSW PSO creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        return true;
    }

    bool VSMShadowRaster::InitSlots() {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& slot = m_Slots[i];
            RHI::RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = 6u;
            poolDesc.MaxStorageTextures = 4u;
            poolDesc.MaxStructuredBuffers = 12u;
            poolDesc.Flags = nri::DescriptorPoolBits::ALLOW_UPDATE_AFTER_SET;
            poolDesc.DebugName = "VSMShadowRasterPool_" + std::to_string(i);
            if (!slot.Pool.Init(poolDesc)) {
                return false;
            }
            slot.SWSpace2Set = slot.Pool.AllocateDescriptorSet(m_SWLayout, 0u);
            slot.SWSpace8Set = slot.Pool.AllocateDescriptorSet(m_SWLayout, 1u);
            if (!slot.SWSpace2Set || !slot.SWSpace8Set) {
                return false;
            }
            slot.Completion = {};
            slot.InFlight = false;
        }
        return true;
    }

    bool VSMShadowRaster::AcquireSlot(size_t& outSlot) {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_Slots[i].InFlight || !m_Slots[i].Completion || m_Device->IsCompleted(m_Slots[i].Completion)) {
                m_Slots[i].InFlight = false;
                outSlot = i;
                return true;
            }
        }
        (void)m_Device->WaitIdle();
        for (auto& s : m_Slots) s.InFlight = false;
        outSlot = 0u;
        return true;
    }

    void VSMShadowRaster::MarkSubmitted(RHI::RHICompletionToken completion) {
        if (m_RecordedThisFrame && m_ActiveSlot < m_Slots.size()) {
            m_Slots[m_ActiveSlot].Completion = completion;
            m_Slots[m_ActiveSlot].InFlight = true;
        }
        m_RecordedThisFrame = false;
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Initialized || !m_Owner->m_RasterReady ||
            !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->Manager->IsInitialized() ||
            !m_Owner->m_Frame->ClusterCull || !m_Owner->m_Frame->ClusterCull->IsComputeReady() ||
            m_Owner->m_Frame->Manager->GetDirtyTileCount() == 0u ||
            !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "VSMShadowRaster bypassed (no dirty tiles)" };
        }
        return {};
    }

    void VSMShadowRaster::ShadowRasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();

        const auto physPoolRes = graph.Import(
            "VSMPhysicalPagePool",
            mgr->GetPhysicalPagePoolTexture().GetNative(),
            mgr->IsPhysicalPoolInitializedOnGPU());
        graph.AddPass(
            GetName(),
            { { physPoolRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite } },
            { "VSMClusterCull" });

        (void)graph.DeclareBuffer(GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), cull->GetSWQueueBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetSelectedClustersBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetIndirectArgsBuffer().AcquireLease(), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);

        if (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
            f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u) {
            (void)graph.DeclareBuffer(GetName(), f.InstancesBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.GeometryArenaBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        } else {
            (void)graph.DeclareBuffer(
                GetName(), m_Owner->m_FallbackSpace8Buffer.AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }

        size_t slotIdx = 0u;
        if (m_Owner->AcquireSlot(slotIdx)) {
            m_Owner->m_ActiveSlot = slotIdx;
        }
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Prepare(const RenderPassContext&) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return RenderPassResult::Failed("VSMShadowRaster: missing frame binding");
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        const std::vector<nri::Descriptor*> poolUav = { mgr->GetPhysicalPagePoolTexture().GetUAV() };
        const std::vector<nri::Descriptor*> s2Srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            cull->GetSWQueueBuffer().GetSRV(),
            cull->GetSelectedClustersBuffer().GetSRV()
        };
        if (!poolUav[0] || !s2Srvs[0] || !s2Srvs[1] || !s2Srvs[2] ||
            !slot.Pool.UpdateTextureRange(slot.SWSpace2Set, 0u, 0u, poolUav) ||
            !slot.Pool.UpdateBufferRange(slot.SWSpace2Set, 1u, 0u, s2Srvs)) {
            return RenderPassResult::Failed("VSMShadowRaster: failed updating space2 descriptor set");
        }

        const bool useLiveGeo = f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
                                f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u;
        const std::vector<nri::Descriptor*> s8Srvs = {
            useLiveGeo ? f.InstancesBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            useLiveGeo ? f.GeometryArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV()
        };
        if (!s8Srvs[0] || !s8Srvs[1] ||
            !slot.Pool.UpdateBufferRange(slot.SWSpace8Set, 0u, 0u, s8Srvs)) {
            return RenderPassResult::Failed("VSMShadowRaster: failed updating space8 descriptor set");
        }
        return {};
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return RenderPassResult::Failed("VSMShadowRaster: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VSMShadowRaster: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        slot.InFlight = true;
        slot.Completion = {};
        m_Owner->m_RecordedThisFrame = true;

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(mgr->GetPhysicalPagePoolTexture().AcquireLease());
        cmd.KeepAlive(mgrSlot.ViewDescUploadBuffer.AcquireLease());
        cmd.KeepAlive(cull->GetSWQueueBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetSelectedClustersBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetIndirectArgsBuffer().AcquireLease());
        if (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
            f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u) {
            cmd.KeepAlive(f.InstancesBuffer->AcquireLease());
            cmd.KeepAlive(f.GeometryArenaBuffer->AcquireLease());
        } else {
            cmd.KeepAlive(m_Owner->m_FallbackSpace8Buffer.AcquireLease());
        }

        if (f.InstanceCount > 0u && !mgr->GetViews().empty()) {
            const auto& cfg = mgr->GetPoolConfig();
            const VSMSWRasterPushConstants pc{ cfg.PoolDim, cfg.PageSizeTexels, cfg.TilesPerAxis, kVSMMaxTileBins };

            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_SWLayout);
            slot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.SWSpace2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.SWSpace8Set, nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_RasterSWPSO);
            cmd.SetRootConstants(0u, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
            cmd.DispatchIndirect(cull->GetIndirectArgsBuffer(), 8ull * sizeof(uint32_t));

            if (f.DispatchCount) {
                *f.DispatchCount += 1u;
            }
        }

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VSMShadowRaster: command recording failed: " + context.Graph->GetError());
        }
        return {};
    }

    void VSMShadowRaster::ShadowRasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
