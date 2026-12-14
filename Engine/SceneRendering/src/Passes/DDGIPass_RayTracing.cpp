#include "DDGIPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        constexpr uint32_t kDDRTMergeMaxRays = 256u;

        uint32_t CountRTDwords(const nri::PipelineLayoutDesc& desc) {
            uint32_t dwords = desc.rootDescriptorNum * 2u + desc.descriptorSetNum;
            for (uint32_t i = 0u; i < desc.rootConstantNum; ++i) {
                dwords += (desc.rootConstants[i].size + 3u) / 4u;
            }
            return dwords;
        }
    } // namespace

    bool DDGIPass::SupportsRayTracing() const {
        return m_Initialized && m_RTSupported &&
               m_RTTracePipeline != nullptr &&
               m_RTIrradiancePipeline != nullptr &&
               m_RTDistancePipeline != nullptr &&
               m_RTRelocatePipeline != nullptr &&
               m_RTTraceLayout.IsValid() && m_RTUpdateLayout.IsValid() &&
               m_RTTraceConstRing.IsValid() && m_RTDescriptorRing.IsValid();
    }

    bool DDGIPass::DispatchRTDDGIUpdate(const DDGIPlan& plan, std::string* outFallbackReason) const {
        if (!SupportsRayTracing()) {
            if (outFallbackReason) {
                *outFallbackReason = "RT-DDGI unavailable on current device/pipeline; executing raster compute fallback";
            }
            return false;
        }
        if (!plan.Active || plan.EffectiveBackend != DDGIBackendMode::RTDDGI) {
            if (outFallbackReason) {
                *outFallbackReason = "RT-DDGI plan inactive or RasterCapture requested";
            }
            return false;
        }
        return true;
    }

    bool DDGIPass::InitRTResources(const RHIDevice& device) {
        ShutdownRTResources();
        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !caps.SupportsShaderModel66 ||
            !device.HasRayTracingInterface()) {
            m_RTSupported = false;
            return true;
        }

        auto& bindless = RHIBindlessRegistry::Get();
        m_RTSpace9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHIBindlessRegistry::EvaluateTierBudget(caps);
        if (!m_RTSpace9Budget.Supported) {
            m_RTSpace9Budget.MaxTextures2D = 256u;
            m_RTSpace9Budget.MaxTexturesCube = 8u;
            m_RTSpace9Budget.MaxTextures2DArray = 16u;
            m_RTSpace9Budget.MaxSamplers = kBindlessMaxSamplers;
            m_RTSpace9Budget.MaxMaterials = 64u;
        }

        const std::vector<RHIShaderMacro> traceMacros = {
            { "KITE_DDGI_RT_TRACE", "1" },
            { "KITE_BINDLESS_CUBE_CAPACITY", std::to_string((std::max)(4u, m_RTSpace9Budget.MaxTexturesCube)) }
        };

        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("DDGIRayTrace.hlsl", shaderPath, shaderSource, "DDGIPassRT")) {
            ShutdownRTResources();
            return true;
        }
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSTraceProbes", RHIShaderStage::Compute,
                                     m_RTTraceShader, "DDGIPass CSTraceProbes", traceMacros, nullptr, "6_6") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSRTUpdateIrradiance", RHIShaderStage::Compute,
                                     m_RTIrradianceShader, "DDGIPass CSRTUpdateIrradiance") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSRTUpdateDistanceMoments", RHIShaderStage::Compute,
                                     m_RTDistanceShader, "DDGIPass CSRTUpdateDistanceMoments") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSRTRelocateAndClassifyProbes", RHIShaderStage::Compute,
                                     m_RTRelocateShader, "DDGIPass CSRTRelocateAndClassifyProbes")) {
            ShutdownRTResources();
            return false;
        }

        // Trace layout: b0 + b1 + s1(t0..t3 textures, t4 cube, t5 TLAS, t6..t8 structured, s0 sampler) + s2(u0) + s9
        std::array<nri::RootDescriptorDesc, 2> traceRoots{};
        traceRoots[0] = { 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        traceRoots[1] = { 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };

        std::array<nri::DescriptorRangeDesc, 5> s1TraceRanges{};
        s1TraceRanges[0] = { 0u, 4u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1TraceRanges[1] = { 4u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1TraceRanges[2] = { 5u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1TraceRanges[3] = { 6u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1TraceRanges[4] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorRangeDesc s2TraceRange{
            0u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };
        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
        RHIBindlessRegistry::FillSpace9DescriptorRanges(m_RTSpace9Budget, s9Ranges, nri::StageBits::COMPUTE_SHADER);

        std::array<nri::DescriptorSetDesc, 3> traceSets{};
        traceSets[0] = { 1u, s1TraceRanges.data(), static_cast<uint32_t>(s1TraceRanges.size()), nri::DescriptorSetBits::NONE };
        traceSets[1] = { 2u, &s2TraceRange, 1u, nri::DescriptorSetBits::NONE };
        traceSets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc traceLayoutDesc{};
        traceLayoutDesc.rootRegisterSpace = 0u;
        traceLayoutDesc.rootDescriptors = traceRoots.data();
        traceLayoutDesc.rootDescriptorNum = static_cast<uint32_t>(traceRoots.size());
        traceLayoutDesc.descriptorSets = traceSets.data();
        traceLayoutDesc.descriptorSetNum = static_cast<uint32_t>(traceSets.size());
        traceLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        m_RTRootSignatureDwords = CountRTDwords(traceLayoutDesc);
        if (m_RTRootSignatureDwords > 64u || !m_RTTraceLayout.Init(traceLayoutDesc)) {
            ShutdownRTResources();
            return false;
        }

        // Update layout: b0 + s1(t0 StructuredBuffer<DDGIRayPayload>) + s2(u0..u1 StorageTex, u2 StorageStructuredBuffer)
        nri::RootDescriptorDesc updateRoot{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        nri::DescriptorRangeDesc s1UpdateRange{
            0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };
        std::array<nri::DescriptorRangeDesc, 2> s2UpdateRanges{};
        s2UpdateRanges[0] = { 0u, 2u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s2UpdateRanges[1] = { 2u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };

        std::array<nri::DescriptorSetDesc, 2> updateSets{};
        updateSets[0] = { 1u, &s1UpdateRange, 1u, nri::DescriptorSetBits::NONE };
        updateSets[1] = { 2u, s2UpdateRanges.data(), static_cast<uint32_t>(s2UpdateRanges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc updateLayoutDesc{};
        updateLayoutDesc.rootRegisterSpace = 0u;
        updateLayoutDesc.rootDescriptors = &updateRoot;
        updateLayoutDesc.rootDescriptorNum = 1u;
        updateLayoutDesc.descriptorSets = updateSets.data();
        updateLayoutDesc.descriptorSetNum = static_cast<uint32_t>(updateSets.size());
        updateLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_RTUpdateLayout.Init(updateLayoutDesc)) {
            ShutdownRTResources();
            return false;
        }

        auto createComputePSO = [](const RHIPipelineLayout& layout, const RHIShaderBytecode& cs) {
            RHIComputePipelineDesc desc{ &layout, cs };
            return RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };
        m_RTTracePipeline = createComputePSO(m_RTTraceLayout, m_RTTraceShader);
        m_RTIrradiancePipeline = createComputePSO(m_RTUpdateLayout, m_RTIrradianceShader);
        m_RTDistancePipeline = createComputePSO(m_RTUpdateLayout, m_RTDistanceShader);
        m_RTRelocatePipeline = createComputePSO(m_RTUpdateLayout, m_RTRelocateShader);
        if (!m_RTTracePipeline || !m_RTIrradiancePipeline || !m_RTDistancePipeline || !m_RTRelocatePipeline) {
            ShutdownRTResources();
            return false;
        }

        RHIBufferRingDesc rtConstRingDesc{};
        rtConstRingDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(DDGIRTFrameConstants), RHIMemoryLocation::HostUpload, "DDGIRTFrameConstantsBuffer");
        rtConstRingDesc.MinSlots = 3u;
        rtConstRingDesc.MaxSlots = 8u;
        const DDGIRTFrameConstants initCB{};
        if (!m_RTTraceConstRing.Init(rtConstRingDesc, &initCB)) {
            ShutdownRTResources();
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(
            ComputeSpace9TextureDescriptorCount(m_RTSpace9Budget) + 64u, 10u);
        ringDesc.PoolDesc.MaxSamplers = (std::max)(64u, m_RTSpace9Budget.MaxSamplers + 16u);
        ringDesc.PoolDesc.MaxStructuredBuffers = 16u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 8u;
        ringDesc.PoolDesc.MaxStorageTextures = 8u;
        ringDesc.PoolDesc.MaxAccelerationStructures = 4u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "DDGIRT_DescRing";
        if (!m_RTDescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                outSets.resize(5u, nullptr);
                outSets[0] = pool.AllocateDescriptorSet(m_RTTraceLayout, 0u);
                outSets[1] = pool.AllocateDescriptorSet(m_RTTraceLayout, 1u);
                outSets[2] = pool.AllocateDescriptorSet(m_RTTraceLayout, 2u);
                outSets[3] = pool.AllocateDescriptorSet(m_RTUpdateLayout, 0u);
                outSets[4] = pool.AllocateDescriptorSet(m_RTUpdateLayout, 1u);
                if (!outSets[0] || !outSets[1] || !outSets[2] || !outSets[3] || !outSets[4]) return false;
                return pool.UpdateSampler(outSets[0], 4u, 0u, m_Sampler.GetNative());
            })) {
            ShutdownRTResources();
            return false;
        }

        m_RTSupported = true;
        if (device.CanCreateResources() && !EnsureRTRayPayloadBuffer()) {
            ShutdownRTResources();
            return false;
        }
        return true;
    }

    bool DDGIPass::EnsureRTRayPayloadBuffer() {
        if (!m_RTSupported) {
            return true;
        }
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        const uint64_t epoch = device.GetEpoch();
        if (!m_RTRayPayloadBuffer.IsValid() || m_RTRayPayloadBuffer.GetHandle().Epoch != epoch) {
            m_RTRayPayloadBuffer.Shutdown();
            const uint32_t payloadElems = DDGIContract::HardMaxProbesPerFrame * kDDRTMergeMaxRays;
            if (!m_RTRayPayloadBuffer.Init(RHIBufferDesc::Structured(
                    payloadElems, sizeof(glm::vec4) * 2u, true, RHIMemoryLocation::Device, "DDGIRTRayPayloadBuffer"))) {
                return false;
            }
        }
        return m_RTRayPayloadBuffer.IsValid() && m_RTRayPayloadBuffer.GetUAV() && m_RTRayPayloadBuffer.GetSRV();
    }

    void DDGIPass::ShutdownRTResources() {
        m_RTTracePipeline = nullptr;
        m_RTIrradiancePipeline = nullptr;
        m_RTDistancePipeline = nullptr;
        m_RTRelocatePipeline = nullptr;
        m_RTDescriptorRing.Shutdown();
        m_RTTraceConstRing.Shutdown();
        m_RTRayPayloadBuffer.Shutdown();
        m_RTTraceLayout.Shutdown();
        m_RTUpdateLayout.Shutdown();
        m_RTTraceShader = {};
        m_RTIrradianceShader = {};
        m_RTDistanceShader = {};
        m_RTRelocateShader = {};
        m_RTRootSignatureDwords = 0u;
        m_RTSupported = false;
    }

    bool DDGIPass::BeginRTFrame() {
        if (!m_RTSupported) {
            return true;
        }
        return m_RTTraceConstRing.AcquireIdle() != nullptr;
    }

    void DDGIPass::StampRTCompletion(RHICompletionToken token) {
        if (m_RTDescriptorRing.IsValid()) {
            m_RTDescriptorRing.StampAllActiveInUse(token);
        }
        if (m_RTTraceConstRing.IsValid()) {
            m_RTTraceConstRing.StampAllActiveInUse(token);
        }
    }

    void DDGIPass::DeclareRT(
        RenderGraph& graph,
        const DDGIPlan& plan,
        RenderGraph::Resource irradAtlas,
        RenderGraph::Resource distAtlas) {
        if (!plan.Active || !m_Frame.has_value()) {
            return;
        }
        const auto& rt = m_Frame->RTInputs;
        if (!SupportsRayTracing() || !rt.ASManager || !rt.ASManager->GetTLAS().IsValid() ||
            !m_RTRayPayloadBuffer.IsValid()) {
            return;
        }

        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;

        if (plan.NeedsClearPass) {
            const Access clearAccess = plan.ResetSeed ? Access::Write : Access::ReadWrite;
            graph.AddPass("DDGISeed", {
                { irradAtlas, Layout::ShaderResourceStorage, clearAccess },
                { distAtlas, Layout::ShaderResourceStorage, clearAccess }
            });
        }

        std::vector<RenderGraph::Use> traceUses;
        if (plan.HasHistory && !plan.ResetSeed) {
            traceUses.push_back({ irradAtlas, Layout::ShaderResource });
            traceUses.push_back({ distAtlas, Layout::ShaderResource });
        }
        if (rt.SkyViewLUT != UINT32_MAX) {
            traceUses.push_back({ rt.SkyViewLUT, Layout::ShaderResource });
        }
        if (rt.TransmittanceLUT != UINT32_MAX) {
            traceUses.push_back({ rt.TransmittanceLUT, Layout::ShaderResource });
        }
        std::vector<std::string> deps{ rt.ASManager->StagePass().GetName() };
        graph.AddPass("DDGIRayTrace", std::move(traceUses), std::move(deps));

        graph.DeclareAccelerationStructure("DDGIRayTrace", rt.ASManager->GetTLAS().AcquireLease(),
                                           RHIAccess::AccelerationStructureRead, Access::Read, false, "RayTracingTLAS");
        const auto& meta = rt.ASManager->GetInstanceMetaBuffer();
        const auto& geoV = rt.ASManager->GetGeoVertexBuffer();
        const auto& geoI = rt.ASManager->GetGeoIndexBuffer();
        if (meta.IsValid()) {
            graph.DeclareBuffer("DDGIRayTrace", meta.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "RTInstanceMeta");
        }
        if (geoV.IsValid()) {
            graph.DeclareBuffer("DDGIRayTrace", geoV.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "RTGeoVertices");
        }
        if (geoI.IsValid()) {
            graph.DeclareBuffer("DDGIRayTrace", geoI.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "RTGeoIndices");
        }
        graph.DeclareBuffer("DDGIRayTrace", m_RTRayPayloadBuffer.AcquireLease(),
                            RHIAccess::ShaderResourceStorage, Access::Write, false, "DDGIRTRayPayload");

        graph.AddPass("DDGIUpdate", {
            { irradAtlas, Layout::ShaderResourceStorage, Access::ReadWrite },
            { distAtlas, Layout::ShaderResourceStorage, Access::ReadWrite }
        });
        graph.DeclareBuffer("DDGIUpdate", m_RTRayPayloadBuffer.AcquireLease(),
                            RHIAccess::ShaderResourceRead, Access::Read, false, "DDGIRTRayPayload");
    }

    bool DDGIPass::PrepareRTBindings(
        RenderGraph& graph,
        const DDGIPlan& plan,
        const DDGIGraphBindingInputs& b,
        const DDGIRTInputs& rt) {
        if (!SupportsRayTracing() || !rt.ASManager || !rt.World || !rt.Camera || !rt.Settings) {
            return false;
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* neutral = RHIMaterial::GetDefaultWhiteTexture().get();
        auto* prefilterFallback = RHIMaterial::GetDefaultPrefilterCubemap().get();
        auto* irradAtlas = b.IrradianceAtlas;
        auto* distAtlas = b.DistanceAtlas;
        if (!blackTex || !neutral || !prefilterFallback || !blackTex->GetSRV() || !neutral->GetSRV() ||
            !prefilterFallback->GetSRV() || !irradAtlas || !distAtlas ||
            !irradAtlas->GetUAV() || !distAtlas->GetUAV() || !irradAtlas->GetSRV() || !distAtlas->GetSRV() ||
            !b.ForwardDescriptorPool || !b.ForwardOcclusionSet || !m_RelocationFeedbackGPU.GetUAV()) {
            return false;
        }

        if (!EnsureRTRayPayloadBuffer()) {
            return false;
        }

        auto* activeCB = m_ConstantRing.GetActiveBuffer();
        auto* rtConstCB = m_RTTraceConstRing.GetActiveBuffer();
        if (!activeCB || !rtConstCB ||
            !activeCB->UpdateData(&plan.Constants, sizeof(plan.Constants)) ||
            !b.ForwardDescriptorPool->UpdateTextureRange(b.ForwardOcclusionSet, 0, 7,
                { irradAtlas->GetSRV(), distAtlas->GetSRV() })) {
            return false;
        }

        const auto& world = *rt.World;
        const auto& sky = world.Skybox;
        const glm::vec3 tlOffset = world.HasViewOrigin ? glm::vec3(0.0f) : glm::vec3(world.ViewOriginD);
        const glm::vec3 sunDir = (rt.Lighting && rt.Lighting->HasAtmosphereSkySun && sky.SyncWithSun)
            ? rt.Lighting->AtmosphereSkySunDirection
            : ((world.DirectionalLight && glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f)
                   ? glm::normalize(world.DirectionalLight->Direction)
                   : glm::vec3(0.0f, 1.0f, 0.0f));
        const float rawSunInt = (rt.Lighting && rt.Lighting->HasAtmosphereSkySun)
            ? (std::max)(0.0f, rt.Lighting->AtmosphereSkySunIntensity)
            : (world.DirectionalLight ? (std::max)(0.0f, world.DirectionalLight->Intensity) : 1.0f);
        const glm::vec3 sunCol = rt.Lighting
            ? (rt.Lighting->HasAtmosphereSkySun ? rt.Lighting->AtmosphereSkySunColor : rt.Lighting->SunColor)
            : glm::vec3(1.0f);
        const float skyIntensity = (std::isfinite(sky.Intensity) && sky.Intensity >= 0.0f ? sky.Intensity : 1.0f) *
                                   (std::isfinite(sky.Exposure) && sky.Exposure >= 0.0f ? sky.Exposure : 1.0f);
        const float camAltKm = std::clamp((std::max)(0.0f, rt.Camera->GetPosition().y) * 0.001f + 0.05f,
                                          0.01f, (std::max)(1.0f, sky.AtmosphereHeightKm - 1.0f));
        const float groundR = (std::max)(sky.PlanetRadiusKm, 100.0f);
        const float topR = groundR + (std::max)(sky.AtmosphereHeightKm, 5.0f);
        const bool hasAtmoSky = rt.Atmosphere && rt.Atmosphere->UsePhysicalAtmosphere &&
            rt.Atmosphere->SkyViewLUT && rt.Atmosphere->SkyViewLUT->IsValid() &&
            rt.Atmosphere->TransmittanceLUT && rt.Atmosphere->TransmittanceLUT->IsValid();
        const float ambInt = rt.Lighting ? rt.Lighting->AmbientIntensity : 0.25f;
        const bool hasTLAS = rt.ASManager->GetTLAS().IsValid() && rt.ASManager->GetTelemetry().TLASInstanceCount > 0u;
        const bool useHistoryForBounce = plan.HasHistory && !plan.ResetSeed;

        DDGIRTFrameConstants rtf{};
        rtf.TLASOrigin = glm::vec4(tlOffset, 0.0f);
        rtf.SunDirAndAngle = glm::vec4(sunDir, world.DirectionalLight ? world.DirectionalLight->SolarAngularRadius : 0.00462512f);
        rtf.SunColorAndDayFactor = glm::vec4(sunCol * rawSunInt, std::clamp((sunDir.y + 0.12f) / 0.25f, 0.0f, 1.0f));
        rtf.AtmoParams = glm::vec4(camAltKm, groundR, topR, skyIntensity);
        rtf.AmbientAndControl = glm::vec4(glm::vec3(0.18f, 0.20f, 0.26f) * ambInt,
                                          static_cast<float>(std::clamp(plan.RaysPerProbe, 32u, kDDRTMergeMaxRays)));
        rtf.TraceParams = glm::uvec4(
            static_cast<uint32_t>(rt.FrameIndex & 0xFFFFFFFFull),
            hasAtmoSky ? 1u : 0u,
            hasTLAS ? 1u : 0u,
            useHistoryForBounce ? 1u : 0u);
        if (!rtConstCB->UpdateData(&rtf, sizeof(rtf))) {
            return false;
        }

        if (!m_RTDescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* rtPool = m_RTDescriptorRing.GetActivePool();
        auto* rtTraceSrvSet = m_RTDescriptorRing.GetActiveSet(0u);
        auto* rtTraceUavSet = m_RTDescriptorRing.GetActiveSet(1u);
        auto* rtTraceS9Set = m_RTDescriptorRing.GetActiveSet(2u);
        auto* rtUpdateSrvSet = m_RTDescriptorRing.GetActiveSet(3u);
        auto* rtUpdateUavSet = m_RTDescriptorRing.GetActiveSet(4u);
        const auto& tlas = rt.ASManager->GetTLAS();
        const auto& metaBuf = rt.ASManager->GetInstanceMetaBuffer();
        const auto& geoVBuf = rt.ASManager->GetGeoVertexBuffer();
        const auto& geoIBuf = rt.ASManager->GetGeoIndexBuffer();
        if (!rtPool || !rtTraceSrvSet || !rtTraceUavSet || !rtTraceS9Set || !rtUpdateSrvSet || !rtUpdateUavSet ||
            !tlas.IsValid() || !tlas.GetSRV() || !metaBuf.IsValid() || !geoVBuf.IsValid() || !geoIBuf.IsValid()) {
            return false;
        }

        nri::Descriptor* histIrradSRV = useHistoryForBounce ? irradAtlas->GetSRV() : neutral->GetSRV();
        nri::Descriptor* histDistSRV = useHistoryForBounce ? distAtlas->GetSRV() : neutral->GetSRV();
        nri::Descriptor* skyViewSRV = hasAtmoSky ? rt.Atmosphere->SkyViewLUT->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* transSRV = hasAtmoSky ? rt.Atmosphere->TransmittanceLUT->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* cubeSRV = (rt.EnvCoordinator && rt.EnvCoordinator->ActivePrefilter() &&
                                    rt.EnvCoordinator->ActivePrefilter()->IsValid())
            ? rt.EnvCoordinator->ActivePrefilter()->GetSRV() : prefilterFallback->GetSRV();

        const std::array<nri::Descriptor*, 4> traceTexs{ histIrradSRV, histDistSRV, skyViewSRV, transSRV };
        const std::array<nri::Descriptor*, 3> traceBufs{ metaBuf.GetSRV(), geoVBuf.GetSRV(), geoIBuf.GetSRV() };
        if (!rtPool->UpdateTextureRange(rtTraceSrvSet, 0u, 0u, traceTexs) ||
            !rtPool->UpdateTexture(rtTraceSrvSet, 1u, 0u, cubeSRV) ||
            !rtPool->UpdateAccelerationStructure(rtTraceSrvSet, 2u, 0u, tlas.GetSRV()) ||
            !rtPool->UpdateBufferRange(rtTraceSrvSet, 3u, 0u, traceBufs) ||
            !rtPool->UpdateSampler(rtTraceSrvSet, 4u, 0u, m_Sampler.GetNative()) ||
            !rtPool->UpdateBufferRange(rtTraceUavSet, 0u, 0u, { m_RTRayPayloadBuffer.GetUAV() }) ||
            !RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(*rtPool, rtTraceS9Set) ||
            !rtPool->UpdateBufferRange(rtUpdateSrvSet, 0u, 0u, { m_RTRayPayloadBuffer.GetSRV() }) ||
            !rtPool->UpdateStorageTexture(rtUpdateUavSet, 0u, 0u, irradAtlas->GetUAV()) ||
            !rtPool->UpdateStorageTexture(rtUpdateUavSet, 0u, 1u, distAtlas->GetUAV()) ||
            !rtPool->UpdateBufferRange(rtUpdateUavSet, 1u, 0u, { m_RelocationFeedbackGPU.GetUAV() })) {
            return false;
        }

        if (!graph.DeclareRead("DDGIRayTrace", rtConstCB->GetCBV()) ||
            !graph.DeclareRead("DDGIRayTrace", blackTex->GetSRV()) ||
            !graph.DeclareRead("DDGIRayTrace", neutral->GetSRV()) ||
            !graph.DeclareRead("DDGIRayTrace", prefilterFallback->GetSRV())) {
            return false;
        }
        if (rt.EnvCoordinator && rt.EnvCoordinator->ActivePrefilter() &&
            rt.EnvCoordinator->ActivePrefilter()->GetSRV() &&
            !graph.DeclareRead("DDGIRayTrace", rt.EnvCoordinator->ActivePrefilter()->GetSRV())) {
            return false;
        }
        auto& bindless = RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            if ((bindless.GetMaterialHeapBuffer().IsValid() &&
                 !graph.DeclareBuffer("DDGIRayTrace", bindless.GetMaterialHeapBuffer().AcquireLease(),
                                      RHIAccess::ShaderResourceRead)) ||
                (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                 !graph.DeclareBuffer("DDGIRayTrace", bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(),
                                      RHIAccess::ShaderResourceRead)) ||
                (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                 !graph.DeclareBuffer("DDGIRayTrace", bindless.GetMaterialReliefHeapBuffer().AcquireLease(),
                                      RHIAccess::ShaderResourceRead))) {
                return false;
            }
            for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                if (srv && !graph.DeclareRead("DDGIRayTrace", srv)) {
                    return false;
                }
            }
        }

        if (!EnsureDescriptorSets(irradAtlas->GetUAV(), distAtlas->GetUAV(), neutral->GetSRV())) {
            return false;
        }
        auto* seedTextureSet = m_DescriptorRing.GetActiveSet(2u);
        if (plan.NeedsClearPass && (!seedTextureSet || !graph.DeclareRead("DDGISeed", seedTextureSet) ||
            !graph.DeclareBuffer("DDGISeed", m_RelocationFeedbackGPU.AcquireLease(),
                                 RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write,
                                 false, "DDGIRelocationFeedbackGPU"))) {
            return false;
        }
        if (!graph.DeclareBuffer("DDGIUpdate", m_RelocationFeedbackGPU.AcquireLease(),
                                 RHIAccess::ShaderResourceStorage | RHIAccess::CopySource,
                                 RenderGraph::Access::Write, false, "DDGIRelocationFeedbackGPU")) {
            return false;
        }
        if (plan.ReadbackSlotIndex < m_RelocationReadbackRing.size() &&
            plan.UpdateCount > 0u &&
            m_RelocationReadbackRing[plan.ReadbackSlotIndex].Buffer.IsValid() &&
            !graph.DeclareBuffer("DDGIUpdate",
                                 m_RelocationReadbackRing[plan.ReadbackSlotIndex].Buffer.AcquireLease(),
                                 RHIAccess::CopyDest, RenderGraph::Access::Write,
                                 false, "DDGIRelocationReadback")) {
            return false;
        }
        return true;
    }

    bool DDGIPass::RecordRTTrace(const DDGIPlan& plan, PassRecorder& recorder, uint32_t& outDispatchCount) {
        if (!plan.Active) return true;
        auto* rtPool = m_RTDescriptorRing.GetActivePool();
        auto* srvSet = m_RTDescriptorRing.GetActiveSet(0u);
        auto* uavSet = m_RTDescriptorRing.GetActiveSet(1u);
        auto* s9Set = m_RTDescriptorRing.GetActiveSet(2u);
        auto* rtConstCB = m_RTTraceConstRing.GetActiveBuffer();
        if (!SupportsRayTracing() || !rtPool || !srvSet || !uavSet || !s9Set || !rtConstCB ||
            !recorder.BeginPass("DDGIRayTrace") ||
            !recorder.Uniform().UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }

        RHICommandBuffer& activeCmd = recorder.Commands();
        activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_RTTraceLayout);
        activeCmd.SetPipeline(m_RTTracePipeline);
        activeCmd.SetRootDescriptor(0u, recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
        activeCmd.SetRootDescriptor(1u, rtConstCB->GetCBV(), 0u, nri::BindPoint::COMPUTE);
        rtPool->Bind(activeCmd.GetNative());
        if (!recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(2u, s9Set, nri::BindPoint::COMPUTE)) {
            return false;
        }
        const uint32_t raysPerProbe = std::clamp(plan.RaysPerProbe, 32u, kDDRTMergeMaxRays);
        activeCmd.Dispatch((raysPerProbe + 63u) / 64u, plan.UpdateCount, 1u);
        ++outDispatchCount;
        return activeCmd.IsRecording();
    }

    bool DDGIPass::RecordRTUpdate(const DDGIPlan& plan, PassRecorder& recorder, uint32_t& outDispatchCount) {
        if (!plan.Active) return true;
        auto* rtPool = m_RTDescriptorRing.GetActivePool();
        auto* srvSet = m_RTDescriptorRing.GetActiveSet(3u);
        auto* uavSet = m_RTDescriptorRing.GetActiveSet(4u);
        if (!SupportsRayTracing() || !rtPool || !srvSet || !uavSet ||
            !recorder.BeginPass("DDGIUpdate") ||
            !recorder.Uniform().UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }

        RHICommandBuffer& activeCmd = recorder.Commands();
        activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_RTUpdateLayout);
        activeCmd.SetRootDescriptor(0u, recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
        rtPool->Bind(activeCmd.GetNative());
        if (!recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
            return false;
        }

        activeCmd.SetPipeline(m_RTIrradiancePipeline);
        activeCmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        activeCmd.SetPipeline(m_RTDistancePipeline);
        activeCmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        activeCmd.SetPipeline(m_RTRelocatePipeline);
        activeCmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        if (plan.ReadbackSlotIndex < m_RelocationReadbackRing.size() &&
            plan.UpdateCount > 0u &&
            m_RelocationFeedbackGPU.IsValid()) {
            auto& rb = m_RelocationReadbackRing[plan.ReadbackSlotIndex];
            if (rb.Buffer.IsValid()) {
                const uint64_t copyBytes = static_cast<uint64_t>(plan.UpdateCount) * sizeof(glm::vec4);
                activeCmd.KeepAlive(rb.Buffer.AcquireLease());
                activeCmd.TransitionBuffer(m_RelocationFeedbackGPU.GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource);
                activeCmd.CopyBuffer(*rb.Buffer.GetNative(), 0ull, *m_RelocationFeedbackGPU.GetNative(), 0ull, copyBytes);
                activeCmd.TransitionBuffer(m_RelocationFeedbackGPU.GetNative(), RHIAccess::CopySource, RHIAccess::ShaderResourceStorage);
                m_LastRecordedReadbackSlot = plan.ReadbackSlotIndex;
            }
        }
        return activeCmd.IsRecording();
    }
} // namespace Kite::Passes
