#include "VolumetricCloudPass.hpp"
#include <Kite/Log.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr uint32_t kAlignedWindBytes = (sizeof(RenderWindEnvironment) + 255u) & ~255u;

        bool UploadTextureSinglePixel(RHITexture& tex, const void* data, uint32_t bytes, nri::StageBits stages) {
            if (!tex.IsValid()) return false;
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = data;
            sub.sliceNum = 1u;
            sub.rowPitch = bytes;
            sub.slicePitch = bytes;
            nri::TextureUploadDesc up{};
            up.texture = tex.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, stages };
            return RHIDevice::Get().UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS;
        }

        bool ClearTextureRGBA16FToNeutralCloud(RHITexture& tex, uint32_t w, uint32_t h) {
            if (!tex.IsValid()) return false;
            std::vector<uint16_t> pixels(static_cast<size_t>(w) * h * 4u, 0u);
            for (size_t i = 3u; i < pixels.size(); i += 4u) {
                pixels[i] = 0x3C00u; // alpha (transmittance) = 1.0
            }
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = pixels.data();
            sub.sliceNum = 1u;
            sub.rowPitch = w * 8u;
            sub.slicePitch = w * h * 8u;
            nri::TextureUploadDesc up{};
            up.texture = tex.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
            return RHIDevice::Get().UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS;
        }
    } // namespace

    bool VolumetricCloudPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_LinearClampSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("VolumetricCloudPass: Failed to initialize linear clamp sampler.");
            Shutdown();
            return false;
        }
        RHIBufferRingDesc windRing{};
        windRing.BufferDesc = RHIBufferDesc::Constant(kAlignedWindBytes, RHIMemoryLocation::HostUpload, "CloudWindConstants");
        windRing.MinSlots = 3u;
        windRing.MaxSlots = 8u;
        const std::vector<uint8_t> zeros(kAlignedWindBytes, 0u);
        if (!m_WindConstantRing.Init(windRing, zeros.data())) {
            KITE_CORE_WARN("VolumetricCloudPass: Failed to initialize Wind CB ring.");
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelineLayouts() || !CreatePipelines() || !CreatePersistentTextures()) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    bool VolumetricCloudPass::ReloadShaders(const RHIDevice& device) {
        if (!CompileShaders(device) || !CreatePipelines()) {
            return false;
        }
        return true;
    }

    void VolumetricCloudPass::Shutdown() {
        m_Frame.reset();
        m_ShadowPipeline = nullptr;
        m_RaymarchPipeline = nullptr;
        m_CompositePipelineSDR = nullptr;
        m_CompositePipelineHDR = nullptr;
        m_ShadowLayout.Shutdown();
        m_RaymarchLayout.Shutdown();
        m_CompositeLayout.Shutdown();
        m_DescriptorRing.Shutdown();
        m_WindConstantRing.Shutdown();
        m_ShadowVS = {};
        m_ShadowPS = {};
        m_RaymarchCS = {};
        m_CompositeVS = {};
        m_CompositePS = {};
        m_CloudShadowMap.Shutdown();
        m_FallbackWhiteShadow.Shutdown();
        m_FallbackWhite2D.Shutdown();
        m_FallbackDepth2D.Shutdown();
        m_ViewHistories.clear();
        m_ActiveHistory = nullptr;
        m_LinearClampSampler.Shutdown();
        m_RootSignatureDwords = 0u;
        m_Initialized = false;
    }

    void VolumetricCloudPass::StampCompletion(RHICompletionToken token) {
        m_DescriptorRing.StampAllActiveInUse(token);
        m_WindConstantRing.StampAllActiveInUse(token);
    }

    bool VolumetricCloudPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("VolumetricClouds.hlsl", shaderPath, shaderSource, "VolumetricCloudPass")) {
            return false;
        }
        std::vector<SceneShaderBatchItem> items;
        items.push_back({ &shaderSource, shaderPath, "VSCloudShadowMap", RHIShaderStage::Vertex, "6_0", {},
                          &m_ShadowVS, "VolumetricCloudPass", false });
        items.push_back({ &shaderSource, shaderPath, "PSCloudShadowMap", RHIShaderStage::Fragment, "6_0", {},
                          &m_ShadowPS, "VolumetricCloudPass", false });
        items.push_back({ &shaderSource, shaderPath, "CSVolumetricClouds", RHIShaderStage::Compute, "6_0",
                          { { "KITE_CLOUD_PASS_RAYMARCH", "1" } },
                          &m_RaymarchCS, "VolumetricCloudPass", false });
        items.push_back({ &shaderSource, shaderPath, "VSCloudComposite", RHIShaderStage::Vertex, "6_0",
                          { { "KITE_CLOUD_PASS_COMPOSITE", "1" } },
                          &m_CompositeVS, "VolumetricCloudPass", false });
        items.push_back({ &shaderSource, shaderPath, "PSCloudComposite", RHIShaderStage::Fragment, "6_0",
                          { { "KITE_CLOUD_PASS_COMPOSITE", "1" } },
                          &m_CompositePS, "VolumetricCloudPass", false });
        return CompileSceneShaderBatch(device, items);
    }

    bool VolumetricCloudPass::CreatePipelineLayouts() {
        auto makeRootCBV = [](uint32_t reg, nri::StageBits stages) {
            nri::RootDescriptorDesc d{};
            d.registerIndex = reg;
            d.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            d.shaderStages = stages;
            return d;
        };

        // 1. Shadow layout: b0 + b12 (4 DWORDs)
        {
            nri::RootDescriptorDesc roots[2] = {
                makeRootCBV(0u, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER),
                makeRootCBV(12u, nri::StageBits::FRAGMENT_SHADER),
            };
            nri::PipelineLayoutDesc desc{};
            desc.rootRegisterSpace = 0u;
            desc.rootDescriptors = roots;
            desc.rootDescriptorNum = 2u;
            desc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (!m_ShadowLayout.Init(desc)) return false;
            m_RootSignatureDwords = (std::max)(m_RootSignatureDwords, 4u);
        }

        // 2. Raymarch layout: b0 + b12 + space1 (t0..t3, s0) + space2 (u0) = 8 DWORDs
        {
            nri::RootDescriptorDesc roots[2] = {
                makeRootCBV(0u, nri::StageBits::COMPUTE_SHADER),
                makeRootCBV(12u, nri::StageBits::COMPUTE_SHADER),
            };

            nri::DescriptorRangeDesc texAndSampler[2]{};
            texAndSampler[0].baseRegisterIndex = 0u;
            texAndSampler[0].descriptorNum = 4u; // t0..t3
            texAndSampler[0].descriptorType = nri::DescriptorType::TEXTURE;
            texAndSampler[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
            texAndSampler[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
            texAndSampler[1].baseRegisterIndex = 0u;
            texAndSampler[1].descriptorNum = 1u; // s0
            texAndSampler[1].descriptorType = nri::DescriptorType::SAMPLER;
            texAndSampler[1].shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc uavRange{};
            uavRange.baseRegisterIndex = 0u;
            uavRange.descriptorNum = 1u;
            uavRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
            uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorSetDesc sets[2]{};
            sets[0].registerSpace = 1u;
            sets[0].ranges = texAndSampler;
            sets[0].rangeNum = 2u;
            sets[1].registerSpace = 2u;
            sets[1].ranges = &uavRange;
            sets[1].rangeNum = 1u;

            nri::PipelineLayoutDesc desc{};
            desc.rootRegisterSpace = 0u;
            desc.rootDescriptors = roots;
            desc.rootDescriptorNum = 2u;
            desc.rootSamplers = nullptr;
            desc.rootSamplerNum = 0u;
            desc.descriptorSets = sets;
            desc.descriptorSetNum = 2u;
            desc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            if (!m_RaymarchLayout.Init(desc)) return false;
            m_RootSignatureDwords = (std::max)(m_RootSignatureDwords, 8u);
        }

        // 3. Composite layout: b0 + b12 + space1 (t0..t1, s0) = 6 DWORDs
        {
            nri::RootDescriptorDesc roots[2] = {
                makeRootCBV(0u, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER),
                makeRootCBV(12u, nri::StageBits::FRAGMENT_SHADER),
            };

            nri::DescriptorRangeDesc texAndSampler[2]{};
            texAndSampler[0].baseRegisterIndex = 0u;
            texAndSampler[0].descriptorNum = 2u; // t0: CurrCloudColor, t1: SceneDepth
            texAndSampler[0].descriptorType = nri::DescriptorType::TEXTURE;
            texAndSampler[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
            texAndSampler[1].baseRegisterIndex = 0u;
            texAndSampler[1].descriptorNum = 1u; // s0
            texAndSampler[1].descriptorType = nri::DescriptorType::SAMPLER;
            texAndSampler[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;

            nri::DescriptorSetDesc set{};
            set.registerSpace = 1u;
            set.ranges = texAndSampler;
            set.rangeNum = 2u;

            nri::PipelineLayoutDesc desc{};
            desc.rootRegisterSpace = 0u;
            desc.rootDescriptors = roots;
            desc.rootDescriptorNum = 2u;
            desc.rootSamplers = nullptr;
            desc.rootSamplerNum = 0u;
            desc.descriptorSets = &set;
            desc.descriptorSetNum = 1u;
            desc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (!m_CompositeLayout.Init(desc)) return false;
            m_RootSignatureDwords = (std::max)(m_RootSignatureDwords, 6u);
        }

        return true;
    }

    nri::Pipeline* VolumetricCloudPass::GetOrCreateCompositePipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_CompositePipelineSDR) return m_CompositePipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_CompositePipelineHDR) return m_CompositePipelineHDR;
        if (!m_CompositeLayout.IsValid() || !m_CompositeVS.IsValid() || !m_CompositePS.IsValid()) return nullptr;

        auto desc = BuildFullscreenGraphicsPipelineDesc(
            &m_CompositeLayout, m_CompositeVS, m_CompositePS, colorFormat);
        // Hardware premultiplied alpha composite: out = inScattering.rgb * 1 + dst * transmittance.a
        RHIBlendAttachmentDesc blend{};
        blend.BlendEnabled = true;
        blend.SrcColor = nri::BlendFactor::ONE;
        blend.DstColor = nri::BlendFactor::SRC_ALPHA;
        blend.ColorOp = nri::BlendOp::ADD;
        blend.SrcAlpha = nri::BlendFactor::ZERO;
        blend.DstAlpha = nri::BlendFactor::ONE;
        blend.AlphaOp = nri::BlendOp::ADD;
        blend.ColorWriteMask = nri::ColorWriteBits::RGBA;
        desc.ColorAttachments = { blend };
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(desc);
    }

    bool VolumetricCloudPass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();
        {
            auto desc = BuildFullscreenGraphicsPipelineDesc(
                &m_ShadowLayout, m_ShadowVS, m_ShadowPS, nri::Format::R8_UNORM);
            m_ShadowPipeline = cache.GetOrCreateGraphicsPipeline(desc);
        }
        {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_RaymarchLayout;
            desc.ComputeShader = m_RaymarchCS;
            m_RaymarchPipeline = cache.GetOrCreateComputePipeline(desc);
        }
        m_CompositePipelineSDR = GetOrCreateCompositePipeline(nri::Format::RGBA8_UNORM);
        m_CompositePipelineHDR = GetOrCreateCompositePipeline(nri::Format::RGBA16_SFLOAT);
        return m_ShadowPipeline && m_RaymarchPipeline && m_CompositePipelineSDR && m_CompositePipelineHDR;
    }

    bool VolumetricCloudPass::CreatePersistentTextures() {
        auto shadowDesc = RHITextureDesc::RenderTarget2D(
            kCloudShadowMapResolution, kCloudShadowMapResolution, RHITextureFormat::R8_UNORM, "CloudShadowMap");
        shadowDesc.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;

        RHITextureDesc fbShadowDesc{};
        fbShadowDesc.Width = 1u;
        fbShadowDesc.Height = 1u;
        fbShadowDesc.Format = RHITextureFormat::R8_UNORM;
        fbShadowDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        fbShadowDesc.DebugName = "CloudShadowFallbackWhite";

        RHITextureDesc fb2DDesc{};
        fb2DDesc.Width = 1u;
        fb2DDesc.Height = 1u;
        fb2DDesc.Format = RHITextureFormat::RGBA16_FLOAT;
        fb2DDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        fb2DDesc.DebugName = "CloudFallbackWhite2D";

        RHITextureDesc fbDepthDesc{};
        fbDepthDesc.Width = 1u;
        fbDepthDesc.Height = 1u;
        fbDepthDesc.Format = RHITextureFormat::R32_FLOAT;
        fbDepthDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        fbDepthDesc.DebugName = "CloudFallbackDepth2D";

        if (!m_CloudShadowMap.Init(shadowDesc) ||
            !m_FallbackWhiteShadow.Init(fbShadowDesc) ||
            !m_FallbackWhite2D.Init(fb2DDesc) ||
            !m_FallbackDepth2D.Init(fbDepthDesc)) {
            return false;
        }

        const uint8_t kWhiteR8 = 255u;
        const uint16_t kWhiteHalf[4] = { 0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u };
        const float kSkyDepth = 0.0f;
        std::vector<uint8_t> shadowClear(static_cast<size_t>(kCloudShadowMapResolution) * kCloudShadowMapResolution, 255u);
        nri::TextureSubresourceUploadDesc shadowSub{};
        shadowSub.slices = shadowClear.data();
        shadowSub.sliceNum = 1u;
        shadowSub.rowPitch = kCloudShadowMapResolution;
        shadowSub.slicePitch = kCloudShadowMapResolution * kCloudShadowMapResolution;
        nri::TextureUploadDesc shadowUp{};
        shadowUp.texture = m_CloudShadowMap.GetNative();
        shadowUp.subresources = &shadowSub;
        shadowUp.planes = nri::PlaneBits::COLOR;
        shadowUp.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };

        return RHIDevice::Get().UploadData(&shadowUp, 1u, nullptr, 0u) == nri::Result::SUCCESS &&
               UploadTextureSinglePixel(m_FallbackWhiteShadow, &kWhiteR8, 1u, nri::StageBits::ALL) &&
               UploadTextureSinglePixel(m_FallbackWhite2D, kWhiteHalf, 8u, nri::StageBits::ALL) &&
               UploadTextureSinglePixel(m_FallbackDepth2D, &kSkyDepth, 4u, nri::StageBits::ALL);
    }

    bool VolumetricCloudPass::EnsureDescriptorSets() {
        if (!m_RaymarchLayout.IsValid() || !m_CompositeLayout.IsValid()) return false;
        if (!m_DescriptorRing.IsValid()) {
            RHIDescriptorRingDesc desc{};
            desc.PoolDesc.DebugName = "VolumetricCloudDescPool";
            desc.PoolDesc.MaxDescriptorSets = 8u;
            desc.PoolDesc.MaxTextures = 24u;
            desc.PoolDesc.MaxSamplers = 16u;
            desc.PoolDesc.MaxStorageTextures = 8u;
            desc.MinSlots = 3u;
            desc.MaxSlots = 8u;
            desc.DebugName = "VolumetricCloudDescRing";
            return m_DescriptorRing.Init(desc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.assign(3u, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_RaymarchLayout, 0u);  // space1: t0..t3, s0
                sets[1] = pool.AllocateDescriptorSet(m_RaymarchLayout, 1u);  // space2: u0
                sets[2] = pool.AllocateDescriptorSet(m_CompositeLayout, 0u); // space1: t0..t1, s0
                return sets[0] != nullptr && sets[1] != nullptr && sets[2] != nullptr &&
                       pool.UpdateSampler(sets[0], 1u, 0u, m_LinearClampSampler.GetNative()) &&
                       pool.UpdateSampler(sets[2], 1u, 0u, m_LinearClampSampler.GetNative());
            });
        }
        return m_DescriptorRing.EnsureIdleSlot(false);
    }

    void VolumetricCloudPass::PrepareViewHistory(uint64_t viewKey, uint32_t width, uint32_t height, uint64_t deviceEpoch,
                                                   bool enabled, const glm::vec3& cameraPos, const RenderVolumetricClouds& vc,
                                                   glm::vec4& outShadowParams,
                                                   RHITexture*& outCurrTex, RHITexture*& outPrevTex, bool& outHasHistory) {
        m_ActiveHistory = nullptr;
        outCurrTex = nullptr;
        outPrevTex = nullptr;
        outHasHistory = false;
        outShadowParams = glm::vec4(0.0f);

        if (!enabled || !IsInitialized() || width == 0u || height == 0u) {
            return;
        }

        if (vc.Coverage > 0.001f && vc.Density > 0.0001f && vc.ShadowIntensity > 0.001f) {
            const float extent = (std::max)(vc.ShadowExtentMeters, 500.0f);
            const float texelM = extent / static_cast<float>(kCloudShadowMapResolution);
            const float originX = std::floor((cameraPos.x - extent * 0.5f) / texelM) * texelM;
            const float originZ = std::floor((cameraPos.z - extent * 0.5f) / texelM) * texelM;
            outShadowParams = glm::vec4(originX, originZ, 1.0f / extent, std::clamp(vc.ShadowIntensity, 0.0f, 1.0f));
        }

        const uint32_t halfW = (std::max)(1u, (width + 1u) / 2u);
        const uint32_t halfH = (std::max)(1u, (height + 1u) / 2u);
        auto& hist = m_ViewHistories[viewKey];
        if (!hist.Color[0].IsValid() || !hist.Color[1].IsValid() ||
            hist.HalfWidth != halfW || hist.HalfHeight != halfH || hist.DeviceEpoch != deviceEpoch) {
            for (int slot = 0; slot < 2; ++slot) {
                hist.Color[slot].Shutdown();
                auto desc = RHITextureDesc::StorageTexture2D(
                    halfW, halfH, RHITextureFormat::RGBA16_FLOAT,
                    "VolumetricCloudColor" + std::to_string(slot));
                desc.Usage = desc.Usage | RHITextureUsage::CopyDest;
                if (!hist.Color[slot].Init(desc) ||
                    !ClearTextureRGBA16FToNeutralCloud(hist.Color[slot], halfW, halfH)) {
                    hist.Color[0].Shutdown();
                    hist.Color[1].Shutdown();
                    return;
                }
            }
            hist.HalfWidth = halfW;
            hist.HalfHeight = halfH;
            hist.DeviceEpoch = deviceEpoch;
            hist.CurrSlot = 0u;
            hist.FrameIndex = 0u;
            hist.HasHistory = false;
            hist.PrevViewProjZO = glm::mat4(1.0f);
        }

        m_ActiveHistory = &hist;
        m_ActiveWriteSlot = hist.CurrSlot & 1u;
        const uint32_t readSlot = m_ActiveWriteSlot ^ 1u;
        m_ActiveHasHistory = hist.HasHistory;
        m_ActivePrevViewProj = hist.PrevViewProjZO;
        m_ActiveFrameIndex = hist.FrameIndex;

        outCurrTex = &hist.Color[m_ActiveWriteSlot];
        outPrevTex = &hist.Color[readSlot];
        outHasHistory = m_ActiveHasHistory;
    }

    RHIVolumetricCloudConstants VolumetricCloudPass::BuildConstants(const VolumetricCloudFrameBinding& b) const {
        RHIVolumetricCloudConstants c{};
        if (!b.World || !b.Camera) return c;

        const auto& vc = b.World->VolumetricClouds;
        const auto& sky = b.World->Skybox;
        glm::vec3 sunDir = (b.World->DirectionalLight && sky.SyncWithSun)
            ? b.Lighting.SunDirection
            : glm::vec3(sky.SunDirection);
        const float sunLenSq = glm::dot(sunDir, sunDir);
        sunDir = (sunLenSq > 1e-6f) ? (sunDir / std::sqrt(sunLenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
        const float sunIntensity = b.World->DirectionalLight ? (std::max)(0.0f, b.World->DirectionalLight->Intensity) : 1.0f;
        const float skyExp = (std::isfinite(sky.Exposure) && sky.Exposure > 0.0f) ? sky.Exposure : 1.0f;
        const float dayFactor = std::clamp(sunDir.y * 3.0f + 0.5f, 0.0f, 1.0f);

        const glm::vec3 camPos = b.Camera->GetPosition();
        const float extent = (std::max)(vc.ShadowExtentMeters, 500.0f);
        // Quantize shadow frustum origin on texel grid (~extent/512) to prevent shadow swimming
        const float texelM = extent / static_cast<float>(kCloudShadowMapResolution);
        const float originX = std::floor((camPos.x - extent * 0.5f) / texelM) * texelM;
        const float originZ = std::floor((camPos.z - extent * 0.5f) / texelM) * texelM;

        const float windTime = (b.World->Wind.Enabled != 0u) ? b.World->Wind.WindSimTime : b.World->SceneTime;

        c.InvViewProjection = glm::inverse(b.UnjitteredViewProjZO);
        c.PrevViewProjection = m_ActivePrevViewProj;
        c.CameraPosAndTime = glm::vec4(camPos, windTime);
        c.SunDirAndIntensity = glm::vec4(sunDir, sunIntensity * skyExp);
        c.SunColorAndDay = glm::vec4(glm::max(b.Lighting.SunColor, glm::vec3(0.0f)), dayFactor);
        c.CloudAlbedoAndCoverage = glm::vec4(
            glm::clamp(vc.Albedo, glm::vec3(0.0f), glm::vec3(2.0f)),
            std::clamp(vc.Coverage, 0.0f, 1.0f));
        c.CloudShapeParams = glm::vec4(
            (std::max)(vc.BottomAltitudeKm, 0.1f),
            (std::max)(vc.TopAltitudeKm, vc.BottomAltitudeKm + 0.25f),
            (std::max)(vc.Density, 0.0f),
            std::clamp(vc.DetailErosion, 0.0f, 1.0f));
        c.CloudOpticalParams = glm::vec4(
            std::clamp(vc.SilverLiningIntensity, 0.0f, 4.0f),
            std::clamp(vc.SilverLiningSpread, 0.05f, 1.0f),
            std::clamp(vc.MultiScatterContribution, 0.0f, 1.0f),
            (std::max)(vc.WindSpeedScale, 0.0f));
        c.CloudShadowParams = glm::vec4(originX, originZ, 1.0f / extent, std::clamp(vc.ShadowIntensity, 0.0f, 1.0f));
        c.ScreenAndTemporal = glm::vec4(
            static_cast<float>(b.Width),
            static_cast<float>(b.Height),
            std::clamp(vc.TemporalBlendFactor, 0.0f, 0.96f),
            static_cast<float>(std::clamp(vc.MaxRaymarchSteps, 16u, 96u)));
        c.PlanetAndFlags = glm::vec4(
            (std::max)(sky.PlanetRadiusKm, 100.0f),
            m_ActiveHasHistory ? 1.0f : 0.0f,
            static_cast<float>(m_ActiveFrameIndex),
            (b.TransmittanceLUT && b.TransmittanceLUT->IsValid()) ? 1.0f : 0.0f);
        return c;
    }

    // -------------------------------------------------------------------------
    // Stage 1: CloudShadowStagePass (512x512 R8_UNORM Graphics Pass)
    // -------------------------------------------------------------------------
    RenderPassResult VolumetricCloudPass::CloudShadowStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->RunShadowMap) {
            return { RenderPassStatus::Disabled, "CloudShadowMap: disabled" };
        }
        if (!m_Owner->IsInitialized()) {
            return RenderPassResult::Failed("CloudShadowMap: GPU resources not initialized");
        }
        (void)context;
        return {};
    }

    void VolumetricCloudPass::CloudShadowStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->RunShadowMap) return;
        const auto& b = *m_Owner->m_Frame;
        if (b.CloudShadowMapRes == UINT32_MAX) return;
        graph.AddPass("CloudShadowMap", {
            { b.CloudShadowMapRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear }
        });
    }

    RenderPassResult VolumetricCloudPass::CloudShadowStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled) {
            return RenderPassResult::Failed("CloudShadowMap: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.PrepareUniform("CloudShadowMap", sizeof(RHIVolumetricCloudConstants))) {
            return RenderPassResult::Failed("CloudShadowMap: uniform prepare failed");
        }
        auto* windBuf = m_Owner->m_WindConstantRing.AcquireIdle();
        if (!windBuf || !windBuf->GetCBV()) {
            return RenderPassResult::Failed("CloudShadowMap: wind CB ring exhausted");
        }
        if (m_Owner->m_Frame->World) {
            alignas(16) uint8_t windBytes[kAlignedWindBytes]{};
            std::memcpy(windBytes, &m_Owner->m_Frame->World->Wind, sizeof(RenderWindEnvironment));
            windBuf->UpdateData(windBytes, kAlignedWindBytes);
        }
        if (context.Graph && !context.Graph->DeclareRead("CloudShadowMap", windBuf->GetCBV())) {
            return RenderPassResult::Failed("CloudShadowMap: wind CB read declaration failed");
        }
        return {};
    }

    RenderPassResult VolumetricCloudPass::CloudShadowStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Frame.has_value() || !context.Commands) {
            return RenderPassResult::Failed("CloudShadowMap: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto constants = m_Owner->BuildConstants(*m_Owner->m_Frame);
        auto* windBuf = m_Owner->m_WindConstantRing.GetActiveBuffer();
        if (!windBuf || !windBuf->GetCBV() ||
            !m_Recorder.BeginPass("CloudShadowMap") ||
            !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants))) {
            return RenderPassResult::Failed("CloudShadowMap: setup failed");
        }
        nri::AttachmentDesc att{};
        att.descriptor = m_Owner->m_CloudShadowMap.GetRTV();
        att.loadOp = nri::LoadOp::CLEAR;
        att.storeOp = nri::StoreOp::STORE;
        att.clearValue.color.f = { 1.0f, 1.0f, 1.0f, 1.0f };
        nri::RenderingDesc rd{};
        rd.colors = &att;
        rd.colorNum = 1u;

        auto& cmd = m_Recorder.Commands();
        m_Recorder.BeginRendering(rd);
        cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kCloudShadowMapResolution),
                          static_cast<float>(kCloudShadowMapResolution), 0.0f, 1.0f });
        cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(kCloudShadowMapResolution),
                         static_cast<nri::Dim_t>(kCloudShadowMapResolution) });
        cmd.SetPipeline(m_Owner->m_ShadowPipeline);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_ShadowLayout);
        cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV());
        cmd.SetRootDescriptor(1u, windBuf->GetCBV());
        cmd.Draw(3u, 1u, 0u, 0u);
        m_Recorder.EndRendering();
        return cmd.IsRecording() ? RenderPassResult{} : RenderPassResult::Failed("CloudShadowMap: draw failed");
    }

    void VolumetricCloudPass::CloudShadowStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // Stage 2: CloudRenderStagePass (Half-Res Raymarch + Premul Alpha Composite)
    // -------------------------------------------------------------------------
    RenderPassResult VolumetricCloudPass::CloudRenderStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled) {
            return { RenderPassStatus::Disabled, "VolumetricClouds: disabled" };
        }
        if (!m_Owner->IsInitialized()) {
            return RenderPassResult::Failed("VolumetricClouds: GPU resources not initialized");
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("VolumetricClouds: compute/storage capability unavailable");
        }
        const auto& b = *m_Owner->m_Frame;
        if (!b.SceneDepthTex || !b.SceneDepthTex->GetSRV() || !b.SceneColorRTV || !m_Owner->m_ActiveHistory) {
            return RenderPassResult::Failed("VolumetricClouds: missing scene color/depth or history");
        }
        return {};
    }

    void VolumetricCloudPass::CloudRenderStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled) return;
        const auto& b = *m_Owner->m_Frame;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        std::vector<RenderGraph::Use> rayUses{
            { b.SceneDepthRes, Layout::ShaderResource },
            { b.CloudCurrRes, Layout::ShaderResourceStorage, Access::Write }
        };
        if (b.NeedsDepthCopy && b.RawSceneDepthRes != UINT32_MAX) {
            graph.AddPass("CloudDepthCopy", {
                { b.RawSceneDepthRes, Layout::CopySource },
                { b.SceneDepthRes, Layout::CopyDest, Access::Write }
            });
        }
        if (m_Owner->m_ActiveHasHistory && b.CloudPrevRes != UINT32_MAX) {
            rayUses.push_back({ b.CloudPrevRes, Layout::ShaderResource });
        }
        if (b.SkyViewRes != UINT32_MAX && b.SkyViewLUT && b.SkyViewLUT->IsValid()) {
            rayUses.push_back({ b.SkyViewRes, Layout::ShaderResource });
        }
        if (b.TransmittanceRes != UINT32_MAX && b.TransmittanceLUT && b.TransmittanceLUT->IsValid()) {
            rayUses.push_back({ b.TransmittanceRes, Layout::ShaderResource });
        }
        graph.AddPass("VolumetricClouds", RenderGraph::PassQueue::AsyncCompute, std::move(rayUses));

        graph.AddPass("VolumetricCloudComposite", {
            { b.CloudCurrRes, Layout::ShaderResource },
            { b.SceneDepthRes, Layout::ShaderResource },
            { b.SceneColorRes, Layout::ColorAttachment, Access::Write, Load::Load }
        });
    }

    RenderPassResult VolumetricCloudPass::CloudRenderStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled) {
            return RenderPassResult::Failed("VolumetricClouds: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->EnsureDescriptorSets() ||
            !m_Owner->GetOrCreateCompositePipeline(m_Owner->m_Frame->SceneTargetFormat)) {
            return RenderPassResult::Failed("VolumetricClouds: descriptor ring or PSO failed");
        }
        if (!m_Recorder.PrepareUniform("VolumetricClouds", sizeof(RHIVolumetricCloudConstants)) ||
            !m_Recorder.PrepareUniform("VolumetricCloudComposite", sizeof(RHIVolumetricCloudConstants))) {
            return RenderPassResult::Failed("VolumetricClouds: uniform prepare failed");
        }
        auto* windBuf = m_Owner->m_WindConstantRing.GetActiveBuffer();
        if (!windBuf || !windBuf->GetCBV()) {
            windBuf = m_Owner->m_WindConstantRing.AcquireIdle();
            if (!windBuf || !windBuf->GetCBV()) {
                return RenderPassResult::Failed("VolumetricClouds: wind CB unavailable");
            }
            if (m_Owner->m_Frame->World) {
                std::vector<uint8_t> windBytes(kAlignedWindBytes, 0u);
                std::memcpy(windBytes.data(), &m_Owner->m_Frame->World->Wind, sizeof(RenderWindEnvironment));
                windBuf->UpdateData(windBytes.data(), windBytes.size());
            }
        }
        if (context.Graph) {
            if (!context.Graph->DeclareRead("VolumetricClouds", windBuf->GetCBV()) ||
                !context.Graph->DeclareRead("VolumetricCloudComposite", windBuf->GetCBV())) {
                return RenderPassResult::Failed("VolumetricClouds: wind CB declaration failed");
            }
            if (!m_Owner->m_ActiveHasHistory &&
                !context.Graph->DeclareRead("VolumetricClouds", m_Owner->m_FallbackWhite2D.GetSRV())) {
                return RenderPassResult::Failed("VolumetricClouds: fallback history declaration failed");
            }
            if (!m_Owner->m_Frame->SkyViewLUT &&
                !context.Graph->DeclareRead("VolumetricClouds", m_Owner->m_FallbackWhite2D.GetSRV())) {
                return RenderPassResult::Failed("VolumetricClouds: fallback sky LUT declaration failed");
            }
            if (!m_Owner->m_Frame->TransmittanceLUT &&
                !context.Graph->DeclareRead("VolumetricClouds", m_Owner->m_FallbackWhite2D.GetSRV())) {
                return RenderPassResult::Failed("VolumetricClouds: fallback trans LUT declaration failed");
            }
        }
        return {};
    }

    RenderPassResult VolumetricCloudPass::CloudRenderStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Frame.has_value() || !context.Commands || !m_Owner->m_ActiveHistory) {
            return RenderPassResult::Failed("VolumetricClouds: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Owner->EnsureDescriptorSets()) {
            return RenderPassResult::Failed("VolumetricClouds: missing descriptor slot");
        }
        auto* poolPtr = m_Owner->m_DescriptorRing.GetActivePool();
        auto& sets = m_Owner->m_DescriptorRing.GetActiveSets();
        auto* windBuf = m_Owner->m_WindConstantRing.GetActiveBuffer();
        if (!poolPtr || sets.size() < 3u || !windBuf || !windBuf->GetCBV()) {
            return RenderPassResult::Failed("VolumetricClouds: invalid descriptor slot or wind CB");
        }
        auto& pool = *poolPtr;
        const auto& b = *m_Owner->m_Frame;
        const auto constants = m_Owner->BuildConstants(b);

        RHITexture* currTex = &m_Owner->m_ActiveHistory->Color[m_Owner->m_ActiveWriteSlot];
        RHITexture* prevTex = &m_Owner->m_ActiveHistory->Color[m_Owner->m_ActiveWriteSlot ^ 1u];
        nri::Descriptor* prevSRV = (m_Owner->m_ActiveHasHistory && prevTex->IsValid() && prevTex->GetSRV())
            ? prevTex->GetSRV() : m_Owner->m_FallbackWhite2D.GetSRV();
        nri::Descriptor* skySRV = (b.SkyViewLUT && b.SkyViewLUT->IsValid() && b.SkyViewLUT->GetSRV())
            ? b.SkyViewLUT->GetSRV() : m_Owner->m_FallbackWhite2D.GetSRV();
        nri::Descriptor* transSRV = (b.TransmittanceLUT && b.TransmittanceLUT->IsValid() && b.TransmittanceLUT->GetSRV())
            ? b.TransmittanceLUT->GetSRV() : m_Owner->m_FallbackWhite2D.GetSRV();
        nri::Descriptor* depthSRV = b.SceneDepthTex ? b.SceneDepthTex->GetSRV() : m_Owner->m_FallbackDepth2D.GetSRV();

        // 0. Copy depth if scene depth lacks native SRV and no prior copy ran
        if (b.NeedsDepthCopy && b.RawSceneDepthNative && b.SceneDepthTex && b.SceneDepthTex->GetNative()) {
            if (!m_Recorder.BeginPass("CloudDepthCopy")) {
                return RenderPassResult::Failed("VolumetricClouds: CloudDepthCopy failed");
            }
            m_Recorder.Commands().CopyTexture(*b.SceneDepthTex->GetNative(), nullptr, *b.RawSceneDepthNative, nullptr);
        }

        // 1. Half-resolution compute raymarch
        if (!m_Recorder.BeginPass("VolumetricClouds") ||
            !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateTextureRange(sets[0], 0u, 0u, { depthSRV, prevSRV, skySRV, transSRV }) ||
            !pool.UpdateStorageTexture(sets[1], 0u, 0u, currTex->GetUAV())) {
            return RenderPassResult::Failed("VolumetricClouds: raymarch setup failed");
        }
        {
            auto& cmd = m_Recorder.Commands();
            cmd.SetPipeline(m_Owner->m_RaymarchPipeline);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_RaymarchLayout);
            cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            cmd.SetRootDescriptor(1u, windBuf->GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool.Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, sets[0], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, sets[1], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VolumetricClouds: raymarch bind failed");
            }
            const uint32_t halfW = (std::max)(1u, (b.Width + 1u) / 2u);
            const uint32_t halfH = (std::max)(1u, (b.Height + 1u) / 2u);
            cmd.Dispatch((halfW + 7u) / 8u, (halfH + 7u) / 8u, 1u);
            if (b.DispatchCount) ++(*b.DispatchCount);
        }

        // 2. Full-resolution hardware premultiplied alpha composite over SceneColor
        nri::Pipeline* compPSO = m_Owner->GetOrCreateCompositePipeline(b.SceneTargetFormat);
        if (!compPSO ||
            !m_Recorder.BeginPass("VolumetricCloudComposite") ||
            !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateTextureRange(sets[2], 0u, 0u, { currTex->GetSRV(), depthSRV })) {
            return RenderPassResult::Failed("VolumetricClouds: composite setup failed");
        }
        {
            nri::AttachmentDesc att{};
            att.descriptor = b.SceneColorRTV;
            att.loadOp = nri::LoadOp::LOAD;
            att.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc rd{};
            rd.colors = &att;
            rd.colorNum = 1u;

            auto& cmd = m_Recorder.Commands();
            m_Recorder.BeginRendering(rd);
            cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(b.Width), static_cast<float>(b.Height), 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(b.Width), static_cast<nri::Dim_t>(b.Height) });
            cmd.SetPipeline(compPSO);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_CompositeLayout);
            cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV());
            cmd.SetRootDescriptor(1u, windBuf->GetCBV());
            pool.Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, sets[2])) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VolumetricClouds: composite bind failed");
            }
            cmd.Draw(3u, 1u, 0u, 0u);
            m_Recorder.EndRendering();
        }

        // Advance per-view temporal history after recording succeeds
        m_Owner->m_ActiveHistory->CurrSlot = m_Owner->m_ActiveWriteSlot ^ 1u;
        m_Owner->m_ActiveHistory->HasHistory = true;
        m_Owner->m_ActiveHistory->PrevViewProjZO = b.UnjitteredViewProjZO;
        ++m_Owner->m_ActiveHistory->FrameIndex;

        return m_Recorder.Commands().IsRecording() ? RenderPassResult{} : RenderPassResult::Failed("VolumetricClouds: command buffer failed");
    }

    void VolumetricCloudPass::CloudRenderStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
