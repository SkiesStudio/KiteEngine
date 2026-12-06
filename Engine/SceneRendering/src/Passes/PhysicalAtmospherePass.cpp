#include "PhysicalAtmospherePass.hpp"
#include <Kite/Log.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr uint32_t kTransmittanceWidth = 256u;
        constexpr uint32_t kTransmittanceHeight = 64u;
        constexpr uint32_t kMultiScatterSize = 32u;
        constexpr uint32_t kSkyViewWidth = 192u;
        constexpr uint32_t kSkyViewHeight = 108u;
        constexpr uint32_t kAerialSize = 32u;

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
    } // namespace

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
        return true;
    }

    void PhysicalAtmospherePass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_TransmittancePipeline = nullptr;
        m_MultiScatteringPipeline = nullptr;
        m_SkyViewPipeline = nullptr;
        m_AerialPerspectivePipeline = nullptr;
        m_PipelineLayout.Shutdown();
        m_DescriptorRing.Shutdown();
        m_TransmittanceCS = {};
        m_MultiScatteringCS = {};
        m_SkyViewCS = {};
        m_AerialPerspectiveCS = {};
        m_TransmittanceLUT.Shutdown();
        m_MultiScatteringLUT.Shutdown();
        m_SkyViewLUT.Shutdown();
        m_AerialPerspectiveLUT.Shutdown();
        m_FallbackWhite2D.Shutdown();
        m_FallbackNeutralAerial3D.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_LastStaticHash = 0ull;
        m_LastDeviceEpoch = 0ull;
        m_StaticLUTsValid = false;
        m_SkyViewValid = false;
        m_AerialValid = false;
        m_RunStaticThisFrame = false;
        m_RootSignatureDwords = 0u;
        m_Initialized = false;
    }

    bool PhysicalAtmospherePass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("PhysicalAtmosphere.hlsl", shaderPath, shaderSource, "PhysicalAtmospherePass")) {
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
        return CompileSceneShaderBatch(device, items);
    }

    bool PhysicalAtmospherePass::CreatePipelineLayout() {
        nri::RootDescriptorDesc rootCBV{};
        rootCBV.registerIndex = 0u;
        rootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBV.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::RootSamplerDesc rootSampler{};
        rootSampler.registerIndex = 0u;
        rootSampler.shaderStages = nri::StageBits::COMPUTE_SHADER;
        rootSampler.desc = m_LinearClampSampler.GetDesc().ToNRIDesc();

        nri::DescriptorRangeDesc texRange{};
        texRange.baseRegisterIndex = 0u;
        texRange.descriptorNum = 2u; // t0: TransmittanceLUT, t1: MultiScatteringLUT
        texRange.descriptorType = nri::DescriptorType::TEXTURE;
        texRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        texRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc uavRange{};
        uavRange.baseRegisterIndex = 0u;
        uavRange.descriptorNum = 1u; // u0: destination LUT (2D or 3D)
        uavRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;
        uavRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1u;
        sets[0].ranges = &texRange;
        sets[0].rangeNum = 1u;
        sets[1].registerSpace = 2u;
        sets[1].ranges = &uavRange;
        sets[1].rangeNum = 1u;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCBV;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.rootSamplers = &rootSampler;
        layoutDesc.rootSamplerNum = 1u;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 2u;
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        // 1 Root CBV (2 DWORDs) + 2 Descriptor Tables (2 DWORDs) + 1 Static Root Sampler (0 DWORDs) = 4 DWORDs <= 64
        m_RootSignatureDwords = 4u;
        return m_PipelineLayout.Init(layoutDesc);
    }

    bool PhysicalAtmospherePass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();
        auto makeCompute = [&](const RHIShaderBytecode& cs) {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_PipelineLayout;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };
        m_TransmittancePipeline = makeCompute(m_TransmittanceCS);
        m_MultiScatteringPipeline = makeCompute(m_MultiScatteringCS);
        m_SkyViewPipeline = makeCompute(m_SkyViewCS);
        m_AerialPerspectivePipeline = makeCompute(m_AerialPerspectiveCS);
        return m_TransmittancePipeline &&
               m_MultiScatteringPipeline &&
               m_SkyViewPipeline &&
               m_AerialPerspectivePipeline;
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

        if (!m_TransmittanceLUT.Init(descTrans) ||
            !m_MultiScatteringLUT.Init(descMS) ||
            !m_SkyViewLUT.Init(descSky) ||
            !m_AerialPerspectiveLUT.Init(descAerial) ||
            !m_FallbackWhite2D.Init(fb2D) ||
            !m_FallbackNeutralAerial3D.Init(fb3D)) {
            KITE_CORE_ERROR("PhysicalAtmospherePass: Failed allocating LUT textures.");
            return false;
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
        if (!m_PipelineLayout.IsValid()) return false;
        if (!m_DescriptorRing.IsValid()) {
            RHIDescriptorRingDesc ringDesc{};
            ringDesc.PoolDesc.DebugName = "PhysicalAtmoDescPool";
            ringDesc.PoolDesc.MaxDescriptorSets = 16u;
            ringDesc.PoolDesc.MaxTextures = 32u;
            ringDesc.PoolDesc.MaxStorageTextures = 16u;
            ringDesc.MinSlots = 3u;
            ringDesc.MaxSlots = 8u;
            ringDesc.DebugName = "PhysicalAtmoDescRing";
            return m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.assign(8u, nullptr);
                // Pairs of (space1 SRV set, space2 UAV set) for the 4 passes:
                // [0,1] Transmittance, [2,3] MultiScattering, [4,5] SkyView, [6,7] AerialPerspective
                for (size_t p = 0u; p < 4u; ++p) {
                    sets[p * 2u + 0u] = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                    sets[p * 2u + 1u] = pool.AllocateDescriptorSet(m_PipelineLayout, 1u);
                    if (!sets[p * 2u + 0u] || !sets[p * 2u + 1u]) return false;
                    if (!pool.UpdateTextureRange(sets[p * 2u + 0u], 0u, 0u,
                                                 { m_FallbackWhite2D.GetSRV(), m_FallbackWhite2D.GetSRV() })) {
                        return false;
                    }
                }
                return true;
            });
        }
        return m_DescriptorRing.EnsureIdleSlot(false);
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
        glm::vec3 sunDir = (b.World->DirectionalLight && sky.SyncWithSun)
            ? b.Lighting.SunDirection
            : glm::vec3(sky.SunDirection);
        const float sunLenSq = glm::dot(sunDir, sunDir);
        sunDir = (sunLenSq > 1e-6f) ? (sunDir / std::sqrt(sunLenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);

        const float rawSunInt = b.World->DirectionalLight
            ? std::max(0.0f, b.World->DirectionalLight->Intensity)
            : 1.0f;
        const float skyIntensity = (std::isfinite(sky.Intensity) && sky.Intensity >= 0.0f) ? sky.Intensity : 1.0f;
        const float skyExposure = (std::isfinite(sky.Exposure) && sky.Exposure >= 0.0f) ? sky.Exposure : 1.0f;

        const glm::vec3 camPos = b.Camera->GetPosition();
        const float camAltKm = std::clamp(std::max(0.0f, camPos.y) * 0.001f + 0.05f, 0.01f, std::max(1.0f, sky.AtmosphereHeightKm - 1.0f));

        c.InvViewProjection = glm::inverse(b.UnjitteredViewProjZO);
        c.CameraPosAndAltKm = glm::vec4(camPos, camAltKm);
        c.SunDirAndIntensity = glm::vec4(sunDir, rawSunInt * skyExposure);
        c.SunColorAndRadius = glm::vec4(
            glm::max(b.Lighting.SunColor, glm::vec3(0.0f)),
            std::clamp(sky.SunSize, 0.001f, 0.25f));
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
        if (!poolPtr || sets.size() < 8u) {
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

        return {};
    }

    void PhysicalAtmospherePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame.reset();
    }

} // namespace Kite::Passes
