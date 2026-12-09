#include "UnderwaterPass.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/SceneLighting.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr double kUWPi = 3.14159265358979323846;
        constexpr double kUWSpread[8] = { 0.0, -0.37, 0.52, -0.81, 0.23, -0.58, 0.94, -0.19 };

        uint32_t CountUnderwaterDwords(const nri::PipelineLayoutDesc& desc) noexcept {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.descriptorSetNum; ++i) {
                bool hasRes = false, hasSamp = false;
                for (uint32_t r = 0u; r < desc.descriptorSets[i].rangeNum; ++r) {
                    if (desc.descriptorSets[i].ranges[r].descriptorType == nri::DescriptorType::SAMPLER) hasSamp = true;
                    else hasRes = true;
                }
                if (hasRes) ++dwords;
                if (hasSamp) ++dwords;
            }
            return dwords;
        }

        void ComputeUWWrappedPhases(const RenderWaterBody& wb,
                                    const glm::dvec2& originShiftD,
                                    const glm::vec2& windXZ,
                                    glm::vec4& outP0,
                                    glm::vec4& outP1) noexcept {
            const float windLen = std::hypot(windXZ.x, windXZ.y);
            double bx = 1.0, bz = 0.0;
            if (windLen > 0.05f) {
                bx = static_cast<double>(windXZ.x / windLen);
                bz = static_cast<double>(windXZ.y / windLen);
            } else {
                const double rad = static_cast<double>(wb.WindDirectionDeg) * (kUWPi / 180.0);
                bx = std::cos(rad);
                bz = std::sin(rad);
            }
            const double baseTheta = std::atan2(bz, bx);
            const double baseWL = (std::max)(0.5, static_cast<double>(wb.SwellWavelength));
            const double spreadScale = 0.5 + 0.5 * std::clamp(static_cast<double>(wb.Choppiness), 0.0, 1.0);
            const uint32_t count = std::clamp(wb.WaveOctaves, 1u, 8u);
            std::array<float, 8> w{};
            for (uint32_t i = 0u; i < count; ++i) {
                const double wl = (std::max)(0.35, baseWL * std::pow(0.62, static_cast<double>(i)));
                const double k = (2.0 * kUWPi) / wl;
                const double th = baseTheta + kUWSpread[i] * spreadScale;
                double p = std::fmod(k * (std::cos(th) * originShiftD.x + std::sin(th) * originShiftD.y), 2.0 * kUWPi);
                if (p < 0.0) p += 2.0 * kUWPi;
                w[i] = static_cast<float>(p);
            }
            outP0 = glm::vec4(w[0], w[1], w[2], w[3]);
            outP1 = glm::vec4(w[4], w[5], w[6], w[7]);
        }
    } // namespace

    bool UnderwaterPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_LinearClampSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)) ||
            !m_PointClampSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelineLayout()) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxTextures = 16u;
        ringDesc.PoolDesc.MaxSamplers = 8u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "UnderwaterPassRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                auto* s1 = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                if (!s1) return false;
                const std::array<nri::Descriptor*, 2> samps{
                    m_LinearClampSampler.GetNative(), m_PointClampSampler.GetNative()
                };
                if (!pool.UpdateSamplerRange(s1, 1u, 0u, samps)) return false;
                outSets.push_back(s1);
                return true;
            })) {
            Shutdown();
            return false;
        }
        m_PipelineCacheEpoch = device.GetEpoch();
        if (!GetOrCreatePipeline(nri::Format::RGBA8_UNORM) ||
            !GetOrCreatePipeline(nri::Format::RGBA16_SFLOAT)) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void UnderwaterPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_DescriptorRing.Shutdown();
        m_PipelineCache.clear();
        m_PipelineLayout.Shutdown();
        m_PixelShader = {};
        m_VertexShader = {};
        m_PointClampSampler.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_RootDwords = 0u;
        m_Initialized = false;
    }

    bool UnderwaterPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    bool UnderwaterPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSrc;
        if (!LoadSceneShaderSource("UnderwaterPost.hlsl", shaderPath, shaderSrc, "UnderwaterPass")) {
            return false;
        }
        return CompileSceneShaderEntry(device, shaderSrc, shaderPath, "VSUnderwaterMain", RHIShaderStage::Vertex,
                   m_VertexShader, "UnderwaterPass VS") &&
               CompileSceneShaderEntry(device, shaderSrc, shaderPath, "PSUnderwaterMain", RHIShaderStage::Fragment,
                   m_PixelShader, "UnderwaterPass PS");
    }

    bool UnderwaterPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER };
        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = { 0u, 4u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 0u, 2u, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        nri::DescriptorSetDesc s1Desc{ 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc desc{};
        desc.rootRegisterSpace = 0u;
        desc.rootDescriptors = &rootCB;
        desc.rootDescriptorNum = 1u;
        desc.descriptorSets = &s1Desc;
        desc.descriptorSetNum = 1u;
        desc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        m_RootDwords = CountUnderwaterDwords(desc);
        return m_RootDwords <= 64u && m_PipelineLayout.Init(desc);
    }

    nri::Pipeline* UnderwaterPass::GetOrCreatePipeline(nri::Format colorFormat) {
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid() || !m_PixelShader.IsValid()) return nullptr;
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_PipelineCacheEpoch) {
            m_PipelineCache.clear();
            m_PipelineCacheEpoch = epoch;
        }
        const uint32_t key = static_cast<uint32_t>(colorFormat);
        if (const auto it = m_PipelineCache.find(key); it != m_PipelineCache.end()) {
            if (auto* p = it->second.Get()) return p;
        }
        RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_PipelineLayout;
        gfx.Shaders = { m_VertexShader, m_PixelShader };
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.DepthStencil.DepthTestEnable = false;
        gfx.DepthStencil.DepthWriteEnable = false;
        gfx.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { colorFormat };
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (created) m_PipelineCache[key] = created;
        return created;
    }

    void UnderwaterPass::StampCompletion(RHICompletionToken token) {
        if (token) m_DescriptorRing.StampActiveCompletion(token);
    }

    RenderPassResult UnderwaterPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) return RenderPassResult::Failed("UnderwaterPass: not initialized");
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->World || !m_Frame->Camera ||
            m_Frame->OpaqueColor == UINT32_MAX || !context.Graph) {
            return { RenderPassStatus::Disabled, "UnderwaterPass: disabled" };
        }
        return {};
    }

    void UnderwaterPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        const auto& f = *m_Frame;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        graph.AddPass("UnderwaterCopy", {
            { f.SceneColor, Layout::CopySource },
            { f.OpaqueColor, Layout::CopyDest, Access::Write }
        });

        std::vector<RenderGraph::Use> uses{
            { f.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear },
            { f.OpaqueColor, Layout::ShaderResource }
        };
        if (f.HasOpaqueDepth && f.OpaqueDepth != UINT32_MAX) {
            uses.push_back({ f.OpaqueDepth, Layout::ShaderResource });
        }
        if (f.HasFFT && f.FFTDisplacementRes != UINT32_MAX) {
            uses.push_back({ f.FFTDisplacementRes, Layout::ShaderResource });
        }
        if (f.HasSkyLUT && f.SkyViewRes != UINT32_MAX) {
            uses.push_back({ f.SkyViewRes, Layout::ShaderResource });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult UnderwaterPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return RenderPassResult::Failed("UnderwaterPass: invalid Prepare state");
        }
        m_Recorder.Reset(&context);
        if (!GetOrCreatePipeline(m_Frame->ColorFormat)) {
            return RenderPassResult::Failed("UnderwaterPass: PSO creation failed");
        }
        if (!m_Recorder.PrepareUniform(GetName(), sizeof(RHIUnderwaterPostConstants))) {
            return RenderPassResult::Failed("UnderwaterPass: uniform allocation failed");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex || (blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV()))) {
            return RenderPassResult::Failed("UnderwaterPass: fallback SRV declare failed");
        }
        return {};
    }

    RenderPassResult UnderwaterPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Enabled ||
            !m_Frame->SceneTargetRTV || !m_Frame->SceneTargetTexture || !m_Frame->OpaqueSceneColor) {
            return RenderPassResult::Failed("UnderwaterPass: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        auto& cmd = *context.Commands;

        if (!m_Recorder.BeginPass("UnderwaterCopy")) {
            return RenderPassResult::Failed("UnderwaterCopy: BeginPass failed");
        }
        cmd.CopyTexture(*f.OpaqueSceneColor->GetNative(), nullptr, *f.SceneTargetTexture, nullptr);

        nri::Pipeline* pso = GetOrCreatePipeline(f.ColorFormat);
        if (!pso || !m_DescriptorRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("UnderwaterPass: missing PSO or busy ring");
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* s1Set = m_DescriptorRing.GetActiveSet(0u);
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!pool || !s1Set || !blackTex) {
            return RenderPassResult::Failed("UnderwaterPass: descriptor resources unavailable");
        }

        const bool hasDepth = f.HasOpaqueDepth && f.OpaqueSceneDepth && f.OpaqueSceneDepth->IsValid();
        const bool hasFFT = f.HasFFT && f.FFTDisplacementTex && f.FFTDisplacementTex->IsValid();
        const bool hasSky = f.HasSkyLUT && f.SkyViewLUT && f.SkyViewLUT->IsValid();
        const std::array<nri::Descriptor*, 4> srvs{
            f.OpaqueSceneColor->GetSRV(),
            hasDepth ? f.OpaqueSceneDepth->GetSRV() : blackTex->GetSRV(),
            hasFFT ? f.FFTDisplacementTex->GetSRV() : blackTex->GetSRV(),
            hasSky ? f.SkyViewLUT->GetSRV() : blackTex->GetSRV()
        };
        if (!pool->UpdateTextureRange(s1Set, 0u, 0u, srvs)) {
            return RenderPassResult::Failed("UnderwaterPass: failed updating space1 descriptors");
        }

        const auto& world = *f.World;
        const auto& cam = *f.Camera;
        const glm::vec3 relCam = world.HasViewOrigin
            ? cam.MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : cam.GetPosition();

        const RenderWaterBody* targetBody = nullptr;
        float bestDistSq = std::numeric_limits<float>::max();
        for (const auto& wb : world.WaterBodies) {
            if ((wb.Flags & RenderWaterFlags::Visible) == 0u ||
                (wb.Flags & RenderWaterFlags::AffectsCameraUnderwater) == 0u) continue;
            const glm::vec3 d = wb.Position - relCam;
            const float dSq = glm::dot(d, d);
            if (!targetBody || dSq < bestDistSq) {
                targetBody = &wb;
                bestDistSq = dSq;
            }
        }
        if (!targetBody && !world.WaterBodies.empty()) {
            targetBody = &world.WaterBodies.front();
        }
        const RenderWaterBody fallbackBody{};
        const RenderWaterBody& wb = targetBody ? *targetBody : fallbackBody;

        const glm::vec2 windXZ = (world.Wind.Enabled != 0u)
            ? glm::vec2(world.Wind.GlobalDirAndSpeed.x, world.Wind.GlobalDirAndSpeed.z) * world.Wind.GlobalDirAndSpeed.w
            : glm::vec2(2.0f, 1.5f);
        const auto& sky = world.Skybox;
        const glm::vec3 sunDir = (f.Lighting && f.Lighting->HasAtmosphereSkySun && sky.SyncWithSun)
            ? f.Lighting->AtmosphereSkySunDirection
            : ((world.DirectionalLight && glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f)
                   ? glm::normalize(world.DirectionalLight->Direction)
                   : glm::vec3(0.45f, 1.0f, 0.65f));
        const float sunInt = (f.Lighting && f.Lighting->HasAtmosphereSkySun)
            ? (std::max)(0.0f, f.Lighting->AtmosphereSkySunIntensity)
            : (world.DirectionalLight ? (std::max)(0.0f, world.DirectionalLight->Intensity) : 1.0f);
        const glm::vec3 sunCol = f.Lighting
            ? (f.Lighting->HasAtmosphereSkySun ? f.Lighting->AtmosphereSkySunColor : f.Lighting->SunColor)
            : (world.DirectionalLight ? world.DirectionalLight->Color : glm::vec3(1.0f));

        RHIUnderwaterPostConstants uc{};
        uc.InvViewProj = glm::inverse(f.ViewProjZO);
        uc.CameraPosAndWaterY = glm::vec4(relCam, wb.Position.y);
        uc.WaveParams0 = glm::vec4(wb.SwellAmplitude, wb.SwellWavelength, wb.SwellSteepness, wb.Choppiness);
        uc.WaveParams1 = glm::vec4(wb.WindCoupling, wb.WindDirectionDeg, static_cast<float>(wb.WaveOctaves), wb.FlowSpeed);
        const bool deepSubmerged = relCam.y < (wb.Position.y - wb.SwellAmplitude * 1.4f - 0.15f);
        uc.WindAndTiming = glm::vec4(windXZ.x, windXZ.y, world.SceneTime, deepSubmerged ? 1.0f : 0.0f);
        uc.AbsorptionAndTurbidity = glm::vec4(wb.AbsorptionRGB, wb.Turbidity);
        uc.ScatterAndGodRay = glm::vec4(wb.ScatterRGB, (std::max)(0.25f, wb.SubsurfaceStrength));
        uc.SunDirAndIntensity = glm::vec4(sunDir, sunInt);
        uc.SunColorAndIOR = glm::vec4(sunCol, (std::max)(1.05f, wb.IndexOfRefraction));
        uc.ScreenSize = glm::vec4(
            static_cast<float>(f.Width), static_cast<float>(f.Height),
            1.0f / static_cast<float>((std::max)(1u, f.Width)),
            1.0f / static_cast<float>((std::max)(1u, f.Height)));
        const glm::dvec2 originShiftD = world.HasViewOrigin
            ? glm::dvec2(world.ViewOriginD.x, world.ViewOriginD.z)
            : glm::dvec2(wb.AbsWorldOriginD.x - static_cast<double>(wb.Position.x),
                         wb.AbsWorldOriginD.z - static_cast<double>(wb.Position.z));
        ComputeUWWrappedPhases(wb, originShiftD, windXZ, uc.WavePhase0, uc.WavePhase1);
        uc.Padding[0] = glm::vec4(static_cast<float>(f.DebugViewMode), 0.0f, 0.0f, 0.0f);

        if (!m_Recorder.BeginPass(GetName()) || !m_Recorder.Uniform().UpdateData(&uc, sizeof(uc))) {
            return RenderPassResult::Failed("UnderwaterPass: BeginPass/Uniform update failed");
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = f.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::CLEAR;
        colorAtt.storeOp = nri::StoreOp::STORE;
        colorAtt.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
        nri::RenderingDesc rdesc{};
        rdesc.colors = &colorAtt;
        rdesc.colorNum = 1u;

        m_Recorder.BeginRendering(rdesc);
        auto& activeCmd = m_Recorder.Commands();
        const ViewPixelRect vp = f.ViewportPixelRect.Width > 0 && f.ViewportPixelRect.Height > 0
            ? f.ViewportPixelRect : ViewPixelRect{ 0u, 0u, f.Width, f.Height };
        activeCmd.SetViewport({ static_cast<float>(vp.X), static_cast<float>(vp.Y),
                                static_cast<float>(vp.Width), static_cast<float>(vp.Height), 0.0f, 1.0f });
        activeCmd.SetScissor({ static_cast<int16_t>(vp.X), static_cast<int16_t>(vp.Y),
                               static_cast<nri::Dim_t>(vp.Width), static_cast<nri::Dim_t>(vp.Height) });
        activeCmd.SetPipeline(pso);
        activeCmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        pool->Bind(activeCmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, s1Set, nri::BindPoint::GRAPHICS)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("UnderwaterPass: failed binding descriptor set");
        }
        activeCmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::GRAPHICS);
        activeCmd.Draw(3u, 1u, 0u, 0u);
        if (f.DrawCallCount) ++(*f.DrawCallCount);
        m_Recorder.EndRendering();
        return {};
    }

    void UnderwaterPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

} // namespace Kite::Passes
