#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "ShadowPass.hpp"
#include "SkyboxAndResolvePass.hpp"
#include "NativeForwardSource.hpp"
#include <Axle/GIService.hpp>
#include <Axle/LightingService.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialTextureCache.hpp>
#include <Axle/ReflectionService.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RHIParticleRenderer.hpp>
#include <Axle/RenderParticleData.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Axle::Passes {
    using namespace Axle::RHI;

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

        constexpr uint32_t materialSets = 4096 + 16;
        auto materialPoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(materialSets * kForwardTextureCount + 16u, materialSets);
        materialPoolDesc.MaxSamplers = 0;
        if (!m_DescriptorPool.Init(materialPoolDesc)) {
            Shutdown();
            return false;
        }

        m_DefaultDescriptorSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        if (!m_DefaultDescriptorSet) {
            Shutdown();
            return false;
        }

        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto normalTex = RHIMaterial::GetDefaultFlatNormalTexture();
        auto roughTex = RHIMaterial::GetDefaultRoughnessTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto irradianceTex = envCoordinator.GetIrradianceMap() ? envCoordinator.GetIrradianceMap() : RHIMaterial::GetDefaultIrradianceCubemap();
        auto prefilterTex = envCoordinator.GetPrefilterMap() ? envCoordinator.GetPrefilterMap() : RHIMaterial::GetDefaultPrefilterCubemap();
        auto brdfLUTTex = envCoordinator.GetBRDFLUT() ? envCoordinator.GetBRDFLUT() : RHIMaterial::GetDefaultBRDFLUT();
        if (!whiteTex || !normalTex || !roughTex || !blackTex || !irradianceTex || !prefilterTex || !brdfLUTTex) {
            Shutdown();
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
        for (uint32_t slot = 6; slot < static_cast<uint32_t>(RHITextureSlot::Count); ++slot) {
            auto fallback = RHIMaterial::GetFallbackTexture(static_cast<RHITextureSlot>(slot));
            if (!fallback || !fallback->IsValid()) {
                Shutdown();
                return false;
            }
            defaultSRVs.push_back(fallback->GetSRV());
        }
        defaultSRVs.push_back(blackTex->GetSRV());
        defaultSRVs.push_back(whiteTex->GetSRV());
        defaultSRVs.push_back(shadowPass.GetCascadedShadows().GetSRV());
        defaultSRVs.push_back(shadowPass.GetLocalShadows().GetSRV());
        if (!m_DescriptorPool.UpdateTextureRange(m_DefaultDescriptorSet, 0, 0, defaultSRVs)) {
            Shutdown();
            return false;
        }

        m_ForwardOcclusionDescriptorSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
        m_DDGICaptureOcclusionSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
        auto defaultProbePrefilter = RHIMaterial::GetDefaultPrefilterCubemap();
        if (!m_ForwardOcclusionDescriptorSet || !m_DDGICaptureOcclusionSet ||
            !defaultProbePrefilter || !InitForwardAreaLightLTC(device, m_AreaLightLTC) ||
            !m_DescriptorPool.UpdateTexture(m_ForwardOcclusionDescriptorSet, 2, 0, m_AreaLightLTC.GetSRV()) ||
            !m_DescriptorPool.UpdateTextureRange(m_ForwardOcclusionDescriptorSet, 0, 0,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !m_DescriptorPool.UpdateTextureRange(m_ForwardOcclusionDescriptorSet, 1, 0,
                {defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV(),
                 defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV()}) ||
            !m_DescriptorPool.UpdateTextureRange(m_ForwardOcclusionDescriptorSet, 3, 0,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !m_DescriptorPool.UpdateTexture(m_DDGICaptureOcclusionSet, 2, 0, m_AreaLightLTC.GetSRV()) ||
            !m_DescriptorPool.UpdateTextureRange(m_DDGICaptureOcclusionSet, 0, 0,
                {whiteTex->GetSRV(), whiteTex->GetSRV()}) ||
            !m_DescriptorPool.UpdateTextureRange(m_DDGICaptureOcclusionSet, 1, 0,
                {defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV(),
                 defaultProbePrefilter->GetSRV(), defaultProbePrefilter->GetSRV()}) ||
            !m_DescriptorPool.UpdateTextureRange(m_DDGICaptureOcclusionSet, 3, 0,
                {whiteTex->GetSRV(), whiteTex->GetSRV()})) {
            Shutdown();
            return false;
        }

        m_ForwardFogFallbackDescriptorSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!m_ForwardFogFallbackDescriptorSet || !emptyFroxel || !emptyFroxel->GetSRV() ||
            !m_DescriptorPool.UpdateTexture(m_ForwardFogFallbackDescriptorSet, 0, 0, emptyFroxel->GetSRV()) ||
            !m_DescriptorPool.UpdateTexture(m_ForwardFogFallbackDescriptorSet, 1, 0, emptyFroxel->GetSRV())) {
            Shutdown();
            return false;
        }
        m_ForwardFogSets.clear();
        for (int slot = 0; slot < 4; ++slot) {
            auto* set = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
            if (!set ||
                !m_DescriptorPool.UpdateTexture(set, 0, 0, emptyFroxel->GetSRV()) ||
                !m_DescriptorPool.UpdateTexture(set, 1, 0, emptyFroxel->GetSRV())) {
                Shutdown();
                return false;
            }
            m_ForwardFogSets.push_back(set);
        }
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
        if (!m_SceneConstantBuffer.Init(RHIBufferDesc::Constant(
                sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "SceneConstantsBuffer")) ||
            !m_LightBuffer.Init(device) ||
            !m_DefaultInstanceBuffer.Init(RHIBufferDesc::Constant(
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
        return true;
    }

    void ForwardOpaquePass::Shutdown() {
        m_LightingStage.ClearFrameInputs();
        m_Frame.reset();
        m_Recorder.Reset();

        m_ForwardFogSets.clear();
        m_ForwardFogFallbackDescriptorSet = nullptr;
        m_DisabledFogConstantBuffer.Shutdown();

        m_DDGICapturePipeline = nullptr;
        m_DDGICaptureOcclusionSet = nullptr;
        m_Pipeline = nullptr;
        m_PipelineHDR = nullptr;
        m_VertexShader = {};
        m_PixelShader = {};
        m_ReflectionPixelShader = {};
        m_SSSPixelShader = {};
        m_ReflectionSSSPixelShader = {};
        m_DDGICapturePixelShader = {};

        m_BoundLocalAtlas = {};
        m_BoundCascadeAtlas = {};
        m_DefaultInstanceBuffer.Shutdown();
        m_LightBuffer.Shutdown();
        m_SceneConstantBuffer.Shutdown();
        m_DefaultDescriptorSet = nullptr;
        m_ForwardOcclusionDescriptorSet = nullptr;
        m_AreaLightLTC.Shutdown();
        m_DescriptorPool.Shutdown();
        m_AnisoSampler.Shutdown();
        m_PipelineLayout.Shutdown();

        m_Device = nullptr;
        m_Initialized = false;
    }

    bool ForwardOpaquePass::CompileShaders(RHIDevice& device) {
        std::string shaderSource;
        auto shaderPath = FindSceneShaderPath("ForwardPBR.hlsl");
        if (shaderPath.empty()) {
            shaderPath = FindSceneShaderPath("ForwardScene.hlsl");
        }
        if (!shaderPath.empty() && std::filesystem::exists(shaderPath)) {
            std::ifstream file(shaderPath);
            if (file.is_open()) {
                std::stringstream ss;
                ss << file.rdbuf();
                shaderSource = ss.str();
            }
        }
        if (shaderSource.empty() || shaderSource.find("cbuffer CascadeReceiver") == std::string::npos ||
            shaderSource.find("AXLE_FORWARD_LOCAL_SHADOWS") == std::string::npos) {
            shaderSource = kNativeForwardSource;
            shaderPath = std::filesystem::path("ForwardPBR.hlsl");
        }

        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSMain", RHIShaderStage::Vertex, m_VertexShader, "ForwardOpaquePass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSMain", RHIShaderStage::Fragment, m_PixelShader, "ForwardOpaquePass PS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReflectionMain", RHIShaderStage::Fragment, m_ReflectionPixelShader, "ForwardOpaquePass ReflectionPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSSSSMain", RHIShaderStage::Fragment, m_SSSPixelShader, "ForwardOpaquePass SSSPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSReflectionSSSMain", RHIShaderStage::Fragment, m_ReflectionSSSPixelShader, "ForwardOpaquePass ReflectionSSSPS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSDDGICapture", RHIShaderStage::Fragment, m_DDGICapturePixelShader, "ForwardOpaquePass DDGICapturePS");
    }

    bool ForwardOpaquePass::CreatePipelineLayout() {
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

        nri::DescriptorRangeDesc occlusionAndProbeRanges[4]{};
        occlusionAndProbeRanges[0].baseRegisterIndex = 0;
        occlusionAndProbeRanges[0].descriptorNum = 2;
        occlusionAndProbeRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        occlusionAndProbeRanges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        occlusionAndProbeRanges[1].baseRegisterIndex = 2;
        occlusionAndProbeRanges[1].descriptorNum = MaxActiveReflectionProbes;
        occlusionAndProbeRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        occlusionAndProbeRanges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        occlusionAndProbeRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        occlusionAndProbeRanges[2].baseRegisterIndex = 6;
        occlusionAndProbeRanges[2].descriptorNum = 1;
        occlusionAndProbeRanges[2].descriptorType = nri::DescriptorType::TEXTURE;
        occlusionAndProbeRanges[2].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        occlusionAndProbeRanges[3].baseRegisterIndex = 7;
        occlusionAndProbeRanges[3].descriptorNum = 2;
        occlusionAndProbeRanges[3].descriptorType = nri::DescriptorType::TEXTURE;
        occlusionAndProbeRanges[3].shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorRangeDesc forwardFogRanges[2]{};
        forwardFogRanges[0].baseRegisterIndex = 0;
        forwardFogRanges[0].descriptorNum = 1;
        forwardFogRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        forwardFogRanges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        forwardFogRanges[1].baseRegisterIndex = 1;
        forwardFogRanges[1].descriptorNum = 1;
        forwardFogRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        forwardFogRanges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorSetDesc descriptorSets[3]{};
        descriptorSets[0].registerSpace = 1;
        descriptorSets[0].ranges = ranges;
        descriptorSets[0].rangeNum = 1;
        descriptorSets[1].registerSpace = 4;
        descriptorSets[1].ranges = occlusionAndProbeRanges;
        descriptorSets[1].rangeNum = 4;
        descriptorSets[2].registerSpace = 5;
        descriptorSets[2].ranges = forwardFogRanges;
        descriptorSets[2].rangeNum = 2;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1;
        layoutDesc.rootDescriptors = rootDescs;
        layoutDesc.rootDescriptorNum = 9;
        layoutDesc.rootSamplers = samplers;
        layoutDesc.rootSamplerNum = 4;
        layoutDesc.descriptorSets = descriptorSets;
        layoutDesc.descriptorSetNum = 3;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_PipelineLayout.Init(layoutDesc);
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
        bool sssTerms) {
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid()) return nullptr;
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        const auto& pixelShader = (sssTerms && reflectionTerms) ? m_ReflectionSSSPixelShader :
                                  sssTerms ? m_SSSPixelShader :
                                  reflectionTerms ? m_ReflectionPixelShader : m_PixelShader;
        gfxDesc.Shaders = { m_VertexShader, pixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        if (cullMode == CullMode::Back) gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
        else if (cullMode == CullMode::Front) gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
        else gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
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
        gfxDesc.SampleCount = sampleCount;
        gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateDDGICapturePipeline() {
        if (m_DDGICapturePipeline) return m_DDGICapturePipeline;
        if (!m_VertexShader.IsValid() || !m_DDGICapturePixelShader.IsValid()) return nullptr;
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        gfxDesc.Shaders = { m_VertexShader, m_DDGICapturePixelShader };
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
        gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        m_DDGICapturePipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        return m_DDGICapturePipeline;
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
            *m_Binding->Reflection, *context.World, m_Binding->CaptureSource);
        std::string shadowDiag;
        if (!m_Owner->m_ShadowPass->PrepareShadowMaps(
                *context.World, *context.Camera, *context.Settings, *m_Binding->MaterialTextures, &shadowDiag)) {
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

        auto* localShadowSRV = shadowPass.GetLocalShadows().GetSRV();
        const auto localIdentity = device->GetResources().AcquireNative(localShadowSRV).GetHandle();
        if (localIdentity != m_Owner->m_BoundLocalAtlas) {
            if (!builder.UpdateAllMaterialTexture(m_Owner->m_DescriptorPool, m_Owner->m_DefaultDescriptorSet, 0, 16, localShadowSRV)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            m_Owner->m_BoundLocalAtlas = localIdentity;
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
        if (identities != env.BoundIBL()) {
            if (!builder.UpdateAllMaterialTextures(m_Owner->m_DescriptorPool, m_Owner->m_DefaultDescriptorSet, 0, 6, descriptors)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            env.BoundIBL() = identities;
        }

        const auto skyTexture = env.GetEnvironment().Ready()
            ? env.GetEnvironment().Ready()->Radiance
            : RHIMaterial::GetDefaultIrradianceCubemap();
        if (!skyTexture || !skybox.UpdateEnvironmentTexture(m_Owner->m_DescriptorPool, skyTexture->GetSRV())) {
            return RenderPassResult::Failed("lighting/environment preparation failed");
        }

        auto* cascadeShadowSRV = shadowPass.GetCascadedShadows().GetSRV();
        const auto shadowIdentity = device->GetResources().AcquireNative(cascadeShadowSRV).GetHandle();
        if (shadowIdentity != m_Owner->m_BoundCascadeAtlas) {
            if (!builder.UpdateAllMaterialTexture(m_Owner->m_DescriptorPool, m_Owner->m_DefaultDescriptorSet, 0, 15, cascadeShadowSRV)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            m_Owner->m_BoundCascadeAtlas = shadowIdentity;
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
        if (!neutral || !defaultPrefilter) {
            return RenderPassResult::Failed("LightingAndShadows: default textures unavailable");
        }
        std::vector<nri::Descriptor*> probeSRVs(MaxActiveReflectionProbes, defaultPrefilter->GetSRV());
        const auto& activeProbes = env.GetActiveProbePrefilters();
        for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
            const auto& probeTex = activeProbes[slot];
            if (probeTex && probeTex->IsValid() && !env.IsCaptureFeedbackTexture(*probeTex)) {
                probeSRVs[slot] = probeTex->GetSRV();
            }
        }
        const auto viewTargets = fs.ViewTargets;
        if (!m_Owner->m_DescriptorPool.UpdateTextureRange(m_Owner->m_ForwardOcclusionDescriptorSet, 0, 0,
                {fs.UseGTAO ? viewTargets->GetGTAOResolved()->GetSRV() : neutral->GetSRV(),
                 fs.UseGTAO ? fs.OpaqueSceneDepth->GetSRV() : neutral->GetSRV()}) ||
            !m_Owner->m_DescriptorPool.UpdateTextureRange(m_Owner->m_ForwardOcclusionDescriptorSet, 1, 0, probeSRVs) ||
            !m_Owner->m_DescriptorPool.UpdateTextureRange(m_Owner->m_ForwardOcclusionDescriptorSet, 3, 0,
                {neutral->GetSRV(), neutral->GetSRV()}) ||
            !m_Owner->m_DescriptorPool.UpdateTextureRange(m_Owner->m_DDGICaptureOcclusionSet, 1, 0, probeSRVs) ||
            !m_Owner->m_DescriptorPool.UpdateTextureRange(m_Owner->m_DDGICaptureOcclusionSet, 3, 0,
                {neutral->GetSRV(), neutral->GetSRV()})) {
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

        if (!m_Owner->m_LightBuffer.Update(lightData)) {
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

        if (b.ParticleRenderer) {
            ParticleLightEnvironment environment;
            environment.SunDirection = glm::vec3(lightData.SunLight.DirectionAndIlluminance);
            environment.SunColor = glm::vec3(lightData.SunLight.ColorAndAmbient) *
                                   lightData.SunLight.DirectionAndIlluminance.w * 0.000035f;
            environment.AmbientColor =
                glm::vec3(lightData.SunLight.AmbientColor) * lightData.SunLight.ColorAndAmbient.w;
            for (uint32_t i = 0; i < lightData.LightCounts.x && environment.PointLights.size() < 4; ++i) {
                const auto& point = lightData.PointLights[i];
                if (point.Params.z > 0.5f) continue;
                environment.PointLights.push_back({glm::vec3(point.PositionAndRadius),
                                                   glm::vec3(point.ColorAndIntensity),
                                                   point.PositionAndRadius.w, point.ColorAndIntensity.w});
            }
            b.ParticleRenderer->SetLightEnvironment(environment);
        }

        const auto& sun = lightData.SunLight;
        fs.SceneConstants.SunDirection = glm::vec4(sun.DirectionAndIlluminance.x,
                                                   sun.DirectionAndIlluminance.y,
                                                   sun.DirectionAndIlluminance.z,
                                                   sun.DirectionAndIlluminance.w);
        fs.SceneConstants.SunColor = sun.ColorAndAmbient;
        fs.SceneConstants.AmbientLight = glm::vec4(sun.AmbientColor.r, sun.AmbientColor.g, sun.AmbientColor.b, sun.ColorAndAmbient.w);

        if (!m_Owner->m_SceneConstantBuffer.IsValid() ||
            !m_Owner->m_SceneConstantBuffer.UpdateData(&fs.SceneConstants, sizeof(RHISceneConstants))) {
            return RenderPassResult::Failed("scene uniform update failed");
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

    void ForwardOpaquePass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->FrameState) return;
        const auto& f = *m_Frame;
        const auto& fs = *f.FrameState;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        std::vector<RenderGraph::Use> opaqueUses{{f.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear}};
        if (f.SceneDepthDSV) {
            opaqueUses.push_back({f.SceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Clear});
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
        graph.AddPass("OpaqueAndSky", std::move(opaqueUses));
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
        auto& graph = *context.Graph;
        if (!fs.DeclareForwardPassReads(graph, "OpaqueAndSky") ||
            !m_DrawListBuilder->DeclareOpaqueBatches(graph, "OpaqueAndSky", fs.DrawList) ||
            !graph.DeclareRead("OpaqueAndSky", m_DefaultInstanceBuffer.GetCBV()) ||
            !graph.DeclareRead("OpaqueAndSky", m_ForwardFogFallbackDescriptorSet) ||
            !graph.DeclareRead("OpaqueAndSky", m_DisabledFogConstantBuffer.GetCBV()) ||
            !graph.DeclareRead("OpaqueAndSky", m_DefaultDescriptorSet)) {
            return RenderPassResult::Failed("OpaqueAndSky: forward resource declaration failed");
        }
        if (context.Settings->EnableSkybox && m_SkyboxPass->GetSkyboxPipeline() && fs.Lighting.Scene.Environment &&
            (!graph.DeclareRead("OpaqueAndSky", m_SkyboxPass->GetSkyboxDescriptorSet()) ||
             !graph.DeclareRead("OpaqueAndSky", m_SkyboxPass->GetSkyboxConstantBuffer().GetCBV()))) {
            return RenderPassResult::Failed("OpaqueAndSky: skybox resource declaration failed");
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
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        colorAttachment.clearValue.color.f = {
            context.Settings->ClearColor.r,
            context.Settings->ClearColor.g,
            context.Settings->ClearColor.b,
            context.Settings->ClearColor.a};

        nri::AttachmentDesc depthAttachment{};
        if (f.SceneDepthDSV) {
            depthAttachment.descriptor = f.SceneDepthDSV;
            depthAttachment.loadOp = nri::LoadOp::CLEAR;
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

        m_Recorder.BeginRendering(opaqueRendering);
        commands.SetViewport({0.0f, 0.0f, static_cast<float>(f.Width), static_cast<float>(f.Height), 0.0f, 1.0f});
        commands.SetScissor({0, 0, static_cast<nri::Dim_t>(f.Width), static_cast<nri::Dim_t>(f.Height)});
        if (!reflectionMRT && !sssMRT) commands.SetPipeline(f.ActivePipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);

        if (m_SceneConstantBuffer.IsValid() && m_SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, m_SceneConstantBuffer.GetCBV());
        }
        if (m_LightBuffer.IsValid() && m_LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, m_LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());

        if (m_DescriptorPool.IsValid()) {
            m_DescriptorPool.Bind(commands.GetNative());
            if (m_DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, m_DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("OpaqueAndSky: default descriptor set bind failed");
            }
        }

        const ForwardDrawBindState drawBindState{
            &m_PipelineLayout,
            &m_DescriptorPool,
            m_SceneConstantBuffer.GetCBV(),
            m_LightBuffer.GetCBV(),
            m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Environment->GetReflectionProbeBuffer().GetCBV(),
            m_DisabledFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_DefaultInstanceBuffer.GetCBV(),
            m_ForwardOcclusionDescriptorSet,
            m_ForwardFogFallbackDescriptorSet};

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;

        if (!m_DrawListBuilder->RenderOpaqueBatches(commands, fs.DrawList, drawBindState, m_Recorder,
                                                    drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: opaque draw recording failed");
        }

        const bool linearHdrOutput = context.Settings->EnableToneMapping || fs.CaptureLinearHdr;
        if (!m_SkyboxPass->RecordSkybox(
                commands, m_DescriptorPool, m_Recorder,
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
    }
}
