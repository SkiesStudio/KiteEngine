#include "CaptureCoordinatorInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::Passes::CaptureCoordinatorInternal;

    bool CaptureCoordinator::EnsureCapturePrefilterSlotBuffers(size_t slotIndex) {
        if (slotIndex >= m_CapturePrefilterConstantSlots.size()) {
            m_CapturePrefilterConstantSlots.resize(slotIndex + 1u);
        }
        auto& buffers = m_CapturePrefilterConstantSlots[slotIndex];
        for (size_t i = 0; i < buffers.size(); ++i) {
            if (buffers[i].IsValid()) continue;
            if (!buffers[i].Init(RHIBufferDesc::Constant(
                    sizeof(RHICubemapPrefilterConstants),
                    RHIMemoryLocation::HostUpload,
                    "CubemapPrefilterConstants_" + std::to_string(slotIndex) + "_" + std::to_string(i)))) {
                return false;
            }
        }
        return true;
    }

    bool CaptureCoordinator::CompileCubemapPrefilterShaders(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string source;
        if (!LoadSceneShaderSource("CubemapPrefilter.hlsl", shaderPath, source, "CaptureCoordinator")) return false;

        RHIShaderCompileDesc downDesc;
        downDesc.Source = source;
        downDesc.SourcePath = PathToUtf8(shaderPath);
        downDesc.EntryPoint = "DownsampleCubeCS";
        downDesc.Stage = RHIShaderStage::Compute;
        downDesc.HLSLVersion = "2021";
        downDesc.ShaderModel = "6_0";
        downDesc.Format = device.GetCapabilities().ActiveBackend == RHIType::Vulkan ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        downDesc.Optimization = true;
        const auto downResult = RHIShaderCompiler::Get().Compile(downDesc);
        if (!downResult.Success) return false;
        m_CaptureDownsampleComputeShader = downResult.Bytecode;

        RHIShaderCompileDesc preDesc = downDesc;
        preDesc.EntryPoint = "PrefilterCubeCS";
        const auto preResult = RHIShaderCompiler::Get().Compile(preDesc);
        if (!preResult.Success) return false;
        m_CapturePrefilterComputeShader = preResult.Bytecode;
        return true;
    }

    bool CaptureCoordinator::CompileOctahedralPrefilterShaders(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string source;
        if (!LoadSceneShaderSource("OctahedralPrefilter.hlsl", shaderPath, source, "CaptureCoordinator")) {
            return false;
        }

        RHIShaderCompileDesc preDesc;
        preDesc.Source = source;
        preDesc.SourcePath = PathToUtf8(shaderPath);
        preDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
        preDesc.EntryPoint = "PrefilterOctahedralMipCS";
        preDesc.Stage = RHIShaderStage::Compute;
        preDesc.HLSLVersion = "2021";
        preDesc.ShaderModel = "6_0";
        preDesc.Format = device.GetCapabilities().ActiveBackend == RHIType::Vulkan ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        preDesc.Optimization = true;
        const auto preResult = RHIShaderCompiler::Get().Compile(preDesc);
        if (!preResult.Success) return false;
        m_OctahedralPrefilterComputeShader = preResult.Bytecode;

        RHIShaderCompileDesc borderDesc = preDesc;
        borderDesc.EntryPoint = "FillOctahedralBorderCS";
        const auto borderResult = RHIShaderCompiler::Get().Compile(borderDesc);
        if (!borderResult.Success) {
            m_OctahedralPrefilterComputeShader = {};
            return false;
        }
        m_OctahedralBorderComputeShader = borderResult.Bytecode;
        return true;
    }

    bool CaptureCoordinator::CreateCubemapPrefilterPipelineLayout() {
        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc textureRanges[2]{};
        textureRanges[0].baseRegisterIndex = 0;
        textureRanges[0].descriptorNum = 1;
        textureRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        textureRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        textureRanges[1].baseRegisterIndex = 0;
        textureRanges[1].descriptorNum = 1;
        textureRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        textureRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        textureRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc storageRange{};
        storageRange.baseRegisterIndex = 0;
        storageRange.descriptorNum = 1;
        storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        storageRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = textureRanges;
        sets[0].rangeNum = 2;
        sets[1].registerSpace = 2;
        sets[1].ranges = &storageRange;
        sets[1].rangeNum = 1;

        nri::PipelineLayoutDesc layout{};
        layout.rootRegisterSpace = 0;
        layout.rootDescriptors = &root;
        layout.rootDescriptorNum = 1;
        layout.descriptorSets = sets;
        layout.descriptorSetNum = 2;
        layout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        return m_CapturePrefilterPipelineLayout.Init(layout);
    }

    bool CaptureCoordinator::CreateCubemapPrefilterPipelines() {
        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc downDesc;
        downDesc.Layout = &m_CapturePrefilterPipelineLayout;
        downDesc.ComputeShader = m_CaptureDownsampleComputeShader;
        m_CaptureDownsamplePipeline = cache.GetOrCreateComputePipeline(downDesc);

        RHIComputePipelineDesc preDesc;
        preDesc.Layout = &m_CapturePrefilterPipelineLayout;
        preDesc.ComputeShader = m_CapturePrefilterComputeShader;
        m_CapturePrefilterPipeline = cache.GetOrCreateComputePipeline(preDesc);
        return m_CaptureDownsamplePipeline != nullptr && m_CapturePrefilterPipeline != nullptr;
    }

    bool CaptureCoordinator::CreateOctahedralPrefilterPipelines() {
        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc preDesc;
        preDesc.Layout = &m_CapturePrefilterPipelineLayout;
        preDesc.ComputeShader = m_OctahedralPrefilterComputeShader;
        m_OctahedralPrefilterPipeline = cache.GetOrCreateComputePipeline(preDesc);

        RHIComputePipelineDesc borderDesc;
        borderDesc.Layout = &m_CapturePrefilterPipelineLayout;
        borderDesc.ComputeShader = m_OctahedralBorderComputeShader;
        m_OctahedralBorderPipeline = cache.GetOrCreateComputePipeline(borderDesc);
        return m_OctahedralPrefilterPipeline != nullptr && m_OctahedralBorderPipeline != nullptr;
    }

    bool CaptureCoordinator::RecordDownsampleCubeMips(
        RHICommandBuffer& commands,
        RenderGraph& graph,
        RHIDescriptorPool& pool,
        const std::vector<nri::DescriptorSet*>& sets,
        std::array<RHIBuffer, MaxCapturePrefilterMips * 2>& slotConstants,
        RHITexture& rawCubemap,
        uint32_t resolution,
        uint32_t mipCount,
        std::string* outDiagnostic) {
        for (uint32_t mip = 1u; mip < mipCount; ++mip) {
            const uint32_t dstSize = std::max(1u, resolution >> mip);
            nri::Descriptor* srcMipSRV = rawCubemap.GetMipSRV(mip - 1u);
            nri::Descriptor* dstMipUAV = rawCubemap.GetMipUAV(mip);
            auto* texSet = sets[static_cast<size_t>(mip) * 4u + 0u];
            auto* storageSet = sets[static_cast<size_t>(mip) * 4u + 1u];
            auto& cb = slotConstants[mip];
            if (!srcMipSRV || !dstMipUAV || !texSet || !storageSet || !cb.IsValid()) {
                if (outDiagnostic) *outDiagnostic = "missing downsample per-mip views or descriptor set";
                return false;
            }

            RHICubemapPrefilterConstants constants{};
            constants.Dims = glm::uvec4(dstSize, resolution, mip, mipCount);
            constants.Params = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
            if (!cb.UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTexture(texSet, 0, 0, srcMipSRV) ||
                !pool.UpdateStorageTexture(storageSet, 0, 0, dstMipUAV)) {
                if (outDiagnostic) *outDiagnostic = "failed to update downsample descriptor or constants";
                return false;
            }

            if (!graph.BeginPass("DownsampleCube_Mip" + std::to_string(mip), commands)) {
                if (outDiagnostic) *outDiagnostic = "downsample RDG BeginPass failed: " + graph.GetError();
                return false;
            }

            commands.KeepAlive(cb.AcquireLease());
            commands.SetPipeline(m_CaptureDownsamplePipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool.Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t groups = (dstSize + 7u) / 8u;
            commands.Dispatch(groups, groups, ReflectionCaptureContract::FaceCount);

            if (!commands.IsRecording()) {
                if (outDiagnostic) *outDiagnostic = "downsample command recording failed";
                return false;
            }
        }
        return true;
    }

    void CaptureCoordinator::PreparePrefilterTimestampSlot(size_t kindIndex) {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid()) return;
        if (slot.Pending) {
            WaitForDeviceToken(slot.PendingCompletion);
            ResolvePrefilterTimestampSlot(kindIndex);
        }
    }

    void CaptureCoordinator::RecordPrefilterTimestampStart(RHICommandBuffer& cmd, size_t kindIndex) {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device || !cmd.GetNative()) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid() || !m_Device->GetNRICore().ResetQueries || !m_Device->GetNRICore().CmdEndQuery) return;
        m_Device->GetNRICore().ResetQueries(*slot.Pool, 0u, 2u);
        m_Device->GetNRICore().CmdEndQuery(*cmd.GetNative(), *slot.Pool, 0u);
    }

    void CaptureCoordinator::RecordPrefilterTimestampEnd(RHICommandBuffer& cmd, size_t kindIndex) {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device || !cmd.GetNative()) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid() || !m_Device->GetNRICore().CmdEndQuery || !m_Device->GetNRICore().CmdCopyQueries) return;
        m_Device->GetNRICore().CmdEndQuery(*cmd.GetNative(), *slot.Pool, 1u);
        m_Device->GetNRICore().CmdCopyQueries(*cmd.GetNative(), *slot.Pool, 0u, 2u, *slot.Readback.GetNative(), 0ull);
        cmd.KeepAlive(slot.Readback.AcquireLease());
    }

    void CaptureCoordinator::MarkPrefilterTimestampSubmitted(size_t kindIndex, const RHICompletionToken& token) {
        if (kindIndex >= m_PrefilterTimestampSlots.size()) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pool || !slot.Readback.IsValid() || !token) return;
        slot.PendingCompletion = token;
        slot.Pending = true;
    }

    void CaptureCoordinator::ResolvePrefilterTimestampSlot(size_t kindIndex) const {
        if (kindIndex >= m_PrefilterTimestampSlots.size() || !m_Device) return;
        auto& slot = m_PrefilterTimestampSlots[kindIndex];
        if (!slot.Pending || !slot.Readback.IsValid()) return;
        if (m_Device->GetResources().IsInUse(slot.Readback.AcquireLease())) return;
        const uint64_t frequency = m_Device->GetCapabilities().TimestampFrequencyHz;
        if (frequency > 0u) {
            if (const void* mapped = slot.Readback.Map()) {
                uint64_t stamps[2]{};
                std::memcpy(stamps, mapped, sizeof(stamps));
                slot.Readback.Unmap();
                if (stamps[1] >= stamps[0]) {
                    m_LastPrefilterGpuMs[kindIndex] =
                        (static_cast<double>(stamps[1] - stamps[0]) * 1000.0) / static_cast<double>(frequency);
                }
            }
        }
        slot.Pending = false;
        slot.PendingCompletion = {};
    }

    bool CaptureCoordinator::PrefilterCapturedCubemap(
        RHITexture& rawCubemap,
        RHITexture& prefilteredCubemap,
        uint32_t resolution,
        uint32_t mipCount,
        std::string* outDiagnostic) {
        static_assert(MaxCapturePrefilterMips == ReflectionCaptureContract::MaxPrefilterMipCount,
            "MaxCapturePrefilterMips must match ReflectionCaptureContract::MaxPrefilterMipCount");
        if (outDiagnostic) outDiagnostic->clear();
        if (!m_Device || !m_Device->CanSubmit() ||
            !rawCubemap.IsValid() || !prefilteredCubemap.IsValid() ||
            !m_CaptureDownsamplePipeline || !m_CapturePrefilterPipeline ||
            !m_CapturePrefilterSampler.IsValid() ||
            mipCount == 0 || mipCount > ReflectionCaptureContract::MaxPrefilterMipCount ||
            rawCubemap.GetMipCount() < mipCount || prefilteredCubemap.GetMipCount() < mipCount) {
            if (outDiagnostic) *outDiagnostic = "prefilter pipeline or target cubemap prerequisites invalid";
            return false;
        }

        if (!m_CapturePrefilterRing.EnsureIdleSlot(false)) {
            if (outDiagnostic) *outDiagnostic = "failed to acquire idle capture prefilter descriptor slot";
            return false;
        }
        PreparePrefilterTimestampSlot(0u);
        const size_t prefilterSlotIdx = m_CapturePrefilterRing.GetActiveSlotIndex();
        if (!EnsureCapturePrefilterSlotBuffers(prefilterSlotIdx)) {
            if (outDiagnostic) *outDiagnostic = "failed to allocate capture prefilter constant buffers";
            return false;
        }
        auto& slotConstants = m_CapturePrefilterConstantSlots[prefilterSlotIdx];
        auto* prefilterPool = m_CapturePrefilterRing.GetActivePool();
        auto& prefilterSets = m_CapturePrefilterRing.GetActiveSets();
        if (!prefilterPool || prefilterSets.size() < ReflectionCaptureContract::MaxPrefilterMipCount * 4u) {
            if (outDiagnostic) *outDiagnostic = "prefilter descriptor ring slot unavailable";
            return false;
        }

        RenderGraph graph;
        const auto rawRes = graph.Import("RawCaptureCube", rawCubemap.GetNative(), true);
        const auto preRes = graph.Import("PrefilteredCube", prefilteredCubemap.GetNative(), false);
        for (uint32_t mip = 1u; mip < mipCount; ++mip) {
            graph.AddPass("DownsampleCube_Mip" + std::to_string(mip), {
                { rawRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None, RenderGraph::Store::Preserve,
                  RHISubresourceRange::Mip(static_cast<uint16_t>(mip - 1u), 0u, ReflectionCaptureContract::FaceCount, nri::PlaneBits::COLOR) },
                { rawRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve,
                  RHISubresourceRange::Mip(static_cast<uint16_t>(mip), 0u, ReflectionCaptureContract::FaceCount, nri::PlaneBits::COLOR) }
            });
        }
        graph.AddPass("PrefilterCubemap", {
            { rawRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { preRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHISubresourceRange::MipRange(0u, static_cast<uint16_t>(mipCount), 0u, ReflectionCaptureContract::FaceCount, nri::PlaneBits::COLOR) }
        });
        graph.AddPass("FinalizePrefilteredCubemap", {
            { preRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHISubresourceRange::MipRange(0u, static_cast<uint16_t>(mipCount), 0u, ReflectionCaptureContract::FaceCount, nri::PlaneBits::COLOR) }
        });
        if (!graph.Compile(true, false)) {
            if (outDiagnostic) *outDiagnostic = "cubemap prefilter RDG compile failed: " + graph.GetError();
            return false;
        }

        RHICommandBuffer commands;
        if (!commands.Init(m_Device->GetGraphicsQueue()) || !commands.Begin()) {
            if (outDiagnostic) *outDiagnostic = "failed to begin cubemap prefilter command buffer";
            return false;
        }
        RecordPrefilterTimestampStart(commands, 0u);

        commands.KeepAlive(rawCubemap.AcquireLease());
        commands.KeepAlive(prefilteredCubemap.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterPipelineLayout.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterSampler.AcquireLease());
        commands.KeepAlive(prefilterPool->AcquireLease());

        if (!RecordDownsampleCubeMips(commands, graph, *prefilterPool, prefilterSets, slotConstants,
                                      rawCubemap, resolution, mipCount, outDiagnostic)) {
            graph.EndRecording();
            return false;
        }

        if (!graph.BeginPass("PrefilterCubemap", commands)) {
            if (outDiagnostic) *outDiagnostic = "prefilter RDG BeginPass failed: " + graph.GetError();
            graph.EndRecording();
            return false;
        }

        nri::Descriptor* rawCubeSRV = rawCubemap.GetSRV();
        if (!rawCubeSRV) {
            if (outDiagnostic) *outDiagnostic = "source cubemap SRV missing";
            graph.EndRecording();
            return false;
        }
        for (uint32_t mip = 0u; mip < mipCount; ++mip) {
            const uint32_t dstSize = std::max(1u, resolution >> mip);
            const float roughness = ReflectionCaptureContract::ComputePrefilterRoughness(mip, mipCount);
            nri::Descriptor* dstMipUAV = prefilteredCubemap.GetMipUAV(mip);
            auto* texSet = prefilterSets[static_cast<size_t>(mip) * 4u + 2u];
            auto* storageSet = prefilterSets[static_cast<size_t>(mip) * 4u + 3u];
            auto& cb = slotConstants[ReflectionCaptureContract::MaxPrefilterMipCount + mip];
            if (!dstMipUAV || !texSet || !storageSet || !cb.IsValid()) {
                if (outDiagnostic) *outDiagnostic = "missing prefilter per-mip UAV or descriptor set";
                graph.EndRecording();
                return false;
            }

            RHICubemapPrefilterConstants constants{};
            constants.Dims = glm::uvec4(dstSize, resolution, mip, mipCount);
            constants.Params = glm::vec4(
                roughness,
                static_cast<float>(ReflectionCaptureContract::DefaultPrefilterSampleCount),
                0.0f,
                0.0f);
            if (!cb.UpdateData(&constants, sizeof(constants)) ||
                !prefilterPool->UpdateTexture(texSet, 0, 0, rawCubeSRV) ||
                !prefilterPool->UpdateStorageTexture(storageSet, 0, 0, dstMipUAV)) {
                if (outDiagnostic) *outDiagnostic = "failed to update prefilter descriptor or constants";
                graph.EndRecording();
                return false;
            }

            commands.KeepAlive(cb.AcquireLease());
            commands.SetPipeline(m_CapturePrefilterPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            prefilterPool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t groups = (dstSize + 7u) / 8u;
            commands.Dispatch(groups, groups, ReflectionCaptureContract::FaceCount);
            if (!commands.IsRecording()) {
                if (outDiagnostic) *outDiagnostic = "prefilter dispatch recording failed";
                graph.EndRecording();
                return false;
            }
        }

        if (!graph.BeginPass("FinalizePrefilteredCubemap", commands)) {
            if (outDiagnostic) *outDiagnostic = "finalize prefilter RDG BeginPass failed: " + graph.GetError();
            graph.EndRecording();
            return false;
        }
        graph.EndRecording();

        RecordPrefilterTimestampEnd(commands, 0u);
        if (!commands.End() || !commands.Submit()) {
            if (outDiagnostic) *outDiagnostic = "cubemap prefilter command submit failed";
            return false;
        }
        m_CaptureLastCompletion = m_Device->GetLastSubmittedToken();
        m_CapturePrefilterRing.StampActiveCompletion(m_CaptureLastCompletion);
        MarkPrefilterTimestampSubmitted(0u, m_CaptureLastCompletion);
        return static_cast<bool>(m_CaptureLastCompletion);
    }

    bool CaptureCoordinator::PrefilterCubemapToOctahedral(
        RHITexture& sourceCubemap,
        RHITexture& dstOctahedral,
        uint32_t srcResolution,
        uint32_t srcMipCount,
        uint32_t octMip0FullSize,
        uint32_t octMipCount,
        bool isAlreadyPrefiltered,
        std::string* outDiagnostic) {
        if (outDiagnostic) outDiagnostic->clear();
        if (ScopedRHIFault::Invoke("PrefilterOctahedral", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter fault injected";
            return false;
        }
        const bool isPOT = (octMip0FullSize != 0u) && ((octMip0FullSize & (octMip0FullSize - 1u)) == 0u);
        if (!m_Device || !m_Device->CanSubmit() ||
            !sourceCubemap.IsValid() || !dstOctahedral.IsValid() ||
            (!isAlreadyPrefiltered && !m_CaptureDownsamplePipeline) ||
            !m_OctahedralPrefilterPipeline || !m_OctahedralBorderPipeline ||
            !m_CapturePrefilterSampler.IsValid() ||
            !isPOT || octMip0FullSize < ReflectionCaptureContract::MinOctahedralMipSize ||
            srcMipCount == 0u || srcMipCount > ReflectionCaptureContract::MaxPrefilterMipCount ||
            octMipCount == 0u || octMipCount > ReflectionCaptureContract::MaxPrefilterMipCount ||
            sourceCubemap.GetMipCount() < srcMipCount ||
            dstOctahedral.GetMipCount() < octMipCount ||
            dstOctahedral.GetWidth() != octMip0FullSize ||
            dstOctahedral.GetHeight() != octMip0FullSize) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter pipeline or texture prerequisites invalid";
            return false;
        }

        if (!m_CapturePrefilterRing.EnsureIdleSlot(false)) {
            if (outDiagnostic) *outDiagnostic = "failed to acquire idle capture prefilter descriptor slot";
            return false;
        }
        PreparePrefilterTimestampSlot(1u);
        const size_t prefilterSlotIdx = m_CapturePrefilterRing.GetActiveSlotIndex();
        if (!EnsureCapturePrefilterSlotBuffers(prefilterSlotIdx)) {
            if (outDiagnostic) *outDiagnostic = "failed to allocate octahedral prefilter constant buffers";
            return false;
        }
        auto& slotConstants = m_CapturePrefilterConstantSlots[prefilterSlotIdx];
        auto* prefilterPool = m_CapturePrefilterRing.GetActivePool();
        auto& prefilterSets = m_CapturePrefilterRing.GetActiveSets();
        if (!prefilterPool || prefilterSets.size() < ReflectionCaptureContract::MaxPrefilterMipCount * 4u) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter descriptor ring slot unavailable";
            return false;
        }

        RenderGraph graph;
        const auto srcRes = graph.Import("SrcCaptureCube", sourceCubemap.GetNative(), true);
        const auto dstRes = graph.Import("DstOctahedral", dstOctahedral.GetNative(), false);
        if (!isAlreadyPrefiltered) {
            for (uint32_t mip = 1u; mip < srcMipCount; ++mip) {
                graph.AddPass("DownsampleCube_Mip" + std::to_string(mip), {
                    { srcRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None, RenderGraph::Store::Preserve,
                      RHISubresourceRange::Mip(static_cast<uint16_t>(mip - 1u), 0u, ReflectionCaptureContract::FaceCount, nri::PlaneBits::COLOR) },
                    { srcRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve,
                      RHISubresourceRange::Mip(static_cast<uint16_t>(mip), 0u, ReflectionCaptureContract::FaceCount, nri::PlaneBits::COLOR) }
                });
            }
        }
        for (uint32_t mip = 0u; mip < octMipCount; ++mip) {
            const auto mipRange = RHISubresourceRange::Mip(static_cast<uint16_t>(mip), 0u, 1u, nri::PlaneBits::COLOR);
            graph.AddPass("OctPrefilter_Mip" + std::to_string(mip), {
                { srcRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
                { dstRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve, mipRange }
            });
            graph.AddPass("OctBorder_Mip" + std::to_string(mip), {
                { dstRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None, RenderGraph::Store::Preserve, mipRange }
            });
        }
        graph.AddPass("FinalizeOctahedral", {
            { dstRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None, RenderGraph::Store::Preserve,
              RHISubresourceRange::MipRange(0u, static_cast<uint16_t>(octMipCount), 0u, 1u, nri::PlaneBits::COLOR) }
        });
        if (!graph.Compile(true, false)) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter RDG compile failed: " + graph.GetError();
            return false;
        }

        RHICommandBuffer commands;
        if (!commands.Init(m_Device->GetGraphicsQueue()) || !commands.Begin()) {
            if (outDiagnostic) *outDiagnostic = "failed to begin octahedral prefilter command buffer";
            return false;
        }
        RecordPrefilterTimestampStart(commands, 1u);

        commands.KeepAlive(sourceCubemap.AcquireLease());
        commands.KeepAlive(dstOctahedral.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterPipelineLayout.AcquireLease());
        commands.KeepAlive(m_CapturePrefilterSampler.AcquireLease());
        commands.KeepAlive(prefilterPool->AcquireLease());

        if (!isAlreadyPrefiltered &&
            !RecordDownsampleCubeMips(commands, graph, *prefilterPool, prefilterSets, slotConstants,
                                       sourceCubemap, srcResolution, srcMipCount, outDiagnostic)) {
            graph.EndRecording();
            return false;
        }

        nri::Descriptor* srcCubeSRV = sourceCubemap.GetSRV();
        if (!srcCubeSRV) {
            if (outDiagnostic) *outDiagnostic = "source cubemap SRV missing for octahedral prefilter";
            graph.EndRecording();
            return false;
        }

        for (uint32_t mip = 0u; mip < octMipCount; ++mip) {
            const uint32_t dstFullSize = std::max(ReflectionCaptureContract::MinOctahedralMipSize, octMip0FullSize >> mip);
            const uint32_t dstInnerSize = dstFullSize - 2u;
            const float roughness = isAlreadyPrefiltered
                ? 0.0f
                : ReflectionCaptureContract::ComputePrefilterRoughness(mip, octMipCount);
            nri::Descriptor* dstMipUAV = dstOctahedral.GetMipUAV(mip);
            auto* texSet = prefilterSets[static_cast<size_t>(mip) * 4u + 2u];
            auto* storageSet = prefilterSets[static_cast<size_t>(mip) * 4u + 3u];
            auto& cb = slotConstants[ReflectionCaptureContract::MaxPrefilterMipCount + mip];
            if (!dstMipUAV || !texSet || !storageSet || !cb.IsValid()) {
                if (outDiagnostic) *outDiagnostic = "missing octahedral per-mip UAV or descriptor set";
                graph.EndRecording();
                return false;
            }

            RHICubemapPrefilterConstants constants{};
            constants.Dims = glm::uvec4(dstFullSize, srcResolution, mip, srcMipCount);
            constants.Params = glm::vec4(
                roughness,
                static_cast<float>(ReflectionCaptureContract::DefaultPrefilterSampleCount),
                isAlreadyPrefiltered ? 1.0f : 0.0f,
                static_cast<float>(dstInnerSize));
            if (!cb.UpdateData(&constants, sizeof(constants)) ||
                !prefilterPool->UpdateTexture(texSet, 0, 0, srcCubeSRV) ||
                !prefilterPool->UpdateStorageTexture(storageSet, 0, 0, dstMipUAV)) {
                if (outDiagnostic) *outDiagnostic = "failed to update octahedral prefilter descriptors or constants";
                graph.EndRecording();
                return false;
            }

            if (!graph.BeginPass("OctPrefilter_Mip" + std::to_string(mip), commands)) {
                if (outDiagnostic) *outDiagnostic = "octahedral prefilter RDG BeginPass failed: " + graph.GetError();
                graph.EndRecording();
                return false;
            }

            commands.KeepAlive(cb.AcquireLease());
            commands.SetPipeline(m_OctahedralPrefilterPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            prefilterPool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t innerGroups = (dstInnerSize + 7u) / 8u;
            commands.Dispatch(innerGroups, innerGroups, 1u);

            // Synchronize interior writes before mirrored 1-texel border fill reads interior texels via RDG.
            if (!graph.BeginPass("OctBorder_Mip" + std::to_string(mip), commands)) {
                if (outDiagnostic) *outDiagnostic = "octahedral border RDG BeginPass failed: " + graph.GetError();
                graph.EndRecording();
                return false;
            }

            commands.SetPipeline(m_OctahedralBorderPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_CapturePrefilterPipelineLayout);
            commands.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
            prefilterPool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0, texSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1, storageSet, nri::BindPoint::COMPUTE);
            const uint32_t fullGroups = (dstFullSize + 7u) / 8u;
            commands.Dispatch(fullGroups, fullGroups, 1u);

            if (!commands.IsRecording()) {
                if (outDiagnostic) *outDiagnostic = "octahedral prefilter dispatch recording failed";
                graph.EndRecording();
                return false;
            }
        }

        if (!graph.BeginPass("FinalizeOctahedral", commands)) {
            if (outDiagnostic) *outDiagnostic = "finalize octahedral RDG BeginPass failed: " + graph.GetError();
            graph.EndRecording();
            return false;
        }
        graph.EndRecording();

        RecordPrefilterTimestampEnd(commands, 1u);
        if (!commands.End() || !commands.Submit()) {
            if (outDiagnostic) *outDiagnostic = "octahedral prefilter command submit failed";
            return false;
        }
        m_CaptureLastCompletion = m_Device->GetLastSubmittedToken();
        m_CapturePrefilterRing.StampActiveCompletion(m_CaptureLastCompletion);
        MarkPrefilterTimestampSubmitted(1u, m_CaptureLastCompletion);
        return static_cast<bool>(m_CaptureLastCompletion);
    }

    OctahedralPrefilterStats CaptureCoordinator::GetOctahedralPrefilterStats() const {
        OctahedralPrefilterStats out{};
        if (m_Device) {
            m_Device->PollCompletedSubmissions();
            ResolvePrefilterTimestampSlot(0u);
            ResolvePrefilterTimestampSlot(1u);
        }
        out.LastCubemapPrefilterMs = m_LastPrefilterGpuMs[0];
        out.LastOctahedralPrefilterMs = m_LastPrefilterGpuMs[1];
        if (!m_DynamicViewCache) {
            return out;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            (void)key;
            if (!gen || !gen->IsValidForDevice(epoch)) {
                continue;
            }
            if (gen->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral) {
                ++out.OctahedralProbeCount;
                out.TotalOctahedralBytes += gen->ResidentBytes;
                const uint64_t eqCubeBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
                    gen->Resolution, gen->MipCount, nri::Format::RGBA16_SFLOAT);
                if (eqCubeBytes > gen->ResidentBytes) {
                    out.SavedVsCubemapBytes += (eqCubeBytes - gen->ResidentBytes);
                }
            } else if (!gen->FallbackReason.empty()) {
                ++out.CubemapFallbackCount;
            }
        }
        return out;
    }

} // namespace Kite::Passes
