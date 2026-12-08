#include "FroxelFogPass.hpp"
#include "ForwardOpaquePass.hpp"
#include "SceneFrameState.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/ClusteredLightData.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <cmath>
#include <utility>
#include <vector>

namespace Kite::Passes {
    using namespace RHI;

    bool FroxelFogPass::Init(const RHIDevice& device) {
        Shutdown();
        {
            ScopedRHIOperation operation("FogShadowSampler");
            if (!m_FogShadowSampler.Init(RHISamplerDesc::ShadowPCF())) {
                KITE_CORE_WARN("FroxelFogPass: Failed to initialize Shadow PCF Sampler; froxel fog shadow injection disabled.");
            }
        }
        if (!CompileShaders(device) || !CreatePipelineLayouts() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_FogSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("FroxelFogPass: Failed to initialize Linear Clamp Sampler.");
            Shutdown();
            return false;
        }
        {
            std::vector<uint8_t> zeros(1024u, 0u);
            RHITextureDesc fallbackTexDesc{};
            fallbackTexDesc.Width = 1u;
            fallbackTexDesc.Height = 1u;
            fallbackTexDesc.Format = RHITextureFormat::R32_UINT;
            fallbackTexDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            fallbackTexDesc.DebugName = "FogFallbackVSMTex";
            if (!m_FallbackVSMCB.Init(RHIBufferDesc::Constant(sizeof(VSMReceiverConstants), RHIMemoryLocation::HostUpload, "FogFallbackVSMCB"), zeros.data()) ||
                !m_FallbackVSMBuffer.Init(RHIBufferDesc::Structured(4u, 256u, false, RHIMemoryLocation::HostUpload, "FogFallbackVSMBuf"), zeros.data()) ||
                !m_FallbackVSMTexture.Init(fallbackTexDesc)) {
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
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER };
            if (RHIDevice::Get().UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                Shutdown();
                return false;
            }
            const ClusterLightHeader disabledHdr{};
            const uint32_t zeroCell[4]{ 0u, 0u, kClusterNoOverflow, 0u };
            const uint32_t zeroIndex = 0u;
            const ClusteredLightRecord zeroLight{};
            RHITextureDesc fallbackAerialDesc{};
            fallbackAerialDesc.Width = 1u;
            fallbackAerialDesc.Height = 1u;
            fallbackAerialDesc.Depth = 1u;
            fallbackAerialDesc.Format = RHITextureFormat::RGBA16_FLOAT;
            fallbackAerialDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            fallbackAerialDesc.DebugName = "FogFallbackNeutralAerial3D";
            RHITextureDesc fallbackWhiteAerialDesc = fallbackAerialDesc;
            fallbackWhiteAerialDesc.DebugName = "FogFallbackWhite3D";
            if (!m_FallbackClusterHeader.Init(RHIBufferDesc::Structured(1u, sizeof(ClusterLightHeader), false, RHIMemoryLocation::HostUpload, "FogFallbackClusterHdr"), &disabledHdr) ||
                !m_FallbackClusterGrid.Init(RHIBufferDesc::Structured(1u, sizeof(ClusterGridCell), false, RHIMemoryLocation::HostUpload, "FogFallbackClusterGrid"), zeroCell) ||
                !m_FallbackClusterIndices.Init(RHIBufferDesc::Structured(1u, sizeof(uint32_t), false, RHIMemoryLocation::HostUpload, "FogFallbackClusterIdx"), &zeroIndex) ||
                !m_FallbackClusterLights.Init(RHIBufferDesc::Structured(1u, sizeof(ClusteredLightRecord), false, RHIMemoryLocation::HostUpload, "FogFallbackClusterLights"), &zeroLight) ||
                !m_FallbackNeutralAerial3D.Init(fallbackAerialDesc) ||
                !m_FallbackWhite3D.Init(fallbackWhiteAerialDesc)) {
                Shutdown();
                return false;
            }
            const uint16_t neutralHalf[4]{ 0u, 0u, 0u, 0x3C00u }; // (0, 0, 0, 1.0)
            const uint16_t whiteHalf[4]{ 0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u };
            auto uploadHalf3D = [](RHITexture& dstTex, const uint16_t texel[4]) {
                nri::TextureSubresourceUploadDesc subDesc{};
                subDesc.slices = texel;
                subDesc.sliceNum = 1u;
                subDesc.rowPitch = sizeof(uint16_t) * 4u;
                subDesc.slicePitch = sizeof(uint16_t) * 4u;
                nri::TextureUploadDesc upload{};
                upload.texture = dstTex.GetNative();
                upload.subresources = &subDesc;
                upload.planes = nri::PlaneBits::COLOR;
                upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
                return RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) == nri::Result::SUCCESS;
            };
            if (!uploadHalf3D(m_FallbackNeutralAerial3D, neutralHalf) ||
                !uploadHalf3D(m_FallbackWhite3D, whiteHalf)) {
                Shutdown();
                return false;
            }
        }
        m_Initialized = true;
        return true;
    }

    void FroxelFogPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_InjectPipeline = nullptr;
        m_ReprojectPipeline = nullptr;
        m_IntegratePipeline = nullptr;
        m_ApplyPipelineSDR = nullptr;
        m_ApplyPipelineHDR = nullptr;
        m_InjectPipelineLayout.Shutdown();
        m_ReprojectPipelineLayout.Shutdown();
        m_IntegratePipelineLayout.Shutdown();
        m_ApplyPipelineLayout.Shutdown();
        m_FogDescriptorRing.Shutdown();
        m_InjectShader = {};
        m_ReprojectShader = {};
        m_IntegrateShader = {};
        m_ApplyVertexShader = {};
        m_ApplyPixelShader = {};
        m_FogShadowSampler.Shutdown();
        m_FogSampler.Shutdown();
        m_FallbackVSMCB.Shutdown();
        m_FallbackVSMTexture.Shutdown();
        m_FallbackVSMBuffer.Shutdown();
        m_FallbackClusterHeader.Shutdown();
        m_FallbackClusterGrid.Shutdown();
        m_FallbackClusterIndices.Shutdown();
        m_FallbackClusterLights.Shutdown();
        m_FallbackNeutralAerial3D.Shutdown();
        m_FallbackWhite3D.Shutdown();
        m_Initialized = false;
    }

    bool FroxelFogPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("VolumetricFog.hlsl", shaderPath, shaderSource, "FroxelFogPass")) return false;

        auto& compiler = RHIShaderCompiler::Get();
        const RHIShaderFormat format = (device.GetCapabilities().ActiveBackend == RHIType::Vulkan)
            ? RHIShaderFormat::SPIRV
            : RHIShaderFormat::DXIL;
        const bool fogShadowsDisabled = !m_FogShadowSampler.IsValid();
        auto compileEntry = [&](const char* entryPoint, RHIShaderStage stage, RHIShaderBytecode& outBytecode) -> bool {
            RHIShaderCompileDesc desc;
            desc.Source = shaderSource;
            desc.SourcePath = PathToUtf8(shaderPath);
            desc.EntryPoint = entryPoint;
            desc.Stage = stage;
            desc.HLSLVersion = "2021";
            desc.ShaderModel = "6_0";
            desc.Format = format;
            desc.Optimization = true;
            if (fogShadowsDisabled) {
                desc.Macros.push_back({"KITE_FOG_SHADOWS_DISABLED", "1"});
            }
            const auto res = compiler.Compile(desc);
            if (!res.Success) {
                KITE_CORE_ERROR("FroxelFogPass: Failed to compile VolumetricFog {0}: {1}", entryPoint, res.ErrorMessage);
                return false;
            }
            outBytecode = res.Bytecode;
            return true;
        };

        if (!compileEntry("CSInjectMedia", RHIShaderStage::Compute, m_InjectShader) ||
            !compileEntry("CSIntegrate", RHIShaderStage::Compute, m_IntegrateShader) ||
            !compileEntry("VSMain", RHIShaderStage::Vertex, m_ApplyVertexShader) ||
            !compileEntry("PSMain", RHIShaderStage::Fragment, m_ApplyPixelShader)) {
            return false;
        }
        compileEntry("CSReproject", RHIShaderStage::Compute, m_ReprojectShader);
        return true;
    }

    bool FroxelFogPass::CreatePipelineLayouts() {
        auto makeRange = [](uint32_t baseRegister, nri::DescriptorType type, nri::StageBits stages) {
            nri::DescriptorRangeDesc range{};
            range.baseRegisterIndex = baseRegister;
            range.descriptorNum = 1;
            range.descriptorType = type;
            range.shaderStages = stages;
            range.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
            return range;
        };

        nri::RootDescriptorDesc compRootDesc{};
        compRootDesc.registerIndex = 0;
        compRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        compRootDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        auto makeRootCBV = [](uint32_t registerIndex) {
            nri::RootDescriptorDesc desc{};
            desc.registerIndex = registerIndex;
            desc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            desc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            return desc;
        };
        nri::RootDescriptorDesc injectRoots[] = {
            makeRootCBV(0),
            makeRootCBV(ConstantBufferContract::LightConstantsRegister),
            makeRootCBV(4),
            makeRootCBV(5),
        };
        nri::DescriptorRangeDesc injectTexRanges[] = {
            makeRange(4, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(5, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(1, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER),
            makeRange(7, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
        };
        nri::DescriptorRangeDesc injectStorageRanges[4] = {
            makeRange(0, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(13, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER),
            makeRange(14, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(15, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER),
        };
        injectStorageRanges[3].descriptorNum = 2;
        nri::DescriptorRangeDesc injectClusterRange{};
        injectClusterRange.baseRegisterIndex = 1;
        injectClusterRange.descriptorNum = 4;
        injectClusterRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        injectClusterRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        const bool injectShadows = m_FogShadowSampler.IsValid();
        nri::DescriptorSetDesc injectDescSets[3]{};
        injectDescSets[0].registerSpace = 1;
        injectDescSets[0].ranges = injectTexRanges;
        injectDescSets[0].rangeNum = std::size(injectTexRanges);
        injectDescSets[1].registerSpace = 2;
        injectDescSets[1].ranges = injectStorageRanges;
        injectDescSets[1].rangeNum = injectShadows ? 4u : 1u;
        injectDescSets[2].registerSpace = 3;
        injectDescSets[2].ranges = &injectClusterRange;
        injectDescSets[2].rangeNum = 1;

        nri::PipelineLayoutDesc injectLayoutDesc{};
        injectLayoutDesc.rootRegisterSpace = 0;
        injectLayoutDesc.rootDescriptors = injectRoots;
        injectLayoutDesc.rootDescriptorNum = injectShadows ? std::size(injectRoots) : 2;
        injectLayoutDesc.descriptorSets = injectShadows ? injectDescSets : &injectDescSets[1];
        injectLayoutDesc.descriptorSetNum = injectShadows ? 3u : 2u;
        injectLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_InjectPipelineLayout.Init(injectLayoutDesc)) return false;

        nri::DescriptorRangeDesc integrateTexRange = makeRange(2, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER);
        nri::DescriptorRangeDesc integrateStorageRange = makeRange(0, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER);
        nri::DescriptorSetDesc integrateDescSets[2]{};
        integrateDescSets[0].registerSpace = 1;
        integrateDescSets[0].ranges = &integrateTexRange;
        integrateDescSets[0].rangeNum = 1;
        integrateDescSets[1].registerSpace = 2;
        integrateDescSets[1].ranges = &integrateStorageRange;
        integrateDescSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc integrateLayoutDesc{};
        integrateLayoutDesc.rootRegisterSpace = 0;
        integrateLayoutDesc.rootDescriptors = &compRootDesc;
        integrateLayoutDesc.rootDescriptorNum = 1;
        integrateLayoutDesc.descriptorSets = integrateDescSets;
        integrateLayoutDesc.descriptorSetNum = 2;
        integrateLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_IntegratePipelineLayout.Init(integrateLayoutDesc)) return false;

        nri::DescriptorRangeDesc reprojectTexRanges[] = {
            integrateTexRange,
            makeRange(3, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(0, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER),
        };
        nri::DescriptorSetDesc reprojectSets[] = {integrateDescSets[0], integrateDescSets[1]};
        reprojectSets[0].ranges = reprojectTexRanges;
        reprojectSets[0].rangeNum = std::size(reprojectTexRanges);
        auto reprojectLayout = integrateLayoutDesc;
        reprojectLayout.descriptorSets = reprojectSets;
        if (m_ReprojectShader.IsValid()) {
            ScopedRHIOperation operation("FogReprojectLayout");
            m_ReprojectPipelineLayout.Init(reprojectLayout);
        }

        nri::RootDescriptorDesc applyRootDesc{};
        applyRootDesc.registerIndex = 0;
        applyRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        applyRootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc applyRanges[] = {
            makeRange(0, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(1, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(2, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(3, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(0, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER),
            makeRange(6, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(7, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(8, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
        };
        nri::DescriptorSetDesc applyDescSet{};
        applyDescSet.registerSpace = 1;
        applyDescSet.ranges = applyRanges;
        applyDescSet.rangeNum = std::size(applyRanges);

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0;
        applyLayoutDesc.rootDescriptors = &applyRootDesc;
        applyLayoutDesc.rootDescriptorNum = 1;
        applyLayoutDesc.descriptorSets = &applyDescSet;
        applyLayoutDesc.descriptorSetNum = 1;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_ApplyPipelineLayout.Init(applyLayoutDesc);
    }

    nri::Pipeline* FroxelFogPass::GetOrCreateApplyPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_ApplyPipelineSDR) return m_ApplyPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_ApplyPipelineHDR) return m_ApplyPipelineHDR;
        if (!m_ApplyPipelineLayout.IsValid() || !m_ApplyVertexShader.IsValid() || !m_ApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_ApplyPipelineLayout, m_ApplyVertexShader, m_ApplyPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool FroxelFogPass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();

        RHIComputePipelineDesc injectDesc;
        injectDesc.Layout = &m_InjectPipelineLayout;
        injectDesc.ComputeShader = m_InjectShader;
        m_InjectPipeline = cache.GetOrCreateComputePipeline(injectDesc);

        if (m_ReprojectPipelineLayout.IsValid()) {
            RHIComputePipelineDesc reprojectDesc;
            reprojectDesc.Layout = &m_ReprojectPipelineLayout;
            reprojectDesc.ComputeShader = m_ReprojectShader;
            m_ReprojectPipeline = cache.GetOrCreateComputePipeline(reprojectDesc);
        }

        RHIComputePipelineDesc integrateDesc;
        integrateDesc.Layout = &m_IntegratePipelineLayout;
        integrateDesc.ComputeShader = m_IntegrateShader;
        m_IntegratePipeline = cache.GetOrCreateComputePipeline(integrateDesc);

        m_ApplyPipelineSDR = GetOrCreateApplyPipeline(nri::Format::RGBA8_UNORM);
        m_ApplyPipelineHDR = GetOrCreateApplyPipeline(nri::Format::RGBA16_SFLOAT);

        return m_InjectPipeline != nullptr &&
               m_IntegratePipeline != nullptr &&
               m_ApplyPipelineSDR != nullptr &&
               m_ApplyPipelineHDR != nullptr;
    }

    bool FroxelFogPass::EnsureDescriptorSets() {
        const bool injectShadows = m_FogShadowSampler.IsValid();
        if (!m_InjectPipelineLayout.IsValid() || !m_IntegratePipelineLayout.IsValid() ||
            !m_ApplyPipelineLayout.IsValid() || !m_FogSampler.IsValid()) {
            return false;
        }
        if (!m_FogDescriptorRing.IsValid()) {
            RHIDescriptorRingDesc ringDesc{};
            ringDesc.PoolDesc.DebugName = "FogDescriptorPool";
            ringDesc.PoolDesc.MaxDescriptorSets = 24;
            ringDesc.PoolDesc.MaxTextures = 80;
            ringDesc.PoolDesc.MaxSamplers = 16;
            ringDesc.PoolDesc.MaxStorageTextures = 16;
            ringDesc.PoolDesc.MaxConstantBuffers = 32;
            ringDesc.PoolDesc.MaxStructuredBuffers = 48;
            ringDesc.MinSlots = 3;
            ringDesc.MaxSlots = 8;
            ringDesc.DebugName = "FogDescriptorRing";
            return m_FogDescriptorRing.Init(ringDesc, [this, injectShadows](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.assign(8, nullptr);
                sets[0] = injectShadows ? pool.AllocateDescriptorSet(m_InjectPipelineLayout, 0) : nullptr;
                sets[1] = pool.AllocateDescriptorSet(m_InjectPipelineLayout, injectShadows ? 1 : 0);
                sets[7] = pool.AllocateDescriptorSet(m_InjectPipelineLayout, injectShadows ? 2 : 1);
                sets[4] = pool.AllocateDescriptorSet(m_IntegratePipelineLayout, 0);
                sets[5] = pool.AllocateDescriptorSet(m_IntegratePipelineLayout, 1);
                sets[6] = pool.AllocateDescriptorSet(m_ApplyPipelineLayout, 0);
                nri::Descriptor* white2DSRV = RHIMaterial::GetDefaultWhiteTexture()
                    ? RHIMaterial::GetDefaultWhiteTexture()->GetSRV()
                    : nullptr;
                if (!sets[1] || !sets[7] || !sets[4] || !sets[5] || !sets[6] || !white2DSRV ||
                    (injectShadows && (!sets[0] || !pool.UpdateSampler(sets[0], 2, 0, m_FogShadowSampler.GetNative()))) ||
                    !pool.UpdateSampler(sets[6], 4, 0, m_FogSampler.GetNative()) ||
                    !pool.UpdateTexture(sets[6], 5, 0, m_FallbackNeutralAerial3D.GetSRV()) ||
                    !pool.UpdateTexture(sets[6], 6, 0, white2DSRV) ||
                    !pool.UpdateTexture(sets[6], 7, 0, m_FallbackWhite3D.GetSRV())) {
                    return false;
                }
                if (m_ReprojectPipeline) {
                    sets[2] = pool.AllocateDescriptorSet(m_ReprojectPipelineLayout, 0);
                    sets[3] = pool.AllocateDescriptorSet(m_ReprojectPipelineLayout, 1);
                    if (!sets[2] || !sets[3] || !pool.UpdateSampler(sets[2], 2, 0, m_FogSampler.GetNative())) {
                        sets[2] = nullptr;
                        sets[3] = nullptr;
                    }
                }
                return true;
            });
        }
        return m_FogDescriptorRing.EnsureIdleSlot(false);
    }

    RenderPassResult FroxelFogPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("FroxelFogPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "FroxelFogPass: disabled"};
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("FroxelFogPass: compute/storage capability unavailable");
        }
        return {};
    }

    void FroxelFogPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        FroxelFogResources res = m_Frame->Resources;
        if (m_Frame->FrameState) {
            const auto& s = m_Frame->FrameState->Shadows;
            res.CascadeAtlas = s.CascadeAtlas;
            res.LocalShadowAtlas = s.LocalShadowAtlas;
            res.UseCascadeAtlas = SupportsShadowInjection() && s.SampledCascadeAtlas != nullptr;
            res.UseLocalShadowAtlas = SupportsShadowInjection() && s.SampledLocalAtlas != nullptr;
            if (SupportsShadowInjection() && m_Frame->FrameState->UseVSM &&
                m_Frame->FrameState->ActiveVSMManager && m_Frame->FrameState->ActiveVSMManager->IsInitialized()) {
                const auto& vsmTex = m_Frame->FrameState->ActiveVSMManager->GetPhysicalPagePoolTexture();
                if (vsmTex.IsValid()) {
                    res.VSMPhysicalPages = graph.Import("VSMPhysicalPagePool", vsmTex.GetNative(), true);
                    res.UseVSM = true;
                }
            }
        }
        Declare(graph, res);
    }

    RenderPassResult FroxelFogPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("FroxelFogPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!EnsureDescriptorSets() || !GetOrCreateApplyPipeline(m_Frame->SceneTargetFormat)) {
            return RenderPassResult::Failed("FroxelFogPass: failed to prepare descriptor sets or pipeline");
        }
        if (!m_Recorder.PrepareUniform("FogInject", sizeof(RHIVolumetricFogConstants)) ||
            !m_Recorder.PrepareUniform("FogIntegrate", sizeof(RHIVolumetricFogConstants)) ||
            !m_Recorder.PrepareUniform("FogApply", sizeof(RHIVolumetricFogConstants))) {
            return RenderPassResult::Failed("FroxelFogPass: failed to prepare fog uniforms");
        }
        if (m_Frame->Resources.Reproject &&
            !m_Recorder.PrepareUniform("FogReproject", sizeof(RHIVolumetricFogConstants))) {
            return RenderPassResult::Failed("FroxelFogPass: failed to prepare reprojection uniform");
        }
        if (context.Graph) {
            if (!m_Frame->Resources.UseAerialPerspective &&
                (!context.Graph->DeclareRead("FogApply", m_FallbackNeutralAerial3D.GetSRV()) ||
                 !context.Graph->DeclareRead("FogApply", m_FallbackWhite3D.GetSRV()))) {
                return RenderPassResult::Failed("FroxelFogPass: aerial fallback declaration failed");
            }
            if (!m_Frame->Resources.UseCloudShadow && RHIMaterial::GetDefaultWhiteTexture() &&
                !context.Graph->DeclareRead("FogApply", RHIMaterial::GetDefaultWhiteTexture()->GetSRV())) {
                return RenderPassResult::Failed("FroxelFogPass: cloud shadow apply fallback declaration failed");
            }
            if (m_Frame->FrameState) {
                if (m_Frame->FrameState->ForwardPass) {
                    m_Frame->LightCBV = m_Frame->FrameState->ForwardPass->GetLightBuffer().GetCBV();
                }
                if (m_Frame->FrameState->ShadowsPass) {
                    m_Frame->CascadeCBV = m_Frame->FrameState->ShadowsPass->GetCascadedShadows().GetConstantsCBV();
                    m_Frame->LocalShadowCBV = m_Frame->FrameState->ShadowsPass->GetLocalShadows().GetConstantsCBV();
                }
            }
            if (!m_Frame->LightCBV || !context.Graph->DeclareRead("FogInject", m_Frame->LightCBV)) {
                return RenderPassResult::Failed("FroxelFogPass: missing light constants");
            }
            if (m_Frame->FrameState && m_Frame->FrameState->ClusterCuller &&
                m_Frame->FrameState->ClusterCuller->IsValid()) {
                if (!m_Frame->FrameState->ClusterCuller->DeclareConsumerReads(
                        *context.Graph, "FogInject", m_Frame->FrameState->UseClusteredLighting)) {
                    return RenderPassResult::Failed("FroxelFogPass: clustered light read declaration failed");
                }
            } else {
                if (!context.Graph->DeclareBuffer("FogInject", m_FallbackClusterHeader.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !context.Graph->DeclareBuffer("FogInject", m_FallbackClusterGrid.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !context.Graph->DeclareBuffer("FogInject", m_FallbackClusterIndices.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !context.Graph->DeclareBuffer("FogInject", m_FallbackClusterLights.AcquireLease(), RHIAccess::ShaderResourceRead)) {
                    return RenderPassResult::Failed("FroxelFogPass: fallback cluster declaration failed");
                }
            }
            if (SupportsShadowInjection()) {
                if (!m_Frame->Resources.UseCloudShadow && RHIMaterial::GetDefaultWhiteTexture() &&
                    !context.Graph->DeclareRead("FogInject", RHIMaterial::GetDefaultWhiteTexture()->GetSRV())) {
                    return RenderPassResult::Failed("FroxelFogPass: cloud shadow fallback declaration failed");
                }
                if (!m_Frame->CascadeCBV || !m_Frame->LocalShadowCBV ||
                    !context.Graph->DeclareRead("FogInject", m_Frame->CascadeCBV) ||
                    !context.Graph->DeclareRead("FogInject", m_Frame->LocalShadowCBV)) {
                    return RenderPassResult::Failed("FroxelFogPass: missing shadow constants");
                }
                const auto* fs = m_Frame->FrameState;
                const bool liveVSM = fs && fs->UseVSM && fs->ActiveVSMManager && fs->ActiveVSMManager->IsInitialized();
                if (liveVSM) {
                    if (!context.Graph->DeclareRead("FogInject", fs->ActiveVSMManager->GetActiveSlot().ReceiverConstantsBuffer.GetCBV()) ||
                        !context.Graph->DeclareRead("FogInject", fs->ActiveVSMManager->GetPhysicalPagePoolTexture().GetSRV()) ||
                        !context.Graph->DeclareBuffer("FogInject", fs->ActiveVSMManager->GetVirtualPageTableBuffer().AcquireLease(), RHIAccess::ShaderResourceRead) ||
                        !context.Graph->DeclareBuffer("FogInject", fs->ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
                        return RenderPassResult::Failed("FroxelFogPass: VSM resource declaration failed");
                    }
                } else {
                    if (!context.Graph->DeclareRead("FogInject", m_FallbackVSMCB.GetCBV()) ||
                        !context.Graph->DeclareRead("FogInject", m_FallbackVSMTexture.GetSRV()) ||
                        !context.Graph->DeclareRead("FogInject", m_FallbackVSMBuffer.GetSRV())) {
                        return RenderPassResult::Failed("FroxelFogPass: VSM fallback declaration failed");
                    }
                }
            }
        }
        return {};
    }

    RenderPassResult FroxelFogPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value()) {
            return RenderPassResult::Failed("FroxelFogPass: missing frame inputs");
        }
        if (m_Frame->FrameState) {
            m_Frame->FrameState->ObserveMaterialGenerationOnce();
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        auto constants = m_Frame->Constants;
        const RHI::RHITexture* historyRead = m_Frame->HistoryRead;
        if (m_Frame->FrameState && m_Frame->FrameState->ViewCtx) {
            const bool reuseFog = historyRead && m_Frame->FrameState->ViewCtx->GetFroxelHistory().Valid;
            if (!reuseFog) {
                constants.TemporalParams.x = 0.0f;
                constants.TemporalParams.y = 0.0f;
                historyRead = nullptr;
            } else {
                constants.TemporalParams.y = std::fmod(
                    static_cast<float>(m_Frame->FrameState->ViewCtx->GetFrameIndex()) * 0.61803398875f, 1.0f);
            }
        }
        RHI::RHITexture* cascadeAtlas = m_Frame->CascadeAtlas;
        RHI::RHITexture* localAtlas = m_Frame->LocalShadowAtlas;
        if (m_Frame->FrameState) {
            cascadeAtlas = m_Frame->FrameState->Shadows.SampledCascadeAtlas;
            localAtlas = m_Frame->FrameState->Shadows.SampledLocalAtlas;
        }
        const FroxelFogRecordInputs inputs{
            constants, m_Frame->Targets,
            historyRead, m_Frame->HistoryWrite,
            m_Frame->SceneTarget, m_Frame->SceneDepthTarget, m_Frame->SceneTargetRTV,
            m_Frame->SceneTargetFormat, m_Frame->Width, m_Frame->Height, dispatchRef,
            m_Frame->OpaqueColor, m_Frame->OpaqueDepth,
            m_Frame->LightCBV, m_Frame->CascadeCBV, m_Frame->LocalShadowCBV,
            cascadeAtlas, localAtlas, m_Frame->FrameState,
            m_Frame->NeedsColorCopy, m_Frame->NeedsDepthCopy,
            m_Frame->AerialPerspectiveLUT, m_Frame->AerialTransmittanceLUT, m_Frame->CloudShadowMap};
        return Record(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("FroxelFogPass: recording failed");
    }

    void FroxelFogPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    FroxelFogContract::FroxelShaderConstants FroxelFogPass::BuildConstants(
        const FroxelFogContract::FroxelMediaState& media,
        const PerspectiveCamera& camera,
        const glm::mat4& projectionZO,
        const RHI::RHIViewTargets* targets,
        const FroxelHistoryFrame& previous,
        bool hasHistoryRead,
        float historyWeight,
        uint32_t width,
        uint32_t height) {
        FroxelFogContract::FroxelShaderConstants constants{};
        const auto* scattering = targets ? targets->GetFroxelScattering() : nullptr;
        const uint32_t gridW = scattering ? scattering->GetWidth() : 0u;
        const uint32_t gridH = scattering ? scattering->GetHeight() : 0u;
        const uint32_t gridD = scattering ? scattering->GetDepth() : 0u;

        constants.InvView = glm::inverse(camera.GetViewMatrix());
        constants.InvProjection = glm::inverse(projectionZO);
        constants.ScreenSize = glm::vec4(static_cast<float>(width), static_cast<float>(height),
            width > 0u ? 1.0f / static_cast<float>(width) : 0.0f,
            height > 0u ? 1.0f / static_cast<float>(height) : 0.0f);
        constants.SunDirectionIntensity = glm::vec4(media.SunDirectionToLight, media.HasDirectionalSun ? 1.0f : 0.0f);
        constants.SunRadiance = glm::vec4(media.SunRadiance, 0.0f);
        constants.FogParams = glm::vec4(media.EffectiveBaseDensity, media.HeightFalloff, media.ScatteringAsymmetry, 0.0f);
        constants.FogAlbedo = glm::vec4(media.Albedo, 0.0f);
        constants.FroxelGridParams = glm::vec4(static_cast<float>(gridW), static_cast<float>(gridH),
            static_cast<float>(gridD), camera.IsOrthographic() ? 1.0f : 0.0f);
        constants.AmbientRadiance = glm::vec4(media.AmbientRadiance, 0.0f);
        const float logRatio = (media.NearDistance > 0.0f && media.MaxDistance > media.NearDistance)
            ? std::log(media.MaxDistance / media.NearDistance) : 0.0f;
        constants.FroxelDepthParams = glm::vec4(logRatio, media.NearDistance, media.MaxDistance, 0.0f);

        if (hasHistoryRead) {
            constants.PrevViewProjection = previous.ViewProjection;
            constants.PrevViewDepthRow = previous.ViewDepthRow;
            constants.TemporalParams.x = historyWeight;
        }
        return constants;
    }

    void FroxelFogPass::Declare(RenderGraph& graph, const FroxelFogResources& r) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        if (r.NeedsColorCopy || r.NeedsDepthCopy) {
            std::vector<RenderGraph::Use> copyUses;
            if (r.NeedsColorCopy) {
                copyUses.push_back({r.SceneColor, Layout::CopySource});
                copyUses.push_back({r.Input, Layout::CopyDest, Access::Write});
            }
            if (r.NeedsDepthCopy) {
                copyUses.push_back({r.SceneDepth, Layout::CopySource});
                copyUses.push_back({r.Depth, Layout::CopyDest, Access::Write});
            }
            graph.AddPass("FogCopy", std::move(copyUses));
        }
        std::vector<RenderGraph::Use> injectUsages;
        injectUsages.reserve(3);
        if (r.UseCascadeAtlas) {
            injectUsages.push_back({r.CascadeAtlas, Layout::ShaderResource});
        }
        if (r.UseLocalShadowAtlas) {
            injectUsages.push_back({r.LocalShadowAtlas, Layout::ShaderResource});
        }
        if (r.UseVSM) {
            injectUsages.push_back({r.VSMPhysicalPages, Layout::ShaderResource});
        }
        if (r.UseCloudShadow) {
            injectUsages.push_back({r.CloudShadowMap, Layout::ShaderResource});
        }
        injectUsages.push_back({r.FroxelScattering, Layout::ShaderResourceStorage, Access::Write});
        graph.AddPass("FogInject", RenderGraph::PassQueue::AsyncCompute, std::move(injectUsages));
        if (r.Reproject) {
            std::vector<RenderGraph::Use> reprojectUsages{
                {r.FroxelScattering, Layout::ShaderResource},
                {r.HistoryWrite, Layout::ShaderResourceStorage, Access::Write}};
            if (r.HasHistory) reprojectUsages.push_back({r.HistoryRead, Layout::ShaderResource});
            graph.AddPass("FogReproject", RenderGraph::PassQueue::AsyncCompute, std::move(reprojectUsages));
        }
        const auto media = r.Reproject ? r.HistoryWrite : r.FroxelScattering;
        graph.AddPass("FogIntegrate", RenderGraph::PassQueue::AsyncCompute, {
            {media, Layout::ShaderResource},
            {r.FroxelIntegrated, Layout::ShaderResourceStorage, Access::Write}});
        std::vector<RenderGraph::Use> applyUses{
            {r.Input, Layout::ShaderResource},
            {r.Depth, Layout::ShaderResource},
            {r.FroxelIntegrated, Layout::ShaderResource},
            {media, Layout::ShaderResource},
            {r.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear}};
        if (r.UseAerialPerspective) {
            applyUses.push_back({r.AerialPerspectiveLUT, Layout::ShaderResource});
            if (r.AerialTransmittanceLUT != UINT32_MAX) {
                applyUses.push_back({r.AerialTransmittanceLUT, Layout::ShaderResource});
            }
        }
        if (r.UseCloudShadow && r.CloudShadowMap != UINT32_MAX) {
            applyUses.push_back({r.CloudShadowMap, Layout::ShaderResource});
        }
        graph.AddPass("FogApply", std::move(applyUses));
    }

    bool FroxelFogPass::Record(RHICommandBuffer& commands, const FroxelFogRecordInputs& i,
                               PassRecorder& recorder) {
        auto* color = i.OpaqueColor;
        auto* depth = i.OpaqueDepth;
        auto* scattering = i.Targets ? i.Targets->GetFroxelScattering() : nullptr;
        auto* integrated = i.Targets ? i.Targets->GetFroxelIntegrated() : nullptr;
        if (!IsInitialized() || !color || !depth || !scattering || !integrated ||
            !color->IsValid() || !depth->IsValid() || !scattering->IsValid() || !integrated->IsValid() ||
            !scattering->GetUAV() || !scattering->GetSRV() || !integrated->GetUAV() || !integrated->GetSRV() ||
            !i.SceneTarget || !i.SceneDepthTarget || !i.SceneTargetRTV || i.Width == 0 || i.Height == 0) {
            return false;
        }

        const uint32_t gridW = scattering->GetWidth();
        const uint32_t gridH = scattering->GetHeight();
        const uint32_t gridD = scattering->GetDepth();
        if (gridW == 0 || gridH == 0 || gridD == 0 ||
            integrated->GetWidth() != gridW || integrated->GetHeight() != gridH || integrated->GetDepth() != gridD) {
            return false;
        }

        const auto& constants = i.Constants;

        if (i.NeedsColorCopy || i.NeedsDepthCopy) {
            if (!recorder.BeginPass("FogCopy")) return false;
            if (i.NeedsColorCopy) recorder.Commands().CopyTexture(*color->GetNative(), nullptr, *i.SceneTarget, nullptr);
            if (i.NeedsDepthCopy) recorder.Commands().CopyTexture(*depth->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);
        }

        if (!EnsureDescriptorSets()) return false;
        auto* poolPtr = m_FogDescriptorRing.GetActivePool();
        auto& sets = m_FogDescriptorRing.GetActiveSets();
        if (!poolPtr || sets.size() < 8u) return false;
        auto& pool = *poolPtr;
        auto* injectTextureSet = sets[0];
        auto* injectStorageSet = sets[1];
        auto* injectClusterSet = sets[7];
        auto* reprojectTextureSet = sets[2];
        auto* reprojectStorageSet = sets[3];
        auto* integrateTextureSet = sets[4];
        auto* integrateStorageSet = sets[5];
        auto* applyDescriptorSet = sets[6];
        nri::Descriptor* lightCBV = i.LightCBV;
        if (!lightCBV || !injectStorageSet || !injectClusterSet) {
            return false;
        }

        if (!recorder.BeginPass("FogInject") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateStorageTexture(injectStorageSet, 0, 0, scattering->GetUAV())) {
            return false;
        }
        auto& injectCmd = recorder.Commands();
        injectCmd.SetPipeline(m_InjectPipeline);
        injectCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_InjectPipelineLayout);
        injectCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        injectCmd.SetRootDescriptor(1, lightCBV, 0, nri::BindPoint::COMPUTE);
        pool.Bind(injectCmd.GetNative());
        const bool injectShadows = m_FogShadowSampler.IsValid();
        if (injectShadows) {
            auto* cascadeCBV = i.CascadeCBV;
            auto* localShadowCBV = i.LocalShadowCBV;
            auto* cascadeAtlas = i.CascadeAtlas;
            auto* localAtlas = i.LocalShadowAtlas;
            nri::Descriptor* cloudShadowSRV = (i.CloudShadowMap && i.CloudShadowMap->IsValid() && i.CloudShadowMap->GetSRV())
                ? i.CloudShadowMap->GetSRV()
                : (RHIMaterial::GetDefaultWhiteTexture() ? RHIMaterial::GetDefaultWhiteTexture()->GetSRV() : nullptr);
            if (!cascadeCBV || !localShadowCBV || !cascadeAtlas || !localAtlas || !injectTextureSet || !cloudShadowSRV ||
                !pool.UpdateTexture(injectTextureSet, 0, 0, cascadeAtlas->GetSRV()) ||
                !pool.UpdateTexture(injectTextureSet, 1, 0, localAtlas->GetSRV()) ||
                !pool.UpdateTexture(injectTextureSet, 3, 0, cloudShadowSRV) ||
                !recorder.BindDescriptor(0, injectTextureSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            injectCmd.SetRootDescriptor(2, cascadeCBV, 0, nri::BindPoint::COMPUTE);
            injectCmd.SetRootDescriptor(3, localShadowCBV, 0, nri::BindPoint::COMPUTE);
            const bool liveVSM = i.FrameState && i.FrameState->UseVSM && i.FrameState->ActiveVSMManager && i.FrameState->ActiveVSMManager->IsInitialized();
            nri::Descriptor* vsmCBV = liveVSM ? i.FrameState->ActiveVSMManager->GetActiveSlot().ReceiverConstantsBuffer.GetCBV() : m_FallbackVSMCB.GetCBV();
            nri::Descriptor* vsmTex = liveVSM ? i.FrameState->ActiveVSMManager->GetPhysicalPagePoolTexture().GetSRV() : m_FallbackVSMTexture.GetSRV();
            nri::Descriptor* vsmPT  = liveVSM ? i.FrameState->ActiveVSMManager->GetVirtualPageTableBuffer().GetSRV() : m_FallbackVSMBuffer.GetSRV();
            nri::Descriptor* vsmVW  = liveVSM ? i.FrameState->ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer.GetSRV() : m_FallbackVSMBuffer.GetSRV();
            if (!pool.UpdateBufferRange(injectStorageSet, 1, 0, { vsmCBV }) ||
                !pool.UpdateTexture(injectStorageSet, 2, 0, vsmTex) ||
                !pool.UpdateBufferRange(injectStorageSet, 3, 0, { vsmPT, vsmVW })) {
                return false;
            }
        }
        {
            nri::Descriptor* clHdr = (i.FrameState && i.FrameState->ClusterHeaderSRV) ? i.FrameState->ClusterHeaderSRV : m_FallbackClusterHeader.GetSRV();
            nri::Descriptor* clGrid = (i.FrameState && i.FrameState->ClusterGridSRV) ? i.FrameState->ClusterGridSRV : m_FallbackClusterGrid.GetSRV();
            nri::Descriptor* clIdx = (i.FrameState && i.FrameState->ClusterIndicesSRV) ? i.FrameState->ClusterIndicesSRV : m_FallbackClusterIndices.GetSRV();
            nri::Descriptor* clLights = (i.FrameState && i.FrameState->ClusterLightsSRV) ? i.FrameState->ClusterLightsSRV : m_FallbackClusterLights.GetSRV();
            if (!clHdr || !clGrid || !clIdx || !clLights ||
                !pool.UpdateBufferRange(injectClusterSet, 0, 0, { clHdr, clGrid, clIdx, clLights }) ||
                !recorder.BindDescriptor(injectShadows ? 2u : 1u, injectClusterSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
        }
        if (!recorder.BindDescriptor(injectShadows ? 1 : 0, injectStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        injectCmd.Dispatch((gridW + 3u) / 4u, (gridH + 3u) / 4u, (gridD + 3u) / 4u);
        ++i.DispatchCount;

        const auto* resolved = scattering;
        if (i.HistoryWrite) {
            // Seed frames bind the already-defined current volume in place of unread history.
            const auto* previous = i.HistoryRead ? i.HistoryRead : scattering;
            if (!HasReprojectionSupport() || !reprojectTextureSet || !reprojectStorageSet ||
                !recorder.BeginPass("FogReproject") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTexture(reprojectTextureSet, 0, 0, scattering->GetSRV()) ||
                !pool.UpdateTexture(reprojectTextureSet, 1, 0, previous->GetSRV()) ||
                !pool.UpdateStorageTexture(reprojectStorageSet, 0, 0, i.HistoryWrite->GetUAV())) {
                return false;
            }
            auto& reprojectCmd = recorder.Commands();
            reprojectCmd.SetPipeline(m_ReprojectPipeline);
            reprojectCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ReprojectPipelineLayout);
            reprojectCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool.Bind(reprojectCmd.GetNative());
            if (!recorder.BindDescriptor(0, reprojectTextureSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1, reprojectStorageSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            reprojectCmd.Dispatch((gridW + 3u) / 4u, (gridH + 3u) / 4u, (gridD + 3u) / 4u);
            ++i.DispatchCount;
            resolved = i.HistoryWrite;
        }

        if (!recorder.BeginPass("FogIntegrate") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateTexture(integrateTextureSet, 0, 0, resolved->GetSRV()) ||
            !pool.UpdateStorageTexture(integrateStorageSet, 0, 0, integrated->GetUAV())) {
            return false;
        }
        auto& integrateCmd = recorder.Commands();
        integrateCmd.SetPipeline(m_IntegratePipeline);
        integrateCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_IntegratePipelineLayout);
        integrateCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool.Bind(integrateCmd.GetNative());
        if (!recorder.BindDescriptor(0, integrateTextureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, integrateStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        integrateCmd.Dispatch((gridW + 7u) / 8u, (gridH + 7u) / 8u, 1u);
        ++i.DispatchCount;

        nri::Descriptor* aerialSRV = (i.AerialPerspectiveLUT && i.AerialPerspectiveLUT->IsValid() && i.AerialPerspectiveLUT->GetSRV())
            ? i.AerialPerspectiveLUT->GetSRV()
            : m_FallbackNeutralAerial3D.GetSRV();
        nri::Descriptor* aerialTransSRV = (i.AerialTransmittanceLUT && i.AerialTransmittanceLUT->IsValid() && i.AerialTransmittanceLUT->GetSRV())
            ? i.AerialTransmittanceLUT->GetSRV()
            : m_FallbackWhite3D.GetSRV();
        nri::Descriptor* cloudApplySRV = (i.CloudShadowMap && i.CloudShadowMap->IsValid() && i.CloudShadowMap->GetSRV())
            ? i.CloudShadowMap->GetSRV()
            : (RHIMaterial::GetDefaultWhiteTexture() ? RHIMaterial::GetDefaultWhiteTexture()->GetSRV() : nullptr);
        if (!recorder.BeginPass("FogApply") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateTexture(applyDescriptorSet, 0, 0, color->GetSRV()) ||
            !pool.UpdateTexture(applyDescriptorSet, 1, 0, depth->GetSRV()) ||
            !pool.UpdateTexture(applyDescriptorSet, 2, 0, integrated->GetSRV()) ||
            !pool.UpdateTexture(applyDescriptorSet, 3, 0, resolved->GetSRV()) ||
            !aerialSRV || !pool.UpdateTexture(applyDescriptorSet, 5, 0, aerialSRV) ||
            !cloudApplySRV || !pool.UpdateTexture(applyDescriptorSet, 6, 0, cloudApplySRV) ||
            !aerialTransSRV || !pool.UpdateTexture(applyDescriptorSet, 7, 0, aerialTransSRV)) {
            return false;
        }
        auto& applyCmd = recorder.Commands();
        nri::Pipeline* applyPipeline = GetOrCreateApplyPipeline(i.SceneTargetFormat);
        if (!applyPipeline) return false;

        nri::AttachmentDesc attachment{};
        attachment.descriptor = i.SceneTargetRTV;
        attachment.loadOp = nri::LoadOp::CLEAR;
        attachment.storeOp = nri::StoreOp::STORE;
        attachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
        nri::RenderingDesc rendering{};
        rendering.colors = &attachment;
        rendering.colorNum = 1;
        recorder.BeginRendering(rendering);
        applyCmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f });
        applyCmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) });
        applyCmd.SetPipeline(applyPipeline);
        applyCmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ApplyPipelineLayout);
        applyCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
        pool.Bind(applyCmd.GetNative());
        if (!recorder.BindDescriptor(0, applyDescriptorSet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        applyCmd.Draw(3, 1, 0, 0);
        recorder.EndRendering();
        return applyCmd.IsRecording();
    }
}
