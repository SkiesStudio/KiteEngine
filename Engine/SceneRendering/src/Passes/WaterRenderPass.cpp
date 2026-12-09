#include "WaterRenderPass.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/SceneLighting.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr double kWaterPi = 3.14159265358979323846;
        constexpr double kSpreadAngles[8] = { 0.0, -0.37, 0.52, -0.81, 0.23, -0.58, 0.94, -0.19 };

        uint32_t CountSurfaceRootDwords(const nri::PipelineLayoutDesc& desc) noexcept {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.descriptorSetNum; ++i) {
                bool hasRes = false;
                bool hasSamp = false;
                for (uint32_t r = 0u; r < desc.descriptorSets[i].rangeNum; ++r) {
                    if (desc.descriptorSets[i].ranges[r].descriptorType == nri::DescriptorType::SAMPLER) {
                        hasSamp = true;
                    } else {
                        hasRes = true;
                    }
                }
                if (hasRes) ++dwords;
                if (hasSamp) ++dwords;
            }
            return dwords;
        }

        void ComputeWrappedGerstnerPhases(const RenderWaterBody& wb,
                                          const glm::dvec2& originShiftD,
                                          const glm::vec2& windXZ,
                                          glm::vec4& outPhase0,
                                          glm::vec4& outPhase1) noexcept {
            const float windLen = std::hypot(windXZ.x, windXZ.y);
            double baseDirX = 1.0, baseDirZ = 0.0;
            if (windLen > 0.05f) {
                baseDirX = static_cast<double>(windXZ.x / windLen);
                baseDirZ = static_cast<double>(windXZ.y / windLen);
            } else {
                const double rad = static_cast<double>(wb.WindDirectionDeg) * (kWaterPi / 180.0);
                baseDirX = std::cos(rad);
                baseDirZ = std::sin(rad);
            }
            const double baseTheta = std::atan2(baseDirZ, baseDirX);
            const double baseWL = std::max(0.5, static_cast<double>(wb.SwellWavelength));
            const double spreadScale = 0.5 + 0.5 * std::clamp(static_cast<double>(wb.Choppiness), 0.0, 1.0);
            const uint32_t count = std::clamp(wb.WaveOctaves, 1u, 8u);

            std::array<float, 8> wrapped{};
            for (uint32_t i = 0u; i < count; ++i) {
                const double wl = std::max(0.35, baseWL * std::pow(0.62, static_cast<double>(i)));
                const double k = (2.0 * kWaterPi) / wl;
                const double theta = baseTheta + kSpreadAngles[i] * spreadScale;
                const double dx = std::cos(theta);
                const double dz = std::sin(theta);
                const double phaseD = k * (dx * originShiftD.x + dz * originShiftD.y);
                double modPhase = std::fmod(phaseD, 2.0 * kWaterPi);
                if (modPhase < 0.0) modPhase += 2.0 * kWaterPi;
                wrapped[i] = static_cast<float>(modPhase);
            }
            outPhase0 = glm::vec4(wrapped[0], wrapped[1], wrapped[2], wrapped[3]);
            outPhase1 = glm::vec4(wrapped[4], wrapped[5], wrapped[6], wrapped[7]);
        }
    } // namespace

    bool WaterRenderPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_LinearClampSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)) ||
            !m_PointClampSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge)) ||
            !m_LinearWrapSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::Repeat))) {
            KITE_CORE_WARN("WaterRenderPass: Failed to initialize samplers.");
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelineLayout() || !EnsureFallbackGridMesh()) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxTextures = 40u;
        ringDesc.PoolDesc.MaxSamplers = 12u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "WaterSurfaceDescRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                auto* surfSet = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                auto* motionSet = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                if (!surfSet || !motionSet) return false;
                const std::array<nri::Descriptor*, 3> samps{
                    m_LinearClampSampler.GetNative(), m_PointClampSampler.GetNative(), m_LinearWrapSampler.GetNative()
                };
                if (!pool.UpdateSamplerRange(surfSet, 1u, 0u, samps) ||
                    !pool.UpdateSamplerRange(motionSet, 1u, 0u, samps)) {
                    return false;
                }
                outSets.push_back(surfSet);
                outSets.push_back(motionSet);
                return true;
            })) {
            Shutdown();
            return false;
        }

        RHIBufferRingDesc cbDesc{};
        cbDesc.BufferDesc = RHIBufferDesc::Constant(
            16ull * sizeof(RHIWaterSurfaceConstants), RHIMemoryLocation::HostUpload, "WaterSurfaceConstantsRing");
        cbDesc.MinSlots = 3u;
        cbDesc.MaxSlots = 8u;
        if (!m_SurfaceConstantRing.Init(cbDesc)) {
            Shutdown();
            return false;
        }

        m_PipelineCacheEpoch = device.GetEpoch();
        if (!GetOrCreateSurfacePipeline(nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT, 1u) ||
            !GetOrCreateSurfacePipeline(nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1u) ||
            !GetOrCreateMotionReactivePipeline(nri::Format::D32_SFLOAT, 1u, true)) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void WaterRenderPass::Shutdown() {
        m_Frame.reset();
        m_VelocityReactiveStage.ClearFrameInputs();
        m_Recorder.Reset();
        m_PreparedDraws.clear();
        m_VelocityDraws.clear();
        m_PreparedConstantBuffer = nullptr;
        m_FallbackGridView.reset();
        m_FallbackGridMesh.reset();
        m_SurfaceConstantRing.Shutdown();
        m_DescriptorRing.Shutdown();
        m_PipelineCache.clear();
        m_PipelineLayout.Shutdown();
        m_VelocityReactivePixelShader = {};
        m_SurfacePixelShader = {};
        m_VertexShader = {};
        m_LinearWrapSampler.Shutdown();
        m_PointClampSampler.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_RootSignatureDwords = 0u;
        m_FallbackPrevSceneTime = -1.0;
        m_Initialized = false;
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::WaterClipmap, 0ull);
    }

    bool WaterRenderPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    bool WaterRenderPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("WaterSurface.hlsl", shaderPath, shaderSource, "WaterRenderPass")) {
            return false;
        }
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "VSWaterMain", RHIShaderStage::Vertex,
                   m_VertexShader, "WaterRenderPass VS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSWaterMain", RHIShaderStage::Fragment,
                   m_SurfacePixelShader, "WaterRenderPass PS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "PSWaterVelocityReactive", RHIShaderStage::Fragment,
                   m_VelocityReactivePixelShader, "WaterRenderPass VelocityReactive PS");
    }

    bool WaterRenderPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc rootCB{
            0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER
        };
        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = {
            0u, 9u, nri::DescriptorType::TEXTURE,
            nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE
        };
        s1Ranges[1] = {
            0u, 3u, nri::DescriptorType::SAMPLER,
            nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE
        };
        nri::DescriptorSetDesc s1Desc{
            1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE
        };

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCB;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.descriptorSets = &s1Desc;
        layoutDesc.descriptorSetNum = 1u;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        m_RootSignatureDwords = CountSurfaceRootDwords(layoutDesc);
        return m_RootSignatureDwords <= 64u && m_PipelineLayout.Init(layoutDesc);
    }

    bool WaterRenderPass::EnsureFallbackGridMesh() {
        constexpr uint32_t kDim = 32u;
        constexpr float kHalfSpan = 32.0f;
        std::vector<RHIVertex3D> verts;
        std::vector<uint32_t> indices;
        verts.reserve((kDim + 1u) * (kDim + 1u));
        indices.reserve(kDim * kDim * 6u);

        for (uint32_t z = 0u; z <= kDim; ++z) {
            const float tz = static_cast<float>(z) / static_cast<float>(kDim);
            const float pz = (tz * 2.0f - 1.0f) * kHalfSpan;
            for (uint32_t x = 0u; x <= kDim; ++x) {
                const float tx = static_cast<float>(x) / static_cast<float>(kDim);
                const float px = (tx * 2.0f - 1.0f) * kHalfSpan;
                RHIVertex3D v{};
                v.Position = { px, 0.0f, pz };
                v.Normal = { 0.0f, 1.0f, 0.0f };
                v.Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
                v.TexCoord = { tx, tz };
                v.Color = { 1.0f, 0.5f, 0.5f, 1.0f };
                verts.push_back(v);
            }
        }
        const uint32_t rowStride = kDim + 1u;
        for (uint32_t z = 0u; z < kDim; ++z) {
            for (uint32_t x = 0u; x < kDim; ++x) {
                const uint32_t i00 = z * rowStride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + rowStride;
                const uint32_t i11 = i01 + 1u;
                indices.push_back(i00); indices.push_back(i01); indices.push_back(i10);
                indices.push_back(i10); indices.push_back(i01); indices.push_back(i11);
            }
        }
        m_FallbackGridMesh = std::make_shared<RHIMesh>();
        if (!m_FallbackGridMesh->Init(verts, indices, "WaterFallbackGrid")) {
            return false;
        }
        m_FallbackGridView = m_FallbackGridMesh->CaptureView();
        return m_FallbackGridView && m_FallbackGridView->IsValid();
    }

    nri::Pipeline* WaterRenderPass::GetOrCreateSurfacePipeline(
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount) {
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid() || !m_SurfacePixelShader.IsValid()) {
            return nullptr;
        }
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_PipelineCacheEpoch) {
            m_PipelineCache.clear();
            m_PipelineCacheEpoch = epoch;
        }
        const uint64_t key =
            (1ull << 60u) |
            ((static_cast<uint64_t>(colorFormat) & 0xFFFFull) << 16u) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFull) << 8u) |
            static_cast<uint64_t>(sampleCount & 0x1Fu);
        if (const auto it = m_PipelineCache.find(key); it != m_PipelineCache.end()) {
            if (auto* p = it->second.Get()) return p;
        }

        RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_PipelineLayout;
        gfx.Shaders = { m_VertexShader, m_SurfacePixelShader };
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = DepthClipContract::FrontCounterClockwise;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER_EQUAL;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.SampleCount = sampleCount;
        gfx.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        gfx.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { colorFormat };

        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (created) {
            m_PipelineCache[key] = created;
        }
        return created;
    }

    nri::Pipeline* WaterRenderPass::GetOrCreateMotionReactivePipeline(
        nri::Format depthFormat, uint8_t sampleCount, bool writeReactive) {
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid() || !m_VelocityReactivePixelShader.IsValid()) {
            return nullptr;
        }
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_PipelineCacheEpoch) {
            m_PipelineCache.clear();
            m_PipelineCacheEpoch = epoch;
        }
        const uint64_t key =
            (2ull << 60u) |
            (writeReactive ? (1ull << 58u) : 0ull) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFull) << 8u) |
            static_cast<uint64_t>(sampleCount & 0x1Fu);
        if (const auto it = m_PipelineCache.find(key); it != m_PipelineCache.end()) {
            if (auto* p = it->second.Get()) return p;
        }

        RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_PipelineLayout;
        gfx.Shaders = { m_VertexShader, m_VelocityReactivePixelShader };
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = DepthClipContract::FrontCounterClockwise;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = false;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER_EQUAL;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.SampleCount = sampleCount;
        gfx.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        gfx.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { nri::Format::RG16_SFLOAT };
        if (writeReactive) {
            gfx.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
            gfx.ColorAttachmentFormats.push_back(nri::Format::R8_UNORM);
        }

        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (created) {
            m_PipelineCache[key] = created;
        }
        return created;
    }

    void WaterRenderPass::StampCompletion(RHICompletionToken token) {
        if (!token) return;
        m_DescriptorRing.StampActiveCompletion(token);
        m_SurfaceConstantRing.StampActive(token);
    }

    bool WaterRenderPass::PrepareBodyDraws(const WaterRenderBinding& f, RHIBuffer*& outCBuf) {
        m_PreparedDraws.clear();
        outCBuf = nullptr;
        if (!f.World || f.World->WaterBodies.empty()) {
            return false;
        }

        std::vector<const RenderWaterBody*> visibleBodies;
        visibleBodies.reserve(f.World->WaterBodies.size());
        for (const auto& wb : f.World->WaterBodies) {
            if ((wb.Flags & RenderWaterFlags::Visible) != 0u) {
                visibleBodies.push_back(&wb);
            }
        }
        if (visibleBodies.empty()) {
            return false;
        }

        const uint64_t requiredBytes = static_cast<uint64_t>(visibleBodies.size()) * sizeof(RHIWaterSurfaceConstants);
        RHIBuffer* cb = m_SurfaceConstantRing.AcquireIdle(requiredBytes);
        if (!cb || !cb->IsValid() || !cb->GetCBV()) {
            return false;
        }

        const auto& world = *f.World;
        const auto& sky = world.Skybox;
        const glm::vec3 relCamPos = (f.Camera && world.HasViewOrigin)
            ? f.Camera->MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : (f.Camera ? f.Camera->GetPosition() : glm::vec3(0.0f));
        const glm::mat4 invVP = glm::inverse(f.ViewProjZO);
        const float simTime = world.SceneTime;
        const float prevTime = (world.PrevSceneTime > 0.0f || m_FallbackPrevSceneTime < 0.0)
            ? world.PrevSceneTime
            : static_cast<float>(m_FallbackPrevSceneTime);
        m_FallbackPrevSceneTime = static_cast<double>(simTime);

        const glm::vec3 sunDir = (f.Lighting && f.Lighting->HasAtmosphereSkySun && sky.SyncWithSun)
            ? f.Lighting->AtmosphereSkySunDirection
            : ((world.DirectionalLight && glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f)
                   ? glm::normalize(world.DirectionalLight->Direction)
                   : glm::vec3(0.45f, 1.0f, 0.65f));
        const float sunInt = (f.Lighting && f.Lighting->HasAtmosphereSkySun)
            ? (std::max)(0.0f, f.Lighting->AtmosphereSkySunIntensity)
            : (world.DirectionalLight ? (std::max)(0.0f, world.DirectionalLight->Intensity) : 1.0f);
        const glm::vec3 sunColor = f.Lighting
            ? (f.Lighting->HasAtmosphereSkySun ? f.Lighting->AtmosphereSkySunColor : f.Lighting->SunColor)
            : (world.DirectionalLight ? world.DirectionalLight->Color : glm::vec3(1.0f));
        const float ambientInt = f.Lighting ? f.Lighting->AmbientIntensity : (world.DirectionalLight ? world.DirectionalLight->AmbientIntensity : 0.28f);
        const float skyInt = (std::isfinite(sky.Intensity) && sky.Intensity >= 0.0f ? sky.Intensity : 1.0f) *
                             (std::isfinite(sky.Exposure) && sky.Exposure >= 0.0f ? sky.Exposure : 1.0f);
        const float camAltKm = std::clamp((std::max)(0.0f, relCamPos.y) * 0.001f + 0.05f,
                                          0.01f, (std::max)(1.0f, sky.AtmosphereHeightKm - 1.0f));
        const float groundR = (std::max)(sky.PlanetRadiusKm, 100.0f);
        const float topR = groundR + (std::max)(sky.AtmosphereHeightKm, 5.0f);

        uint32_t baseFeatureFlags = 0u;
        if (f.HasBackdrop && f.OpaqueSceneColor && f.OpaqueSceneColor->IsValid() && f.OpaqueSceneDepth && f.OpaqueSceneDepth->IsValid()) {
            baseFeatureFlags |= (1u << 0u);
        }
        if (f.HasReflection && f.WaterReflectionTex && f.WaterReflectionTex->IsValid()) {
            baseFeatureFlags |= (1u << 1u);
        }
        if (f.HasAtmoLUT && f.SkyViewLUT && f.SkyViewLUT->IsValid() && f.TransmittanceLUT && f.TransmittanceLUT->IsValid()) {
            baseFeatureFlags |= (1u << 2u);
        }
        if (f.HasWakeMap && f.WakeGridTex && f.WakeGridTex->IsValid()) {
            baseFeatureFlags |= (1u << 3u);
        }
        if (f.HasFroxelFog && f.FroxelIntegratedTex && f.FroxelIntegratedTex->IsValid()) {
            baseFeatureFlags |= (1u << 4u);
        }
        baseFeatureFlags |= (1u << 5u); // Depth write enabled

        const glm::vec2 windXZ(
            world.Wind.GlobalDirAndSpeed.x * world.Wind.GlobalDirAndSpeed.w,
            world.Wind.GlobalDirAndSpeed.z * world.Wind.GlobalDirAndSpeed.w);

        std::vector<RHIWaterSurfaceConstants> payload(visibleBodies.size());
        for (size_t i = 0u; i < visibleBodies.size(); ++i) {
            const RenderWaterBody& wb = *visibleBodies[i];
            const RHIMeshView* meshView = (wb.NativeView && wb.NativeView->IsValid())
                ? wb.NativeView.get()
                : m_FallbackGridView.get();
            if (!meshView || !meshView->IsValid()) {
                continue;
            }

            RHIWaterSurfaceConstants c{};
            c.ViewProj = f.ViewProjZO;
            c.UnjitteredViewProj = f.UnjitteredViewProjZO;
            c.PrevUnjitteredViewProj = f.PrevUnjitteredViewProjZO;
            c.Proj = f.ProjZO;
            c.InvViewProj = invVP;

            if (wb.HasMeshTransform) {
                c.MeshWorldTransform = wb.MeshWorldTransform;
                c.PrevMeshWorldTransform = wb.PrevMeshWorldTransform;
            } else {
                const glm::mat4 t = glm::translate(glm::mat4(1.0f), wb.Position);
                c.MeshWorldTransform = t;
                const glm::dvec3 prevOriginShift = world.HasPrevViewOrigin ? world.PrevViewOriginD : world.ViewOriginD;
                const glm::vec3 prevPos = world.HasViewOrigin
                    ? glm::vec3(wb.AbsWorldOriginD - prevOriginShift)
                    : wb.Position;
                c.PrevMeshWorldTransform = glm::translate(glm::mat4(1.0f), prevPos);
            }

            c.CameraPosAndTime = glm::vec4(relCamPos, simTime);
            c.BodyOriginRelAndDepth = glm::vec4(wb.Position, (std::max)(0.1f, wb.DepthMeters));
            c.WaveParams0 = glm::vec4(wb.SwellAmplitude, wb.SwellWavelength, wb.SwellSteepness, wb.Choppiness);
            c.WaveParams1 = glm::vec4(wb.WindCoupling, wb.WindDirectionDeg, static_cast<float>(wb.WaveOctaves), wb.FlowSpeed);
            c.WindAndTiming = glm::vec4(windXZ.x, windXZ.y, prevTime, wb.ShorelineWidth);
            c.AbsorptionAndTurbidity = glm::vec4(wb.AbsorptionRGB, wb.Turbidity);
            c.ScatterAndSSS = glm::vec4(wb.ScatterRGB, wb.SubsurfaceStrength);
            c.Optics0 = glm::vec4(wb.IndexOfRefraction, wb.RefractionDistortion, wb.NormalStrength, wb.Roughness);
            c.Optics1 = glm::vec4(wb.FoamDepthFadeMeters, wb.FoamCrestThreshold, wb.CausticsIntensity, wb.ShorelineWetnessHeight);
            c.SunDirAndIntensity = glm::vec4(sunDir, sunInt);
            c.SunColorAndAmbient = glm::vec4(sunColor * sunInt, ambientInt);
            c.ScreenSize = glm::vec4(
                static_cast<float>(f.Width), static_cast<float>(f.Height),
                1.0f / static_cast<float>((std::max)(1u, f.Width)),
                1.0f / static_cast<float>((std::max)(1u, f.Height)));
            c.AtmoParams = glm::vec4(camAltKm, groundR, topR, skyInt);
            const uint32_t bodyFeatureFlags = baseFeatureFlags |
                ((f.HasFFT && (wb.Flags & RenderWaterFlags::EnableFFT) != 0u) ? (1u << 6u) : 0u) |
                ((f.HasCaustics && (wb.Flags & RenderWaterFlags::EnableCaustics) != 0u) ? (1u << 7u) : 0u);
            c.WaterFlags = glm::uvec4(
                static_cast<uint32_t>(wb.Kind),
                bodyFeatureFlags,
                f.DebugViewMode,
                std::clamp(wb.WaveOctaves, 1u, 8u));
            const float invWakeSpan = 1.0f / (std::max)(8.0f, f.WakeGridWorldSpan);
            const float wakeTexelInv = (f.WakeGridTex && f.WakeGridTex->GetWidth() > 0u)
                ? (1.0f / static_cast<float>(f.WakeGridTex->GetWidth()))
                : (1.0f / 512.0f);
            c.WakeGridOriginAndInvSize = f.HasWakeMap
                ? glm::vec4(f.WakeGridOriginRelXZ.x, f.WakeGridOriginRelXZ.y, invWakeSpan, 1.0f)
                : glm::vec4(0.0f);
            c.FFTParams = glm::vec4(
                64.0f,
                ((f.HasFFT && (wb.Flags & RenderWaterFlags::EnableFFT) != 0u) ? 0.55f : 0.0f),
                (std::max)(0.5f, wb.Turbidity * 3.0f),
                wakeTexelInv);

            const glm::dvec2 originShiftD = world.HasViewOrigin
                ? glm::dvec2(world.ViewOriginD.x, world.ViewOriginD.z)
                : glm::dvec2(wb.AbsWorldOriginD.x - static_cast<double>(wb.Position.x),
                             wb.AbsWorldOriginD.z - static_cast<double>(wb.Position.z));
            ComputeWrappedGerstnerPhases(wb, originShiftD, windXZ, c.WavePhaseOffset0, c.WavePhaseOffset1);

            const uint32_t drawSlot = static_cast<uint32_t>(m_PreparedDraws.size());
            payload[drawSlot] = c;
            m_PreparedDraws.push_back({ meshView, drawSlot * static_cast<uint32_t>(sizeof(RHIWaterSurfaceConstants)) });
        }

        if (m_PreparedDraws.empty()) {
            return false;
        }
        if (!cb->UpdateData(payload.data(), m_PreparedDraws.size() * sizeof(RHIWaterSurfaceConstants))) {
            m_PreparedDraws.clear();
            m_VelocityDraws.clear();
            return false;
        }
        outCBuf = cb;
        m_PreparedConstantBuffer = cb;
        m_VelocityDraws = m_PreparedDraws;

        uint64_t waterGeoBytes = 0ull;
        for (const auto& draw : m_PreparedDraws) {
            if (!draw.MeshView) continue;
            waterGeoBytes += static_cast<uint64_t>(draw.MeshView->GetVertexCount()) * sizeof(RHIVertex3D) +
                             static_cast<uint64_t>(draw.MeshView->GetIndexCount()) * sizeof(uint32_t);
        }
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::WaterClipmap, waterGeoBytes);
        return true;
    }

    RenderPassResult WaterRenderPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("WaterRenderPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->World ||
            m_Frame->World->WaterBodies.empty() || !context.Graph) {
            return { RenderPassStatus::Disabled, "WaterRenderPass: disabled" };
        }
        return {};
    }

    void WaterRenderPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        const auto& f = *m_Frame;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        std::vector<RenderGraph::Use> uses{
            { f.SceneColor, Layout::ColorAttachment, Access::ReadWrite, Load::Load },
            { f.SceneDepth, Layout::DepthStencilWrite, Access::ReadWrite, Load::Load }
        };
        if (f.HasBackdrop) {
            if (f.OpaqueColor != UINT32_MAX) uses.push_back({ f.OpaqueColor, Layout::ShaderResource });
            if (f.OpaqueDepth != UINT32_MAX) uses.push_back({ f.OpaqueDepth, Layout::ShaderResource });
        }
        if (f.HasReflection && f.WaterReflectionRes != UINT32_MAX) {
            uses.push_back({ f.WaterReflectionRes, Layout::ShaderResource });
        }
        if (f.HasWakeMap && f.WakeGridReadRes != UINT32_MAX) {
            uses.push_back({ f.WakeGridReadRes, Layout::ShaderResource });
        }
        if (f.HasFFT) {
            if (f.FFTDisplacementRes != UINT32_MAX) uses.push_back({ f.FFTDisplacementRes, Layout::ShaderResource });
            if (f.FFTNormalJacobianRes != UINT32_MAX) uses.push_back({ f.FFTNormalJacobianRes, Layout::ShaderResource });
        }
        if (f.HasAtmoLUT) {
            if (f.SkyViewRes != UINT32_MAX) uses.push_back({ f.SkyViewRes, Layout::ShaderResource });
            if (f.TransmittanceRes != UINT32_MAX) uses.push_back({ f.TransmittanceRes, Layout::ShaderResource });
        }
        if (f.HasFroxelFog && f.FogIntegratedRes != UINT32_MAX) {
            uses.push_back({ f.FogIntegratedRes, Layout::ShaderResource });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult WaterRenderPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return RenderPassResult::Failed("WaterRenderPass: invalid Prepare state");
        }
        m_Recorder.Reset(&context);
        const auto& f = *m_Frame;

        RHIBuffer* cb = nullptr;
        if (!PrepareBodyDraws(f, cb) || !cb || !context.Graph->DeclareRead(GetName(), cb->GetCBV())) {
            return { RenderPassStatus::Disabled, "WaterRenderPass: no drawable water bodies" };
        }
        if (!GetOrCreateSurfacePipeline(f.ColorFormat, f.DepthFormat, f.SampleCount)) {
            return RenderPassResult::Failed("WaterRenderPass: failed creating water surface PSO");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* whiteTex = RHIMaterial::GetDefaultWhiteTexture().get();
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!blackTex || !whiteTex || !emptyFroxel ||
            (blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV())) ||
            (whiteTex->GetSRV() && !context.Graph->DeclareRead(GetName(), whiteTex->GetSRV())) ||
            (emptyFroxel->GetSRV() && !context.Graph->DeclareRead(GetName(), emptyFroxel->GetSRV()))) {
            return RenderPassResult::Failed("WaterRenderPass: fallback SRVs unavailable");
        }
        for (const auto& draw : m_PreparedDraws) {
            if (!draw.MeshView) continue;
            if (!context.Graph->DeclareBuffer(GetName(), draw.MeshView->AcquireVertexLease(), RHIAccess::VertexBuffer) ||
                !context.Graph->DeclareBuffer(GetName(), draw.MeshView->AcquireIndexLease(), RHIAccess::IndexBuffer)) {
                return RenderPassResult::Failed("WaterRenderPass: failed declaring water mesh VB/IB");
            }
        }
        return {};
    }

    RenderPassResult WaterRenderPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Enabled ||
            !m_Frame->SceneTargetRTV || !m_Frame->SceneDepthDSV) {
            return RenderPassResult::Failed("WaterRenderPass: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        if (m_PreparedDraws.empty() || !m_PreparedConstantBuffer || !m_PreparedConstantBuffer->GetCBV()) {
            return {};
        }

        nri::Pipeline* pso = GetOrCreateSurfacePipeline(f.ColorFormat, f.DepthFormat, f.SampleCount);
        if (!pso || !m_DescriptorRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("WaterRenderPass: missing PSO or busy descriptor ring");
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* s1Set = m_DescriptorRing.GetActiveSet(0u);
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!pool || !s1Set || !blackTex || !emptyFroxel) {
            return RenderPassResult::Failed("WaterRenderPass: descriptor resources unavailable");
        }

        const bool hasBackdrop = f.HasBackdrop && f.OpaqueSceneColor && f.OpaqueSceneColor->IsValid() &&
            f.OpaqueSceneDepth && f.OpaqueSceneDepth->IsValid();
        const bool hasRefl = f.HasReflection && f.WaterReflectionTex && f.WaterReflectionTex->IsValid();
        const bool hasWake = f.HasWakeMap && f.WakeGridTex && f.WakeGridTex->IsValid();
        const bool hasAtmo = f.HasAtmoLUT && f.SkyViewLUT && f.SkyViewLUT->IsValid() &&
            f.TransmittanceLUT && f.TransmittanceLUT->IsValid();
        const bool hasFog = f.HasFroxelFog && f.FroxelIntegratedTex && f.FroxelIntegratedTex->IsValid();
        const bool hasFFT = f.HasFFT && f.FFTDisplacementTex && f.FFTDisplacementTex->IsValid() &&
            f.FFTNormalJacobianTex && f.FFTNormalJacobianTex->IsValid();

        const std::array<nri::Descriptor*, 9> srvs{
            hasBackdrop ? f.OpaqueSceneColor->GetSRV() : blackTex->GetSRV(),
            hasBackdrop ? f.OpaqueSceneDepth->GetSRV() : blackTex->GetSRV(),
            hasRefl ? f.WaterReflectionTex->GetSRV() : blackTex->GetSRV(),
            hasWake ? f.WakeGridTex->GetSRV() : blackTex->GetSRV(),
            hasAtmo ? f.SkyViewLUT->GetSRV() : blackTex->GetSRV(),
            hasAtmo ? f.TransmittanceLUT->GetSRV() : blackTex->GetSRV(),
            hasFog ? f.FroxelIntegratedTex->GetSRV() : emptyFroxel->GetSRV(),
            hasFFT ? f.FFTDisplacementTex->GetSRV() : blackTex->GetSRV(),
            hasFFT ? f.FFTNormalJacobianTex->GetSRV() : blackTex->GetSRV()
        };
        if (!pool->UpdateTextureRange(s1Set, 0u, 0u, srvs)) {
            return RenderPassResult::Failed("WaterRenderPass: failed updating space1 descriptors");
        }
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("WaterRenderPass: BeginPass failed");
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = f.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;

        nri::AttachmentDesc depthAtt{};
        depthAtt.descriptor = f.SceneDepthDSV;
        depthAtt.loadOp = nri::LoadOp::LOAD;
        depthAtt.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAtt;
        renderDesc.colorNum = 1u;
        renderDesc.depth = depthAtt;

        m_Recorder.BeginRendering(renderDesc);
        auto& cmd = m_Recorder.Commands();
        const ViewPixelRect vpRect = f.ViewportPixelRect.Width > 0 && f.ViewportPixelRect.Height > 0
            ? f.ViewportPixelRect : ViewPixelRect{ 0u, 0u, f.Width, f.Height };
        cmd.SetViewport({ static_cast<float>(vpRect.X), static_cast<float>(vpRect.Y),
                          static_cast<float>(vpRect.Width), static_cast<float>(vpRect.Height), 0.0f, 1.0f });
        cmd.SetScissor({ static_cast<int16_t>(vpRect.X), static_cast<int16_t>(vpRect.Y),
                         static_cast<nri::Dim_t>(vpRect.Width), static_cast<nri::Dim_t>(vpRect.Height) });
        cmd.SetPipeline(pso);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        pool->Bind(cmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, s1Set, nri::BindPoint::GRAPHICS)) {
            m_Recorder.EndRendering();
            const std::string gErr = context.Graph ? context.Graph->GetError() : std::string();
            return RenderPassResult::Failed(
                gErr.empty()
                    ? std::string("WaterRenderPass: failed binding space1 descriptors")
                    : ("WaterRenderPass: failed binding space1 descriptors: " + gErr));
        }

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.MeshView || !draw.MeshView->IsValid()) continue;
            cmd.SetRootDescriptor(0u, m_PreparedConstantBuffer->GetCBV(), draw.ConstantByteOffset, nri::BindPoint::GRAPHICS);
            draw.MeshView->Bind(cmd);
            draw.MeshView->Draw(cmd, 1u);
            if (f.DrawCallCount) ++(*f.DrawCallCount);
        }
        m_Recorder.EndRendering();
        return {};
    }

    void WaterRenderPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    RenderPassResult WaterRenderPass::VelocityReactiveStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized()) {
            return RenderPassResult::Failed("WaterVelocityReactive: pass not initialized");
        }
        if (!m_Binding.has_value() || !m_Binding->Enabled ||
            !m_Binding->VelocityTex || !m_Binding->VelocityTex->IsValid() || !m_Binding->SceneDepthDSV || !context.Graph) {
            return { RenderPassStatus::Disabled, "WaterVelocityReactive: disabled" };
        }
        return {};
    }

    void WaterRenderPass::VelocityReactiveStagePass::Declare(RenderGraph& graph) {
        if (!m_Binding.has_value() || !m_Binding->Enabled || !m_Owner) return;
        const auto& b = *m_Binding;
        std::vector<RenderGraph::Use> uses{
            { b.VelocityTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load },
            { b.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
        };
        if (b.ReactiveTex && b.ReactiveTex->IsValid() && b.ReactiveTarget != UINT32_MAX) {
            uses.push_back({ b.ReactiveTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult WaterRenderPass::VelocityReactiveStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->Enabled || !context.Graph ||
            m_Owner->m_VelocityDraws.empty() ||
            !m_Owner->m_PreparedConstantBuffer || !m_Owner->m_PreparedConstantBuffer->GetCBV()) {
            return { RenderPassStatus::Disabled, "WaterVelocityReactive: no water motion draws" };
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Binding;
        const bool writeReactive = b.ReactiveTex && b.ReactiveTex->IsValid() && b.ReactiveTex->GetRTV() != nullptr;
        if (!m_Owner->GetOrCreateMotionReactivePipeline(b.DepthFormat, b.SampleCount, writeReactive)) {
            return RenderPassResult::Failed("WaterVelocityReactive: failed creating motion/reactive PSO");
        }
        if (!context.Graph->DeclareRead(GetName(), m_Owner->m_PreparedConstantBuffer->GetCBV())) {
            return RenderPassResult::Failed("WaterVelocityReactive: failed declaring constant buffer read");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!blackTex || !emptyFroxel ||
            (blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV())) ||
            (emptyFroxel->GetSRV() && !context.Graph->DeclareRead(GetName(), emptyFroxel->GetSRV()))) {
            return RenderPassResult::Failed("WaterVelocityReactive: fallback SRVs unavailable");
        }
        for (const auto& draw : m_Owner->m_VelocityDraws) {
            if (!draw.MeshView) continue;
            if (!context.Graph->DeclareBuffer(GetName(), draw.MeshView->AcquireVertexLease(), RHIAccess::VertexBuffer) ||
                !context.Graph->DeclareBuffer(GetName(), draw.MeshView->AcquireIndexLease(), RHIAccess::IndexBuffer)) {
                return RenderPassResult::Failed("WaterVelocityReactive: failed declaring water mesh VB/IB");
            }
        }
        return {};
    }

    RenderPassResult WaterRenderPass::VelocityReactiveStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner || !m_Binding.has_value() || !m_Binding->Enabled ||
            m_Owner->m_VelocityDraws.empty() || !m_Owner->m_PreparedConstantBuffer) {
            return {};
        }
        m_Recorder.SetContext(&context);
        const auto& b = *m_Binding;
        const bool writeReactive = b.ReactiveTex && b.ReactiveTex->IsValid() && b.ReactiveTex->GetRTV() != nullptr;
        nri::Pipeline* pso = m_Owner->GetOrCreateMotionReactivePipeline(b.DepthFormat, b.SampleCount, writeReactive);
        auto* pool = m_Owner->m_DescriptorRing.GetActivePool();
        auto* motionSet = m_Owner->m_DescriptorRing.GetActiveSet(1u);
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto emptyFroxel = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!pso || !pool || !motionSet || !blackTex || !emptyFroxel) {
            return RenderPassResult::Failed("WaterVelocityReactive: pipeline or descriptor set unavailable");
        }
        const std::array<nri::Descriptor*, 9> motionSrvs{
            blackTex->GetSRV(), blackTex->GetSRV(), blackTex->GetSRV(), blackTex->GetSRV(),
            blackTex->GetSRV(), blackTex->GetSRV(), emptyFroxel->GetSRV(),
            blackTex->GetSRV(), blackTex->GetSRV()
        };
        if (!pool->UpdateTextureRange(motionSet, 0u, 0u, motionSrvs) || !m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("WaterVelocityReactive: descriptor update or BeginPass failed");
        }

        std::array<nri::AttachmentDesc, 2> colorAtts{};
        colorAtts[0].descriptor = b.VelocityTex->GetRTV();
        colorAtts[0].loadOp = nri::LoadOp::LOAD;
        colorAtts[0].storeOp = nri::StoreOp::STORE;
        uint32_t attCount = 1u;
        if (writeReactive) {
            colorAtts[1].descriptor = b.ReactiveTex->GetRTV();
            colorAtts[1].loadOp = nri::LoadOp::LOAD;
            colorAtts[1].storeOp = nri::StoreOp::STORE;
            attCount = 2u;
        }
        nri::AttachmentDesc depthAtt{};
        depthAtt.descriptor = b.SceneDepthDSV;
        depthAtt.loadOp = nri::LoadOp::LOAD;
        depthAtt.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc renderDesc{};
        renderDesc.colors = colorAtts.data();
        renderDesc.colorNum = attCount;
        renderDesc.depth = depthAtt;

        m_Recorder.BeginRendering(renderDesc);
        auto& cmd = m_Recorder.Commands();
        const ViewPixelRect vpRect = b.ViewportPixelRect.Width > 0 && b.ViewportPixelRect.Height > 0
            ? b.ViewportPixelRect : ViewPixelRect{ 0u, 0u, b.Width, b.Height };
        cmd.SetViewport({ static_cast<float>(vpRect.X), static_cast<float>(vpRect.Y),
                          static_cast<float>(vpRect.Width), static_cast<float>(vpRect.Height), 0.0f, 1.0f });
        cmd.SetScissor({ static_cast<int16_t>(vpRect.X), static_cast<int16_t>(vpRect.Y),
                         static_cast<nri::Dim_t>(vpRect.Width), static_cast<nri::Dim_t>(vpRect.Height) });
        cmd.SetPipeline(pso);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
        pool->Bind(cmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, motionSet, nri::BindPoint::GRAPHICS)) {
            m_Recorder.EndRendering();
            const std::string gErr = context.Graph ? context.Graph->GetError() : std::string();
            return RenderPassResult::Failed(
                gErr.empty()
                    ? std::string("WaterVelocityReactive: failed binding descriptor set")
                    : ("WaterVelocityReactive: failed binding descriptor set: " + gErr));
        }

        for (const auto& draw : m_Owner->m_VelocityDraws) {
            if (!draw.MeshView || !draw.MeshView->IsValid()) continue;
            cmd.SetRootDescriptor(0u, m_Owner->m_PreparedConstantBuffer->GetCBV(), draw.ConstantByteOffset, nri::BindPoint::GRAPHICS);
            draw.MeshView->Bind(cmd);
            draw.MeshView->Draw(cmd, 1u);
            if (b.DrawCallCount) ++(*b.DrawCallCount);
        }
        m_Recorder.EndRendering();
        return {};
    }

    void WaterRenderPass::VelocityReactiveStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
        if (m_Owner) {
            m_Owner->m_VelocityDraws.clear();
            m_Owner->m_PreparedDraws.clear();
            m_Owner->m_PreparedConstantBuffer = nullptr;
        }
    }

} // namespace Kite::Passes
