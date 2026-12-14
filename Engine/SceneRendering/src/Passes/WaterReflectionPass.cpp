#include "WaterReflectionPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/SceneLighting.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t CountRootDwords(const nri::PipelineLayoutDesc& desc) noexcept {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.rootConstantNum; ++i) {
                dwords += (desc.rootConstants[i].size + 3u) / 4u;
            }
            for (uint32_t i = 0u; i < desc.descriptorSetNum; ++i) {
                bool hasSampler = false;
                bool hasResource = false;
                for (uint32_t r = 0u; r < desc.descriptorSets[i].rangeNum; ++r) {
                    if (desc.descriptorSets[i].ranges[r].descriptorType == nri::DescriptorType::SAMPLER) {
                        hasSampler = true;
                    } else {
                        hasResource = true;
                    }
                }
                if (hasResource) ++dwords;
                if (hasSampler) ++dwords;
            }
            return dwords;
        }
    } // namespace

    bool WaterReflectionPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_LinearSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("WaterReflectionPass: Failed to initialize linear clamp sampler.");
            Shutdown();
            return false;
        }
        auto& bindless = RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxTextures2DArray = 16u;
            m_Space9Budget.MaxSamplers = kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }
        if (!CompileShaders(device) || !CreateComputeResources()) {
            Shutdown();
            return false;
        }
        (void)CreateRayQueryResources(device);
        m_Initialized = true;
        return true;
    }

    void WaterReflectionPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_ViewTargets.clear();
        m_RayQueryRing.Shutdown();
        m_ComputeRing.Shutdown();
        m_RayQueryPipeline = nullptr;
        m_ComputePipeline = nullptr;
        m_RayQueryLayout.Shutdown();
        m_ComputeLayout.Shutdown();
        m_RayQueryShader = {};
        m_ComputeShader = {};
        m_LinearSampler.Shutdown();
        m_ComputeRootDwords = 0u;
        m_RayQueryRootDwords = 0u;
        m_SupportsRayQuery = false;
        m_Initialized = false;
    }

    bool WaterReflectionPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    bool WaterReflectionPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path reflPath;
        std::string reflSource;
        if (!LoadSceneShaderSource("WaterReflection.hlsl", reflPath, reflSource, "WaterReflectionPass")) {
            return false;
        }
        if (!CompileSceneShaderEntry(device, reflSource, reflPath, "CSWaterReflect", RHIShaderStage::Compute,
                                     m_ComputeShader, "WaterReflectionPass CS")) {
            return false;
        }

        const auto& caps = device.GetCapabilities();
        if (caps.IsRayTracingSupported && caps.SupportsRayQuery && caps.SupportsShaderModel66 &&
            device.HasRayTracingInterface()) {
            std::filesystem::path rqPath;
            std::string rqSource;
            if (LoadSceneShaderSource("WaterReflectionRayQuery.hlsl", rqPath, rqSource, "WaterReflectionPassRQ")) {
                const std::vector<RHIShaderMacro> csMacros = {
                    { "KITE_BINDLESS_CUBE_CAPACITY", std::to_string((std::max)(4u, m_Space9Budget.MaxTexturesCube)) }
                };
                if (!CompileSceneShaderEntry(device, rqSource, rqPath, "CSTraceWaterRT", RHIShaderStage::Compute,
                                             m_RayQueryShader, "WaterReflectionPass RQ CS", csMacros, nullptr, "6_6")) {
                    m_RayQueryShader = {};
                }
            }
        }
        return true;
    }

    bool WaterReflectionPass::CreateComputeResources() {
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = { 0u, 5u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        nri::DescriptorRangeDesc s2Range{
            0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };

        std::array<nri::DescriptorSetDesc, 2> sets{};
        sets[0] = { 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };
        sets[1] = { 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCB;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.descriptorSets = sets.data();
        layoutDesc.descriptorSetNum = static_cast<uint32_t>(sets.size());
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        m_ComputeRootDwords = CountRootDwords(layoutDesc);
        if (m_ComputeRootDwords > 64u || !m_ComputeLayout.Init(layoutDesc)) {
            return false;
        }
        RHIComputePipelineDesc psoDesc{ &m_ComputeLayout, m_ComputeShader };
        m_ComputePipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
        if (!m_ComputePipeline) {
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxTextures = 16u;
        ringDesc.PoolDesc.MaxStorageTextures = 4u;
        ringDesc.PoolDesc.MaxSamplers = 4u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "WaterReflComputeRing";
        return m_ComputeRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
            outSets.resize(2u, nullptr);
            outSets[0] = pool.AllocateDescriptorSet(m_ComputeLayout, 0u);
            outSets[1] = pool.AllocateDescriptorSet(m_ComputeLayout, 1u);
            if (!outSets[0] || !outSets[1]) return false;
            return pool.UpdateSampler(outSets[0], 1u, 0u, m_LinearSampler.GetNative());
        });
    }

    bool WaterReflectionPass::CreateRayQueryResources(const RHIDevice& device) {
        if (!m_RayQueryShader.IsValid()) {
            m_SupportsRayQuery = false;
            return false;
        }
        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !device.HasRayTracingInterface()) {
            m_SupportsRayQuery = false;
            return false;
        }

        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
        std::array<nri::DescriptorRangeDesc, 4> s1Ranges{};
        s1Ranges[0] = { 0u, 5u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1Ranges[1] = { 5u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[2] = { 6u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1Ranges[3] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorRangeDesc s2Range{
            0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE
        };
        std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
        RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, nri::StageBits::COMPUTE_SHADER);

        std::array<nri::DescriptorSetDesc, 3> sets{};
        sets[0] = { 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };
        sets[1] = { 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };
        sets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCB;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.descriptorSets = sets.data();
        layoutDesc.descriptorSetNum = static_cast<uint32_t>(sets.size());
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        m_RayQueryRootDwords = CountRootDwords(layoutDesc);
        if (m_RayQueryRootDwords > 64u || !m_RayQueryLayout.Init(layoutDesc)) {
            m_RayQueryRootDwords = 0u;
            m_SupportsRayQuery = false;
            return false;
        }
        RHIComputePipelineDesc psoDesc{ &m_RayQueryLayout, m_RayQueryShader };
        m_RayQueryPipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
        if (!m_RayQueryPipeline) {
            m_SupportsRayQuery = false;
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(
            ComputeSpace9TextureDescriptorCount(m_Space9Budget) + 64u, 8u);
        ringDesc.PoolDesc.MaxSamplers = (std::max)(64u, m_Space9Budget.MaxSamplers + 16u);
        ringDesc.PoolDesc.MaxStructuredBuffers = 16u;
        ringDesc.PoolDesc.MaxStorageTextures = 4u;
        ringDesc.PoolDesc.MaxAccelerationStructures = 4u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "WaterReflRayQueryRing";
        if (!m_RayQueryRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                outSets.resize(3u, nullptr);
                outSets[0] = pool.AllocateDescriptorSet(m_RayQueryLayout, 0u);
                outSets[1] = pool.AllocateDescriptorSet(m_RayQueryLayout, 1u);
                outSets[2] = pool.AllocateDescriptorSet(m_RayQueryLayout, 2u);
                if (!outSets[0] || !outSets[1] || !outSets[2]) return false;
                return pool.UpdateSampler(outSets[0], 3u, 0u, m_LinearSampler.GetNative());
            })) {
            m_SupportsRayQuery = false;
            return false;
        }
        m_SupportsRayQuery = true;
        return true;
    }

    RHITexture* WaterReflectionPass::EnsureViewReflectionTarget(uint64_t viewKey, uint32_t fullWidth, uint32_t fullHeight) {
        if (fullWidth == 0u || fullHeight == 0u || !RHIDevice::Get().IsNativeReady()) {
            return nullptr;
        }
        const uint32_t halfW = (std::max)(1u, fullWidth / 2u);
        const uint32_t halfH = (std::max)(1u, fullHeight / 2u);
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        auto& vt = m_ViewTargets[viewKey];
        if (!vt.ReflectionTex.IsValid() || vt.Width != halfW || vt.Height != halfH || vt.DeviceEpoch != epoch) {
            vt.ReflectionTex.Shutdown();
            auto desc = RHITextureDesc::StorageTexture2D(halfW, halfH, RHITextureFormat::RGBA16_FLOAT, "WaterReflectionHalf");
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage | RHITextureUsage::CopyDest;
            if (!vt.ReflectionTex.Init(desc)) {
                return nullptr;
            }
            vt.Width = halfW;
            vt.Height = halfH;
            vt.DeviceEpoch = epoch;
        }
        return &vt.ReflectionTex;
    }

    RHITexture* WaterReflectionPass::GetViewReflectionTarget(uint64_t viewKey) const noexcept {
        const auto it = m_ViewTargets.find(viewKey);
        return (it != m_ViewTargets.end() && it->second.ReflectionTex.IsValid()) ? const_cast<RHITexture*>(&it->second.ReflectionTex) : nullptr;
    }

    void WaterReflectionPass::RetireView(uint64_t viewKey) {
        m_ViewTargets.erase(viewKey);
    }

    void WaterReflectionPass::StampCompletion(RHICompletionToken token) {
        if (!token) return;
        m_ComputeRing.StampActiveCompletion(token);
        if (m_SupportsRayQuery) {
            m_RayQueryRing.StampActiveCompletion(token);
        }
    }

    RenderPassResult WaterReflectionPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("WaterReflectionPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->WaterReflectionOutTex ||
            !m_Frame->WaterReflectionOutTex->IsValid() || !context.Graph) {
            return { RenderPassStatus::Disabled, "WaterReflectionPass: disabled" };
        }
        return {};
    }

    void WaterReflectionPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->WaterReflectionOutTex ||
            !m_Frame->WaterReflectionOutTex->IsValid()) {
            return;
        }
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        const auto& f = *m_Frame;

        if (f.NeedsBackdropCopy) {
            std::vector<RenderGraph::Use> copyUses{
                { f.SceneColor, Layout::CopySource },
                { f.OpaqueColor, Layout::CopyDest, Access::Write }
            };
            if (f.NeedsDepthCopy) {
                copyUses.push_back({ f.SceneDepth, Layout::CopySource });
                copyUses.push_back({ f.OpaqueDepth, Layout::CopyDest, Access::Write });
            }
            graph.AddPass("WaterBackdropCopy", std::move(copyUses));
        }

        std::vector<RenderGraph::Use> reflUses{
            { f.WaterReflectionRes, Layout::ShaderResourceStorage, Access::Write }
        };
        if (f.NeedsBackdropCopy) {
            reflUses.push_back({ f.OpaqueColor, Layout::ShaderResource });
            reflUses.push_back({ f.OpaqueDepth, Layout::ShaderResource });
        }
        if (f.UsePlanar && f.PlanarColorRes != UINT32_MAX) {
            reflUses.push_back({ f.PlanarColorRes, Layout::ShaderResource });
        }
        if (f.HasAtmoLUT) {
            if (f.SkyViewRes != UINT32_MAX) reflUses.push_back({ f.SkyViewRes, Layout::ShaderResource });
            if (f.TransmittanceRes != UINT32_MAX) reflUses.push_back({ f.TransmittanceRes, Layout::ShaderResource });
        }

        const bool useRQ = f.UseRayQuery && m_SupportsRayQuery && f.ASManager &&
            f.ASManager->GetTLAS().IsValid() && RHIBindlessRegistry::Get().IsInitialized();
        std::vector<std::string> deps;
        if (useRQ && !f.TLASPassName.empty()) {
            deps.push_back(f.TLASPassName);
        }
        graph.AddPass(GetName(), std::move(reflUses), std::move(deps));

        if (useRQ) {
            graph.DeclareAccelerationStructure(GetName(), f.ASManager->GetTLAS().AcquireLease(),
                                               RHIAccess::AccelerationStructureRead, Access::Read, false, "WaterRayTracingTLAS");
            const auto& meta = f.ASManager->GetInstanceMetaBuffer();
            const auto& geoV = f.ASManager->GetGeoVertexBuffer();
            const auto& geoI = f.ASManager->GetGeoIndexBuffer();
            if (meta.IsValid()) {
                graph.DeclareBuffer(GetName(), meta.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "WaterRTInstanceMeta");
            }
            if (geoV.IsValid()) {
                graph.DeclareBuffer(GetName(), geoV.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "WaterRTGeoVertices");
            }
            if (geoI.IsValid()) {
                graph.DeclareBuffer(GetName(), geoI.AcquireLease(), RHIAccess::ShaderResourceRead, Access::Read, true, "WaterRTGeoIndices");
            }
        }
    }

    RenderPassResult WaterReflectionPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return RenderPassResult::Failed("WaterReflectionPass: invalid Prepare state");
        }
        m_Recorder.Reset(&context);
        const auto& f = *m_Frame;
        const bool useRQ = f.UseRayQuery && m_SupportsRayQuery && f.ASManager &&
            f.ASManager->GetTLAS().IsValid() && RHIBindlessRegistry::Get().IsInitialized();
        const size_t cbufBytes = useRQ ? sizeof(RHIWaterRayQueryConstants) : sizeof(RHIWaterReflectionConstants);
        if (!m_Recorder.PrepareUniform(GetName(), cbufBytes)) {
            return RenderPassResult::Failed("WaterReflectionPass: PrepareUniform failed");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* whiteTex = RHIMaterial::GetDefaultWhiteTexture().get();
        auto* defaultCube = RHIMaterial::GetDefaultPrefilterCubemap().get();
        if (!blackTex || !whiteTex || !defaultCube) {
            return RenderPassResult::Failed("WaterReflectionPass: fallback textures missing");
        }
        if ((blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV())) ||
            (whiteTex->GetSRV() && !context.Graph->DeclareRead(GetName(), whiteTex->GetSRV()))) {
            return RenderPassResult::Failed("WaterReflectionPass: fallback SRV declare failed");
        }
        if (useRQ) {
            if (defaultCube->GetSRV() && !context.Graph->DeclareRead(GetName(), defaultCube->GetSRV())) {
                return RenderPassResult::Failed("WaterReflectionPass: prefilter fallback declare failed");
            }
            if (f.EnvCoordinator && f.EnvCoordinator->ActivePrefilter() && f.EnvCoordinator->ActivePrefilter()->GetSRV() &&
                !context.Graph->DeclareRead(GetName(), f.EnvCoordinator->ActivePrefilter()->GetSRV())) {
                return RenderPassResult::Failed("WaterReflectionPass: active prefilter declare failed");
            }
            auto& bindless = RHIBindlessRegistry::Get();
            if ((bindless.GetMaterialHeapBuffer().IsValid() &&
                 !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(), RHIAccess::ShaderResourceRead)) ||
                (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                 !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHIAccess::ShaderResourceRead)) ||
                (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                 !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHIAccess::ShaderResourceRead))) {
                return RenderPassResult::Failed("WaterReflectionPass: space9 buffer declare failed");
            }
            for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                if (srv && !context.Graph->DeclareRead(GetName(), srv)) {
                    return RenderPassResult::Failed("WaterReflectionPass: space9 texture declare failed");
                }
            }
        }
        return {};
    }

    RenderPassResult WaterReflectionPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->WaterReflectionOutTex) {
            return RenderPassResult::Failed("WaterReflectionPass: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        auto& cmd = *context.Commands;

        if (f.NeedsBackdropCopy) {
            if (!m_Recorder.BeginPass("WaterBackdropCopy") || !f.SceneTargetTexture || !f.OpaqueSceneColor ||
                (f.NeedsDepthCopy && (!f.SceneDepthTexture || !f.OpaqueSceneDepth))) {
                return RenderPassResult::Failed("WaterBackdropCopy: invalid backdrop targets");
            }
            cmd.CopyTexture(*f.OpaqueSceneColor->GetNative(), nullptr, *f.SceneTargetTexture, nullptr);
            if (f.NeedsDepthCopy) {
                cmd.CopyTexture(*f.OpaqueSceneDepth->GetNative(), nullptr, *f.SceneDepthTexture, nullptr);
            }
        }

        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* defaultCube = RHIMaterial::GetDefaultPrefilterCubemap().get();
        const uint32_t outW = f.WaterReflectionOutTex->GetWidth();
        const uint32_t outH = f.WaterReflectionOutTex->GetHeight();
        if (outW == 0u || outH == 0u || !blackTex || !defaultCube) {
            return RenderPassResult::Failed("WaterReflectionPass: invalid reflection output extents");
        }

        const auto& world = *f.World;
        const auto& sky = world.Skybox;
        const glm::vec3 relCamPos = (f.Camera && world.HasViewOrigin)
            ? f.Camera->MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : (f.Camera ? f.Camera->GetPosition() : glm::vec3(0.0f));
        const glm::vec3 sunDir = (f.Lighting && f.Lighting->HasAtmosphereSkySun && sky.SyncWithSun)
            ? f.Lighting->AtmosphereSkySunDirection
            : ((world.DirectionalLight && glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f)
                   ? glm::normalize(world.DirectionalLight->Direction)
                   : glm::vec3(0.45f, 1.0f, 0.65f));
        const float sunIntensity = (f.Lighting && f.Lighting->HasAtmosphereSkySun)
            ? (std::max)(0.0f, f.Lighting->AtmosphereSkySunIntensity)
            : (world.DirectionalLight ? (std::max)(0.0f, world.DirectionalLight->Intensity) : 1.0f);
        const glm::vec3 sunColor = f.Lighting
            ? (f.Lighting->HasAtmosphereSkySun ? f.Lighting->AtmosphereSkySunColor : f.Lighting->SunColor)
            : (world.DirectionalLight ? world.DirectionalLight->Color : glm::vec3(1.0f));
        const float skyIntensity = (std::isfinite(sky.Intensity) && sky.Intensity >= 0.0f ? sky.Intensity : 1.0f) *
                                   (std::isfinite(sky.Exposure) && sky.Exposure >= 0.0f ? sky.Exposure : 1.0f);
        const float camAltKm = std::clamp((std::max)(0.0f, relCamPos.y) * 0.001f + 0.05f,
                                          0.01f, (std::max)(1.0f, sky.AtmosphereHeightKm - 1.0f));
        const float groundR = (std::max)(sky.PlanetRadiusKm, 100.0f);
        const float topR = groundR + (std::max)(sky.AtmosphereHeightKm, 5.0f);

        const bool hasBackdrop = f.NeedsBackdropCopy && f.OpaqueSceneColor && f.OpaqueSceneColor->IsValid() &&
            f.OpaqueSceneDepth && f.OpaqueSceneDepth->IsValid();
        const bool hasPlanar = f.UsePlanar && f.PlanarColorTex && f.PlanarColorTex->IsValid();
        const bool hasAtmo = f.HasAtmoLUT && f.SkyViewLUT && f.SkyViewLUT->IsValid() &&
            f.TransmittanceLUT && f.TransmittanceLUT->IsValid();

        nri::Descriptor* opqColorSRV = hasBackdrop ? f.OpaqueSceneColor->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* opqDepthSRV = hasBackdrop ? f.OpaqueSceneDepth->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* planarSRV = hasPlanar ? f.PlanarColorTex->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* skySRV = hasAtmo ? f.SkyViewLUT->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* transSRV = hasAtmo ? f.TransmittanceLUT->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* outUAV = f.WaterReflectionOutTex->GetUAV();

        const bool useRQ = f.UseRayQuery && m_SupportsRayQuery && f.ASManager &&
            f.ASManager->GetTLAS().IsValid() && RHIBindlessRegistry::Get().IsInitialized();

        if (useRQ) {
            if (!m_RayQueryRing.EnsureIdleSlot(false)) {
                return RenderPassResult::Failed("WaterReflectionPass: RayQuery descriptor ring busy");
            }
            auto* pool = m_RayQueryRing.GetActivePool();
            auto* srvSet = m_RayQueryRing.GetActiveSet(0u);
            auto* uavSet = m_RayQueryRing.GetActiveSet(1u);
            auto* s9Set = m_RayQueryRing.GetActiveSet(2u);
            const auto& tlas = f.ASManager->GetTLAS();
            const auto& meta = f.ASManager->GetInstanceMetaBuffer();
            const auto& geoV = f.ASManager->GetGeoVertexBuffer();
            const auto& geoI = f.ASManager->GetGeoIndexBuffer();
            if (!pool || !srvSet || !uavSet || !s9Set || !tlas.GetSRV() ||
                !meta.IsValid() || !geoV.IsValid() || !geoI.IsValid()) {
                return RenderPassResult::Failed("WaterReflectionPass: RayQuery descriptor resources incomplete");
            }

            const glm::vec3 tlOffset = world.HasViewOrigin ? glm::vec3(0.0f) : glm::vec3(world.ViewOriginD);
            nri::Descriptor* cubeSRV = (f.EnvCoordinator && f.EnvCoordinator->ActivePrefilter() &&
                                        f.EnvCoordinator->ActivePrefilter()->IsValid())
                ? f.EnvCoordinator->ActivePrefilter()->GetSRV() : defaultCube->GetSRV();

            const std::array<nri::Descriptor*, 5> s1Texs{ opqColorSRV, opqDepthSRV, skySRV, transSRV, cubeSRV };
            const std::array<nri::Descriptor*, 3> s1Bufs{ meta.GetSRV(), geoV.GetSRV(), geoI.GetSRV() };
            if (!pool->UpdateTextureRange(srvSet, 0u, 0u, s1Texs) ||
                !pool->UpdateAccelerationStructure(srvSet, 1u, 0u, tlas.GetSRV()) ||
                !pool->UpdateBufferRange(srvSet, 2u, 0u, s1Bufs) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 0u, outUAV) ||
                !RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(*pool, s9Set)) {
                return RenderPassResult::Failed("WaterReflectionPass: RayQuery descriptor update failed");
            }

            RHIWaterRayQueryConstants rqc{};
            rqc.ViewProj = f.ViewProjZO;
            rqc.InvViewProj = glm::inverse(f.ViewProjZO);
            rqc.CameraPosAndWaterY = glm::vec4(relCamPos, f.PrimaryWaterSurfaceY);
            rqc.TLASOriginAndMaxDist = glm::vec4(
                tlOffset, f.Settings ? (std::max)(10.0f, f.Settings->RayTracingMaxDistance) : 250.0f);
            rqc.OutputSizeAndInv = glm::vec4(
                static_cast<float>(outW), static_cast<float>(outH),
                1.0f / static_cast<float>(outW), 1.0f / static_cast<float>(outH));
            rqc.SunDirAndRadius = glm::vec4(
                sunDir, world.DirectionalLight ? world.DirectionalLight->SolarAngularRadius : 0.00462512f);
            rqc.SunColorAndDayFactor = glm::vec4(
                sunColor * sunIntensity, std::clamp((sunDir.y + 0.12f) / 0.25f, 0.0f, 1.0f));
            rqc.AtmoParams = glm::vec4(camAltKm, groundR, topR, skyIntensity);
            rqc.TraceFlags = glm::uvec4(
                static_cast<uint32_t>(f.FrameIndex & 0xFFFFFFFFull), hasAtmo ? 1u : 0u, 1u, 0u);

            if (!m_Recorder.BeginPass(GetName()) || !m_Recorder.Uniform().UpdateData(&rqc, sizeof(rqc))) {
                return RenderPassResult::Failed("WaterReflectionPass: BeginPass/Uniform update failed");
            }
            auto& activeCmd = m_Recorder.Commands();
            activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_RayQueryLayout);
            activeCmd.SetPipeline(m_RayQueryPipeline);
            activeCmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(activeCmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(2u, s9Set, nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("WaterReflectionPass: RayQuery descriptor bind failed");
            }
            activeCmd.Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);
            if (f.DispatchCount) ++(*f.DispatchCount);
            return {};
        }

        if (!m_ComputeRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("WaterReflectionPass: compute descriptor ring busy");
        }
        auto* pool = m_ComputeRing.GetActivePool();
        auto* srvSet = m_ComputeRing.GetActiveSet(0u);
        auto* uavSet = m_ComputeRing.GetActiveSet(1u);
        if (!pool || !srvSet || !uavSet) {
            return RenderPassResult::Failed("WaterReflectionPass: compute descriptor sets unavailable");
        }

        const std::array<nri::Descriptor*, 5> srvs{ opqColorSRV, opqDepthSRV, planarSRV, skySRV, transSRV };
        if (!pool->UpdateTextureRange(srvSet, 0u, 0u, srvs) ||
            !pool->UpdateStorageTexture(uavSet, 0u, 0u, outUAV)) {
            return RenderPassResult::Failed("WaterReflectionPass: compute descriptor update failed");
        }

        RHIWaterReflectionConstants rc{};
        rc.ViewProj = f.ViewProjZO;
        rc.InvViewProj = glm::inverse(f.ViewProjZO);
        rc.PlanarViewProj = f.PlanarReflectedViewProj;
        rc.Proj = f.ProjZO;
        rc.CameraPosAndWaterY = glm::vec4(relCamPos, f.PrimaryWaterSurfaceY);
        rc.OutputSizeAndScale = glm::vec4(
            static_cast<float>(outW), static_cast<float>(outH),
            1.0f / static_cast<float>(outW), 1.0f / static_cast<float>(outH));
        rc.SunDirAndIntensity = glm::vec4(sunDir, sunIntensity);
        rc.SunColorAndDistort = glm::vec4(sunColor * sunIntensity, 0.35f);
        rc.AtmoParams = glm::vec4(camAltKm, groundR, topR, skyIntensity);
        rc.ReflFlags = glm::uvec4(
            hasPlanar ? 1u : 0u,
            hasBackdrop ? 1u : 0u,
            hasAtmo ? 1u : 0u,
            static_cast<uint32_t>(f.FrameIndex & 0xFFFFFFFFull));

        if (!m_Recorder.BeginPass(GetName()) || !m_Recorder.Uniform().UpdateData(&rc, sizeof(rc))) {
            return RenderPassResult::Failed("WaterReflectionPass: BeginPass/Uniform update failed");
        }
        auto& activeCmd = m_Recorder.Commands();
        activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        activeCmd.SetPipeline(m_ComputePipeline);
        activeCmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
        pool->Bind(activeCmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("WaterReflectionPass: compute descriptor bind failed");
        }
        activeCmd.Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);
        if (f.DispatchCount) ++(*f.DispatchCount);
        return {};
    }

    void WaterReflectionPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame.reset();
    }

} // namespace Kite::Passes
