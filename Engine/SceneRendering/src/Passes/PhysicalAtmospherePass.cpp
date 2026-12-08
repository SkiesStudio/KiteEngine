#include "PhysicalAtmospherePass.hpp"
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <vector>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr uint32_t kTransmittanceWidth = 256u;
        constexpr uint32_t kTransmittanceHeight = 64u;
        constexpr uint32_t kMultiScatterSize = 32u;
        constexpr uint32_t kSkyViewWidth = 192u;
        constexpr uint32_t kSkyViewHeight = 108u;
        constexpr uint32_t kAerialSize = 32u;
        constexpr uint32_t kDynamicSkyCubeSize = 64u;
        constexpr uint32_t kDynamicIrradSize = 32u;
        constexpr uint32_t kDynamicPrefilterSize = 64u;
        constexpr uint32_t kDynamicPrefilterMips = 5u;

        struct DynamicSkyIBLPushConstants {
            uint32_t DstSize = 64u;
            uint32_t FaceIndex = 0u;
            uint32_t MipIndex = 0u;
            float Roughness = 0.0f;
        };
        static_assert(sizeof(DynamicSkyIBLPushConstants) == 16u);

        bool UploadSingleRGBA16F(RHITexture& tex, const uint16_t rgba[4]) {
            if (!tex.IsValid()) return false;
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = rgba;
            sub.sliceNum = 1u;
            sub.rowPitch = 8u;
            sub.slicePitch = 8u;
            nri::TextureUploadDesc up{};
            up.texture = tex.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = {
                nri::AccessBits::SHADER_RESOURCE,
                nri::Layout::SHADER_RESOURCE,
                nri::StageBits::ALL
            };
            return RHIDevice::Get().UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS;
        }

        bool ClearCubemapToZeroRGBA16F(RHITexture& cubeTex) {
            if (!cubeTex.IsValid()) return false;
            const uint32_t baseSize = cubeTex.GetWidth();
            const uint32_t mipCount = cubeTex.GetMipCount();
            std::vector<uint16_t> zeros(static_cast<size_t>(baseSize) * baseSize * 4u, 0u);
            std::vector<nri::TextureSubresourceUploadDesc> subs;
            subs.reserve(6u * mipCount);
            for (uint32_t layer = 0u; layer < 6u; ++layer) {
                for (uint32_t mip = 0u; mip < mipCount; ++mip) {
                    const uint32_t mipSize = (std::max)(1u, baseSize >> mip);
                    nri::TextureSubresourceUploadDesc sub{};
                    sub.slices = zeros.data();
                    sub.sliceNum = 1u;
                    sub.rowPitch = mipSize * 8u;
                    sub.slicePitch = mipSize * mipSize * 8u;
                    subs.push_back(sub);
                }
            }
            nri::TextureUploadDesc up{};
            up.texture = cubeTex.GetNative();
            up.subresources = subs.data();
            up.planes = nri::PlaneBits::COLOR;
            up.after = {
                nri::AccessBits::SHADER_RESOURCE,
                nri::Layout::SHADER_RESOURCE,
                nri::StageBits::ALL
            };
            return RHIDevice::Get().UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS;
        }
    } // namespace

    uint64_t PhysicalAtmospherePass::ComputeDynamicIBLHash(const RenderWorld& world, const SceneLighting& lighting) {
        uint64_t h = ComputeStaticParamsHash(world.Skybox);
        auto mixF = [&](float v) {
            h = (h ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
        };
        const glm::vec3 skySunDir = lighting.HasAtmosphereSkySun ? lighting.AtmosphereSkySunDirection : lighting.SunDirection;
        const glm::vec3 skySunColor = lighting.HasAtmosphereSkySun ? lighting.AtmosphereSkySunColor : lighting.SunColor;
        const float rawSunInt = lighting.HasAtmosphereSkySun
            ? lighting.AtmosphereSkySunIntensity
            : (world.DirectionalLight ? world.DirectionalLight->Intensity : 1.0f);
        mixF(skySunDir.x);
        mixF(skySunDir.y);
        mixF(skySunDir.z);
        mixF(skySunColor.x);
        mixF(skySunColor.y);
        mixF(skySunColor.z);
        mixF(rawSunInt);
        mixF(world.Skybox.Intensity);
        mixF(world.Skybox.Exposure);
        mixF(world.Skybox.SunSize);
        mixF(world.Skybox.Turbidity);
        return h;
    }

    uint64_t PhysicalAtmospherePass::ComputeStaticParamsHash(const RenderSkyboxData& sky) {
        uint64_t h = 14695981039346656037ull;
        auto mixF = [&](float v) {
            h = (h ^ std::bit_cast<uint32_t>(v)) * 1099511628211ull;
        };
        mixF(sky.PlanetRadiusKm);
        mixF(sky.AtmosphereHeightKm);
        mixF(sky.RayleighScattering.x);
        mixF(sky.RayleighScattering.y);
        mixF(sky.RayleighScattering.z);
        mixF(sky.RayleighScaleHeightKm);
        mixF(sky.MieScattering);
        mixF(sky.MieExtinction);
        mixF(sky.MieScaleHeightKm);
        mixF(sky.MieAnisotropy);
        mixF(sky.OzoneAbsorption.x);
        mixF(sky.OzoneAbsorption.y);
        mixF(sky.OzoneAbsorption.z);
        mixF(sky.OzoneCenterKm);
        mixF(sky.OzoneWidthKm);
        mixF(sky.GroundAlbedo.x);
        mixF(sky.GroundAlbedo.y);
        mixF(sky.GroundAlbedo.z);
        mixF(sky.AtmosphericWeatherTurbidity);
        return h;
    }

    bool PhysicalAtmospherePass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_LinearClampSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("PhysicalAtmospherePass: Failed to initialize linear clamp sampler.");
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreatePipelines() || !CreatePersistentTextures()) {
            Shutdown();
            return false;
        }
        m_LastDeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        return true;
    }

    bool PhysicalAtmospherePass::ReloadShaders(const RHIDevice& device) {
        const auto prevEpoch = device.GetEpoch();
        if (!CompileShaders(device) || !CreatePipelines()) {
            return false;
        }
        m_LastDeviceEpoch = prevEpoch;
        m_StaticLUTsValid = false;
        m_SkyViewValid = false;
        m_AerialValid = false;
        m_IBL.HasPublished = false;
        m_IBL.CycleActive = false;
        m_IBL.LastPublishedHash = 0ull;
        return true;
    }

    void PhysicalAtmospherePass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_TransmittancePipeline = nullptr;
        m_MultiScatteringPipeline = nullptr;
        m_SkyViewPipeline = nullptr;
        m_AerialPerspectivePipeline = nullptr;
        m_CaptureSkyFacePipeline = nullptr;
        m_ConvolveIrradiancePipeline = nullptr;
        m_PrefilterSpecularPipeline = nullptr;
        m_PipelineLayout.Shutdown();
        m_IBLPipelineLayout.Shutdown();
        m_DescriptorRing.Shutdown();
        m_TransmittanceCS = {};
        m_MultiScatteringCS = {};
        m_SkyViewCS = {};
        m_AerialPerspectiveCS = {};
        m_CaptureSkyFaceCS = {};
        m_ConvolveIrradianceCS = {};
        m_PrefilterSpecularCS = {};
        m_TransmittanceLUT.Shutdown();
        m_MultiScatteringLUT.Shutdown();
        m_SkyViewLUT.Shutdown();
        m_AerialPerspectiveLUT.Shutdown();
        m_DynamicSkyCube.Shutdown();
        for (auto& tex : m_DynamicIrradiance) tex.reset();
        for (auto& tex : m_DynamicPrefilter) tex.reset();
        m_FallbackWhite2D.Shutdown();
        m_FallbackNeutralAerial3D.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_LastStaticHash = 0ull;
        m_LastDeviceEpoch = 0ull;
        m_StaticLUTsValid = false;
        m_SkyViewValid = false;
        m_AerialValid = false;
        m_RunStaticThisFrame = false;
        m_IBL = {};
        m_IBLRunCaptureThisFrame = false;
        m_IBLRunConvolveThisFrame = false;
        m_IBLStartStage = 0u;
        m_IBLEndStage = 0u;
        m_RootSignatureDwords = 0u;
        m_Initialized = false;
    }

    bool PhysicalAtmospherePass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("PhysicalAtmosphere.hlsl", shaderPath, shaderSource, "PhysicalAtmospherePass")) {
            return false;
        }
        std::filesystem::path iblShaderPath;
        std::string iblShaderSource;
        if (!LoadSceneShaderSource("DynamicSkyIBL.hlsl", iblShaderPath, iblShaderSource, "PhysicalAtmospherePass")) {
            return false;
        }

        std::vector<SceneShaderBatchItem> items;
        items.push_back({ &shaderSource, shaderPath, "CSTransmittanceLUT", RHIShaderStage::Compute, "6_0", {},
                          &m_TransmittanceCS, "PhysicalAtmospherePass", false });
        items.push_back({ &shaderSource, shaderPath, "CSMultiScatteringLUT", RHIShaderStage::Compute, "6_0", {},
                          &m_MultiScatteringCS, "PhysicalAtmospherePass", false });
        items.push_back({ &shaderSource, shaderPath, "CSSkyViewLUT", RHIShaderStage::Compute, "6_0", {},
                          &m_SkyViewCS, "PhysicalAtmospherePass", false });
        items.push_back({ &shaderSource, shaderPath, "CSAerialPerspectiveLUT", RHIShaderStage::Compute, "6_0",
                          { { "KITE_ATMO_VOLUME_OUT", "1" } },
                          &m_AerialPerspectiveCS, "PhysicalAtmospherePass", false });
        items.push_back({ &iblShaderSource, iblShaderPath, "CSCaptureSkyFace", RHIShaderStage::Compute, "6_0", {},
                          &m_CaptureSkyFaceCS, "PhysicalAtmospherePass", false });
        items.push_back({ &iblShaderSource, iblShaderPath, "CSConvolveIrradianceFace", RHIShaderStage::Compute, "6_0", {},
                          &m_ConvolveIrradianceCS, "PhysicalAtmospherePass", false });
        items.push_back({ &iblShaderSource, iblShaderPath, "CSPrefilterSpecularFaceMip", RHIShaderStage::Compute, "6_0", {},
                          &m_PrefilterSpecularCS, "PhysicalAtmospherePass", false });
        return CompileSceneShaderBatch(device, items);
    }

    bool PhysicalAtmospherePass::CreatePipelineLayout() {
        nri::RootDescriptorDesc rootCBV{};
        rootCBV.registerIndex = 0u;
        rootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBV.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc texAndSamplerRanges[2]{};
        texAndSamplerRanges[0].baseRegisterIndex = 0u;
        texAndSamplerRanges[0].descriptorNum = 2u; // t0: TransmittanceLUT, t1: MultiScatteringLUT
        texAndSamplerRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        texAndSamplerRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        texAndSamplerRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        texAndSamplerRanges[1].baseRegisterIndex = 0u;
        texAndSamplerRanges[1].descriptorNum = 1u; // s0: LinearClamp
        texAndSamplerRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        texAndSamplerRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc uavRange{};
        uavRange.baseRegisterIndex = 0u;
        uavRange.descriptorNum = 1u; // u0: destination LUT (2D or 3D)
        uavRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        uavRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1u;
        sets[0].ranges = texAndSamplerRanges;
        sets[0].rangeNum = 2u;
        sets[1].registerSpace = 2u;
        sets[1].ranges = &uavRange;
        sets[1].rangeNum = 1u;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCBV;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.rootSamplers = nullptr;
        layoutDesc.rootSamplerNum = 0u;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 2u;
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        // 1 Root CBV (2 DWORDs) + 3 Descriptor Tables (space1 SRV + space1 Sampler + space2 UAV) = 5 DWORDs <= 64
        m_RootSignatureDwords = 5u;
        if (!m_PipelineLayout.Init(layoutDesc)) {
            return false;
        }

        nri::RootConstantDesc iblRootConst{};
        iblRootConst.registerIndex = 1u;
        iblRootConst.size = sizeof(DynamicSkyIBLPushConstants);
        iblRootConst.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc iblRanges[2]{};
        iblRanges[0].baseRegisterIndex = 0u;
        iblRanges[0].descriptorNum = 3u; // t0: SkyViewLUT, t1: TransmittanceLUT, t2: SrcSkyCube
        iblRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        iblRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        iblRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        iblRanges[1].baseRegisterIndex = 0u;
        iblRanges[1].descriptorNum = 1u; // s0: LinearClamp
        iblRanges[1].descriptorType = nri::DescriptorType::SAMPLER;
        iblRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc iblUavRange{};
        iblUavRange.baseRegisterIndex = 0u;
        iblUavRange.descriptorNum = 1u;
        iblUavRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        iblUavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        iblUavRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorSetDesc iblSets[2]{};
        iblSets[0].registerSpace = 1u;
        iblSets[0].ranges = iblRanges;
        iblSets[0].rangeNum = 2u;
        iblSets[1].registerSpace = 2u;
        iblSets[1].ranges = &iblUavRange;
        iblSets[1].rangeNum = 1u;

        nri::PipelineLayoutDesc iblLayoutDesc{};
        iblLayoutDesc.rootRegisterSpace = 0u;
        iblLayoutDesc.rootDescriptors = &rootCBV;
        iblLayoutDesc.rootDescriptorNum = 1u;
        iblLayoutDesc.rootConstants = &iblRootConst;
        iblLayoutDesc.rootConstantNum = 1u;
        iblLayoutDesc.rootSamplers = nullptr;
        iblLayoutDesc.rootSamplerNum = 0u;
        iblLayoutDesc.descriptorSets = iblSets;
        iblLayoutDesc.descriptorSetNum = 2u;
        iblLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        // 1 Root CBV (2) + 16B Root Constants (4) + 3 Descriptor Tables (3) = 9 DWORDs <= 64
        m_RootSignatureDwords = (std::max)(m_RootSignatureDwords, 9u);
        return m_IBLPipelineLayout.Init(iblLayoutDesc);
    }

    bool PhysicalAtmospherePass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();
        auto makeCompute = [&](const RHIPipelineLayout& layout, const RHIShaderBytecode& cs) {
            RHIComputePipelineDesc desc{};
            desc.Layout = &layout;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };
        m_TransmittancePipeline = makeCompute(m_PipelineLayout, m_TransmittanceCS);
        m_MultiScatteringPipeline = makeCompute(m_PipelineLayout, m_MultiScatteringCS);
        m_SkyViewPipeline = makeCompute(m_PipelineLayout, m_SkyViewCS);
        m_AerialPerspectivePipeline = makeCompute(m_PipelineLayout, m_AerialPerspectiveCS);
        m_CaptureSkyFacePipeline = makeCompute(m_IBLPipelineLayout, m_CaptureSkyFaceCS);
        m_ConvolveIrradiancePipeline = makeCompute(m_IBLPipelineLayout, m_ConvolveIrradianceCS);
        m_PrefilterSpecularPipeline = makeCompute(m_IBLPipelineLayout, m_PrefilterSpecularCS);
        return m_TransmittancePipeline &&
               m_MultiScatteringPipeline &&
               m_SkyViewPipeline &&
               m_AerialPerspectivePipeline &&
               m_CaptureSkyFacePipeline &&
               m_ConvolveIrradiancePipeline &&
               m_PrefilterSpecularPipeline;
    }

    bool PhysicalAtmospherePass::IsDynamicIBLReady() const {
        if (!m_DynamicSkyCube.IsValid() || !m_DynamicSkyCube.GetSRV() || !m_DynamicSkyCube.GetUAV()) {
            return false;
        }
        for (size_t i = 0u; i < 2u; ++i) {
            if (!m_DynamicIrradiance[i] || !m_DynamicIrradiance[i]->IsValid() ||
                !m_DynamicIrradiance[i]->GetSRV() || !m_DynamicIrradiance[i]->GetUAV() ||
                !m_DynamicPrefilter[i] || !m_DynamicPrefilter[i]->IsValid() ||
                !m_DynamicPrefilter[i]->GetSRV()) {
                return false;
            }
            for (uint32_t mip = 0u; mip < kDynamicPrefilterMips; ++mip) {
                if (!m_DynamicPrefilter[i]->GetMipUAV(mip)) return false;
            }
        }
        return true;
    }

    bool PhysicalAtmospherePass::CreatePersistentTextures() {
        auto descTrans = RHITextureDesc::StorageTexture2D(
            kTransmittanceWidth, kTransmittanceHeight, RHITextureFormat::RGBA16_FLOAT, "AtmoTransmittanceLUT");
        auto descMS = RHITextureDesc::StorageTexture2D(
            kMultiScatterSize, kMultiScatterSize, RHITextureFormat::RGBA16_FLOAT, "AtmoMultiScatteringLUT");
        auto descSky = RHITextureDesc::StorageTexture2D(
            kSkyViewWidth, kSkyViewHeight, RHITextureFormat::RGBA16_FLOAT, "AtmoSkyViewLUT");
        auto descAerial = RHITextureDesc::StorageTexture3D(
            kAerialSize, kAerialSize, kAerialSize, RHITextureFormat::RGBA16_FLOAT, "AtmoAerialPerspectiveLUT");

        RHITextureDesc fb2D = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::RGBA16_FLOAT, "AtmoFallback2D");
        fb2D.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        RHITextureDesc fb3D = RHITextureDesc::StorageTexture3D(1u, 1u, 1u, RHITextureFormat::RGBA16_FLOAT, "AtmoFallback3D");
        fb3D.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;

        RHITextureDesc skyCubeDesc = RHITextureDesc::CubemapStorage(
            kDynamicSkyCubeSize, 1u, RHITextureFormat::RGBA16_FLOAT, "AtmoDynamicSkyCube");
        skyCubeDesc.Usage = skyCubeDesc.Usage | RHITextureUsage::CopyDest;

        if (!m_TransmittanceLUT.Init(descTrans) ||
            !m_MultiScatteringLUT.Init(descMS) ||
            !m_SkyViewLUT.Init(descSky) ||
            !m_AerialPerspectiveLUT.Init(descAerial) ||
            !m_DynamicSkyCube.Init(skyCubeDesc) ||
            !m_FallbackWhite2D.Init(fb2D) ||
            !m_FallbackNeutralAerial3D.Init(fb3D)) {
            KITE_CORE_ERROR("PhysicalAtmospherePass: Failed allocating LUT/sky cube textures.");
            return false;
        }
        if (!ClearCubemapToZeroRGBA16F(m_DynamicSkyCube)) {
            KITE_CORE_ERROR("PhysicalAtmospherePass: Failed initializing DynamicSkyCube.");
            return false;
        }

        for (uint32_t slot = 0u; slot < 2u; ++slot) {
            RHITextureDesc irradDesc = RHITextureDesc::CubemapStorage(
                kDynamicIrradSize, 1u, RHITextureFormat::RGBA16_FLOAT,
                "AtmoDynamicSkyIrradiance" + std::to_string(slot));
            irradDesc.Usage = irradDesc.Usage | RHITextureUsage::CopyDest;

            RHITextureDesc prefDesc = RHITextureDesc::CubemapStorage(
                kDynamicPrefilterSize, kDynamicPrefilterMips, RHITextureFormat::RGBA16_FLOAT,
                "AtmoDynamicSkyPrefilter" + std::to_string(slot));
            prefDesc.Usage = prefDesc.Usage | RHITextureUsage::CopyDest;

            m_DynamicIrradiance[slot] = std::make_shared<RHITexture>();
            m_DynamicPrefilter[slot] = std::make_shared<RHITexture>();
            if (!m_DynamicIrradiance[slot]->Init(irradDesc) ||
                !m_DynamicPrefilter[slot]->Init(prefDesc) ||
                !ClearCubemapToZeroRGBA16F(*m_DynamicIrradiance[slot]) ||
                !ClearCubemapToZeroRGBA16F(*m_DynamicPrefilter[slot])) {
                KITE_CORE_ERROR("PhysicalAtmospherePass: Failed allocating DynamicSkyIBL slot {}.", slot);
                return false;
            }
        }

        // IEEE-754 half-precision float constants: 0x3C00 = 1.0f, 0x0000 = 0.0f
        const uint16_t kWhiteHalf[4] = { 0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u };
        const uint16_t kNeutralAerialHalf[4] = { 0x0000u, 0x0000u, 0x0000u, 0x3C00u };
        if (!UploadSingleRGBA16F(m_FallbackWhite2D, kWhiteHalf) ||
            !UploadSingleRGBA16F(m_FallbackNeutralAerial3D, kNeutralAerialHalf)) {
            KITE_CORE_ERROR("PhysicalAtmospherePass: Failed uploading fallback LUT texels.");
            return false;
        }
        return true;
    }

    bool PhysicalAtmospherePass::EnsureDescriptorSets() {
        if (!m_PipelineLayout.IsValid() || !m_IBLPipelineLayout.IsValid()) return false;
        if (!m_DescriptorRing.IsValid()) {
            RHIDescriptorRingDesc ringDesc{};
            ringDesc.PoolDesc.DebugName = "PhysicalAtmoDescPool";
            ringDesc.PoolDesc.MaxDescriptorSets = 32u;
            ringDesc.PoolDesc.MaxTextures = 64u;
            ringDesc.PoolDesc.MaxSamplers = 16u;
            ringDesc.PoolDesc.MaxStorageTextures = 32u;
            ringDesc.MinSlots = 3u;
            ringDesc.MaxSlots = 8u;
            ringDesc.DebugName = "PhysicalAtmoDescRing";
            return m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.assign(17u, nullptr);
                // [0..7] 4 LUT passes (space1 SRV + space2 UAV)
                for (size_t p = 0u; p < 4u; ++p) {
                    sets[p * 2u + 0u] = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                    sets[p * 2u + 1u] = pool.AllocateDescriptorSet(m_PipelineLayout, 1u);
                    if (!sets[p * 2u + 0u] || !sets[p * 2u + 1u]) return false;
                    if (!pool.UpdateTextureRange(sets[p * 2u + 0u], 0u, 0u,
                                                 { m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV() }) ||
                        !pool.UpdateSampler(sets[p * 2u + 0u], 1u, 0u, m_LinearClampSampler.GetNative())) {
                        return false;
                    }
                }
                // [8..16] Dynamic Sky IBL sets:
                // [8] capture space1, [9] capture space2, [10] convolve/prefilter space1,
                // [11] irradiance space2, [12..16] prefilter mips 0..4 space2
                nri::Descriptor* defaultCubeSRV = RHIMaterial::GetDefaultIrradianceCubemap()
                    ? RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV() : nullptr;
                if (!defaultCubeSRV) return false;
                sets[8] = pool.AllocateDescriptorSet(m_IBLPipelineLayout, 0u);
                sets[9] = pool.AllocateDescriptorSet(m_IBLPipelineLayout, 1u);
                sets[10] = pool.AllocateDescriptorSet(m_IBLPipelineLayout, 0u);
                sets[11] = pool.AllocateDescriptorSet(m_IBLPipelineLayout, 1u);
                for (size_t m = 0u; m < kDynamicPrefilterMips; ++m) {
                    sets[12u + m] = pool.AllocateDescriptorSet(m_IBLPipelineLayout, 1u);
                    if (!sets[12u + m]) return false;
                }
                if (!sets[8] || !sets[9] || !sets[10] || !sets[11]) return false;
                if (!pool.UpdateTextureRange(sets[8], 0u, 0u, { m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV(), defaultCubeSRV }) ||
                    !pool.UpdateSampler(sets[8], 1u, 0u, m_LinearClampSampler.GetNative()) ||
                    !pool.UpdateTextureRange(sets[10], 0u, 0u, { m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV(), m_DynamicSkyCube.GetSRV() }) ||
                    !pool.UpdateSampler(sets[10], 1u, 0u, m_LinearClampSampler.GetNative())) {
                    return false;
                }
                return true;
            });
        }
        return m_DescriptorRing.EnsureIdleSlot(false);
    }

    void PhysicalAtmospherePass::PrepareFramePlan(const RenderWorld& world,
                                                  const SceneLighting& lighting,
                                                  const SceneRenderSettings& settings,
                                                  bool atmosphereEnabled,
                                                  bool allowIBLCycleAdvance,
                                                  uint64_t deviceEpoch) {
        m_IBLRunCaptureThisFrame = false;
        m_IBLRunConvolveThisFrame = false;
        m_IBLStartStage = 0u;
        m_IBLEndStage = 0u;
        m_IBL.FacesUpdatedLastFrame = 0u;

        if (!atmosphereEnabled || !IsInitialized()) {
            return;
        }
        if (m_IBL.LastDeviceEpoch != deviceEpoch) {
            m_IBL = {};
            m_IBL.LastDeviceEpoch = deviceEpoch;
        }
        if (!allowIBLCycleAdvance || !settings.EnableDynamicSkyIBL || !IsDynamicIBLReady()) {
            return;
        }

        const uint64_t curHash = ComputeDynamicIBLHash(world, lighting);
        if (!m_IBL.CycleActive) {
            if (!m_IBL.HasPublished || m_IBL.LastPublishedHash != curHash) {
                m_IBL.CycleActive = true;
                m_IBL.WriteSlot = m_IBL.HasPublished ? (m_IBL.PublishedSlot ^ 1u) : 0u;
                m_IBL.StageCursor = 0u;
                m_IBL.ActiveCycleHash = curHash;
                m_IBL.PendingHashRestart = false;
            }
        } else if (m_IBL.ActiveCycleHash != curHash) {
            m_IBL.PendingHashRestart = true;
            m_IBL.PendingRestartHash = curHash;
        }

        if (m_IBL.CycleActive) {
            const uint32_t amortFrames = std::clamp(settings.DynamicSkyIBLAmortizationFrames, 1u, 12u);
            const uint32_t stagesPerFrame = (std::max)(1u, (12u + amortFrames - 1u) / amortFrames);
            m_IBLStartStage = m_IBL.StageCursor;
            m_IBLEndStage = (std::min)(12u, m_IBLStartStage + stagesPerFrame);
            m_IBLRunCaptureThisFrame = (m_IBLStartStage < 6u);
            m_IBLRunConvolveThisFrame = (m_IBLEndStage > 6u);
        }
    }

    void PhysicalAtmospherePass::SetFrameInputs(const PhysicalAtmosphereFrameBinding& binding) {
        m_Frame = binding;
        m_RunStaticThisFrame = false;
        if (m_Frame->Enabled && m_Frame->World) {
            const uint64_t curHash = ComputeStaticParamsHash(m_Frame->World->Skybox);
            const uint64_t curEpoch = RHIDevice::Get().IsInitialized() ? RHIDevice::Get().GetEpoch() : 0ull;
            m_PendingStaticHash = curHash;
            m_RunStaticThisFrame = (!m_StaticLUTsValid || m_LastStaticHash != curHash || m_LastDeviceEpoch != curEpoch);
        }
    }

    RHIPhysicalAtmosphereConstants PhysicalAtmospherePass::BuildConstants(const PhysicalAtmosphereFrameBinding& b) const {
        RHIPhysicalAtmosphereConstants c{};
        if (!b.World || !b.Camera) return c;

        const auto& sky = b.World->Skybox;
        glm::vec3 sunDir = (b.Lighting.HasAtmosphereSkySun && sky.SyncWithSun)
            ? b.Lighting.AtmosphereSkySunDirection
            : ((b.World->DirectionalLight && sky.SyncWithSun) ? b.Lighting.SunDirection : glm::vec3(sky.SunDirection));
        const float sunLenSq = glm::dot(sunDir, sunDir);
        sunDir = (sunLenSq > 1e-6f) ? (sunDir / std::sqrt(sunLenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);

        const float rawSunInt = b.Lighting.HasAtmosphereSkySun
            ? std::max(0.0f, b.Lighting.AtmosphereSkySunIntensity)
            : (b.World->DirectionalLight ? std::max(0.0f, b.World->DirectionalLight->Intensity) : 1.0f);
        const glm::vec3 skySunColor = b.Lighting.HasAtmosphereSkySun
            ? b.Lighting.AtmosphereSkySunColor
            : b.Lighting.SunColor;
        const float skyIntensity = (std::isfinite(sky.Intensity) && sky.Intensity >= 0.0f) ? sky.Intensity : 1.0f;
        const float skyExposure = (std::isfinite(sky.Exposure) && sky.Exposure >= 0.0f) ? sky.Exposure : 1.0f;

        const glm::vec3 camPos = b.Camera->GetPosition();
        const float camAltKm = std::clamp(std::max(0.0f, camPos.y) * 0.001f + 0.05f, 0.01f, std::max(1.0f, sky.AtmosphereHeightKm - 1.0f));

        constexpr float kDefaultPhysSunRadius = 0.00462512f;
        float sunAngularRadius = sky.PhysicalSunAngularRadius;
        if (b.World->DirectionalLight && sky.SyncWithSun &&
            (std::abs(b.World->DirectionalLight->SolarAngularRadius - kDefaultPhysSunRadius) > 1e-6f ||
             std::abs(sky.PhysicalSunAngularRadius - kDefaultPhysSunRadius) <= 1e-6f)) {
            sunAngularRadius = b.World->DirectionalLight->SolarAngularRadius;
        }
        sunAngularRadius = std::clamp(sunAngularRadius, 0.001f, 0.25f);

        c.InvViewProjection = glm::inverse(b.UnjitteredViewProjZO);
        c.CameraPosAndAltKm = glm::vec4(camPos, camAltKm);
        c.SunDirAndIntensity = glm::vec4(sunDir, rawSunInt * skyExposure);
        c.SunColorAndRadius = glm::vec4(
            glm::max(skySunColor, glm::vec3(0.0f)),
            sunAngularRadius);
        c.RayleighAndScaleH = glm::vec4(
            glm::max(sky.RayleighScattering, glm::vec3(0.0f)),
            std::max(sky.RayleighScaleHeightKm, 0.1f));
        c.MieAndScaleH = glm::vec4(
            std::max(sky.MieScattering, 0.0f),
            std::max(sky.MieExtinction, std::max(sky.MieScattering, 0.0f)),
            std::max(sky.MieScaleHeightKm, 0.1f),
            std::clamp(sky.MieAnisotropy, -0.95f, 0.95f));
        c.OzoneAndBounds = glm::vec4(
            glm::max(sky.OzoneAbsorption, glm::vec3(0.0f)),
            std::max(sky.OzoneCenterKm, 1.0f));
        c.PlanetAndAerial = glm::vec4(
            std::max(sky.PlanetRadiusKm, 100.0f),
            std::max(sky.AtmosphereHeightKm, 5.0f),
            std::max(sky.OzoneWidthKm, 0.5f),
            std::max(sky.AerialPerspectiveDistanceKm, 0.5f));
        c.GroundAlbedoAndWeather = glm::vec4(
            glm::clamp(sky.GroundAlbedo, glm::vec3(0.0f), glm::vec3(1.0f)),
            std::clamp(sky.AtmosphericWeatherTurbidity * std::max(sky.Turbidity, 0.1f), 0.05f, 10.0f));
        c.SkyViewParams = glm::vec4(
            skyIntensity,
            skyExposure,
            static_cast<float>(kTransmittanceWidth),
            static_cast<float>(kTransmittanceHeight));
        return c;
    }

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
            graph.AddPass("AtmoAerialPerspective", Queue::AsyncCompute, {
                { b.TransmittanceRes, Layout::ShaderResource },
                { b.MultiScatteringRes, Layout::ShaderResource },
                { b.AerialPerspectiveRes, Layout::ShaderResourceStorage, Access::Write }
            });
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
                                  nri::Pipeline* pipeline,
                                  size_t setPairIndex,
                                  nri::Descriptor* srv0,
                                  nri::Descriptor* srv1,
                                  nri::Descriptor* uavDst,
                                  uint32_t gx, uint32_t gy, uint32_t gz) -> bool {
            nri::DescriptorSet* texSet = sets[setPairIndex * 2u + 0u];
            nri::DescriptorSet* uavSet = sets[setPairIndex * 2u + 1u];
            if (!texSet || !uavSet || !uavDst || !pipeline) return false;
            if (!m_Recorder.BeginPass(passName) ||
                !m_Recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTextureRange(texSet, 0u, 0u, { srv0, srv1 }) ||
                !pool.UpdateStorageTexture(uavSet, 0u, 0u, uavDst)) {
                return false;
            }
            auto& cmd = m_Recorder.Commands();
            cmd.SetPipeline(pipeline);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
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
            if (!recordDispatch("AtmoTransmittance", m_TransmittancePipeline, 0u,
                                m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV(),
                                m_TransmittanceLUT.GetUAV(),
                                (kTransmittanceWidth + 7u) / 8u, (kTransmittanceHeight + 7u) / 8u, 1u)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoTransmittance failed");
            }
            if (!recordDispatch("AtmoMultiScattering", m_MultiScatteringPipeline, 1u,
                                m_TransmittanceLUT.GetSRV(), m_FallbackWhite2D.GetSRV(),
                                m_MultiScatteringLUT.GetUAV(),
                                (kMultiScatterSize + 7u) / 8u, (kMultiScatterSize + 7u) / 8u, 1u)) {
                return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoMultiScattering failed");
            }
            m_StaticLUTsValid = true;
            m_LastStaticHash = m_PendingStaticHash;
            m_LastDeviceEpoch = RHIDevice::Get().IsInitialized() ? RHIDevice::Get().GetEpoch() : 0ull;
        }

        if (!recordDispatch("AtmoSkyView", m_SkyViewPipeline, 2u,
                            m_TransmittanceLUT.GetSRV(), m_MultiScatteringLUT.GetSRV(),
                            m_SkyViewLUT.GetUAV(),
                            (kSkyViewWidth + 7u) / 8u, (kSkyViewHeight + 7u) / 8u, 1u)) {
            return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoSkyView failed");
        }
        m_SkyViewValid = true;

        if (m_Frame->RunAerialPerspective && m_Frame->AerialPerspectiveRes != UINT32_MAX) {
            if (!recordDispatch("AtmoAerialPerspective", m_AerialPerspectivePipeline, 3u,
                                m_TransmittanceLUT.GetSRV(), m_MultiScatteringLUT.GetSRV(),
                                m_AerialPerspectiveLUT.GetUAV(),
                                (kAerialSize + 3u) / 4u, (kAerialSize + 3u) / 4u, (kAerialSize + 3u) / 4u)) {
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
                                         { m_SkyViewLUT.GetSRV(), m_TransmittanceLUT.GetSRV(), defaultCubeSRV }) ||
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
                const DynamicSkyIBLPushConstants push{ kDynamicSkyCubeSize, stage, 0u, 0.0f };
                cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
                cmd.Dispatch((kDynamicSkyCubeSize + 7u) / 8u, (kDynamicSkyCubeSize + 7u) / 8u, 1u);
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
            for (uint32_t mip = 0u; mip < kDynamicPrefilterMips; ++mip) {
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
                const DynamicSkyIBLPushConstants irradPush{ kDynamicIrradSize, face, 0u, 0.0f };
                cmd.SetRootConstants(0u, &irradPush, sizeof(irradPush), nri::BindPoint::COMPUTE);
                cmd.Dispatch((kDynamicIrradSize + 7u) / 8u, (kDynamicIrradSize + 7u) / 8u, 1u);
                if (m_Frame->DispatchCount) ++(*m_Frame->DispatchCount);

                cmd.SetPipeline(m_PrefilterSpecularPipeline);
                for (uint32_t mip = 0u; mip < kDynamicPrefilterMips; ++mip) {
                    if (!m_Recorder.BindDescriptor(1u, sets[12u + mip], nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("PhysicalAtmospherePass: AtmoDynamicSkyIBL prefilter bind failed");
                    }
                    const uint32_t mipSize = (std::max)(1u, kDynamicPrefilterSize >> mip);
                    const float roughness = static_cast<float>(mip) / static_cast<float>(kDynamicPrefilterMips - 1u);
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
