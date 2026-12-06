#include "VSMRenderPass.hpp"
#include "PassShaderUtils.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <vector>

namespace Kite::Passes {

    VSMRenderPass::VSMRenderPass()
        : m_MarkPagesStage(*this)
        , m_DirtyPyramidStage(*this) {}

    bool VSMRenderPass::Init(RHI::RHIDevice& device) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();
        if (!CreateComputePipelines(device)) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void VSMRenderPass::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.Pool.Shutdown();
            slot.Space2Set = nullptr;
            slot.ClearTilesSpace2Set = nullptr;
            slot.DirtyPyramidSpace2Set = nullptr;
            slot.Completion = {};
            slot.InFlight = false;
            slot.ResetDescriptorCache();
        }
        m_ClearRequestsPSO = nullptr;
        m_MarkPagesPSO = nullptr;
        m_ClearDirtyTilesPSO = nullptr;
        m_DirtyPyramidMip0PSO = nullptr;
        m_DirtyPyramidReducePSO = nullptr;
        m_MarkPagesLayout.Shutdown();
        m_ClearDirtyTilesLayout.Shutdown();
        m_DirtyPyramidLayout.Shutdown();
        m_ClearRequestsCS = {};
        m_MarkPagesCS = {};
        m_ClearDirtyTilesCS = {};
        m_DirtyPyramidMip0CS = {};
        m_DirtyPyramidReduceCS = {};
        m_Frame.reset();
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_Initialized = false;
        m_ComputeReady = false;
        m_ActivePassSlot = 0u;
        m_LastRecorded = false;
    }

    bool VSMRenderPass::ReloadShaders(RHI::RHIDevice& device) {
        Shutdown();
        return Init(device);
    }

    bool VSMRenderPass::CreateComputePipelines(RHI::RHIDevice& device) {
        const auto policy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        if (!device.CanCreateResources() || !policy.Supports(BackendFeature::VirtualShadowMaps)) {
            m_Diagnostic = "VSMRenderPass: R32_UINT storage atomics unavailable; VSM bypassed.";
            m_ComputeReady = false;
            return true;
        }

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        auto& compiler = RHI::RHIShaderCompiler::Get();

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VSMMarkPages.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VSMMarkPages.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        RHI::RHIShaderCompileDesc cd{};
        cd.Source = loaded.Source;
        cd.SourcePath = loaded.VirtualPath;
        cd.IncludeDirs = loaded.IncludeDirs;
        cd.Stage = RHI::RHIShaderStage::Compute;
        cd.Format = fmt;
        cd.ShaderModel = "6_0";

        cd.EntryPoint = "CSClearRequests";
        auto clearRes = compiler.Compile(cd);
        if (!clearRes.Success) {
            m_Diagnostic = "VSMMarkPages CSClearRequests compile failed: " + clearRes.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_ClearRequestsCS = std::move(clearRes.Bytecode);

        cd.EntryPoint = "CSMain";
        auto markRes = compiler.Compile(cd);
        if (!markRes.Success) {
            m_Diagnostic = "VSMMarkPages CSMain compile failed: " + markRes.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_MarkPagesCS = std::move(markRes.Bytecode);

        cd.EntryPoint = "CSClearDirtyTiles";
        cd.Macros = { { "KITE_VSM_CLEAR_TILES", "1" } };
        auto clearTilesRes = compiler.Compile(cd);
        if (!clearTilesRes.Success) {
            m_Diagnostic = "VSMMarkPages CSClearDirtyTiles compile failed: " + clearTilesRes.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_ClearDirtyTilesCS = std::move(clearTilesRes.Bytecode);

        RHI::LoadedShaderSource pyrLoaded;
        std::string pyrErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VSMDirtyPyramid.hlsl", pyrLoaded, &pyrErr)) {
            m_Diagnostic = "VSMDirtyPyramid.hlsl load failed: " + pyrErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        RHI::RHIShaderCompileDesc pcd{};
        pcd.Source = pyrLoaded.Source;
        pcd.SourcePath = pyrLoaded.VirtualPath;
        pcd.IncludeDirs = pyrLoaded.IncludeDirs;
        pcd.Stage = RHI::RHIShaderStage::Compute;
        pcd.Format = fmt;
        pcd.ShaderModel = "6_0";

        pcd.EntryPoint = "CSBuildDirtyMip0";
        auto pyr0Res = compiler.Compile(pcd);
        if (!pyr0Res.Success) {
            m_Diagnostic = "VSMDirtyPyramid CSBuildDirtyMip0 compile failed: " + pyr0Res.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_DirtyPyramidMip0CS = std::move(pyr0Res.Bytecode);

        pcd.EntryPoint = "CSReduceDirtyMip";
        auto pyrRedRes = compiler.Compile(pcd);
        if (!pyrRedRes.Success) {
            m_Diagnostic = "VSMDirtyPyramid CSReduceDirtyMip compile failed: " + pyrRedRes.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_DirtyPyramidReduceCS = std::move(pyrRedRes.Bytecode);

        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

        nri::DescriptorRangeDesc s2Ranges[3]{};
        s2Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
        s2Ranges[1] = { 1u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
        s2Ranges[2] = { 2u, 2u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

        nri::DescriptorSetDesc s2Set{};
        s2Set.registerSpace = 2u;
        s2Set.ranges = s2Ranges;
        s2Set.rangeNum = 3u;
        s2Set.flags = nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET;

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &rootCB;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = &s2Set;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = cs;

        RHI::RHIAutoPipelineLayout autoCheck{};
        autoCheck.ShaderStages = cs;
        autoCheck.RootDescriptors.push_back(rootCB);
        RHI::RHIAutoPipelineLayout::DescriptorSetStorage s2Storage{};
        s2Storage.RegisterSpace = 2u;
        s2Storage.Ranges.assign(s2Ranges, s2Ranges + 3u);
        autoCheck.DescriptorSets.push_back(std::move(s2Storage));

        const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VSMMarkPagesCompute);
        if (!val.Valid || !m_MarkPagesLayout.Init(pl)) {
            m_Diagnostic = std::string("VSMMarkPages layout invalid: ") + val.Diagnostic;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        // Dirty tile clear pipeline layout: 16-byte push constant + space2 { t0 DirtyTileList, u1 PhysicalPagePool }
        nri::RootConstantDesc clearTilesRC{ 0u, 16u, cs };
        nri::DescriptorRangeDesc clearTilesRanges[2]{};
        clearTilesRanges[0] = { 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
        clearTilesRanges[1] = { 1u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

        nri::DescriptorSetDesc clearTilesSet{};
        clearTilesSet.registerSpace = 2u;
        clearTilesSet.ranges = clearTilesRanges;
        clearTilesSet.rangeNum = 2u;
        clearTilesSet.flags = nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET;

        nri::PipelineLayoutDesc clearTilesPL{};
        clearTilesPL.rootRegisterSpace = 0u;
        clearTilesPL.rootConstants = &clearTilesRC;
        clearTilesPL.rootConstantNum = 1u;
        clearTilesPL.descriptorSets = &clearTilesSet;
        clearTilesPL.descriptorSetNum = 1u;
        clearTilesPL.shaderStages = cs;

        RHI::RHIAutoPipelineLayout clearAutoCheck{};
        clearAutoCheck.ShaderStages = cs;
        clearAutoCheck.RootConstants.push_back(clearTilesRC);
        RHI::RHIAutoPipelineLayout::DescriptorSetStorage ctStorage{};
        ctStorage.RegisterSpace = 2u;
        ctStorage.Ranges.assign(clearTilesRanges, clearTilesRanges + 2u);
        clearAutoCheck.DescriptorSets.push_back(std::move(ctStorage));

        const auto clearVal = ValidateM23PipelineRootSignature(clearAutoCheck, M23PipelineFamily::VSMMarkPagesCompute);
        if (!clearVal.Valid || !m_ClearDirtyTilesLayout.Init(clearTilesPL)) {
            m_Diagnostic = std::string("VSMClearDirtyTiles layout invalid: ") + clearVal.Diagnostic;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        // Dirty pyramid pipeline layout: 16-byte push constant + space2 { t0 Views, t1 PageTable, u2 DirtyPyramid }
        nri::RootConstantDesc pyrRC{ 0u, 16u, cs };
        nri::DescriptorRangeDesc pyrRanges[2]{};
        pyrRanges[0] = { 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
        pyrRanges[1] = { 2u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

        nri::DescriptorSetDesc pyrSet{};
        pyrSet.registerSpace = 2u;
        pyrSet.ranges = pyrRanges;
        pyrSet.rangeNum = 2u;
        pyrSet.flags = nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET;

        nri::PipelineLayoutDesc pyrPL{};
        pyrPL.rootRegisterSpace = 0u;
        pyrPL.rootConstants = &pyrRC;
        pyrPL.rootConstantNum = 1u;
        pyrPL.descriptorSets = &pyrSet;
        pyrPL.descriptorSetNum = 1u;
        pyrPL.shaderStages = cs;

        RHI::RHIAutoPipelineLayout pyrAutoCheck{};
        pyrAutoCheck.ShaderStages = cs;
        pyrAutoCheck.RootConstants.push_back(pyrRC);
        RHI::RHIAutoPipelineLayout::DescriptorSetStorage pyrStorage{};
        pyrStorage.RegisterSpace = 2u;
        pyrStorage.Ranges.assign(pyrRanges, pyrRanges + 2u);
        pyrAutoCheck.DescriptorSets.push_back(std::move(pyrStorage));

        const auto pyrVal = ValidateM23PipelineRootSignature(pyrAutoCheck, M23PipelineFamily::VSMMarkPagesCompute);
        if (!pyrVal.Valid || !m_DirtyPyramidLayout.Init(pyrPL)) {
            m_Diagnostic = std::string("VSMDirtyPyramid layout invalid: ") + pyrVal.Diagnostic;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        auto createPSO = [&](const RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& code, nri::Pipeline*& outPSO) {
            RHI::RHIComputePipelineDesc pdesc{};
            pdesc.Layout = &layout;
            pdesc.ComputeShader = code;
            outPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
            return outPSO != nullptr;
        };
        if (!createPSO(m_MarkPagesLayout, m_ClearRequestsCS, m_ClearRequestsPSO) ||
            !createPSO(m_MarkPagesLayout, m_MarkPagesCS, m_MarkPagesPSO) ||
            !createPSO(m_ClearDirtyTilesLayout, m_ClearDirtyTilesCS, m_ClearDirtyTilesPSO) ||
            !createPSO(m_DirtyPyramidLayout, m_DirtyPyramidMip0CS, m_DirtyPyramidMip0PSO) ||
            !createPSO(m_DirtyPyramidLayout, m_DirtyPyramidReduceCS, m_DirtyPyramidReducePSO)) {
            m_Diagnostic = "VSMMarkPages compute PSO creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        if (!EnsureDescriptorSlots()) {
            m_Diagnostic = "VSMMarkPages descriptor slot creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        m_ComputeReady = true;
        m_Diagnostic.clear();
        return true;
    }

    bool VSMRenderPass::EnsureDescriptorSlots() {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& slot = m_Slots[i];
            if (slot.Pool.IsValid() && slot.Space2Set != nullptr &&
                slot.ClearTilesSpace2Set != nullptr && slot.DirtyPyramidSpace2Set != nullptr) {
                continue;
            }
            RHI::RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = 6u;
            poolDesc.MaxTextures = 4u;
            poolDesc.MaxStorageTextures = 4u;
            poolDesc.MaxStructuredBuffers = 12u;
            poolDesc.MaxStorageStructuredBuffers = 8u;
            poolDesc.MaxConstantBuffers = 0u;
            poolDesc.MaxSamplers = 0u;
            poolDesc.Flags = nri::DescriptorPoolBits::ALLOW_UPDATE_AFTER_SET;
            poolDesc.DebugName = "VSMMarkPagesPool_" + std::to_string(i);
            if (!slot.Pool.Init(poolDesc)) {
                return false;
            }
            slot.Space2Set = slot.Pool.AllocateDescriptorSet(m_MarkPagesLayout, 0u);
            slot.ClearTilesSpace2Set = slot.Pool.AllocateDescriptorSet(m_ClearDirtyTilesLayout, 0u);
            slot.DirtyPyramidSpace2Set = slot.Pool.AllocateDescriptorSet(m_DirtyPyramidLayout, 0u);
            if (!slot.Space2Set || !slot.ClearTilesSpace2Set || !slot.DirtyPyramidSpace2Set) {
                return false;
            }
            slot.Completion = {};
            slot.InFlight = false;
            slot.ResetDescriptorCache();
        }
        return true;
    }

    bool VSMRenderPass::AcquirePassSlot(size_t& outSlot) {
        if (!m_Device || !EnsureDescriptorSlots()) return false;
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

    void VSMRenderPass::MarkSubmitted(RHI::RHICompletionToken completion) {
        if (m_LastRecorded && m_ActivePassSlot < m_Slots.size()) {
            m_Slots[m_ActivePassSlot].Completion = completion;
        }
        m_LastRecorded = false;
    }

    RenderPassResult VSMRenderPass::MarkPagesStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Initialized || !m_Owner->m_ComputeReady ||
            !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->Manager->IsInitialized() ||
            !m_Owner->m_Frame->SceneDepthTex || !m_Owner->m_Frame->SceneDepthTex->IsValid() ||
            m_Owner->m_Frame->SceneDepthRes == UINT32_MAX ||
            m_Owner->m_Frame->Width == 0u || m_Owner->m_Frame->Height == 0u ||
            !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "VSMMarkPages bypassed" };
        }
        return {};
    }

    void VSMRenderPass::MarkPagesStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->Manager) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto& mgrSlot = mgr->GetActiveSlot();

        std::vector<RenderGraph::Use> inputs = {
            { f.SceneDepthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read }
        };
        const bool uploadDirtyTiles = (mgr->GetDirtyTileCount() > 0u && mgr->GetPhysicalPagePoolTexture().IsValid());
        if (uploadDirtyTiles) {
            const auto physPoolRes = graph.Import(
                "VSMPhysicalPagePool",
                mgr->GetPhysicalPagePoolTexture().GetNative(),
                mgr->IsPhysicalPoolInitializedOnGPU());
            inputs.push_back({ physPoolRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write });
        }

        graph.AddPass(GetName(), inputs, f.AfterPasses);

        if (uploadDirtyTiles) {
            (void)graph.DeclareBuffer(
                GetName(), mgrSlot.DirtyTileListUploadBuffer.AcquireLease(),
                RHI::RHIAccess::CopySource, RenderGraph::Access::Read, true);
            (void)graph.DeclareBuffer(
                GetName(), mgr->GetDirtyTileListBuffer().AcquireLease(),
                RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceRead,
                RenderGraph::Access::Write, false);
        }

        (void)graph.DeclareBuffer(GetName(), mgrSlot.MarkConstantsBuffer.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        (void)graph.DeclareBuffer(GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(
            GetName(), mgr->GetPageRequestBuffer().AcquireLease(),
            RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource,
            RenderGraph::Access::ReadWrite, true);
        (void)graph.DeclareBuffer(
            GetName(), mgr->GetMarkStatsBuffer().AcquireLease(),
            RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource,
            RenderGraph::Access::ReadWrite, true);
        (void)graph.DeclareBuffer(
            GetName(), mgrSlot.PageRequestReadbackBuffer.AcquireLease(),
            RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(
            GetName(), mgrSlot.MarkStatsReadbackBuffer.AcquireLease(),
            RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false);
        if (mgr->HasPendingPageTableUpload() && !mgr->GetCPUPageTable().empty()) {
            (void)graph.DeclareBuffer(
                GetName(), mgrSlot.PageTableUploadBuffer.AcquireLease(),
                RHI::RHIAccess::CopySource, RenderGraph::Access::Read, true);
            (void)graph.DeclareBuffer(
                GetName(), mgr->GetVirtualPageTableBuffer().AcquireLease(),
                RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceRead,
                RenderGraph::Access::Write, false);
        }
    }

    RenderPassResult VSMRenderPass::MarkPagesStagePass::Prepare(const RenderPassContext&) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->Manager) {
            return RenderPassResult::Failed("VSMMarkPages: missing frame binding");
        }
        size_t passSlotIdx = 0u;
        if (!m_Owner->AcquirePassSlot(passSlotIdx)) {
            return RenderPassResult::Failed("VSMMarkPages: failed acquiring descriptor slot");
        }
        m_Owner->m_ActivePassSlot = passSlotIdx;

        auto& passSlot = m_Owner->m_Slots[passSlotIdx];
        auto* mgr = m_Owner->m_Frame->Manager;
        auto& mgrSlot = mgr->GetActiveSlot();

        const std::array<nri::Descriptor*, 1> depthSRV = { m_Owner->m_Frame->SceneDepthTex->GetSRV() };
        const std::array<nri::Descriptor*, 1> viewsSRV = { mgrSlot.ViewDescUploadBuffer.GetSRV() };
        const std::array<nri::Descriptor*, 2> uavBufs = {
            mgr->GetPageRequestBuffer().GetUAV(),
            mgr->GetMarkStatsBuffer().GetUAV()
        };
        if (!depthSRV[0] || !viewsSRV[0] || !uavBufs[0] || !uavBufs[1]) {
            return RenderPassResult::Failed("VSMMarkPages: missing descriptor handles");
        }
        if (passSlot.LastMarkDepthSRV != depthSRV[0]) {
            if (!passSlot.Pool.UpdateTextureRange(passSlot.Space2Set, 0u, 0u, depthSRV)) {
                return RenderPassResult::Failed("VSMMarkPages: failed updating depth descriptor");
            }
            passSlot.LastMarkDepthSRV = depthSRV[0];
        }
        if (passSlot.LastMarkViewsSRV != viewsSRV[0]) {
            if (!passSlot.Pool.UpdateBufferRange(passSlot.Space2Set, 1u, 0u, viewsSRV)) {
                return RenderPassResult::Failed("VSMMarkPages: failed updating views descriptor");
            }
            passSlot.LastMarkViewsSRV = viewsSRV[0];
        }
        if (passSlot.LastMarkUAVs[0] != uavBufs[0] || passSlot.LastMarkUAVs[1] != uavBufs[1]) {
            if (!passSlot.Pool.UpdateBufferRange(passSlot.Space2Set, 2u, 0u, uavBufs)) {
                return RenderPassResult::Failed("VSMMarkPages: failed updating UAV descriptors");
            }
            passSlot.LastMarkUAVs[0] = uavBufs[0];
            passSlot.LastMarkUAVs[1] = uavBufs[1];
        }
        if (mgr->GetDirtyTileCount() > 0u) {
            const std::array<nri::Descriptor*, 1> dirtyListSRV = { mgr->GetDirtyTileListBuffer().GetSRV() };
            const std::array<nri::Descriptor*, 1> poolUAV = { mgr->GetPhysicalPagePoolTexture().GetUAV() };
            if (!dirtyListSRV[0] || !poolUAV[0]) {
                return RenderPassResult::Failed("VSMMarkPages: missing dirty tile clear descriptor handles");
            }
            if (passSlot.LastClearListSRV != dirtyListSRV[0]) {
                if (!passSlot.Pool.UpdateBufferRange(passSlot.ClearTilesSpace2Set, 0u, 0u, dirtyListSRV)) {
                    return RenderPassResult::Failed("VSMMarkPages: failed updating dirty tile list descriptor");
                }
                passSlot.LastClearListSRV = dirtyListSRV[0];
            }
            if (passSlot.LastClearPoolUAV != poolUAV[0]) {
                if (!passSlot.Pool.UpdateTextureRange(passSlot.ClearTilesSpace2Set, 1u, 0u, poolUAV)) {
                    return RenderPassResult::Failed("VSMMarkPages: failed updating dirty tile pool descriptor");
                }
                passSlot.LastClearPoolUAV = poolUAV[0];
            }
        }
        return {};
    }

    RenderPassResult VSMRenderPass::MarkPagesStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Manager) {
            return RenderPassResult::Failed("VSMMarkPages: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VSMMarkPages: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& passSlot = m_Owner->m_Slots[m_Owner->m_ActivePassSlot];

        passSlot.InFlight = true;
        passSlot.Completion = {};
        m_Owner->m_LastRecorded = true;

        cmd.KeepAlive(passSlot.Pool.AcquireLease());
        cmd.KeepAlive(mgrSlot.MarkConstantsBuffer.AcquireLease());
        cmd.KeepAlive(mgrSlot.ViewDescUploadBuffer.AcquireLease());
        cmd.KeepAlive(mgrSlot.PageRequestReadbackBuffer.AcquireLease());
        cmd.KeepAlive(mgrSlot.MarkStatsReadbackBuffer.AcquireLease());
        cmd.KeepAlive(mgr->GetPageRequestBuffer().AcquireLease());
        cmd.KeepAlive(mgr->GetMarkStatsBuffer().AcquireLease());

        if (mgr->HasPendingPageTableUpload() && !mgr->GetCPUPageTable().empty()) {
            cmd.KeepAlive(mgrSlot.PageTableUploadBuffer.AcquireLease());
            cmd.KeepAlive(mgr->GetVirtualPageTableBuffer().AcquireLease());
            const RHI::RHIAccess prevAccess = mgr->HasUploadedPageTable()
                ? RHI::RHIAccess::ShaderResourceRead
                : RHI::RHIAccess::None;
            const uint64_t bytes = static_cast<uint64_t>(mgr->GetCPUPageTable().size()) * sizeof(uint32_t);
            cmd.TransitionBuffer(mgr->GetVirtualPageTableBuffer().GetNative(), prevAccess, RHI::RHIAccess::CopyDest);
            cmd.CopyBuffer(
                *mgr->GetVirtualPageTableBuffer().GetNative(), 0ull,
                *mgrSlot.PageTableUploadBuffer.GetNative(), 0ull,
                bytes);
            cmd.TransitionBuffer(
                mgr->GetVirtualPageTableBuffer().GetNative(), RHI::RHIAccess::CopyDest, RHI::RHIAccess::ShaderResourceRead);
            mgr->MarkPageTableUploaded();
            mgr->ClearPendingPageTableUpload();
        }

        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_MarkPagesLayout);
        passSlot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, passSlot.Space2Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, mgrSlot.MarkConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        const uint32_t entryCount = kVSMPageTableMaxEntries;
        const uint32_t clearGroups = std::max(1u, (entryCount + 63u) / 64u);
        cmd.SetPipeline(m_Owner->m_ClearRequestsPSO);
        cmd.Dispatch(clearGroups, 1u, 1u);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddBuffer(
            mgr->GetPageRequestBuffer().GetNative(),
            RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        uavBarrier.AddBuffer(
            mgr->GetMarkStatsBuffer().GetNative(),
            RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        cmd.PipelineBarrier(uavBarrier);

        if (!mgr->GetViews().empty()) {
            cmd.SetPipeline(m_Owner->m_MarkPagesPSO);
            cmd.Dispatch((f.Width + 7u) / 8u, (f.Height + 7u) / 8u, 1u);
        }

        const uint64_t reqBytes = static_cast<uint64_t>(kVSMPageTableMaxEntries) * sizeof(uint32_t);
        const uint64_t statsBytes = 4ull * sizeof(uint32_t);
        {
            RHI::RHIBarrierGroup toCopySrc;
            toCopySrc.AddBuffer(
                mgr->GetPageRequestBuffer().GetNative(),
                RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::CopySource,
                RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::Copy);
            toCopySrc.AddBuffer(
                mgr->GetMarkStatsBuffer().GetNative(),
                RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::CopySource,
                RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::Copy);
            cmd.PipelineBarrier(toCopySrc);
        }
        cmd.CopyBuffer(*mgrSlot.PageRequestReadbackBuffer.GetNative(), 0ull, *mgr->GetPageRequestBuffer().GetNative(), 0ull, reqBytes);
        cmd.CopyBuffer(*mgrSlot.MarkStatsReadbackBuffer.GetNative(), 0ull, *mgr->GetMarkStatsBuffer().GetNative(), 0ull, statsBytes);
        {
            RHI::RHIBarrierGroup toUav;
            toUav.AddBuffer(
                mgr->GetPageRequestBuffer().GetNative(),
                RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::Copy, RHI::RHIPipelineStage::ComputeShader);
            toUav.AddBuffer(
                mgr->GetMarkStatsBuffer().GetNative(),
                RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::Copy, RHI::RHIPipelineStage::ComputeShader);
            cmd.PipelineBarrier(toUav);
        }

        const uint32_t dirtyTileCount = std::min<uint32_t>(
            mgr->GetDirtyTileCount(), kVSMMaxSupportedPhysicalPages);
        if (dirtyTileCount > 0u) {
            cmd.KeepAlive(mgrSlot.DirtyTileListUploadBuffer.AcquireLease());
            cmd.KeepAlive(mgr->GetDirtyTileListBuffer().AcquireLease());
            cmd.KeepAlive(mgr->GetPhysicalPagePoolTexture().AcquireLease());

            const RHI::RHIAccess prevTileAccess = mgr->HasUploadedDirtyTileList()
                ? RHI::RHIAccess::ShaderResourceRead
                : RHI::RHIAccess::None;
            const uint64_t listBytes = static_cast<uint64_t>(dirtyTileCount) * sizeof(uint32_t);
            cmd.TransitionBuffer(mgr->GetDirtyTileListBuffer().GetNative(), prevTileAccess, RHI::RHIAccess::CopyDest);
            cmd.CopyBuffer(
                *mgr->GetDirtyTileListBuffer().GetNative(), 0ull,
                *mgrSlot.DirtyTileListUploadBuffer.GetNative(), 0ull,
                listBytes);
            cmd.TransitionBuffer(
                mgr->GetDirtyTileListBuffer().GetNative(), RHI::RHIAccess::CopyDest, RHI::RHIAccess::ShaderResourceRead);
            mgr->MarkDirtyTileListUploaded();

            const auto& poolCfg = mgr->GetPoolConfig();
            const uint32_t clearConsts[4] = {
                dirtyTileCount,
                poolCfg.TilesPerAxis,
                poolCfg.PageSizeTexels,
                kVSMStandardZClearUInt
            };
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_ClearDirtyTilesLayout);
            passSlot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, passSlot.ClearTilesSpace2Set, nri::BindPoint::COMPUTE);
            cmd.SetRootConstants(0u, clearConsts, sizeof(clearConsts), nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_ClearDirtyTilesPSO);
            const uint32_t tileGroupsXY = std::max(1u, (poolCfg.PageSizeTexels + 7u) / 8u);
            cmd.Dispatch(tileGroupsXY, tileGroupsXY, dirtyTileCount);

            mgr->MarkPhysicalPoolInitializedOnGPU();
            if (f.DispatchCount) {
                *f.DispatchCount += 1u;
            }
        }

        if (f.DispatchCount) {
            *f.DispatchCount += mgr->GetViews().empty() ? 1u : 2u;
        }
        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VSMMarkPages: command recording failed: " + context.Graph->GetError());
        }
        return {};
    }

    void VSMRenderPass::MarkPagesStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    RenderPassResult VSMRenderPass::DirtyPyramidStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Initialized || !m_Owner->m_ComputeReady ||
            !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->Manager->IsInitialized() ||
            m_Owner->m_Frame->Manager->GetDirtyTileCount() == 0u ||
            !m_Owner->m_DirtyPyramidMip0PSO || !m_Owner->m_DirtyPyramidReducePSO ||
            !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "VSMDirtyPyramid bypassed (no dirty tiles)" };
        }
        return {};
    }

    void VSMRenderPass::DirtyPyramidStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->Manager) {
            return;
        }
        auto* mgr = m_Owner->m_Frame->Manager;
        auto& mgrSlot = mgr->GetActiveSlot();

        graph.AddPass(GetName(), std::vector<RenderGraph::Use>{}, { "VSMMarkPages" });

        (void)graph.DeclareBuffer(
            GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(
            GetName(), mgr->GetVirtualPageTableBuffer().AcquireLease(),
            RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, mgr->HasUploadedPageTable());
        (void)graph.DeclareBuffer(
            GetName(), mgr->GetDirtyPyramidBuffer().AcquireLease(),
            RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
    }

    RenderPassResult VSMRenderPass::DirtyPyramidStagePass::Prepare(const RenderPassContext&) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->Manager) {
            return RenderPassResult::Failed("VSMDirtyPyramid: missing frame binding");
        }
        if (m_Owner->m_ActivePassSlot >= m_Owner->m_Slots.size()) {
            return RenderPassResult::Failed("VSMDirtyPyramid: invalid active pass slot");
        }
        auto& passSlot = m_Owner->m_Slots[m_Owner->m_ActivePassSlot];
        auto* mgr = m_Owner->m_Frame->Manager;
        auto& mgrSlot = mgr->GetActiveSlot();

        const std::array<nri::Descriptor*, 2> srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            mgr->GetVirtualPageTableBuffer().GetSRV()
        };
        const std::array<nri::Descriptor*, 1> uavs = {
            mgr->GetDirtyPyramidBuffer().GetUAV()
        };
        if (!srvs[0] || !srvs[1] || !uavs[0]) {
            return RenderPassResult::Failed("VSMDirtyPyramid: missing descriptor handles");
        }
        if (passSlot.LastPyramidSRVs[0] != srvs[0] || passSlot.LastPyramidSRVs[1] != srvs[1]) {
            if (!passSlot.Pool.UpdateBufferRange(passSlot.DirtyPyramidSpace2Set, 0u, 0u, srvs)) {
                return RenderPassResult::Failed("VSMDirtyPyramid: failed updating SRV descriptors");
            }
            passSlot.LastPyramidSRVs[0] = srvs[0];
            passSlot.LastPyramidSRVs[1] = srvs[1];
        }
        if (passSlot.LastPyramidUAV != uavs[0]) {
            if (!passSlot.Pool.UpdateBufferRange(passSlot.DirtyPyramidSpace2Set, 1u, 0u, uavs)) {
                return RenderPassResult::Failed("VSMDirtyPyramid: failed updating UAV descriptor");
            }
            passSlot.LastPyramidUAV = uavs[0];
        }
        return {};
    }

    RenderPassResult VSMRenderPass::DirtyPyramidStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Manager) {
            return RenderPassResult::Failed("VSMDirtyPyramid: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VSMDirtyPyramid: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& passSlot = m_Owner->m_Slots[m_Owner->m_ActivePassSlot];

        cmd.KeepAlive(passSlot.Pool.AcquireLease());
        cmd.KeepAlive(mgrSlot.ViewDescUploadBuffer.AcquireLease());
        cmd.KeepAlive(mgr->GetVirtualPageTableBuffer().AcquireLease());
        cmd.KeepAlive(mgr->GetDirtyPyramidBuffer().AcquireLease());

        const uint32_t viewCount = static_cast<uint32_t>(std::min<size_t>(mgr->GetViews().size(), kVSMMaxTotalViews));
        if (viewCount > 0u) {
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_DirtyPyramidLayout);
            passSlot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(
                cmd.GetNative(), 0u, passSlot.DirtyPyramidSpace2Set, nri::BindPoint::COMPUTE);

            const uint32_t mip0Consts[4] = { viewCount, 0u, kVSMDirtyPyramidMipOffsets[0], 128u };
            cmd.SetRootConstants(0u, mip0Consts, sizeof(mip0Consts), nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_DirtyPyramidMip0PSO);
            cmd.Dispatch(16u, 16u, viewCount);

            RHI::RHIBarrierGroup uavBarrier;
            uavBarrier.AddBuffer(
                mgr->GetDirtyPyramidBuffer().GetNative(),
                RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

            cmd.SetPipeline(m_Owner->m_DirtyPyramidReducePSO);
            uint32_t dstDim = 64u;
            for (uint32_t mip = 1u; mip < kVSMDirtyPyramidMipCount; ++mip) {
                cmd.PipelineBarrier(uavBarrier);
                const uint32_t redConsts[4] = {
                    viewCount,
                    kVSMDirtyPyramidMipOffsets[mip - 1u],
                    kVSMDirtyPyramidMipOffsets[mip],
                    dstDim
                };
                cmd.SetRootConstants(0u, redConsts, sizeof(redConsts), nri::BindPoint::COMPUTE);
                const uint32_t groups = std::max(1u, (dstDim + 7u) / 8u);
                cmd.Dispatch(groups, groups, viewCount);
                dstDim = std::max(1u, dstDim >> 1u);
            }
            mgr->MarkDirtyPyramidInitializedOnGPU();
            if (f.DispatchCount) {
                *f.DispatchCount += kVSMDirtyPyramidMipCount;
            }
        }
        if (!f.ShadowRasterActive) {
            mgr->MarkDirtyPagesRasterized();
        }

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VSMDirtyPyramid: command recording failed: " + context.Graph->GetError());
        }
        return {};
    }

    void VSMRenderPass::DirtyPyramidStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
