#include "PostProcessPass.hpp"
#include "SceneFrameState.hpp"
#include <Kite/Log.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <cmath>
#include <string>

namespace Kite::Passes {
    using namespace RHI;

    bool PostProcessPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!InitToneMapping(device) ||
            !InitFXAA(device) ||
            !InitBloom(device) ||
            !InitAutoExposure(device) ||
            !InitTAA(device)) {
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
        ranges[0].descriptorNum = 2;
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
        return m_ToneMappingConstantRing.Init(toneCBDesc);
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

    bool PostProcessPass::RenderToneMapping(RHICommandBuffer& cmd,
                                            nri::Descriptor* inputHDR_SRV,
                                            nri::Texture* outputTarget,
                                            nri::Descriptor* outputRTV,
                                            uint32_t width, uint32_t height,
                                            nri::Format outFormat,
                                            const RHIToneMappingConstants& constants,
                                            RHIBuffer* frameConstants,
                                            nri::Descriptor* exposureSRV) {
        if (!IsInitialized() || !inputHDR_SRV || !outputTarget || !outputRTV || width == 0 || height == 0) return false;

        auto* constantBuffer = frameConstants ? frameConstants : m_ToneMappingConstantRing.AcquireIdle();
        if (!constantBuffer || !constantBuffer->UpdateData(&constants, sizeof(RHIToneMappingConstants)) ||
            !m_ToneMappingDescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* tonePool = m_ToneMappingDescriptorRing.GetActivePool();
        auto* toneSet = m_ToneMappingDescriptorRing.GetActiveSet(0);
        if (!tonePool || !tonePool->IsValid() || !toneSet) {
            return false;
        }
        if (!tonePool->UpdateTexture(toneSet, 0, 0, inputHDR_SRV) ||
            !tonePool->UpdateTexture(toneSet, 0, 1, exposureSRV ? exposureSRV : inputHDR_SRV)) {
            return false;
        }
        if (m_ToneMappingSampler.IsValid() &&
            !tonePool->UpdateSampler(toneSet, 1, 0, m_ToneMappingSampler.GetNative())) {
            return false;
        }

        nri::Pipeline* activePipeline = GetOrCreateToneMappingPipeline(outFormat);
        if (!activePipeline) return false;

        cmd.TransitionTexture(outputTarget, RHIResourceLayout::ShaderResource, RHIResourceLayout::ColorAttachment);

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

        cmd.TransitionTexture(outputTarget, RHIResourceLayout::ShaderResource, RHIResourceLayout::ColorAttachment);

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

    RenderPassResult PostProcessPass::Configure(const RenderPassContext&) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("PostProcessPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value()) {
            return {RenderPassStatus::Disabled, "PostProcessPass: disabled"};
        }
        return {};
    }

    void PostProcessPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value()) return;
        Declare(graph, m_Frame->Resources);
    }

    RenderPassResult PostProcessPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value()) {
            return RenderPassResult::Failed("PostProcessPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& f = *m_Frame;
        if (f.UseBloom) {
            if (!m_Recorder.PrepareUniform("BloomApply", sizeof(RHIBloomConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare BloomApply uniform");
            }
            for (uint32_t level = 0; level < f.Resources.Bloom.size(); ++level) {
                if (!m_Recorder.PrepareUniform("BloomDown" + std::to_string(level), sizeof(RHIBloomConstants))) {
                    return RenderPassResult::Failed("PostProcessPass: failed to prepare BloomDown uniform");
                }
            }
            for (int level = static_cast<int>(f.Resources.Bloom.size()) - 2; level >= 0; --level) {
                if (!m_Recorder.PrepareUniform("BloomUp" + std::to_string(level), sizeof(RHIBloomConstants))) {
                    return RenderPassResult::Failed("PostProcessPass: failed to prepare BloomUp uniform");
                }
            }
        }
        if (f.UseAutoExposure &&
            (!m_Recorder.PrepareUniform("AutoExposureHistogramClear", sizeof(RHIExposureConstants)) ||
             !m_Recorder.PrepareUniform("AutoExposureHistogram", sizeof(RHIExposureConstants)) ||
             !m_Recorder.PrepareUniform("AutoExposure", sizeof(RHIExposureConstants)))) {
            return RenderPassResult::Failed("PostProcessPass: failed to prepare AutoExposure uniforms");
        }
        if (f.UseTAA) {
            nri::Descriptor* taaVelSRV = (f.UseVelocity && f.VelocityTexture && f.VelocityTexture->IsValid())
                ? f.VelocityTexture->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            nri::Descriptor* taaReactSRV = (f.UseReactive && f.ReactiveTexture && f.ReactiveTexture->IsValid())
                ? f.ReactiveTexture->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            auto* currentTex = f.TAAInputTarget ? f.TAAInputTarget
                : ((f.UseToneMap && f.IntermediateHDRTarget) ? f.IntermediateHDRTarget : f.OpaqueColor);
            auto* taaDepthTex = f.TAADepthInputTarget ? f.TAADepthInputTarget : f.OpaqueDepth;
            nri::Descriptor* motionPrevSRV = (f.UseVelocity && f.MotionPreviousDepth)
                ? f.MotionPreviousDepth->GetSRV() : (taaDepthTex ? taaDepthTex->GetSRV() : nullptr);
            if (!currentTex || !taaDepthTex || !f.HistoryRead || !f.HistoryDepth || !taaVelSRV || !taaReactSRV ||
                (f.UseVelocity && !f.MotionPreviousDepth) ||
                !PrepareTAADescriptors(currentTex->GetSRV(), taaDepthTex->GetSRV(), f.HistoryRead->GetSRV(),
                                       taaVelSRV, taaReactSRV, f.HistoryDepth->GetSRV(), motionPrevSRV) ||
                !m_Recorder.PrepareUniform("TAAResolve", sizeof(RHITAAConstants))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare TAA descriptor/uniform");
            }
            if (context.Graph) {
                auto* taaSet = GetTAADescriptorSet();
                if (!taaSet ||
                    !context.Graph->DeclareRead("TAAResolve", taaSet) ||
                    !context.Graph->DeclareRead("TAAResolve", currentTex->GetSRV()) ||
                    !context.Graph->DeclareRead("TAAResolve", taaDepthTex->GetSRV()) ||
                    !context.Graph->DeclareRead("TAAResolve", f.HistoryRead->GetSRV()) ||
                    !context.Graph->DeclareRead("TAAResolve", f.HistoryDepth->GetSRV()) ||
                    (f.UseVelocity && !context.Graph->DeclareRead("TAAResolve", f.MotionPreviousDepth->GetSRV())) ||
                    !context.Graph->DeclareRead("TAAResolve", taaVelSRV) ||
                    !context.Graph->DeclareRead("TAAResolve", taaReactSRV)) {
                    return RenderPassResult::Failed("PostProcessPass: failed to declare TAA reads");
                }
            }
        }
        if (f.UseToneMap &&
            !m_Recorder.PrepareUniform("ToneMapping", sizeof(RHIToneMappingConstants))) {
            return RenderPassResult::Failed("PostProcessPass: failed to prepare ToneMapping uniform");
        }
        if (f.UseToneMap && f.UseAutoExposure && context.Graph && f.Targets && f.Targets->GetExposure() &&
            !context.Graph->DeclareRead("ToneMapping", f.Targets->GetExposure()->GetSRV())) {
            return RenderPassResult::Failed("PostProcessPass: failed to declare ToneMapping exposure read");
        }
        if (f.UseFXAA && !f.UseTAA) {
            if (!m_Recorder.PrepareUniform("FXAA", sizeof(RHIFXAAConstants)) ||
                (context.Graph && !context.Graph->DeclareRead("FXAA", RHIMaterial::GetDefaultWhiteTexture()->GetSRV()))) {
                return RenderPassResult::Failed("PostProcessPass: failed to prepare FXAA");
            }
        }
        return {};
    }

    RenderPassResult PostProcessPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Settings) {
            return RenderPassResult::Failed("PostProcessPass: missing frame inputs");
        }
        const auto& f = *m_Frame;
        if (f.FrameState) {
            f.FrameState->ObserveMaterialGenerationOnce();
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t localDraw = 0;
        uint32_t& dispatchRef = f.DispatchCount ? *f.DispatchCount : localDispatch;
        uint32_t& drawRef = f.DrawCallCount ? *f.DrawCallCount : localDraw;
        const TemporalHistorySelection& activeTemporal = (f.FrameState && f.FrameState->TemporalSelection)
            ? *f.FrameState->TemporalSelection
            : f.TemporalSelection;
        const glm::mat4 prevUnjitteredVP = (f.FrameState && context.View)
            ? context.View->Temporal().GetPreviousUnjitteredViewProjection()
            : f.PreviousUnjitteredViewProjectionZO;
        const PostProcessRecordInputs inputs{
            *f.Settings, f.Targets, activeTemporal,
            f.ViewProjectionZO, f.UnjitteredViewProjectionZO, prevUnjitteredVP,
            f.SceneTarget, f.SceneTargetRTV, f.ColorTarget, f.ColorRTV,
            f.SceneTargetFormat, f.ColorOutputFormat, f.Width, f.Height,
            f.JitterX, f.JitterY, f.DeltaTime, f.ResetAutoExposure,
            f.UseBloom, f.UseAutoExposure, f.UseTAA, f.UseVelocity, f.UseReactive,
            f.UseToneMap, f.UseFXAA && !f.UseTAA,
            f.HistoryRead, f.HistoryWrite, f.VelocityTexture, f.ReactiveTexture,
            f.HistoryDepth, f.MotionPreviousDepth,
            f.OpaqueColor, f.OpaqueDepth,
            f.IntermediateHDRTarget, f.IntermediateFXAATarget, f.TAADepthTarget,
            dispatchRef, drawRef,
            f.ExplicitTargets, f.AutoExposureNeedsCopy, f.BloomNeedsCopy,
            f.TAANeedsSourceCopy, f.TAANeedsDepthCopy, f.TAACopyColorToScene,
            f.ExposureInputTarget, f.BloomInputTarget, f.BloomOutputTarget,
            f.TAAInputTarget, f.TAADepthInputTarget, f.ToneMapInputTarget, f.BloomTargets};
        return Record(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("PostProcessPass: recording failed");
    }

    void PostProcessPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void PostProcessPass::Declare(RenderGraph& graph, const PostProcessResources& r) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        const bool aeNeedsCopy = r.ExplicitTargets ? r.AutoExposureNeedsCopy : !r.UseToneMap;
        const bool bloomNeedsCopy = r.ExplicitTargets ? r.BloomNeedsCopy : true;
        const bool taaSourceCopy = r.ExplicitTargets ? r.TAANeedsSourceCopy : !r.UseToneMap;
        const bool taaDepthCopy = r.ExplicitTargets ? r.TAANeedsDepthCopy : true;
        const bool taaCopyColor = r.ExplicitTargets ? r.TAACopyColorToScene : true;
        const auto bloomOutputRes = r.ExplicitTargets ? r.BloomOutput : r.SceneColor;
        const auto taaSourceRes = r.ExplicitTargets ? r.TAAInput : (r.UseToneMap ? r.HDR : r.TAAColor);
        const auto taaDepthRes = r.ExplicitTargets ? r.TAADepthInput : r.TAADepth;
        const auto toneMapSourceRes = r.ExplicitTargets ? r.ToneMapInput : r.HDR;

        if (r.UseAutoExposure) {
            if (aeNeedsCopy) graph.AddPass("AutoExposureCopy", {
                {r.SceneColor, Layout::CopySource}, {r.ExposureInput, Layout::CopyDest, Access::Write}});
            graph.AddPass("AutoExposureHistogramClear", {
                {r.ExposureInput, Layout::ShaderResource},
                {r.ExposureHistogram, Layout::ShaderResourceStorage, Access::Write}});
            graph.AddPass("AutoExposureHistogram", {
                {r.ExposureInput, Layout::ShaderResource},
                {r.ExposureHistogram, Layout::ShaderResourceStorage, Access::ReadWrite}});
            graph.AddPass("AutoExposure", {
                {r.ExposureHistogram, Layout::ShaderResource},
                {r.ExposureOutput, Layout::ShaderResourceStorage,
                 r.ResetExposure ? Access::Write : Access::ReadWrite}});
        }
        if (r.UseBloom) {
            if (bloomNeedsCopy) {
                graph.AddPass("BloomCopy", {{r.SceneColor, Layout::CopySource}, {r.BloomInput, Layout::CopyDest, Access::Write}});
            }
            for (uint32_t level = 0; level < r.Bloom.size(); ++level) {
                graph.AddPass("BloomDown" + std::to_string(level), {
                    {level == 0 ? r.BloomInput : r.Bloom[level - 1], Layout::ShaderResource},
                    {r.Bloom[level], Layout::ShaderResourceStorage, Access::Write}});
            }
            for (int level = static_cast<int>(r.Bloom.size()) - 2; level >= 0; --level) {
                graph.AddPass("BloomUp" + std::to_string(level), {
                    {r.Bloom[level + 1], Layout::ShaderResource},
                    {r.Bloom[level], Layout::ColorAttachment, Access::ReadWrite, Load::Load}});
            }
            graph.AddPass("BloomApply", {
                {r.Bloom[0], Layout::ShaderResource}, {r.BloomInput, Layout::ShaderResource},
                {bloomOutputRes, Layout::ColorAttachment, Access::Write, Load::Clear}});
        }
        if (r.UseTAA) {
            if (taaSourceCopy) {
                graph.AddPass("TAASourceCopy", {
                    {r.SceneColor, Layout::CopySource},
                    {r.TAAColor, Layout::CopyDest, Access::Write}});
            }
            if (taaDepthCopy) {
                graph.AddPass("TAADepthCopy", {
                    {r.SceneDepth, Layout::CopySource},
                    {taaDepthRes, Layout::CopyDest, Access::Write}});
            }
            std::vector<RenderGraph::Use> taaUses = {
                {taaSourceRes, Layout::ShaderResource}, {taaDepthRes, Layout::ShaderResource},
                {r.TAAHistoryRead, Layout::ShaderResource},
                {r.TAAHistoryDepth, Layout::ShaderResource},
                {r.TAAHistoryWrite, Layout::ColorAttachment, Access::Write, Load::Clear}
            };
            if (r.UseVelocity) {
                taaUses.push_back({r.TAAVelocity, Layout::ShaderResource});
                taaUses.push_back({r.TAAMotionPreviousDepth, Layout::ShaderResource});
            }
            if (r.UseReactive) {
                taaUses.push_back({r.TAAReactive, Layout::ShaderResource});
            }
            graph.AddPass("TAAResolve", std::move(taaUses));
            std::vector<RenderGraph::Use> taaCopyUses;
            if (taaCopyColor) {
                taaCopyUses.push_back({r.TAAHistoryWrite, Layout::CopySource});
                taaCopyUses.push_back({r.UseToneMap ? r.HDR : r.SceneColor, Layout::CopyDest, Access::Write});
            }
            taaCopyUses.push_back({taaDepthRes, Layout::CopySource});
            taaCopyUses.push_back({r.TAAHistoryDepth, Layout::CopyDest, Access::Write});
            graph.AddPass("TAACopy", std::move(taaCopyUses));
        }
        if (r.UseToneMap) {
            if (r.UseAutoExposure) graph.AddPass("ToneMapping", {
                {toneMapSourceRes, Layout::ShaderResource}, {r.ExposureOutput, Layout::ShaderResource},
                {r.UseFXAA ? r.FXAA : r.Output, Layout::ColorAttachment, Access::Write, Load::Clear}});
            else graph.AddPass("ToneMapping", {
                {toneMapSourceRes, Layout::ShaderResource},
                {r.UseFXAA ? r.FXAA : r.Output, Layout::ColorAttachment, Access::Write, Load::Clear}});
        }
        if (r.UseFXAA && !r.UseTAA) graph.AddPass("FXAA", {
            {r.FXAA, Layout::ShaderResource}, {r.Output, Layout::ColorAttachment, Access::Write, Load::Clear}});
    }

    bool PostProcessPass::Record(RHICommandBuffer& commands,
                                 const PostProcessRecordInputs& i,
                                 PassRecorder& recorder) {
        if (!IsInitialized()) return false;
        const auto& settings = i.Settings;
        const auto& viewTargets = i.Targets;
        const auto& temporalSelection = i.TemporalSelection;
        auto* sceneTargetTexture = i.SceneTarget;
        auto* sceneTargetRTV = i.SceneTargetRTV;
        auto* colorTarget = i.ColorTarget;
        auto* colorRTV = i.ColorRTV;
        const auto sceneTargetFormat = i.SceneTargetFormat;
        const auto width = i.Width, height = i.Height;
        const auto jitterX = i.JitterX, jitterY = i.JitterY;
        const bool useBloom = i.UseBloom, useAutoExposure = i.UseAutoExposure;
        const bool useTAA = i.UseTAA, useVelocity = i.UseVelocity, useReactive = i.UseReactive, useToneMap = i.UseToneMap;
        const bool useFXAA = i.UseFXAA && !useTAA;
        auto* historyRead = i.HistoryRead;
        auto* historyWrite = i.HistoryWrite;
        auto& dispatchCount = i.DispatchCount;
        auto beginPass = [&](std::string_view name) { return recorder.BeginPass(name); };
        auto passUniform = [&]() -> RHI::RHIBuffer& { return recorder.Uniform(); };
        auto bindDescriptorSet = [&](uint32_t index, nri::DescriptorSet* set,
                                     nri::BindPoint point = nri::BindPoint::GRAPHICS) {
            return recorder.BindDescriptor(index, set, point);
        };
        auto beginRendering = [&](const nri::RenderingDesc& desc) { recorder.BeginRendering(desc); };
        auto endRendering = [&]() { recorder.EndRendering(); };

        // 7b. Histogram-based eye adaptation runs on clean linear HDR BEFORE Bloom/UI
        if (useAutoExposure) {
            if (!IsAutoExposureReady()) return false;
            if (!m_AutoExposureDescriptorRing.EnsureIdleSlot(false)) return false;
            auto* aePool = m_AutoExposureDescriptorRing.GetActivePool();
            auto* aeHistTexSet = m_AutoExposureDescriptorRing.GetActiveSet(0);
            auto* aeHistStorSet = m_AutoExposureDescriptorRing.GetActiveSet(1);
            auto* aeTexSet = m_AutoExposureDescriptorRing.GetActiveSet(2);
            auto* aeStorSet = m_AutoExposureDescriptorRing.GetActiveSet(3);
            if (!aePool || !aeHistTexSet || !aeHistStorSet || !aeTexSet || !aeStorSet) return false;
            const bool aeNeedsCopy = i.ExplicitTargets ? i.AutoExposureNeedsCopy : !useToneMap;
            if (aeNeedsCopy) {
                if (!i.OpaqueColor || !beginPass("AutoExposureCopy")) return false;
                commands.CopyTexture(*i.OpaqueColor->GetNative(), nullptr, *sceneTargetTexture, nullptr);
            }
            RHITexture* exposureSource = i.ExposureInputTarget ? i.ExposureInputTarget
                : (useToneMap && i.IntermediateHDRTarget ? i.IntermediateHDRTarget : i.OpaqueColor);
            auto* exposureHistogram = &m_AutoExposureHistogram;
            auto* exposureTarget = viewTargets ? viewTargets->GetExposure() : nullptr;
            if (!exposureSource || !exposureHistogram->IsValid() || !exposureTarget) return false;

            const uint32_t exposureWidth = useToneMap && exposureSource ? exposureSource->GetWidth() : width;
            const uint32_t exposureHeight = useToneMap && exposureSource ? exposureSource->GetHeight() : height;
            RHIExposureConstants exposureConstants{};
            exposureConstants.ScreenSize = glm::vec4(
                static_cast<float>(exposureWidth),
                static_cast<float>(exposureHeight),
                1.0f / static_cast<float>(std::max(exposureWidth, 1u)),
                1.0f / static_cast<float>(std::max(exposureHeight, 1u)));
            exposureConstants.ExposureParams = glm::vec4(
                AutoExposureContract::MinLogLuminance,
                AutoExposureContract::MaxLogLuminance,
                std::max(settings.AutoExposureSpeed, 0.0f),
                (std::isfinite(i.DeltaTime) && i.DeltaTime > 0.0f) ? i.DeltaTime : 0.0f);
            exposureConstants.ExposureLimits = glm::vec4(
                settings.AutoExposureMin,
                settings.AutoExposureMax,
                settings.AutoExposureKeyValue,
                i.ResetAutoExposure ? 1.0f : 0.0f);
            exposureConstants.ExposureFallback = glm::vec4(settings.Exposure, 0.0f, 0.0f, 0.0f);

            if (!beginPass("AutoExposureHistogramClear")) return false;
            if (!passUniform().UpdateData(&exposureConstants, sizeof(RHIExposureConstants))) return false;
            if (!aePool->UpdateTexture(aeHistTexSet, 0, 0, exposureSource->GetSRV()) ||
                !aePool->UpdateSampler(aeHistTexSet, 1, 0, m_AutoExposureSampler.GetNative()) ||
                !aePool->UpdateStorageTexture(aeHistStorSet, 0, 0, exposureHistogram->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_AutoExposureClearPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_AutoExposureHistPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            aePool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, aeHistTexSet, nri::BindPoint::COMPUTE) ||
                !bindDescriptorSet(1, aeHistStorSet, nri::BindPoint::COMPUTE)) return false;
            commands.Dispatch(1, 1, 1); ++dispatchCount;

            if (!beginPass("AutoExposureHistogram")) return false;
            if (!passUniform().UpdateData(&exposureConstants, sizeof(RHIExposureConstants))) return false;
            commands.SetPipeline(m_AutoExposureHistogramPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_AutoExposureHistPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            aePool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, aeHistTexSet, nri::BindPoint::COMPUTE) ||
                !bindDescriptorSet(1, aeHistStorSet, nri::BindPoint::COMPUTE)) return false;
            commands.Dispatch((exposureWidth + 15u) / 16u, (exposureHeight + 15u) / 16u, 1u); ++dispatchCount;

            if (!beginPass("AutoExposure")) return false;
            if (!passUniform().UpdateData(&exposureConstants, sizeof(RHIExposureConstants))) return false;
            if (!aePool->UpdateTexture(aeTexSet, 0, 0, exposureHistogram->GetSRV()) ||
                !aePool->UpdateStorageTexture(aeStorSet, 0, 0, exposureTarget->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_AutoExposurePipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_AutoExposurePipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            aePool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, aeTexSet, nri::BindPoint::COMPUTE) ||
                !bindDescriptorSet(1, aeStorSet, nri::BindPoint::COMPUTE)) return false;
            commands.Dispatch(1, 1, 1); ++dispatchCount;
        }

        auto* bloomInputTex = i.BloomInputTarget ? i.BloomInputTarget : i.OpaqueColor;
        auto getBloomTarget = [&](uint32_t level) -> RHITexture* {
            return (level < 6u && i.BloomTargets[level]) ? i.BloomTargets[level]
                : (viewTargets ? viewTargets->GetBloom(level) : nullptr);
        };
        if (useBloom && bloomInputTex && bloomInputTex->IsValid()) {
            if (!IsBloomReady() || !m_BloomDescriptorRing.EnsureIdleSlot(false)) return false;
            auto* bloomPool = m_BloomDescriptorRing.GetActivePool();
            auto& bloomSets = m_BloomDescriptorRing.GetActiveSets();
            if (!bloomPool || bloomSets.size() < 28u) return false;
            auto* bloomApplySet = bloomSets[0];
            const bool bloomNeedsCopy = i.ExplicitTargets ? i.BloomNeedsCopy : true;
            if (bloomNeedsCopy) {
                if (!beginPass("BloomCopy")) return false;
                commands.CopyTexture(*bloomInputTex->GetNative(), nullptr, *sceneTargetTexture, nullptr);
            }
            uint32_t bloomPassIndex = 0;
            auto makeBloomConstants = [&](uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH, float mode) {
                RHIBloomConstants c{};
                const float safeDstW = static_cast<float>(std::max(dstW, 1u));
                const float safeDstH = static_cast<float>(std::max(dstH, 1u));
                const float safeSrcW = static_cast<float>(std::max(srcW, 1u));
                const float safeSrcH = static_cast<float>(std::max(srcH, 1u));
                c.ScreenSize = glm::vec4(safeDstW, safeDstH, 1.0f / safeDstW, 1.0f / safeDstH);
                c.BloomParams = glm::vec4(
                    std::max(settings.BloomThreshold, 0.0f),
                    std::max(settings.BloomIntensity, 0.0f),
                    std::max(settings.BloomKnee, 0.0f),
                    mode);
                c.BloomTint = glm::vec4(
                    glm::max(settings.BloomTint, glm::vec3(0.0f)),
                    std::max(settings.BloomRadius, 0.25f));
                c.SourceSize = glm::vec4(safeSrcW, safeSrcH, 1.0f / safeSrcW, 1.0f / safeSrcH);
                return c;
            };
            auto dispatchBloomDown = [&](std::string_view passName, RHITexture* source, RHITexture* destination, uint32_t level) -> bool {
                if (!source || !destination || !source->IsValid() || !destination->IsValid()) {
                    KITE_CORE_ERROR("Bloom pass {0}: invalid source/destination", passName);
                    return false;
                }
                if (!beginPass(passName)) return false;
                const RHIBloomConstants bloomConstants = makeBloomConstants(
                    source->GetWidth(), source->GetHeight(),
                    destination->GetWidth(), destination->GetHeight(),
                    level == 0u ? 0.0f : 1.0f);
                if (!passUniform().UpdateData(&bloomConstants, sizeof(RHIBloomConstants))) {
                    KITE_CORE_ERROR("Bloom pass {0}: constant update failed", passName);
                    return false;
                }
                if (bloomPassIndex >= 11u) return false;
                auto* textureSet = bloomSets[1u + bloomPassIndex];
                auto* storageSet = bloomSets[12u + bloomPassIndex++];
                if (!bloomPool->UpdateTexture(textureSet, 0, 0, source->GetSRV()) ||
                    !bloomPool->UpdateStorageTexture(storageSet, 0, 0, destination->GetUAV())) {
                    KITE_CORE_ERROR("Bloom pass {0}: descriptor update failed", passName);
                    return false;
                }
                if (m_BloomSampler.IsValid() &&
                    !bloomPool->UpdateSampler(textureSet, 1, 0, m_BloomSampler.GetNative())) {
                    return false;
                }
                commands.SetPipeline(m_BloomComputePipeline);
                commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_BloomComputePipelineLayout);
                commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
                bloomPool->Bind(commands.GetNative());
                if (!bindDescriptorSet(0, textureSet, nri::BindPoint::COMPUTE) ||
                    !bindDescriptorSet(1, storageSet, nri::BindPoint::COMPUTE)) {
                    return false;
                }
                commands.Dispatch((destination->GetWidth() + 7) / 8, (destination->GetHeight() + 7) / 8, 1); ++dispatchCount;
                return true;
            };
            for (uint32_t level = 0; level < BloomContract::PyramidLevels; ++level) {
                auto* source = level == 0 ? bloomInputTex : getBloomTarget(level - 1);
                if (!dispatchBloomDown("BloomDown" + std::to_string(level), source, getBloomTarget(level), level)) return false;
            }
            for (int level = static_cast<int>(BloomContract::PyramidLevels) - 2; level >= 0; --level) {
                const uint32_t lvl = static_cast<uint32_t>(level);
                RHITexture* source = getBloomTarget(lvl + 1u);
                RHITexture* destination = getBloomTarget(lvl);
                if (!source || !destination || !source->IsValid() || !destination->IsValid() || !destination->GetRTV()) return false;
                if (!beginPass("BloomUp" + std::to_string(level))) return false;
                const RHIBloomConstants upConstants = makeBloomConstants(
                    source->GetWidth(), source->GetHeight(),
                    destination->GetWidth(), destination->GetHeight(),
                    2.0f);
                if (!passUniform().UpdateData(&upConstants, sizeof(RHIBloomConstants))) return false;
                if (lvl >= 5u) return false;
                auto* upsampleSet = bloomSets[23u + lvl];
                if (!bloomPool->UpdateTexture(upsampleSet, 0, 0, source->GetSRV()) ||
                    !bloomPool->UpdateTexture(upsampleSet, 1, 0, source->GetSRV())) return false;
                if (m_BloomSampler.IsValid() &&
                    !bloomPool->UpdateSampler(upsampleSet, 2, 0, m_BloomSampler.GetNative())) return false;
                nri::Pipeline* upsamplePipeline = m_BloomUpsamplePipelineHDR;
                if (!upsamplePipeline) return false;

                nri::AttachmentDesc upAttachment{};
                upAttachment.descriptor = destination->GetRTV();
                upAttachment.loadOp = nri::LoadOp::LOAD;
                upAttachment.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc upRenderingDesc{};
                upRenderingDesc.colors = &upAttachment;
                upRenderingDesc.colorNum = 1;

                beginRendering(upRenderingDesc);
                const uint32_t dstW = destination->GetWidth();
                const uint32_t dstH = destination->GetHeight();
                commands.SetViewport({0.0f, 0.0f, static_cast<float>(dstW), static_cast<float>(dstH), 0.0f, 1.0f});
                commands.SetScissor({0, 0, static_cast<nri::Dim_t>(dstW), static_cast<nri::Dim_t>(dstH)});
                commands.SetPipeline(upsamplePipeline);
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_BloomApplyPipelineLayout);
                commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
                bloomPool->Bind(commands.GetNative());
                if (!bindDescriptorSet(0, upsampleSet)) {
                    endRendering();
                    return false;
                }
                commands.Draw(3, 1, 0, 0);
                endRendering();
            }

            if (!beginPass("BloomApply")) return false;
            auto* bloom0 = getBloomTarget(0);
            if (!bloom0 || !bloom0->IsValid()) return false;
            const RHIBloomConstants applyConstants = makeBloomConstants(
                bloom0->GetWidth(), bloom0->GetHeight(), width, height, 3.0f);
            if (!passUniform().UpdateData(&applyConstants, sizeof(applyConstants))) return false;
            if (!bloomPool->UpdateTexture(bloomApplySet, 0, 0, bloom0->GetSRV())) return false;
            if (!bloomPool->UpdateTexture(bloomApplySet, 1, 0, bloomInputTex->GetSRV())) return false;
            if (m_BloomSampler.IsValid() &&
                !bloomPool->UpdateSampler(bloomApplySet, 2, 0, m_BloomSampler.GetNative())) {
                return false;
            }

            nri::Pipeline* bloomPipeline = GetOrCreateBloomApplyPipeline(sceneTargetFormat);
            if (!bloomPipeline) return false;

            nri::AttachmentDesc bloomColorAttachment{};
            bloomColorAttachment.descriptor = i.BloomOutputTarget ? i.BloomOutputTarget->GetRTV() : sceneTargetRTV;
            if (!bloomColorAttachment.descriptor) return false;
            bloomColorAttachment.loadOp = nri::LoadOp::CLEAR;
            bloomColorAttachment.storeOp = nri::StoreOp::STORE;
            bloomColorAttachment.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            nri::RenderingDesc bloomRenderingDesc{};
            bloomRenderingDesc.colors = &bloomColorAttachment;
            bloomRenderingDesc.colorNum = 1;

            beginRendering(bloomRenderingDesc);
            commands.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
            commands.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
            commands.SetPipeline(bloomPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_BloomApplyPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            bloomPool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, bloomApplySet)) {
                endRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            endRendering();
        }

        // 7d. Temporal Anti-Aliasing (TAA) Pass
        if (useTAA && historyRead && historyWrite) {
            auto* taaDepthTex = i.TAADepthInputTarget ? i.TAADepthInputTarget : i.OpaqueDepth;
            auto* taaInputTex = i.TAAInputTarget ? i.TAAInputTarget
                : ((useToneMap && i.IntermediateHDRTarget) ? i.IntermediateHDRTarget : i.OpaqueColor);
            if (!IsTAAReady() || !taaInputTex || !taaDepthTex || !i.TAADepthTarget) return false;
            if (!PrepareTAADescriptorSet()) return false;
            auto* taaPool = m_TAADescriptorRing.GetActivePool();
            auto* taaSet = m_TAADescriptorRing.GetActiveSet(0);
            if (!taaPool || !taaSet) return false;
            const bool taaSourceCopy = i.ExplicitTargets ? i.TAANeedsSourceCopy : !useToneMap;
            const bool taaDepthCopy = i.ExplicitTargets ? i.TAANeedsDepthCopy : true;
            const bool taaCopyColor = i.ExplicitTargets ? i.TAACopyColorToScene : true;
            if (taaSourceCopy) {
                if (!i.OpaqueColor || !beginPass("TAASourceCopy")) return false;
                commands.CopyTexture(*i.OpaqueColor->GetNative(), nullptr, *sceneTargetTexture, nullptr);
            }
            if (taaDepthCopy) {
                if (!beginPass("TAADepthCopy")) return false;
                commands.CopyTexture(*taaDepthTex->GetNative(), nullptr, *i.TAADepthTarget, nullptr);
            }

            if (!beginPass("TAAResolve")) return false;
            RHITAAConstants taaConstants{};
            taaConstants.InvViewProj = glm::inverse(i.UnjitteredViewProjectionZO);
            taaConstants.PrevViewProj = temporalSelection.HistoryValid
                ? i.PreviousUnjitteredViewProjectionZO
                : i.UnjitteredViewProjectionZO;
            taaConstants.ScreenSize = glm::vec4(static_cast<float>(width), static_cast<float>(height),
                                                1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
            taaConstants.TAAParams = glm::vec4(jitterX, jitterY, settings.TAAFeedbackMin, settings.TAAFeedbackMax);
            const bool hasVelocitySRV = useVelocity && i.VelocityTexture && i.VelocityTexture->IsValid() && i.VelocityTexture->GetSRV() != nullptr;
            const bool hasReactiveSRV = useReactive && i.ReactiveTexture && i.ReactiveTexture->IsValid() && i.ReactiveTexture->GetSRV() != nullptr;
            taaConstants.Reserved[0] = glm::vec4(
                temporalSelection.HistoryValid ? 1.0f : 0.0f,
                hasVelocitySRV ? 1.0f : 0.0f,
                hasReactiveSRV ? 1.0f : 0.0f,
                0.02f);
            taaConstants.Reserved[1] = glm::vec4(temporalSelection.PreviousJitter, 0.0f, 0.0f);
            if (!passUniform().UpdateData(&taaConstants, sizeof(RHITAAConstants))) return false;

            nri::Descriptor* currentSRV = taaInputTex->GetSRV();
            nri::Descriptor* depthSRV = taaDepthTex->GetSRV();
            nri::Descriptor* velocitySRV = hasVelocitySRV
                ? i.VelocityTexture->GetSRV()
                : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            nri::Descriptor* reactiveSRV = hasReactiveSRV
                ? i.ReactiveTexture->GetSRV()
                : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
            if (!taaPool->UpdateTexture(taaSet, 0, 0, currentSRV) ||
                !taaPool->UpdateTexture(taaSet, 1, 0, depthSRV) ||
                !taaPool->UpdateTexture(taaSet, 2, 0, historyRead->GetSRV()) ||
                !taaPool->UpdateTexture(taaSet, 3, 0, velocitySRV) ||
                !taaPool->UpdateTexture(taaSet, 4, 0, reactiveSRV) ||
                !taaPool->UpdateTexture(taaSet, 5, 0, i.HistoryDepth->GetSRV()) ||
                !taaPool->UpdateTexture(taaSet, 6, 0,
                    hasVelocitySRV ? i.MotionPreviousDepth->GetSRV() : depthSRV)) {
                return false;
            }
            if (!taaPool->UpdateSampler(taaSet, 7, 0, m_TAALinearSampler.GetNative()) ||
                !taaPool->UpdateSampler(taaSet, 8, 0, m_TAAPointSampler.GetNative())) {
                return false;
            }

            nri::Pipeline* taaPipeline = GetOrCreateTAAPipeline(ToNRIFormat(historyWrite->GetFormat()));
            if (!taaPipeline) return false;

            nri::AttachmentDesc taaColorAttachment{};
            taaColorAttachment.descriptor = historyWrite->GetRTV();
            taaColorAttachment.loadOp = nri::LoadOp::CLEAR;
            taaColorAttachment.storeOp = nri::StoreOp::STORE;
            taaColorAttachment.clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            nri::RenderingDesc taaRenderingDesc{};
            taaRenderingDesc.colors = &taaColorAttachment;
            taaRenderingDesc.colorNum = 1;

            beginRendering(taaRenderingDesc);
            commands.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
            commands.SetScissor({0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height)});
            commands.SetPipeline(taaPipeline);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_TAAPipelineLayout);
            commands.SetRootDescriptor(0, passUniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
            taaPool->Bind(commands.GetNative());
            if (!bindDescriptorSet(0, taaSet)) {
                endRendering();
                return false;
            }
            commands.Draw(3, 1, 0, 0);
            endRendering();

            if (!beginPass("TAACopy")) return false;
            if (taaCopyColor) {
                commands.CopyTexture(*sceneTargetTexture, nullptr, *historyWrite->GetNative(), nullptr);
            }
            commands.CopyTexture(*i.HistoryDepth->GetNative(), nullptr, *taaDepthTex->GetNative(), nullptr);
        }

        // 8. Post-Processing Tone Mapping Pass
        auto* toneMapInputTex = i.ToneMapInputTarget ? i.ToneMapInputTarget : i.IntermediateHDRTarget;
        if (useToneMap && toneMapInputTex && toneMapInputTex->IsValid()) {
            if (!beginPass("ToneMapping")) return false;
            RHIToneMappingConstants toneConstants{};
            toneConstants.Params = glm::vec4(settings.Exposure, settings.Gamma, static_cast<float>(settings.ToneMappingMode), settings.WhitePoint);
            toneConstants.ColorGrading = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
            toneConstants.Reserved[0].x = useAutoExposure ? 1.0f : 0.0f;

            nri::Texture* toneOutTexture = colorTarget;
            nri::Descriptor* toneOutRTV = colorRTV;
            if (useFXAA && i.IntermediateFXAATarget) {
                toneOutTexture = i.IntermediateFXAATarget->GetNative();
                toneOutRTV = i.IntermediateFXAATarget->GetRTV();
            }

            if (!RenderToneMapping(commands,
                                   toneMapInputTex->GetSRV(),
                                   toneOutTexture,
                                   toneOutRTV,
                                   width, height,
                                   i.ColorOutputFormat,
                                   toneConstants, &passUniform(),
                                   useAutoExposure && viewTargets ? viewTargets->GetExposure()->GetSRV() : nullptr)) {
                return false;
            }
            ++i.DrawCallCount;
        }

        // 9. Post-Processing FXAA Pass
        if (useFXAA && i.IntermediateFXAATarget && i.IntermediateFXAATarget->IsValid()) {
            if (!beginPass("FXAA")) return false;
            RHIFXAAConstants fxaaConstants{};
            fxaaConstants.ScreenSize = glm::vec4(
                static_cast<float>(width),
                static_cast<float>(height),
                1.0f / static_cast<float>(width),
                1.0f / static_cast<float>(height)
            );
            fxaaConstants.FXAAParams = glm::vec4(settings.FXAASubpixQuality, settings.FXAAEdgeThreshold, settings.FXAAEdgeThresholdMin, 0.0f);

            if (!RenderFXAA(commands,
                            i.IntermediateFXAATarget->GetSRV(),
                            colorTarget,
                            colorRTV,
                            width, height,
                            i.ColorOutputFormat,
                            fxaaConstants, nullptr, &passUniform())) {
                return false;
            }
            ++i.DrawCallCount;
        }

        return commands.IsRecording();
    }
}
