#include "PostProcessPassInternal.hpp"
#include <Kite/ColorGradingLUT.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>

namespace Kite::Passes {
    using namespace RHI;


    bool PostProcessPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!InitToneMapping(device) ||
            !InitFXAA(device) ||
            !InitBloom(device) ||
            !InitAutoExposure(device) ||
            !InitTAA(device) ||
            !InitDOF(device) ||
            !InitMotionBlur(device)) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }


    void PostProcessPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();

        m_ToneMappingPipelineSDR = nullptr;
        m_ToneMappingPipelineHDR = nullptr;
        m_ToneMappingPipelineLayout.Shutdown();
        m_ToneMappingConstantRing.Shutdown();
        m_ToneMappingDescriptorRing.Shutdown();
        m_ToneMappingSampler.Shutdown();
        m_CustomColorLUT.Shutdown();
        m_IdentityColorLUT.Shutdown();
        m_LoadedColorLUTPath.clear();
        m_LastColorLUTDiagnostic.clear();
        m_HasProgrammaticColorLUT = false;
        m_ToneMappingVertexShader = {};
        m_ToneMappingPixelShader = {};

        m_FXAAPipelineSDR = nullptr;
        m_FXAAPipelineHDR = nullptr;
        m_FXAAPipelineLayout.Shutdown();
        m_FXAAConstantRing.Shutdown();
        m_FXAADescriptorRing.Shutdown();
        m_FXAASampler.Shutdown();
        m_FXAAVertexShader = {};
        m_FXAAPixelShader = {};

        m_BloomComputePipeline = nullptr;
        m_BloomUpsamplePipelineHDR = nullptr;
        m_BloomApplyPipelineSDR = nullptr;
        m_BloomApplyPipelineHDR = nullptr;
        m_BloomComputePipelineLayout.Shutdown();
        m_BloomApplyPipelineLayout.Shutdown();
        m_BloomDescriptorRing.Shutdown();
        m_BloomSampler.Shutdown();
        m_BloomComputeShader = {};
        m_BloomApplyVertexShader = {};
        m_BloomUpsamplePixelShader = {};
        m_BloomApplyPixelShader = {};

        m_AutoExposureClearPipeline = nullptr;
        m_AutoExposureHistogramPipeline = nullptr;
        m_AutoExposurePipeline = nullptr;
        m_AutoExposureHistPipelineLayout.Shutdown();
        m_AutoExposurePipelineLayout.Shutdown();
        m_AutoExposureHistogram.Shutdown();
        m_AutoExposureDescriptorRing.Shutdown();
        m_AutoExposureSampler.Shutdown();
        m_AutoExposureClearShader = {};
        m_AutoExposureHistogramShader = {};
        m_AutoExposureComputeShader = {};

        m_TAAPipelineSDR = nullptr;
        m_TAAPipelineHDR = nullptr;
        m_TAAPipelineLayout.Shutdown();
        m_TAADescriptorRing.Shutdown();
        m_TAALinearSampler.Shutdown();
        m_TAAPointSampler.Shutdown();
        m_TAAVertexShader = {};
        m_TAAPixelShader = {};

        m_DOFPipelineSDR = nullptr;
        m_DOFPipelineHDR = nullptr;
        m_DOFPipelineLayout.Shutdown();
        m_DOFDescriptorRing.Shutdown();
        m_DOFLinearSampler.Shutdown();
        m_DOFPointSampler.Shutdown();
        m_FallbackDOFTarget.Shutdown();
        m_DOFVertexShader = {};
        m_DOFPixelShader = {};

        m_MotionBlurPipelineSDR = nullptr;
        m_MotionBlurPipelineHDR = nullptr;
        m_MotionBlurPipelineLayout.Shutdown();
        m_MotionBlurDescriptorRing.Shutdown();
        m_MotionBlurLinearSampler.Shutdown();
        m_MotionBlurPointSampler.Shutdown();
        m_FallbackMotionBlurTarget.Shutdown();
        m_MotionBlurVertexShader = {};
        m_MotionBlurPixelShader = {};

        m_Initialized = false;
    }

    bool PostProcessPass::InitToneMapping(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("ToneMapping.hlsl", shaderPath, shaderSource, "PostProcessPass::ToneMapping")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_ToneMappingVertexShader, "PostProcessPass ToneMapping VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_ToneMappingPixelShader, "PostProcessPass ToneMapping PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[2]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 3; // t0: HDR scene, t1: AutoExposure, t2: 32x32x32 3D Color LUT
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1;
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 2;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_ToneMappingPipelineLayout.Init(layoutDesc)) return false;

        m_ToneMappingPipelineSDR = GetOrCreateToneMappingPipeline(nri::Format::RGBA8_UNORM);
        m_ToneMappingPipelineHDR = GetOrCreateToneMappingPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_ToneMappingPipelineSDR || !m_ToneMappingPipelineHDR) return false;

        if (!m_ToneMappingSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize ToneMapping Clamp Sampler.");
            return false;
        }
        RHIDescriptorRingDesc toneRingDesc{};
        toneRingDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(64, 16);
        toneRingDesc.MinSlots = 3;
        toneRingDesc.MaxSlots = 8;
        toneRingDesc.DebugName = "ToneMappingDescriptorRing";
        if (!m_ToneMappingDescriptorRing.Init(toneRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                auto* set = pool.AllocateDescriptorSet(m_ToneMappingPipelineLayout, 0);
                if (!set || !pool.UpdateSampler(set, 1, 0, m_ToneMappingSampler.GetNative())) return false;
                sets.push_back(set);
                return true;
            })) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize ToneMapping Descriptor Ring.");
            return false;
        }
        RHIBufferRingDesc toneCBDesc{};
        toneCBDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIToneMappingConstants), RHIMemoryLocation::HostUpload, "ToneMappingConstantsBuffer");
        toneCBDesc.MinSlots = 3;
        toneCBDesc.MaxSlots = 8;
        if (!m_ToneMappingConstantRing.Init(toneCBDesc)) {
            return false;
        }

        const auto identityLut = CreateIdentityColorGradingLUT(kCanonicalColorLUTSize);
        std::vector<uint16_t> identityHalfRGBA;
        if (!BakeColorGradingLUTToRGBA16F(identityLut, identityHalfRGBA, kCanonicalColorLUTSize)) {
            KITE_CORE_WARN("PostProcessPass: Failed to bake identity 3D Color LUT.");
            return false;
        }
        const auto lutDesc = RHITextureDesc::Volume3D(
            kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
            RHITextureFormat::RGBA16_FLOAT, "PostProcess_IdentityColorLUT_32");
        if (!m_IdentityColorLUT.Init(lutDesc) ||
            !m_IdentityColorLUT.UploadVolume3D(identityHalfRGBA.data(),
                                                identityHalfRGBA.size() * sizeof(uint16_t),
                                                nri::StageBits::FRAGMENT_SHADER)) {
            KITE_CORE_WARN("PostProcessPass: Failed to upload identity 3D Color LUT.");
            return false;
        }
        return true;
    }

    bool PostProcessPass::InitFXAA(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("FXAA.hlsl", shaderPath, shaderSource, "PostProcessPass::FXAA")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_FXAAVertexShader, "PostProcessPass FXAA VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_FXAAPixelShader, "PostProcessPass FXAA PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[3]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 1;
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[1].baseRegisterIndex = 1;
        ranges[1].descriptorNum = 1;
        ranges[1].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[2].baseRegisterIndex = 0;
        ranges[2].descriptorNum = 1;
        ranges[2].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 3;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_FXAAPipelineLayout.Init(layoutDesc)) return false;

        m_FXAAPipelineSDR = GetOrCreateFXAAPipeline(nri::Format::RGBA8_UNORM);
        m_FXAAPipelineHDR = GetOrCreateFXAAPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_FXAAPipelineSDR || !m_FXAAPipelineHDR) return false;

        if (!m_FXAASampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize FXAA Bilinear Clamp Sampler.");
            return false;
        }
        RHIDescriptorRingDesc fxaaRingDesc{};
        fxaaRingDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(64, 16);
        fxaaRingDesc.MinSlots = 3;
        fxaaRingDesc.MaxSlots = 8;
        fxaaRingDesc.DebugName = "FXAADescriptorRing";
        if (!m_FXAADescriptorRing.Init(fxaaRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                auto* set = pool.AllocateDescriptorSet(m_FXAAPipelineLayout, 0);
                if (!set || !pool.UpdateSampler(set, 2, 0, m_FXAASampler.GetNative())) return false;
                sets.push_back(set);
                return true;
            })) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize FXAA Descriptor Ring.");
            return false;
        }
        RHIBufferRingDesc fxaaCBDesc{};
        fxaaCBDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIFXAAConstants), RHIMemoryLocation::HostUpload, "FXAAConstantsBuffer");
        fxaaCBDesc.MinSlots = 3;
        fxaaCBDesc.MaxSlots = 8;
        return m_FXAAConstantRing.Init(fxaaCBDesc);
    }

    bool PostProcessPass::InitBloom(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("Bloom.hlsl", shaderPath, shaderSource, "PostProcessPass::Bloom")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSMain", RHIShaderStage::Compute,
                m_BloomComputeShader, "PostProcessPass Bloom CS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_BloomApplyVertexShader, "PostProcessPass Bloom VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSUpsample", RHIShaderStage::Fragment,
                m_BloomUpsamplePixelShader, "PostProcessPass Bloom Upsample PS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSApply", RHIShaderStage::Fragment,
                m_BloomApplyPixelShader, "PostProcessPass Bloom Apply PS")) {
            return false;
        }

        nri::RootDescriptorDesc compRootDesc{};
        compRootDesc.registerIndex = 0;
        compRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        compRootDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc compTexRanges[2]{};
        compTexRanges[0].baseRegisterIndex = 0;
        compTexRanges[0].descriptorNum = 1;
        compTexRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        compTexRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        compTexRanges[1].baseRegisterIndex = 0;
        compTexRanges[1].descriptorNum = 1;
        compTexRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        compTexRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compTexRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc compStorageRanges[1]{};
        compStorageRanges[0].baseRegisterIndex = 0;
        compStorageRanges[0].descriptorNum = 1;
        compStorageRanges[0].descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        compStorageRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        compStorageRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc compDescSets[2]{};
        compDescSets[0].registerSpace = 1;
        compDescSets[0].ranges = compTexRanges;
        compDescSets[0].rangeNum = 2;
        compDescSets[1].registerSpace = 2;
        compDescSets[1].ranges = compStorageRanges;
        compDescSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc compLayoutDesc{};
        compLayoutDesc.rootRegisterSpace = 0;
        compLayoutDesc.rootDescriptors = &compRootDesc;
        compLayoutDesc.rootDescriptorNum = 1;
        compLayoutDesc.descriptorSets = compDescSets;
        compLayoutDesc.descriptorSetNum = 2;
        compLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_BloomComputePipelineLayout.Init(compLayoutDesc)) return false;

        nri::RootDescriptorDesc applyRootDesc{};
        applyRootDesc.registerIndex = 0;
        applyRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        applyRootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc applyRanges[3]{};
        applyRanges[0].baseRegisterIndex = 0;
        applyRanges[0].descriptorNum = 1;
        applyRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        applyRanges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        applyRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        applyRanges[1].baseRegisterIndex = 1;
        applyRanges[1].descriptorNum = 1;
        applyRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        applyRanges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        applyRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        applyRanges[2].baseRegisterIndex = 0;
        applyRanges[2].descriptorNum = 1;
        applyRanges[2].descriptorType = nri::DescriptorType::SAMPLER;
        applyRanges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        applyRanges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc applyDescSet{};
        applyDescSet.registerSpace = 1;
        applyDescSet.ranges = applyRanges;
        applyDescSet.rangeNum = 3;

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0;
        applyLayoutDesc.rootDescriptors = &applyRootDesc;
        applyLayoutDesc.rootDescriptorNum = 1;
        applyLayoutDesc.descriptorSets = &applyDescSet;
        applyLayoutDesc.descriptorSetNum = 1;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_BloomApplyPipelineLayout.Init(applyLayoutDesc)) return false;

        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc compDesc;
        compDesc.Layout = &m_BloomComputePipelineLayout;
        compDesc.ComputeShader = m_BloomComputeShader;
        m_BloomComputePipeline = cache.GetOrCreateComputePipeline(compDesc);

        auto upsampleDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_BloomApplyPipelineLayout, m_BloomApplyVertexShader, m_BloomUpsamplePixelShader, nri::Format::RGBA16_SFLOAT);
        RHIBlendAttachmentDesc additiveOneOne;
        additiveOneOne.BlendEnabled = true;
        additiveOneOne.SrcColor = nri::BlendFactor::ONE;
        additiveOneOne.DstColor = nri::BlendFactor::ONE;
        additiveOneOne.ColorOp = nri::BlendOp::ADD;
        additiveOneOne.SrcAlpha = nri::BlendFactor::ONE;
        additiveOneOne.DstAlpha = nri::BlendFactor::ONE;
        additiveOneOne.AlphaOp = nri::BlendOp::ADD;
        upsampleDesc.ColorAttachments = { additiveOneOne };
        m_BloomUpsamplePipelineHDR = cache.GetOrCreateGraphicsPipeline(upsampleDesc);
        m_BloomApplyPipelineSDR = GetOrCreateBloomApplyPipeline(nri::Format::RGBA8_UNORM);
        m_BloomApplyPipelineHDR = GetOrCreateBloomApplyPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_BloomComputePipeline || !m_BloomUpsamplePipelineHDR ||
            !m_BloomApplyPipelineSDR || !m_BloomApplyPipelineHDR) {
            return false;
        }

        if (!m_BloomSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize Bloom Clamp Sampler.");
            return false;
        }
        RHIDescriptorRingDesc bloomRingDesc{};
        bloomRingDesc.PoolDesc.MaxDescriptorSets = 40;
        bloomRingDesc.PoolDesc.MaxTextures = 64;
        bloomRingDesc.PoolDesc.MaxSamplers = 32;
        bloomRingDesc.PoolDesc.MaxStorageTextures = 16;
        bloomRingDesc.PoolDesc.MaxConstantBuffers = 16;
        bloomRingDesc.MinSlots = 3;
        bloomRingDesc.MaxSlots = 8;
        bloomRingDesc.DebugName = "BloomDescriptorRing";
        if (!m_BloomDescriptorRing.Init(bloomRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                // [0] apply, [1..11] computeTex, [12..22] computeStorage, [23..27] upsample
                sets.assign(28, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_BloomApplyPipelineLayout, 0);
                if (!sets[0] || !pool.UpdateSampler(sets[0], 2, 0, m_BloomSampler.GetNative())) return false;
                for (size_t idx = 0; idx < 11u; ++idx) {
                    sets[1 + idx] = pool.AllocateDescriptorSet(m_BloomComputePipelineLayout, 0);
                    sets[12 + idx] = pool.AllocateDescriptorSet(m_BloomComputePipelineLayout, 1);
                    if (!sets[1 + idx] || !sets[12 + idx] ||
                        !pool.UpdateSampler(sets[1 + idx], 1, 0, m_BloomSampler.GetNative())) {
                        return false;
                    }
                }
                for (size_t idx = 0; idx < 5u; ++idx) {
                    sets[23 + idx] = pool.AllocateDescriptorSet(m_BloomApplyPipelineLayout, 0);
                    if (!sets[23 + idx] || !pool.UpdateSampler(sets[23 + idx], 2, 0, m_BloomSampler.GetNative())) {
                        return false;
                    }
                }
                return true;
            })) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize Bloom Descriptor Ring.");
            return false;
        }
        return true;
    }

    bool PostProcessPass::InitAutoExposure(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("AutoExposure.hlsl", shaderPath, shaderSource, "PostProcessPass::AutoExposure")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSClearHistogram", RHIShaderStage::Compute,
                m_AutoExposureClearShader, "PostProcessPass AutoExposure Clear CS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSBuildHistogram", RHIShaderStage::Compute,
                m_AutoExposureHistogramShader, "PostProcessPass AutoExposure Histogram CS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSReduceExposure", RHIShaderStage::Compute,
                m_AutoExposureComputeShader, "PostProcessPass AutoExposure Reduce CS")) {
            return false;
        }

        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc histTexRanges[2]{};
        histTexRanges[0].baseRegisterIndex = 0; histTexRanges[0].descriptorNum = 1;
        histTexRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        histTexRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        histTexRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        histTexRanges[1].baseRegisterIndex = 0; histTexRanges[1].descriptorNum = 1;
        histTexRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        histTexRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        histTexRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        nri::DescriptorRangeDesc histStorage{};
        histStorage.baseRegisterIndex = 1; histStorage.descriptorNum = 1;
        histStorage.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        histStorage.shaderStages = nri::StageBits::COMPUTE_SHADER;
        histStorage.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        nri::DescriptorSetDesc histSets[2]{};
        histSets[0].registerSpace = 1; histSets[0].ranges = histTexRanges; histSets[0].rangeNum = 2;
        histSets[1].registerSpace = 2; histSets[1].ranges = &histStorage; histSets[1].rangeNum = 1;
        nri::PipelineLayoutDesc histLayout{};
        histLayout.rootRegisterSpace = 0; histLayout.rootDescriptors = &root; histLayout.rootDescriptorNum = 1;
        histLayout.descriptorSets = histSets; histLayout.descriptorSetNum = 2;
        histLayout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_AutoExposureHistPipelineLayout.Init(histLayout)) return false;

        nri::DescriptorRangeDesc reduceTexRange{};
        reduceTexRange.baseRegisterIndex = 1; reduceTexRange.descriptorNum = 1;
        reduceTexRange.descriptorType = nri::DescriptorType::TEXTURE;
        reduceTexRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        reduceTexRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        nri::DescriptorRangeDesc reduceStorage{};
        reduceStorage.baseRegisterIndex = 0; reduceStorage.descriptorNum = 1;
        reduceStorage.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        reduceStorage.shaderStages = nri::StageBits::COMPUTE_SHADER;
        reduceStorage.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        nri::DescriptorSetDesc reduceSets[2]{};
        reduceSets[0].registerSpace = 1; reduceSets[0].ranges = &reduceTexRange; reduceSets[0].rangeNum = 1;
        reduceSets[1].registerSpace = 2; reduceSets[1].ranges = &reduceStorage; reduceSets[1].rangeNum = 1;
        nri::PipelineLayoutDesc reduceLayout{};
        reduceLayout.rootRegisterSpace = 0; reduceLayout.rootDescriptors = &root; reduceLayout.rootDescriptorNum = 1;
        reduceLayout.descriptorSets = reduceSets; reduceLayout.descriptorSetNum = 2;
        reduceLayout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_AutoExposurePipelineLayout.Init(reduceLayout)) return false;

        auto createCS = [](const RHIPipelineLayout& layout, const RHIShaderBytecode& shader) {
            RHIComputePipelineDesc desc;
            desc.Layout = &layout;
            desc.ComputeShader = shader;
            return RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };
        m_AutoExposureClearPipeline = createCS(m_AutoExposureHistPipelineLayout, m_AutoExposureClearShader);
        m_AutoExposureHistogramPipeline = createCS(m_AutoExposureHistPipelineLayout, m_AutoExposureHistogramShader);
        m_AutoExposurePipeline = createCS(m_AutoExposurePipelineLayout, m_AutoExposureComputeShader);
        if (!m_AutoExposureClearPipeline || !m_AutoExposureHistogramPipeline || !m_AutoExposurePipeline) return false;

        if (!m_AutoExposureSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) return false;
        if (!m_AutoExposureHistogram.Init(RHITextureDesc::StorageTexture2D(
                AutoExposureContract::HistogramBinCount, 1, RHITextureFormat::R32_UINT, "AutoExposureHistogram"))) {
            return false;
        }
        RHIDescriptorRingDesc exposureRingDesc{};
        exposureRingDesc.PoolDesc.MaxDescriptorSets = 16;
        exposureRingDesc.PoolDesc.MaxTextures = 16;
        exposureRingDesc.PoolDesc.MaxSamplers = 8;
        exposureRingDesc.PoolDesc.MaxStorageTextures = 16;
        exposureRingDesc.PoolDesc.MaxConstantBuffers = 8;
        exposureRingDesc.MinSlots = 3;
        exposureRingDesc.MaxSlots = 8;
        exposureRingDesc.DebugName = "AutoExposureDescriptorRing";
        return m_AutoExposureDescriptorRing.Init(exposureRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
            sets.resize(4, nullptr);
            sets[0] = pool.AllocateDescriptorSet(m_AutoExposureHistPipelineLayout, 0);
            sets[1] = pool.AllocateDescriptorSet(m_AutoExposureHistPipelineLayout, 1);
            sets[2] = pool.AllocateDescriptorSet(m_AutoExposurePipelineLayout, 0);
            sets[3] = pool.AllocateDescriptorSet(m_AutoExposurePipelineLayout, 1);
            if (!sets[0] || !sets[1] || !sets[2] || !sets[3]) return false;
            return pool.UpdateSampler(sets[0], 1, 0, m_AutoExposureSampler.GetNative());
        });
    }

    bool PostProcessPass::InitTAA(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("TAA.hlsl", shaderPath, shaderSource, "PostProcessPass::TAA")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_TAAVertexShader, "PostProcessPass TAA VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_TAAPixelShader, "PostProcessPass TAA PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[9]{};
        for (uint32_t t = 0; t < 7; ++t) {
            ranges[t].baseRegisterIndex = t;
            ranges[t].descriptorNum = 1;
            ranges[t].descriptorType = nri::DescriptorType::TEXTURE;
            ranges[t].shaderStages = nri::StageBits::FRAGMENT_SHADER;
            ranges[t].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        }
        ranges[7].baseRegisterIndex = 0;
        ranges[7].descriptorNum = 1;
        ranges[7].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[7].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[7].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[8].baseRegisterIndex = 1;
        ranges[8].descriptorNum = 1;
        ranges[8].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[8].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[8].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 9;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_TAAPipelineLayout.Init(layoutDesc)) return false;

        m_TAAPipelineSDR = GetOrCreateTAAPipeline(nri::Format::RGBA8_UNORM);
        m_TAAPipelineHDR = GetOrCreateTAAPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_TAAPipelineSDR || !m_TAAPipelineHDR) return false;

        if (!m_TAALinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_TAAPointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize TAA samplers.");
            return false;
        }
        return true;
    }

    bool PostProcessPass::PrepareTAADescriptorSet() {
        if (!m_TAAPipelineLayout.IsValid() || !m_TAALinearSampler.IsValid() || !m_TAAPointSampler.IsValid()) {
            return false;
        }
        if (!m_TAADescriptorRing.IsValid()) {
            RHIDescriptorRingDesc taaRingDesc{};
            taaRingDesc.PoolDesc.DebugName = "TemporalDescriptors";
            taaRingDesc.PoolDesc.MaxDescriptorSets = 16;
            taaRingDesc.PoolDesc.MaxTextures = 64;
            taaRingDesc.PoolDesc.MaxSamplers = 16;
            taaRingDesc.PoolDesc.MaxStorageTextures = 8;
            taaRingDesc.PoolDesc.MaxConstantBuffers = 16;
            taaRingDesc.MinSlots = 3;
            taaRingDesc.MaxSlots = 8;
            taaRingDesc.DebugName = "TemporalDescriptorRing";
            if (!m_TAADescriptorRing.Init(taaRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                    auto* set = pool.AllocateDescriptorSet(m_TAAPipelineLayout, 0);
                    if (!set ||
                        !pool.UpdateSampler(set, 7, 0, m_TAALinearSampler.GetNative()) ||
                        !pool.UpdateSampler(set, 8, 0, m_TAAPointSampler.GetNative())) {
                        return false;
                    }
                    sets.push_back(set);
                    return true;
                })) {
                KITE_CORE_WARN("PostProcessPass: Failed to initialize TAA Descriptor Ring.");
                return false;
            }
        }
        return m_TAADescriptorRing.EnsureIdleSlot(false);
    }

    bool PostProcessPass::InitDOF(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("DepthOfField.hlsl", shaderPath, shaderSource, "PostProcessPass::DOF")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_DOFVertexShader, "PostProcessPass DOF VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_DOFPixelShader, "PostProcessPass DOF PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[3]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 2; // t0: HDR color, t1: Depth
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1; // s0: Linear
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[2].baseRegisterIndex = 1;
        ranges[2].descriptorNum = 1; // s1: Point
        ranges[2].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 3;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_DOFPipelineLayout.Init(layoutDesc)) return false;

        m_DOFPipelineSDR = GetOrCreateDOFPipeline(nri::Format::RGBA8_UNORM);
        m_DOFPipelineHDR = GetOrCreateDOFPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_DOFPipelineSDR || !m_DOFPipelineHDR) return false;

        if (!m_DOFLinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_DOFPointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize DOF samplers.");
            return false;
        }
        RHIDescriptorRingDesc dofRingDesc{};
        dofRingDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(64, 16);
        dofRingDesc.MinSlots = 3;
        dofRingDesc.MaxSlots = 8;
        dofRingDesc.DebugName = "DOFDescriptorRing";
        return m_DOFDescriptorRing.Init(dofRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
            auto* set = pool.AllocateDescriptorSet(m_DOFPipelineLayout, 0);
            if (!set ||
                !pool.UpdateSampler(set, 1, 0, m_DOFLinearSampler.GetNative()) ||
                !pool.UpdateSampler(set, 2, 0, m_DOFPointSampler.GetNative())) {
                return false;
            }
            sets.push_back(set);
            return true;
        });
    }

    bool PostProcessPass::InitMotionBlur(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("MotionBlur.hlsl", shaderPath, shaderSource, "PostProcessPass::MotionBlur")) return false;
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex,
                m_MotionBlurVertexShader, "PostProcessPass MotionBlur VS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment,
                m_MotionBlurPixelShader, "PostProcessPass MotionBlur PS")) {
            return false;
        }

        nri::RootDescriptorDesc rootDesc{};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc ranges[3]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 3; // t0: HDR color, t1: Depth, t2: Velocity
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1; // s0: Linear
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        ranges[2].baseRegisterIndex = 1;
        ranges[2].descriptorNum = 1; // s1: Point
        ranges[2].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        ranges[2].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc descSet{};
        descSet.registerSpace = 1;
        descSet.ranges = ranges;
        descSet.rangeNum = 3;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &descSet;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_MotionBlurPipelineLayout.Init(layoutDesc)) return false;

        m_MotionBlurPipelineSDR = GetOrCreateMotionBlurPipeline(nri::Format::RGBA8_UNORM);
        m_MotionBlurPipelineHDR = GetOrCreateMotionBlurPipeline(nri::Format::RGBA16_SFLOAT);
        if (!m_MotionBlurPipelineSDR || !m_MotionBlurPipelineHDR) return false;

        if (!m_MotionBlurLinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_MotionBlurPointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PostProcessPass: Failed to initialize MotionBlur samplers.");
            return false;
        }
        RHIDescriptorRingDesc mbRingDesc{};
        mbRingDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(64, 16);
        mbRingDesc.MinSlots = 3;
        mbRingDesc.MaxSlots = 8;
        mbRingDesc.DebugName = "MotionBlurDescriptorRing";
        return m_MotionBlurDescriptorRing.Init(mbRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
            auto* set = pool.AllocateDescriptorSet(m_MotionBlurPipelineLayout, 0);
            if (!set ||
                !pool.UpdateSampler(set, 1, 0, m_MotionBlurLinearSampler.GetNative()) ||
                !pool.UpdateSampler(set, 2, 0, m_MotionBlurPointSampler.GetNative())) {
                return false;
            }
            sets.push_back(set);
            return true;
        });
    }

    RHITexture* PostProcessPass::EnsureFallbackDOFTarget(uint32_t width, uint32_t height) {
        const uint32_t safeW = (std::max)(1u, width);
        const uint32_t safeH = (std::max)(1u, height);
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (!m_FallbackDOFTarget.IsValid() ||
            m_FallbackDOFTarget.GetWidth() != safeW ||
            m_FallbackDOFTarget.GetHeight() != safeH ||
            m_FallbackDOFTarget.GetHandle().Epoch != epoch) {
            m_FallbackDOFTarget.Shutdown();
            auto desc = RHITextureDesc::RenderTarget2D(safeW, safeH, RHITextureFormat::RGBA16_FLOAT, "PostProcess_FallbackDOF");
            if (!m_FallbackDOFTarget.Init(desc)) {
                return nullptr;
            }
        }
        return &m_FallbackDOFTarget;
    }

    RHITexture* PostProcessPass::EnsureFallbackMotionBlurTarget(uint32_t width, uint32_t height) {
        const uint32_t safeW = (std::max)(1u, width);
        const uint32_t safeH = (std::max)(1u, height);
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (!m_FallbackMotionBlurTarget.IsValid() ||
            m_FallbackMotionBlurTarget.GetWidth() != safeW ||
            m_FallbackMotionBlurTarget.GetHeight() != safeH ||
            m_FallbackMotionBlurTarget.GetHandle().Epoch != epoch) {
            m_FallbackMotionBlurTarget.Shutdown();
            auto desc = RHITextureDesc::RenderTarget2D(safeW, safeH, RHITextureFormat::RGBA16_FLOAT, "PostProcess_FallbackMotionBlur");
            if (!m_FallbackMotionBlurTarget.Init(desc)) {
                return nullptr;
            }
        }
        return &m_FallbackMotionBlurTarget;
    }

    bool PostProcessPass::PrepareTAADescriptors(nri::Descriptor* currentSRV,
                                                nri::Descriptor* depthSRV,
                                                nri::Descriptor* historyReadSRV,
                                                nri::Descriptor* velocitySRV,
                                                nri::Descriptor* reactiveSRV,
                                                nri::Descriptor* historyDepthSRV,
                                                nri::Descriptor* motionPrevDepthSRV) {
        if (!PrepareTAADescriptorSet()) {
            return false;
        }
        auto* pool = m_TAADescriptorRing.GetActivePool();
        auto* taaSet = m_TAADescriptorRing.GetActiveSet(0);
        if (!pool || !taaSet) return false;
        return pool->UpdateTexture(taaSet, 0, 0, currentSRV) &&
               pool->UpdateTexture(taaSet, 1, 0, depthSRV) &&
               pool->UpdateTexture(taaSet, 2, 0, historyReadSRV) &&
               pool->UpdateTexture(taaSet, 3, 0, velocitySRV) &&
               pool->UpdateTexture(taaSet, 4, 0, reactiveSRV) &&
               pool->UpdateTexture(taaSet, 5, 0, historyDepthSRV) &&
               pool->UpdateTexture(taaSet, 6, 0, motionPrevDepthSRV) &&
               pool->UpdateSampler(taaSet, 7, 0, m_TAALinearSampler.GetNative()) &&
               pool->UpdateSampler(taaSet, 8, 0, m_TAAPointSampler.GetNative());
    }

    nri::Pipeline* PostProcessPass::GetOrCreateBloomApplyPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_BloomApplyPipelineSDR) return m_BloomApplyPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_BloomApplyPipelineHDR) return m_BloomApplyPipelineHDR;
        if (!m_BloomApplyPipelineLayout.IsValid() || !m_BloomApplyVertexShader.IsValid() || !m_BloomApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_BloomApplyPipelineLayout, m_BloomApplyVertexShader, m_BloomApplyPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateTAAPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_TAAPipelineSDR) return m_TAAPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_TAAPipelineHDR) return m_TAAPipelineHDR;
        if (!m_TAAPipelineLayout.IsValid() || !m_TAAVertexShader.IsValid() || !m_TAAPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_TAAPipelineLayout, m_TAAVertexShader, m_TAAPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateDOFPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_DOFPipelineSDR) return m_DOFPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_DOFPipelineHDR) return m_DOFPipelineHDR;
        if (!m_DOFPipelineLayout.IsValid() || !m_DOFVertexShader.IsValid() || !m_DOFPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_DOFPipelineLayout, m_DOFVertexShader, m_DOFPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateMotionBlurPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_MotionBlurPipelineSDR) return m_MotionBlurPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_MotionBlurPipelineHDR) return m_MotionBlurPipelineHDR;
        if (!m_MotionBlurPipelineLayout.IsValid() || !m_MotionBlurVertexShader.IsValid() || !m_MotionBlurPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_MotionBlurPipelineLayout, m_MotionBlurVertexShader, m_MotionBlurPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateToneMappingPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_ToneMappingPipelineSDR) return m_ToneMappingPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_ToneMappingPipelineHDR) return m_ToneMappingPipelineHDR;
        if (!m_ToneMappingPipelineLayout.IsValid() || !m_ToneMappingVertexShader.IsValid() || !m_ToneMappingPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_ToneMappingPipelineLayout, m_ToneMappingVertexShader, m_ToneMappingPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* PostProcessPass::GetOrCreateFXAAPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_FXAAPipelineSDR) return m_FXAAPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_FXAAPipelineHDR) return m_FXAAPipelineHDR;
        if (!m_FXAAPipelineLayout.IsValid() || !m_FXAAVertexShader.IsValid() || !m_FXAAPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_FXAAPipelineLayout, m_FXAAVertexShader, m_FXAAPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    RHIToneMappingConstants PostProcessPass::BuildToneMappingConstants(const SceneRenderSettings& settings,
                                                                       bool useAutoExposure,
                                                                       bool hasColorLUT) {
        RHIToneMappingConstants constants{};
        float baseExposure = (std::isfinite(settings.Exposure) && settings.Exposure > 0.0f)
            ? settings.Exposure : 1.0f;
        float evCompScale = std::exp2(std::clamp(
            std::isfinite(settings.ExposureCompensationEV) ? settings.ExposureCompensationEV : 0.0f,
            -8.0f, 8.0f));
        if (settings.UsePhysicalCameraExposure) {
            const float ev100 = ComputePhysicalCameraEV100(
                settings.CameraAperture, settings.CameraShutterSpeed, settings.CameraISO);
            baseExposure = ComputePhysicalExposureMultiplier(ev100, settings.ExposureCompensationEV);
            // If AutoExposure is also active, EV compensation will scale adapted exposure in shader;
            // if manual physical camera is active, baseExposure already includes ExposureCompensationEV.
            if (!useAutoExposure) {
                evCompScale = 1.0f;
            }
        } else if (!useAutoExposure && std::abs(settings.ExposureCompensationEV) <= 1e-4f) {
            evCompScale = 1.0f;
        }

        const int clampedMode = std::clamp(settings.ToneMappingMode, 0, kMaxToneMappingMode);
        const float safeGamma = (std::isfinite(settings.Gamma) && settings.Gamma > 0.0f) ? settings.Gamma : 2.2f;
        const float safeWhite = (std::isfinite(settings.WhitePoint) && settings.WhitePoint > 0.0f) ? settings.WhitePoint : 4.0f;
        constants.Params = glm::vec4(baseExposure, safeGamma, static_cast<float>(clampedMode), safeWhite);

        const float lutIntensity = hasColorLUT
            ? std::clamp(std::isfinite(settings.ColorLUTIntensity) ? settings.ColorLUTIntensity : 0.0f, 0.0f, 1.0f)
            : 0.0f;
        constants.ColorGrading = glm::vec4(
            std::clamp(std::isfinite(settings.ColorContrast) ? settings.ColorContrast : 1.0f, 0.25f, 2.5f),
            std::clamp(std::isfinite(settings.ColorSaturation) ? settings.ColorSaturation : 1.0f, 0.0f, 2.5f),
            std::clamp(std::isfinite(settings.VignetteIntensity) ? settings.VignetteIntensity : 0.0f, 0.0f, 1.0f),
            lutIntensity);

        constants.FlagsAndWhiteBalance = glm::vec4(
            useAutoExposure ? 1.0f : 0.0f,
            settings.AgXPunchy ? 1.0f : 0.0f,
            std::clamp(std::isfinite(settings.WhiteBalanceTemperature) ? settings.WhiteBalanceTemperature : 6500.0f, 2000.0f, 12000.0f),
            std::clamp(std::isfinite(settings.WhiteBalanceTint) ? settings.WhiteBalanceTint : 0.0f, -1.0f, 1.0f));

        constants.ColorLift = glm::vec4(
            glm::clamp(settings.ColorLift, glm::vec3(-0.5f), glm::vec3(0.5f)),
            evCompScale);
        constants.ColorGamma = glm::vec4(
            glm::clamp(settings.ColorGamma, glm::vec3(0.2f), glm::vec3(3.0f)),
            static_cast<float>(kCanonicalColorLUTSize));
        constants.ColorGain = glm::vec4(
            glm::clamp(settings.ColorGain, glm::vec3(0.0f), glm::vec3(4.0f)),
            settings.UseExactSRGBOETF ? 1.0f : 0.0f);
        return constants;
    }

    bool PostProcessPass::SetColorGradingLUTFromCubeText(std::string_view cubeText, std::string* outError) {
        ColorGradingLUTData parsed;
        std::string parseError;
        if (!ParseCubeLUTText(cubeText, parsed, &parseError)) {
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LoadedColorLUTPath.clear();
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + parseError;
            KITE_CORE_WARN("PostProcessPass: {}", m_LastColorLUTDiagnostic);
            if (outError) *outError = parseError;
            return false;
        }
        std::vector<uint16_t> baked;
        if (!BakeColorGradingLUTToRGBA16F(parsed, baked, kCanonicalColorLUTSize)) {
            const std::string err = "Failed to resample .cube LUT to 32x32x32 RGBA16F";
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LoadedColorLUTPath.clear();
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + err;
            if (outError) *outError = err;
            return false;
        }
        const auto lutDesc = RHITextureDesc::Volume3D(
            kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
            RHITextureFormat::RGBA16_FLOAT, "PostProcess_CustomColorLUT_32");
        RHITexture uploaded;
        if (!uploaded.Init(lutDesc) ||
            !uploaded.UploadVolume3D(baked.data(), baked.size() * sizeof(uint16_t), nri::StageBits::FRAGMENT_SHADER)) {
            const std::string err = "Failed to upload custom 3D Color LUT to GPU";
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LoadedColorLUTPath.clear();
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + err;
            if (outError) *outError = err;
            return false;
        }
        m_CustomColorLUT = std::move(uploaded);
        m_HasProgrammaticColorLUT = true;
        m_LoadedColorLUTPath.clear();
        m_LastColorLUTDiagnostic.clear();
        if (outError) outError->clear();
        return true;
    }

    bool PostProcessPass::LoadColorGradingLUTFile(const std::filesystem::path& path, std::string* outError) {
        auto failLUT = [&](const std::string& errMsg) -> bool {
            m_CustomColorLUT.Shutdown();
            m_HasProgrammaticColorLUT = false;
            m_LastColorLUTDiagnostic = "color_lut_load_failed:" + errMsg;
            KITE_CORE_WARN("PostProcessPass: {}", m_LastColorLUTDiagnostic);
            if (outError) *outError = errMsg;
            return false;
        };

        if (path.empty()) {
            return failLUT("Empty color LUT path");
        }

        // Strict VFS fast-path: resolve pre-cooked 32x32x32 RGBA16F .kitetex from CookManifest or direct .kitetex file.
        {
            std::shared_ptr<const DecodedImage> cookedImg;
            ImageDecodeOptions opts{};
            opts.ForceFloat = true;
            opts.UsageHint = ImageUsageHint::ColorLUT_3D;
            ImageSourceData cookedData;
            if (TryLoadCookedTexture(path, opts, cookedData) && cookedData.Image) {
                cookedImg = std::move(cookedData.Image);
            } else {
                std::string extLower = PathToUtf8(path.extension());
                std::transform(extLower.begin(), extLower.end(), extLower.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (extLower == ".kitetex") {
                    const std::vector<uint8_t> rawKiteTex = FileSystem::ReadBinaryFile(path);
                    if (rawKiteTex.empty()) {
                        return failLUT("Missing cooked 3D Color LUT '" + PathToUtf8(path) + "'");
                    }
                    std::shared_ptr<DecodedImage> deserialized;
                    std::string deserErr;
                    if (!CookedTextureCodec::Deserialize(rawKiteTex, deserialized, &deserErr) || !deserialized) {
                        return failLUT(deserErr.empty() ? "Corrupt cooked 3D Color LUT .kitetex" : deserErr);
                    }
                    cookedImg = std::move(deserialized);
                }
            }

            if (cookedImg) {
                const size_t expectedBytes = static_cast<size_t>(kCanonicalColorLUTSize) *
                                             kCanonicalColorLUTSize * kCanonicalColorLUTSize * 8u;
                if (!cookedImg->IsVolume3D ||
                    cookedImg->EffectiveFormat() != CookedPixelFormat::RGBA16_FLOAT ||
                    cookedImg->Mips.empty() ||
                    cookedImg->Mips[0].Width != kCanonicalColorLUTSize ||
                    cookedImg->Mips[0].Height != kCanonicalColorLUTSize ||
                    cookedImg->Mips[0].Depth != kCanonicalColorLUTSize ||
                    cookedImg->Mips[0].Pixels.size() != expectedBytes) {
                    return failLUT("Cooked 3D Color LUT must be 32x32x32 RGBA16_FLOAT");
                }
                const auto lutDesc = RHITextureDesc::Volume3D(
                    kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
                    RHITextureFormat::RGBA16_FLOAT, "PostProcess_CustomColorLUT_32");
                RHITexture uploaded;
                if (!uploaded.Init(lutDesc) ||
                    !uploaded.UploadVolume3D(cookedImg->Mips[0].Pixels.data(), cookedImg->Mips[0].Pixels.size(), nri::StageBits::FRAGMENT_SHADER)) {
                    return failLUT("Failed to upload cooked 3D Color LUT to GPU");
                }
                m_CustomColorLUT = std::move(uploaded);
                m_HasProgrammaticColorLUT = false;
                m_LoadedColorLUTPath = PathToUtf8(path);
                m_LastColorLUTDiagnostic.clear();
                if (outError) outError->clear();
                return true;
            }
        }

        ColorGradingLUTData parsed;
        std::string loadError;
        if (!LoadCubeLUTFile(path, parsed, &loadError)) {
            return failLUT(loadError);
        }
        std::vector<uint16_t> baked;
        if (!BakeColorGradingLUTToRGBA16F(parsed, baked, kCanonicalColorLUTSize)) {
            return failLUT("Failed to resample .cube LUT to 32x32x32 RGBA16F");
        }
        const auto lutDesc = RHITextureDesc::Volume3D(
            kCanonicalColorLUTSize, kCanonicalColorLUTSize, kCanonicalColorLUTSize,
            RHITextureFormat::RGBA16_FLOAT, "PostProcess_CustomColorLUT_32");
        RHITexture uploaded;
        if (!uploaded.Init(lutDesc) ||
            !uploaded.UploadVolume3D(baked.data(), baked.size() * sizeof(uint16_t), nri::StageBits::FRAGMENT_SHADER)) {
            return failLUT("Failed to upload custom 3D Color LUT to GPU");
        }
        m_CustomColorLUT = std::move(uploaded);
        m_HasProgrammaticColorLUT = false;
        m_LoadedColorLUTPath = PathToUtf8(path);
        m_LastColorLUTDiagnostic.clear();
        if (outError) outError->clear();
        return true;
    }

    bool PostProcessPass::SyncColorGradingLUT(const std::string& path) {
        if (path.empty()) {
            if (!m_HasProgrammaticColorLUT && !m_LoadedColorLUTPath.empty()) {
                m_CustomColorLUT.Shutdown();
                m_LoadedColorLUTPath.clear();
                m_LastColorLUTDiagnostic.clear();
            }
            return true;
        }
        if (path == m_LoadedColorLUTPath && !m_HasProgrammaticColorLUT) {
            return m_CustomColorLUT.IsValid();
        }
        m_LoadedColorLUTPath = path;
        m_HasProgrammaticColorLUT = false;
        return LoadColorGradingLUTFile(path, nullptr);
    }

    void PostProcessPass::ClearColorGradingLUT() {
        m_CustomColorLUT.Shutdown();
        m_LoadedColorLUTPath.clear();
        m_LastColorLUTDiagnostic.clear();
        m_HasProgrammaticColorLUT = false;
    }

    nri::Descriptor* PostProcessPass::GetActiveColorLUTSRV() const {
        if (m_CustomColorLUT.IsValid() && m_CustomColorLUT.GetSRV()) {
            return m_CustomColorLUT.GetSRV();
        }
        return m_IdentityColorLUT.IsValid() ? m_IdentityColorLUT.GetSRV() : nullptr;
    }

    bool PostProcessPass::RenderToneMapping(RHICommandBuffer& cmd,
                                            nri::Descriptor* inputHDR_SRV,
                                            nri::Texture* outputTarget,
                                            nri::Descriptor* outputRTV,
                                            uint32_t width, uint32_t height,
                                            nri::Format outFormat,
                                            const RHIToneMappingConstants& constants,
                                            RHIBuffer* frameConstants,
                                            nri::Descriptor* exposureSRV,
                                            nri::Descriptor* colorLUTSRV) {
        if (!IsInitialized() || !inputHDR_SRV || !outputTarget || !outputRTV || width == 0 || height == 0) return false;

        auto* constantBuffer = frameConstants ? frameConstants : m_ToneMappingConstantRing.AcquireIdle();
        if (!constantBuffer || !constantBuffer->UpdateData(&constants, sizeof(RHIToneMappingConstants)) ||
            !m_ToneMappingDescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* tonePool = m_ToneMappingDescriptorRing.GetActivePool();
        auto* toneSet = m_ToneMappingDescriptorRing.GetActiveSet(0);
        nri::Descriptor* activeLUT = colorLUTSRV ? colorLUTSRV : GetActiveColorLUTSRV();
        if (!tonePool || !tonePool->IsValid() || !toneSet || !activeLUT) {
            return false;
        }
        if (!tonePool->UpdateTexture(toneSet, 0, 0, inputHDR_SRV) ||
            !tonePool->UpdateTexture(toneSet, 0, 1, exposureSRV ? exposureSRV : inputHDR_SRV) ||
            !tonePool->UpdateTexture(toneSet, 0, 2, activeLUT)) {
            return false;
        }
        if (m_ToneMappingSampler.IsValid() &&
            !tonePool->UpdateSampler(toneSet, 1, 0, m_ToneMappingSampler.GetNative())) {
            return false;
        }

        nri::Pipeline* activePipeline = GetOrCreateToneMappingPipeline(outFormat);
        if (!activePipeline) return false;

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ShaderResource, RHIResourceLayout::ColorAttachment);
        }

        nri::AttachmentDesc colorAttachment{};
        colorAttachment.descriptor = outputRTV;
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderingDesc{};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        cmd.BeginRendering(renderingDesc);

        cmd.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
        cmd.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
        cmd.SetPipeline(activePipeline);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ToneMappingPipelineLayout);
        if (constantBuffer->IsValid() && constantBuffer->GetCBV()) {
            cmd.SetRootDescriptor(0, constantBuffer->GetCBV());
        }
        tonePool->Bind(cmd.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, toneSet);
        cmd.Draw(3, 1, 0, 0);
        cmd.EndRendering();

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
        }
        return cmd.IsRecording();
    }

    bool PostProcessPass::RenderFXAA(RHICommandBuffer& cmd,
                                     nri::Descriptor* inputSRV,
                                     nri::Texture* outputTarget,
                                     nri::Descriptor* outputRTV,
                                     uint32_t width, uint32_t height,
                                     nri::Format outFormat,
                                     const RHIFXAAConstants& constants,
                                     nri::Descriptor* depthSRV,
                                     RHIBuffer* frameConstants) {
        if (!IsInitialized() || !inputSRV || !outputTarget || !outputRTV || width == 0 || height == 0) return false;

        auto* constantBuffer = frameConstants ? frameConstants : m_FXAAConstantRing.AcquireIdle();
        if (!constantBuffer || !constantBuffer->UpdateData(&constants, sizeof(RHIFXAAConstants)) ||
            !m_FXAADescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* fxaaPool = m_FXAADescriptorRing.GetActivePool();
        auto* fxaaSet = m_FXAADescriptorRing.GetActiveSet(0);
        if (!fxaaPool || !fxaaPool->IsValid() || !fxaaSet) {
            return false;
        }
        if (!fxaaPool->UpdateTexture(fxaaSet, 0, 0, inputSRV) ||
            !fxaaPool->UpdateTexture(fxaaSet, 1, 0,
                depthSRV ? depthSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV())) {
            return false;
        }
        if (m_FXAASampler.IsValid() &&
            !fxaaPool->UpdateSampler(fxaaSet, 2, 0, m_FXAASampler.GetNative())) {
            return false;
        }

        nri::Pipeline* activePipeline = GetOrCreateFXAAPipeline(outFormat);
        if (!activePipeline) return false;

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ShaderResource, RHIResourceLayout::ColorAttachment);
        }

        nri::AttachmentDesc colorAttachment{};
        colorAttachment.descriptor = outputRTV;
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderingDesc{};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        cmd.BeginRendering(renderingDesc);

        cmd.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
        cmd.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
        cmd.SetPipeline(activePipeline);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_FXAAPipelineLayout);
        if (constantBuffer->IsValid() && constantBuffer->GetCBV()) {
            cmd.SetRootDescriptor(0, constantBuffer->GetCBV());
        }
        fxaaPool->Bind(cmd.GetNative());
        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, fxaaSet);
        cmd.Draw(3, 1, 0, 0);
        cmd.EndRendering();

        if (!RHIDevice::Get().GetResources().HasAccessValidator(cmd.GetNative())) {
            cmd.TransitionTexture(outputTarget, RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
        }
        return cmd.IsRecording();
    }

} // namespace Kite::Passes
