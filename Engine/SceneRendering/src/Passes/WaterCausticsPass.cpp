#include "WaterCausticsPass.hpp"
#include <Kite/SceneLighting.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t CountCausticDwords(const nri::PipelineLayoutDesc& desc) noexcept {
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
    } // namespace

    bool WaterCausticsPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_PointClampSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelineLayout()) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxTextures = 8u;
        ringDesc.PoolDesc.MaxSamplers = 8u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = "WaterCausticsRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                auto* s1 = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                if (!s1 || !pool.UpdateSampler(s1, 1u, 0u, m_PointClampSampler.GetNative())) return false;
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

    void WaterCausticsPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_DescriptorRing.Shutdown();
        m_PipelineCache.clear();
        m_PipelineLayout.Shutdown();
        m_PixelShader = {};
        m_VertexShader = {};
        m_PointClampSampler.Shutdown();
        m_RootDwords = 0u;
        m_Initialized = false;
    }

    bool WaterCausticsPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    bool WaterCausticsPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSrc;
        if (!LoadSceneShaderSource("WaterCaustics.hlsl", shaderPath, shaderSrc, "WaterCausticsPass")) {
            return false;
        }
        return CompileSceneShaderEntry(device, shaderSrc, shaderPath, "VSCausticsMain", RHIShaderStage::Vertex,
                   m_VertexShader, "WaterCausticsPass VS") &&
               CompileSceneShaderEntry(device, shaderSrc, shaderPath, "PSCausticsMain", RHIShaderStage::Fragment,
                   m_PixelShader, "WaterCausticsPass PS");
    }

    bool WaterCausticsPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER };
        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        nri::DescriptorSetDesc s1Desc{ 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc desc{};
        desc.rootRegisterSpace = 0u;
        desc.rootDescriptors = &rootCB;
        desc.rootDescriptorNum = 1u;
        desc.descriptorSets = &s1Desc;
        desc.descriptorSetNum = 1u;
        desc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        m_RootDwords = CountCausticDwords(desc);
        return m_RootDwords <= 64u && m_PipelineLayout.Init(desc);
    }

    nri::Pipeline* WaterCausticsPass::GetOrCreatePipeline(nri::Format colorFormat) {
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
        RHIBlendAttachmentDesc addBlend = RHIBlendAttachmentDesc::Additive();
        addBlend.SrcAlpha = nri::BlendFactor::ZERO;
        addBlend.DstAlpha = nri::BlendFactor::ONE;
        addBlend.ColorWriteMask = nri::ColorWriteBits::RGB;
        gfx.ColorAttachments = { addBlend };
        gfx.ColorAttachmentFormats = { colorFormat };
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (created) m_PipelineCache[key] = created;
        return created;
    }

    void WaterCausticsPass::StampCompletion(RHICompletionToken token) {
        if (token) m_DescriptorRing.StampActiveCompletion(token);
    }

    RenderPassResult WaterCausticsPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) return RenderPassResult::Failed("WaterCausticsPass: not initialized");
        if (!m_Frame.has_value() || !m_Frame->Enabled || m_Frame->CausticsIntensity <= 0.001f ||
            m_Frame->OpaqueDepth == UINT32_MAX || !context.Graph) {
            return { RenderPassStatus::Disabled, "WaterCausticsPass: disabled" };
        }
        return {};
    }

    void WaterCausticsPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        const auto& f = *m_Frame;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (f.NeedsDepthCopy && f.SceneDepth != UINT32_MAX && f.OpaqueDepth != UINT32_MAX) {
            graph.AddPass("WaterCausticsDepthCopy", {
                { f.SceneDepth, Layout::CopySource },
                { f.OpaqueDepth, Layout::CopyDest, Access::Write }
            });
        }
        graph.AddPass(GetName(), {
            { f.SceneColor, Layout::ColorAttachment, Access::ReadWrite, Load::Load },
            { f.OpaqueDepth, Layout::ShaderResource }
        });
    }

    RenderPassResult WaterCausticsPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return RenderPassResult::Failed("WaterCausticsPass: invalid Prepare state");
        }
        m_Recorder.Reset(&context);
        if (!GetOrCreatePipeline(m_Frame->ColorFormat)) {
            return RenderPassResult::Failed("WaterCausticsPass: PSO creation failed");
        }
        if (!m_Recorder.PrepareUniform(GetName(), sizeof(RHIWaterCausticsConstants))) {
            return RenderPassResult::Failed("WaterCausticsPass: uniform allocation failed");
        }
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex || (blackTex->GetSRV() && !context.Graph->DeclareRead(GetName(), blackTex->GetSRV()))) {
            return RenderPassResult::Failed("WaterCausticsPass: fallback SRV declare failed");
        }
        return {};
    }

    RenderPassResult WaterCausticsPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->SceneTargetRTV) {
            return RenderPassResult::Failed("WaterCausticsPass: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        auto& cmd = *context.Commands;

        if (f.NeedsDepthCopy) {
            if (!m_Recorder.BeginPass("WaterCausticsDepthCopy") || !f.OpaqueSceneDepth || !f.SceneDepthTexture) {
                return RenderPassResult::Failed("WaterCausticsDepthCopy: missing depth textures");
            }
            cmd.CopyTexture(*f.OpaqueSceneDepth->GetNative(), nullptr, *f.SceneDepthTexture, nullptr);
        }

        nri::Pipeline* pso = GetOrCreatePipeline(f.ColorFormat);
        if (!pso || !m_DescriptorRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("WaterCausticsPass: missing PSO or busy descriptor ring");
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* s1Set = m_DescriptorRing.GetActiveSet(0u);
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        nri::Descriptor* depSrv = (f.OpaqueSceneDepth && f.OpaqueSceneDepth->IsValid())
            ? f.OpaqueSceneDepth->GetSRV()
            : (blackTex ? blackTex->GetSRV() : nullptr);
        if (!pool || !s1Set || !depSrv || !pool->UpdateTexture(s1Set, 0u, 0u, depSrv)) {
            return RenderPassResult::Failed("WaterCausticsPass: failed updating depth SRV");
        }

        const auto& world = *f.World;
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

        RHIWaterCausticsConstants cc{};
        cc.InvViewProj = glm::inverse(f.ViewProjZO);
        cc.SunDirAndInt = glm::vec4(sunDir, sunInt);
        cc.SunColorAndTime = glm::vec4(sunCol, world.SceneTime);
        cc.WaterBounds = glm::vec4(f.PrimaryWaterSurfaceY, f.CausticsIntensity, f.Turbidity, f.WaveAmp);
        cc.AbsorptionAndFade = glm::vec4(f.AbsorptionRGB, 32.0f);

        if (!m_Recorder.BeginPass(GetName()) || !m_Recorder.Uniform().UpdateData(&cc, sizeof(cc))) {
            return RenderPassResult::Failed("WaterCausticsPass: BeginPass/Uniform update failed");
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = f.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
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
            return RenderPassResult::Failed("WaterCausticsPass: failed binding descriptor set");
        }
        activeCmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::GRAPHICS);
        activeCmd.Draw(3u, 1u, 0u, 0u);
        if (f.DrawCallCount) ++(*f.DrawCallCount);
        m_Recorder.EndRendering();
        return {};
    }

    void WaterCausticsPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

} // namespace Kite::Passes
