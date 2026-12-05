#include "DDGIPass.hpp"
#include "SceneFrameState.hpp"
#include <Kite/GIService.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/ViewContext.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace RHI;
    static_assert(sizeof(DDGICaptureDraw{}.PushConstants) == sizeof(RHIObjectPushConstants),
        "DDGICaptureDraw push constant staging must match 128-byte RHIObjectPushConstants");

    bool DDGIPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_Sampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("DDGIPass: Failed to initialize Linear Clamp Sampler.");
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 8;
        ringDesc.PoolDesc.MaxTextures = 16;
        ringDesc.PoolDesc.MaxSamplers = 8;
        ringDesc.PoolDesc.MaxStorageTextures = 8;
        ringDesc.PoolDesc.MaxConstantBuffers = 8;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        ringDesc.DebugName = "DDGIDescriptorRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(2, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_PipelineLayout, 0);
                sets[1] = pool.AllocateDescriptorSet(m_PipelineLayout, 1);
                if (!sets[0] || !sets[1]) return false;
                return pool.UpdateSampler(sets[0], 1, 0, m_Sampler.GetNative());
            })) {
            Shutdown();
            return false;
        }
        RHIBufferRingDesc constRingDesc{};
        constRingDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIDDGIConstants), RHIMemoryLocation::HostUpload, "DDGIConstantsBuffer");
        constRingDesc.MinSlots = 3;
        constRingDesc.MaxSlots = 8;
        const RHIDDGIConstants disabledConstants{};
        if (!m_ConstantRing.Init(constRingDesc, &disabledConstants) ||
            !m_DisabledConstantBuffer.Init(RHIBufferDesc::Constant(sizeof(RHIDDGIConstants), RHIMemoryLocation::HostUpload, "DisabledDDGIConstantsBuffer"))) {
            Shutdown();
            return false;
        }
        if (!m_DisabledConstantBuffer.UpdateData(&disabledConstants, sizeof(disabledConstants))) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    bool DDGIPass::BeginFrame() {
        return m_Initialized && m_ConstantRing.AcquireIdle() != nullptr;
    }

    void DDGIPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_SeedPipeline = nullptr;
        m_IrradiancePipeline = nullptr;
        m_DistancePipeline = nullptr;
        m_CaptureColor.Shutdown();
        m_CaptureDepth.Shutdown();
        m_PipelineLayout.Shutdown();
        m_ConstantRing.Shutdown();
        m_DisabledConstantBuffer.Shutdown();
        m_DescriptorRing.Shutdown();
        m_Sampler.Shutdown();
        m_SeedShader = {};
        m_UpdateIrradianceShader = {};
        m_UpdateDistanceShader = {};
        m_Initialized = false;
    }

    bool DDGIPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("DDGI.hlsl", shaderPath, shaderSource, "DDGIPass")) return false;
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSSeedClear", RHIShaderStage::Compute,
                   m_SeedShader, "DDGIPass Seed CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSUpdateIrradiance", RHIShaderStage::Compute,
                   m_UpdateIrradianceShader, "DDGIPass Irradiance CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSUpdateDistanceMoments", RHIShaderStage::Compute,
                   m_UpdateDistanceShader, "DDGIPass Distance CS");
    }

    bool DDGIPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc ranges[2]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 2;
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1;
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc storage{};
        storage.baseRegisterIndex = 0;
        storage.descriptorNum = 2;
        storage.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storage.shaderStages = nri::StageBits::COMPUTE_SHADER;
        storage.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = ranges;
        sets[0].rangeNum = 2;
        sets[1].registerSpace = 2;
        sets[1].ranges = &storage;
        sets[1].rangeNum = 1;

        nri::PipelineLayoutDesc layout{};
        layout.rootRegisterSpace = 0;
        layout.rootDescriptors = &root;
        layout.rootDescriptorNum = 1;
        layout.descriptorSets = sets;
        layout.descriptorSetNum = 2;
        layout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        return m_PipelineLayout.Init(layout);
    }

    bool DDGIPass::CreatePipelines() {
        auto createCS = [&](const RHIShaderBytecode& shader) {
            RHIComputePipelineDesc desc;
            desc.Layout = &m_PipelineLayout;
            desc.ComputeShader = shader;
            return RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };
        m_SeedPipeline = createCS(m_SeedShader);
        m_IrradiancePipeline = createCS(m_UpdateIrradianceShader);
        m_DistancePipeline = createCS(m_UpdateDistanceShader);
        return m_SeedPipeline != nullptr &&
               m_IrradiancePipeline != nullptr &&
               m_DistancePipeline != nullptr;
    }

    bool DDGIPass::EnsureScratchTargets() {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        uint32_t maxCols = 0, maxRows = 0, maxWidth = 0, maxHeight = 0;
        DDGIContract::ComputeCaptureScratchLayout(
            DDGIContract::HardMaxProbesPerFrame, maxCols, maxRows, maxWidth, maxHeight);
        const uint64_t epoch = device.GetEpoch();

        if (!m_CaptureColor.IsValid() ||
            m_CaptureColor.GetWidth() != maxWidth ||
            m_CaptureColor.GetHeight() != maxHeight ||
            m_CaptureColor.GetHandle().Epoch != epoch) {
            if (!m_CaptureColor.Init(RHITextureDesc::RenderTarget2D(
                    maxWidth, maxHeight, RHITextureFormat::RGBA16_FLOAT, "DDGICaptureColor"))) {
                return false;
            }
        }
        if (!m_CaptureDepth.IsValid() ||
            m_CaptureDepth.GetWidth() != maxWidth ||
            m_CaptureDepth.GetHeight() != maxHeight ||
            m_CaptureDepth.GetHandle().Epoch != epoch) {
            if (!m_CaptureDepth.Init(RHITextureDesc::DepthStencil2D(
                    maxWidth, maxHeight, RHITextureFormat::D32_FLOAT, "DDGICaptureDepth"))) {
                return false;
            }
        }
        return m_CaptureColor.GetRTV() && m_CaptureColor.GetSRV() &&
               m_CaptureDepth.GetDSV() && m_CaptureDepth.GetSRV();
    }

    bool DDGIPass::EnsureDescriptorSets(nri::Descriptor* irradUAV, nri::Descriptor* distUAV) {
        if (!m_Sampler.IsValid() || !m_CaptureColor.GetSRV() || !m_CaptureDepth.GetSRV() ||
            !irradUAV || !distUAV) {
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* textureSet = m_DescriptorRing.GetActiveSet(0);
        auto* storageSet = m_DescriptorRing.GetActiveSet(1);
        if (!pool || !textureSet || !storageSet) {
            return false;
        }

        return pool->UpdateTexture(textureSet, 0, 0, m_CaptureColor.GetSRV()) &&
               pool->UpdateTexture(textureSet, 0, 1, m_CaptureDepth.GetSRV()) &&
               pool->UpdateSampler(textureSet, 1, 0, m_Sampler.GetNative()) &&
               pool->UpdateStorageTexture(storageSet, 0, 0, irradUAV) &&
               pool->UpdateStorageTexture(storageSet, 0, 1, distUAV);
    }

    RenderPassResult DDGIPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("DDGIPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "DDGIPass: disabled"};
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("DDGIPass: compute/storage capability unavailable");
        }
        return {};
    }

    void DDGIPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->Plan) return;
        auto shadowAtlas = m_Frame->ShadowAtlas;
        auto localAtlas = m_Frame->LocalShadowAtlas;
        bool hasCascade = m_Frame->HasCascadeAtlas;
        bool hasLocal = m_Frame->HasLocalAtlas;
        if (m_Frame->FrameState) {
            const auto& s = m_Frame->FrameState->Shadows;
            shadowAtlas = s.CascadeAtlas;
            localAtlas = s.LocalShadowAtlas;
            hasCascade = s.SampledCascadeAtlas != nullptr;
            hasLocal = s.SampledLocalAtlas != nullptr;
        }
        Declare(graph, *m_Frame->Plan,
                m_Frame->CaptureColor, m_Frame->CaptureDepth,
                m_Frame->IrradAtlas, m_Frame->DistAtlas,
                shadowAtlas, localAtlas,
                hasCascade, hasLocal);
    }

    RenderPassResult DDGIPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("DDGIPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (m_Frame->FrameState) {
            if (!m_Frame->FrameState->PrepareSceneQueues(*context.Graph) ||
                !m_Frame->FrameState->PrepareDDGI(*context.Graph, *this, m_Frame->CaptureInputs, m_Frame->GraphBindings)) {
                return RenderPassResult::Failed("DDGIPass: failed to prepare DDGI plan");
            }
            m_Frame->Plan = &m_Frame->FrameState->DDGIPlanData;
        }
        if (!m_Frame->Plan) {
            return RenderPassResult::Failed("DDGIPass: missing frame plan");
        }
        if (m_Frame->Plan->ResetSeed &&
            !m_Recorder.PrepareUniform("DDGISeed", sizeof(RHIDDGIConstants))) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare seed uniform");
        }
        if (!m_Recorder.PrepareUniform("DDGIUpdate", sizeof(RHIDDGIConstants))) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare update uniform");
        }
        if (!m_Frame->FrameState && context.Graph &&
            !PrepareGraphBindings(*context.Graph, *m_Frame->Plan, m_Frame->GraphBindings)) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare graph bindings");
        }
        return {};
    }

    RenderPassResult DDGIPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Plan) {
            return RenderPassResult::Failed("DDGIPass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDraw = 0;
        uint32_t localDispatch = 0;
        uint32_t& drawRef = m_Frame->DrawCount ? *m_Frame->DrawCount : localDraw;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        if (!RecordCapture(*context.Commands, *m_Frame->Plan, m_Frame->CaptureInputs, m_Recorder, drawRef) ||
            !RecordSeedAndUpdate(*context.Commands, *m_Frame->Plan, m_Recorder, dispatchRef)) {
            return RenderPassResult::Failed("DDGIPass: recording failed");
        }
        return {};
    }

    void DDGIPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    bool DDGIPass::BuildPlan(
        ViewContext& viewCtx,
        const RenderWorld& world,
        const DDGIHistoryFrame& previous,
        uint64_t stateHash,
        const GIFrame& giFrame,
        const RHI::RHISceneConstants& mainSceneConstants,
        const RHISkyboxConstants* skyboxBaseConstants,
        bool hasSkyboxDraw,
        RHIViewTargets* viewTargets,
        std::vector<DDGICaptureDraw>&& draws,
        DDGIPlan& outPlan) {
        outPlan = DDGIPlan{};
        if (!giFrame.UpdateScheduled || !world.DDGIProbeGrid || !viewTargets) {
            return true;
        }
        auto* irrad = viewTargets->GetDDGI();
        auto* dist = viewTargets->GetDDGIDistance();
        if (!irrad || !irrad->IsValid() || !irrad->GetUAV() || !irrad->GetSRV() ||
            !dist || !dist->IsValid() || !dist->GetUAV() || !dist->GetSRV()) {
            return false;
        }
        if (!EnsureScratchTargets()) {
            return false;
        }

        const auto& grid = *world.DDGIProbeGrid;
        const auto extent = DDGIContract::ComputeAtlasExtent(grid.GridDimensions);
        if (!extent.Valid || extent.ProbeCount == 0 ||
            irrad->GetWidth() != extent.IrradianceWidth || irrad->GetHeight() != extent.IrradianceHeight ||
            dist->GetWidth() != extent.DistanceWidth || dist->GetHeight() != extent.DistanceHeight) {
            return false;
        }

        const bool hasHistory = previous.Valid;
        const bool resetSeed = !hasHistory;
        const uint32_t startCursor = resetSeed ? 0u : (previous.NextProbeCursor % extent.ProbeCount);
        const uint32_t updateCount = DDGIContract::ComputeStaggeredUpdateCount(
            extent.ProbeCount, giFrame.UpdateFraction, giFrame.MaxProbesPerFrame, resetSeed);
        if (updateCount == 0u) {
            return false;
        }

        uint32_t capCols = 0, capRows = 0, capW = 0, capH = 0;
        DDGIContract::ComputeCaptureScratchLayout(updateCount, capCols, capRows, capW, capH);

        const float maxRayDist = DDGIContract::ComputeProbeMaxDistance(grid.GridSpacing);
        const float captureNear = 0.05f;
        const float captureFar = std::max(maxRayDist * 2.0f, 100.0f);

        outPlan.Active = true;
        outPlan.ResetSeed = resetSeed;
        outPlan.HasHistory = hasHistory;
        outPlan.HasSkyboxDraw = hasSkyboxDraw && skyboxBaseConstants != nullptr;
        outPlan.StateHash = stateHash;
        outPlan.ProbeCount = extent.ProbeCount;
        outPlan.StartProbeCursor = startCursor;
        outPlan.UpdateCount = updateCount;
        outPlan.NextProbeCursor = (startCursor + updateCount) % extent.ProbeCount;
        outPlan.CaptureCols = capCols;
        outPlan.CaptureRows = capRows;
        outPlan.CaptureWidth = capW;
        outPlan.CaptureHeight = capH;
        outPlan.CaptureNear = captureNear;
        outPlan.CaptureFar = captureFar;
        outPlan.ProbeMaxDistance = maxRayDist;
        outPlan.AtlasExtent = extent;
        outPlan.Draws = std::move(draws);

        auto& cb = outPlan.Constants;
        cb.ScreenSize = glm::vec4(
            static_cast<float>(viewCtx.GetInput().Width),
            static_cast<float>(viewCtx.GetInput().Height),
            1.0f / static_cast<float>(std::max(1u, viewCtx.GetInput().Width)),
            1.0f / static_cast<float>(std::max(1u, viewCtx.GetInput().Height)));
        cb.AtlasSize = glm::vec4(
            static_cast<float>(extent.IrradianceWidth),
            static_cast<float>(extent.IrradianceHeight),
            static_cast<float>(extent.DistanceWidth),
            static_cast<float>(extent.DistanceHeight));
        cb.GridDimensions = glm::vec4(
            static_cast<float>(grid.GridDimensions.x),
            static_cast<float>(grid.GridDimensions.y),
            static_cast<float>(grid.GridDimensions.z),
            static_cast<float>(extent.ProbeCount));
        cb.GridOrigin = glm::vec4(grid.GridOrigin, static_cast<float>(extent.AtlasCols));
        cb.GridSpacing = glm::vec4(grid.GridSpacing, maxRayDist);
        cb.Params = glm::vec4(
            giFrame.EnergyMultiplier,
            giFrame.Hysteresis,
            giFrame.ViewBias,
            giFrame.NormalBias);
        cb.UpdateParams = glm::vec4(
            static_cast<float>(startCursor),
            static_cast<float>(updateCount),
            static_cast<float>(capCols),
            static_cast<float>(DDGIContract::CaptureFaceResolution));
        cb.Flags = glm::vec4(
            1.0f, // Forward diffuse GI sampling enabled after DDGIUpdate completes
            hasHistory ? 1.0f : 0.0f,
            resetSeed ? 1.0f : 0.0f,
            static_cast<float>(extent.AtlasRows));
        cb.ClipParams = glm::vec4(captureNear, captureFar, 0.0f, 0.0f);

        // Multi-bounce capture samples prior-frame DDGI irradiance only when steady-state history exists.
        auto* captureConstsCB = viewCtx.PreparePassUniform("DDGICaptureConsts", sizeof(DDGIContract::DDGIShaderConstants));
        if (!captureConstsCB) {
            return false;
        }
        DDGIContract::DDGIShaderConstants captureConstants = cb;
        captureConstants.Flags.x = hasHistory ? 1.0f : 0.0f;
        // Apply the authored energy gain at the receiver without amplifying the feedback loop.
        captureConstants.Params.x = 1.0f;
        const auto& shadowView = mainSceneConstants.View;
        captureConstants.CaptureShadowDepth = -glm::vec4(
            shadowView[0][2], shadowView[1][2], shadowView[2][2], shadowView[3][2]);
        if (!captureConstsCB->UpdateData(&captureConstants, sizeof(captureConstants))) {
            return false;
        }
        outPlan.CaptureConstantsCB = captureConstsCB;

        const uint32_t totalFaces = updateCount * DDGIContract::FacesPerProbe;
        outPlan.Faces.reserve(totalFaces);
        for (uint32_t slot = 0; slot < updateCount; ++slot) {
            const uint32_t probeIdx = (startCursor + slot) % extent.ProbeCount;
            const glm::vec3 probePos = DDGIContract::ProbeIndexToWorldPos(probeIdx, grid);
            for (uint32_t face = 0; face < DDGIContract::FacesPerProbe; ++face) {
                const uint32_t linearIdx = slot * DDGIContract::FacesPerProbe + face;
                const glm::ivec2 tile = DDGIContract::CaptureSlotToTile(slot, face, capCols);
                const PerspectiveCamera faceCam = ReflectionCaptureContract::BuildCubeFaceCamera(
                    probePos, face, captureNear, captureFar);

                auto* sceneCB = viewCtx.PreparePassUniform(
                    "DDGICapScene_" + std::to_string(linearIdx), sizeof(RHISceneConstants));
                if (!sceneCB) {
                    return false;
                }
                RHISceneConstants faceScene = mainSceneConstants;
                faceScene.View = faceCam.GetViewMatrix();
                faceScene.Projection = faceCam.GetProjectionMatrixZO();
                faceScene.ViewProjection = faceCam.GetViewProjectionMatrixZO();
                faceScene.CameraPosition = glm::vec4(probePos, 1.0f); // Always linear HDR capture
                if (!sceneCB->UpdateData(&faceScene, sizeof(RHISceneConstants))) {
                    return false;
                }

                RHIBuffer* skyCB = nullptr;
                if (outPlan.HasSkyboxDraw) {
                    skyCB = viewCtx.PreparePassUniform(
                        "DDGICapSky_" + std::to_string(linearIdx), sizeof(RHISkyboxConstants));
                    if (!skyCB) {
                        return false;
                    }
                    RHISkyboxConstants faceSky = *skyboxBaseConstants;
                    faceSky.InvViewProjection = glm::inverse(
                        faceCam.GetUnclippedProjectionMatrixZO() * faceCam.GetViewMatrix());
                    faceSky.CameraPosition = glm::vec4(probePos, 1.0f);
                    faceSky.Params.z = -1.0f; // Force linear HDR radiance into capture atlas
                    faceSky.Params.w = 1.0f;
                    if (faceSky.Reserved[0].x > 0.5f) {
                        faceSky.Reserved[0].z = skyboxBaseConstants->Reserved[0].z;
                    }
                    if (!skyCB->UpdateData(&faceSky, sizeof(RHISkyboxConstants))) {
                        return false;
                    }
                }

                DDGICaptureFaceTarget target{};
                target.ProbeSlot = slot;
                target.FaceIndex = face;
                target.TileX = static_cast<uint32_t>(tile.x);
                target.TileY = static_cast<uint32_t>(tile.y);
                target.SceneCB = sceneCB;
                target.SkyCB = skyCB;
                outPlan.Faces.push_back(target);
            }
        }
        return true;
    }

    void DDGIPass::Declare(
        RenderGraph& graph,
        const DDGIPlan& plan,
        RenderGraph::Resource captureColor,
        RenderGraph::Resource captureDepth,
        RenderGraph::Resource irradAtlas,
        RenderGraph::Resource distAtlas,
        RenderGraph::Resource shadowAtlas,
        RenderGraph::Resource localShadowAtlas,
        bool hasCascadeAtlas,
        bool hasLocalAtlas) {
        if (!plan.Active) {
            return;
        }
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        std::vector<RenderGraph::Use> capUses{
            {captureColor, Layout::ColorAttachment, Access::Write, Load::Clear},
            {captureDepth, Layout::DepthStencilWrite, Access::Write, Load::Clear}
        };
        if (!plan.ResetSeed) {
            capUses.push_back({irradAtlas, Layout::ShaderResource});
            capUses.push_back({distAtlas, Layout::ShaderResource});
        }
        if (hasCascadeAtlas) {
            capUses.push_back({shadowAtlas, Layout::ShaderResource});
        }
        if (hasLocalAtlas) {
            capUses.push_back({localShadowAtlas, Layout::ShaderResource});
        }
        graph.AddPass("DDGICapture", std::move(capUses));

        if (plan.ResetSeed) {
            graph.AddPass("DDGISeed", {
                {irradAtlas, Layout::ShaderResourceStorage, Access::Write},
                {distAtlas, Layout::ShaderResourceStorage, Access::Write}
            });
        }

        graph.AddPass("DDGIUpdate", {
            {captureColor, Layout::ShaderResource},
            {captureDepth, Layout::ShaderResource},
            {irradAtlas, Layout::ShaderResourceStorage, Access::ReadWrite},
            {distAtlas, Layout::ShaderResourceStorage, Access::ReadWrite}
        });
    }

    bool DDGIPass::PrepareGraphBindings(
        RenderGraph& graph,
        const DDGIPlan& plan,
        const DDGIGraphBindingInputs& b) {
        if (!plan.Active) {
            return true;
        }
        auto* neutral = RHIMaterial::GetDefaultWhiteTexture().get();
        auto* irradAtlas = b.IrradianceAtlas;
        auto* distAtlas = b.DistanceAtlas;
        if (!IsInitialized() || !irradAtlas || !distAtlas ||
            !irradAtlas->GetUAV() || !distAtlas->GetUAV() ||
            !irradAtlas->GetSRV() || !distAtlas->GetSRV() || !neutral || !neutral->GetSRV() ||
            !m_CaptureColor.GetSRV() || !m_CaptureDepth.GetSRV() ||
            !b.ForwardDescriptorPool) {
            return false;
        }

        auto* activeCB = m_ConstantRing.GetActiveBuffer();
        if (!activeCB || !activeCB->UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }
        if (!b.CaptureOcclusionSet || !b.ForwardOcclusionSet ||
            !b.ForwardDescriptorPool->UpdateTextureRange(b.CaptureOcclusionSet, 0, 7,
                {plan.HasHistory ? irradAtlas->GetSRV() : neutral->GetSRV(),
                 plan.HasHistory ? distAtlas->GetSRV() : neutral->GetSRV()}) ||
            !b.ForwardDescriptorPool->UpdateTextureRange(b.ForwardOcclusionSet, 0, 7,
                {irradAtlas->GetSRV(), distAtlas->GetSRV()})) {
            return false;
        }

        // Capture pass descriptor & buffer read declarations
        if (!plan.CaptureConstantsCB || !plan.CaptureConstantsCB->GetCBV() ||
            !graph.DeclareRead("DDGICapture", plan.CaptureConstantsCB->GetCBV()) ||
            !graph.DeclareRead("DDGICapture", b.CaptureOcclusionSet) ||
            !graph.DeclareRead("DDGICapture", b.ForwardFogFallbackSet) ||
            !graph.DeclareRead("DDGICapture", b.DisabledFogCBV) ||
            !graph.DeclareRead("DDGICapture", b.DefaultMaterialSet) ||
            (b.DefaultInstanceCBV && !graph.DeclareRead("DDGICapture", b.DefaultInstanceCBV)) ||
            (b.SkinningPaletteSet && !graph.DeclareRead("DDGICapture", b.SkinningPaletteSet)) ||
            (b.SkinDrawConstantsCBV && !graph.DeclareRead("DDGICapture", b.SkinDrawConstantsCBV)) ||
            (b.ClusteredLightFallbackSet && !graph.DeclareRead("DDGICapture", b.ClusteredLightFallbackSet)) ||
            (b.VSMFallbackSet && !graph.DeclareRead("DDGICapture", b.VSMFallbackSet))) {
            return false;
        }
        for (auto* cbv : {b.LightCBV, b.CascadeShadowCBV, b.LocalShadowCBV, b.ReflectionProbeCBV}) {
            if (!cbv || !graph.DeclareRead("DDGICapture", cbv)) {
                return false;
            }
        }
        for (auto* probeSRV : b.ActiveProbePrefilterSRVs) {
            if (probeSRV && !graph.DeclareRead("DDGICapture", probeSRV)) {
                return false;
            }
        }
        if (b.HasSkybox && b.SkyboxDescriptorSet &&
            !graph.DeclareRead("DDGICapture", b.SkyboxDescriptorSet)) {
            return false;
        }
        for (const auto& face : plan.Faces) {
            if (!face.SceneCB || !graph.DeclareRead("DDGICapture", face.SceneCB->GetCBV())) {
                return false;
            }
            if (face.SkyCB && !graph.DeclareRead("DDGICapture", face.SkyCB->GetCBV())) {
                return false;
            }
        }
        auto& resources = RHIDevice::Get().GetResources();
        for (const auto& draw : plan.Draws) {
            if (!draw.MaterialCBV || !draw.MaterialSet) {
                return false;
            }
            if (draw.IsSkinned) {
                if (!draw.SkinnedMesh || !draw.SkinnedMesh->IsValid() ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.SkinnedMesh->GetVertexHandle()), RHIAccess::VertexBuffer) ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.SkinnedMesh->GetIndexHandle()), RHIAccess::IndexBuffer)) {
                    return false;
                }
            } else {
                if (!draw.Mesh || !draw.Mesh->IsValid() ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.Mesh->GetVertexHandle()), RHIAccess::VertexBuffer) ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.Mesh->GetIndexHandle()), RHIAccess::IndexBuffer)) {
                    return false;
                }
            }
            if (!graph.DeclareRead("DDGICapture", draw.MaterialCBV) ||
                !graph.DeclareRead("DDGICapture", draw.MaterialSet)) {
                return false;
            }
        }

        if (!EnsureDescriptorSets(irradAtlas->GetUAV(), distAtlas->GetUAV())) {
            return false;
        }

        auto* textureSet = m_DescriptorRing.GetActiveSet(0);
        if (!textureSet) {
            return false;
        }

        // Only declare SRV descriptor set reads via DeclareRead; UAV storage sets use ShaderResourceStorage in Declare()
        if (plan.ResetSeed && !graph.DeclareRead("DDGISeed", textureSet)) {
            return false;
        }
        return graph.DeclareRead("DDGIUpdate", textureSet);
    }

    bool DDGIPass::RecordCapture(
        RHICommandBuffer& cmd,
        const DDGIPlan& plan,
        const DDGICaptureRecordInputs& inputs,
        PassRecorder& recorder,
        uint32_t& outDrawCount) {
        if (!plan.Active) {
            return true;
        }
        if (!inputs.CapturePipeline || !inputs.ForwardPipelineLayout || !inputs.ForwardDescriptorPool ||
            !m_CaptureColor.IsValid() || !m_CaptureDepth.IsValid()) {
            return false;
        }
        if (!recorder.BeginPass("DDGICapture")) {
            return false;
        }

        nri::AttachmentDesc colorAttach{};
        colorAttach.descriptor = m_CaptureColor.GetRTV();
        colorAttach.loadOp = nri::LoadOp::CLEAR;
        colorAttach.storeOp = nri::StoreOp::STORE;
        colorAttach.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f }; // Alpha 1.0 keeps sky/miss distinct from backface 0.0

        nri::AttachmentDesc depthAttach{};
        depthAttach.descriptor = m_CaptureDepth.GetDSV();
        depthAttach.loadOp = nri::LoadOp::CLEAR;
        depthAttach.storeOp = nri::StoreOp::STORE;
        depthAttach.clearValue.depthStencil.depth = 1.0f;

        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAttach;
        renderDesc.colorNum = 1;
        renderDesc.depth = depthAttach;
        recorder.BeginRendering(renderDesc);

        const float faceResF = static_cast<float>(DDGIContract::CaptureFaceResolution);
        const auto faceResI = static_cast<nri::Dim_t>(DDGIContract::CaptureFaceResolution);

        // Pass 1 across all probe face tiles: opaque geometry
        if (!plan.Draws.empty()) {
            cmd.SetPipeline(inputs.CapturePipeline);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, *inputs.ForwardPipelineLayout);
            cmd.SetRootDescriptor(1, inputs.LightCBV);
            cmd.SetRootDescriptor(3, inputs.CascadeShadowCBV);
            cmd.SetRootDescriptor(4, inputs.LocalShadowCBV);
            cmd.SetRootDescriptor(5, inputs.ReflectionProbeCBV);
            cmd.SetRootDescriptor(6, inputs.DisabledFogCBV);
            cmd.SetRootDescriptor(7, plan.CaptureConstantsCB->GetCBV());
            if (inputs.DefaultInstanceCBV) {
                cmd.SetRootDescriptor(8, inputs.DefaultInstanceCBV);
            }
            inputs.ForwardDescriptorPool->Bind(cmd.GetNative());
            if (!recorder.BindDescriptor(1, inputs.CaptureOcclusionSet, nri::BindPoint::GRAPHICS) ||
                !recorder.BindDescriptor(2, inputs.ForwardFogFallbackSet, nri::BindPoint::GRAPHICS) ||
                (inputs.ClusteredLightFallbackSet &&
                 !recorder.BindDescriptor(4, inputs.ClusteredLightFallbackSet, nri::BindPoint::GRAPHICS)) ||
                (inputs.VSMFallbackSet &&
                 !recorder.BindDescriptor(5, inputs.VSMFallbackSet, nri::BindPoint::GRAPHICS))) {
                recorder.EndRendering();
                return false;
            }
            if (inputs.SkinningPaletteSet &&
                !recorder.BindDescriptor(3, inputs.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }

            nri::Pipeline* boundPipeline = inputs.CapturePipeline;
            nri::Descriptor* boundInstanceCBV = inputs.DefaultInstanceCBV;
            uint32_t boundInstanceCBOffset = 0;
            nri::Descriptor* boundMaterialCBV = nullptr;
            nri::DescriptorSet* boundMaterialSet = nullptr;
            const RHIMeshView* boundMesh = nullptr;
            const RHISkinnedMeshView* boundSkinnedMesh = nullptr;
            for (const auto& face : plan.Faces) {
                cmd.SetViewport({ static_cast<float>(face.TileX) * faceResF,
                                  static_cast<float>(face.TileY) * faceResF,
                                  faceResF, faceResF, 0.0f, 1.0f });
                cmd.SetScissor({ static_cast<int16_t>(face.TileX * DDGIContract::CaptureFaceResolution),
                                 static_cast<int16_t>(face.TileY * DDGIContract::CaptureFaceResolution),
                                 faceResI, faceResI });
                cmd.SetRootDescriptor(0, face.SceneCB->GetCBV());

                for (const auto& draw : plan.Draws) {
                    nri::Pipeline* desiredPipeline = draw.IsSkinned ? inputs.SkinnedCapturePipeline : inputs.CapturePipeline;
                    if (!desiredPipeline) {
                        recorder.EndRendering();
                        return false;
                    }
                    if (boundPipeline != desiredPipeline) {
                        cmd.SetPipeline(desiredPipeline);
                        boundPipeline = desiredPipeline;
                    }
                    if (draw.MaterialCBV != boundMaterialCBV) {
                        cmd.SetRootDescriptor(2, draw.MaterialCBV);
                        boundMaterialCBV = draw.MaterialCBV;
                    }
                    if (draw.MaterialSet != boundMaterialSet) {
                        if (!recorder.BindDescriptor(0, draw.MaterialSet, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMaterialSet = draw.MaterialSet;
                    }
                    if (draw.IsSkinned) {
                        if (!inputs.SkinDrawConstantsCBV) {
                            recorder.EndRendering();
                            return false;
                        }
                        if (boundInstanceCBV != inputs.SkinDrawConstantsCBV || boundInstanceCBOffset != draw.SkinDrawCBOffset) {
                            cmd.SetRootDescriptor(8, inputs.SkinDrawConstantsCBV, draw.SkinDrawCBOffset);
                            boundInstanceCBV = inputs.SkinDrawConstantsCBV;
                            boundInstanceCBOffset = draw.SkinDrawCBOffset;
                        }
                        cmd.SetRootConstants(0, draw.PushConstants.data(), static_cast<uint32_t>(sizeof(draw.PushConstants)));
                        if (draw.SkinnedMesh != boundSkinnedMesh) {
                            draw.SkinnedMesh->Bind(cmd);
                            boundSkinnedMesh = draw.SkinnedMesh;
                            boundMesh = nullptr;
                        }
                        draw.SkinnedMesh->DrawSubmesh(cmd, draw.SubmeshIndex, 1u);
                        ++outDrawCount;
                    } else {
                        if (boundInstanceCBV != inputs.DefaultInstanceCBV || boundInstanceCBOffset != 0) {
                            if (inputs.DefaultInstanceCBV) {
                                cmd.SetRootDescriptor(8, inputs.DefaultInstanceCBV, 0);
                            }
                            boundInstanceCBV = inputs.DefaultInstanceCBV;
                            boundInstanceCBOffset = 0;
                        }
                        cmd.SetRootConstants(0, draw.PushConstants.data(), static_cast<uint32_t>(sizeof(draw.PushConstants)));
                        if (draw.Mesh != boundMesh) {
                            draw.Mesh->Bind(cmd);
                            boundMesh = draw.Mesh;
                            boundSkinnedMesh = nullptr;
                        }
                        draw.Mesh->DrawLOD(cmd, draw.LODIndex);
                        outDrawCount += static_cast<uint32_t>(draw.Mesh->GetSubmeshCount());
                    }
                }
            }
        }

        // Pass 2 across all probe face tiles: procedural/HDR skybox fill at depth == 1.0
        if (plan.HasSkyboxDraw && inputs.SkyboxPipeline && inputs.SkyboxPipelineLayout && inputs.SkyboxDescriptorSet) {
            cmd.SetPipeline(inputs.SkyboxPipeline);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, *inputs.SkyboxPipelineLayout);
            inputs.ForwardDescriptorPool->Bind(cmd.GetNative());
            if (!recorder.BindDescriptor(0, inputs.SkyboxDescriptorSet, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }

            for (const auto& face : plan.Faces) {
                if (!face.SkyCB) {
                    continue;
                }
                cmd.SetViewport({ static_cast<float>(face.TileX) * faceResF,
                                  static_cast<float>(face.TileY) * faceResF,
                                  faceResF, faceResF, 0.0f, 1.0f });
                cmd.SetScissor({ static_cast<int16_t>(face.TileX * DDGIContract::CaptureFaceResolution),
                                 static_cast<int16_t>(face.TileY * DDGIContract::CaptureFaceResolution),
                                 faceResI, faceResI });
                cmd.SetRootDescriptor(0, face.SkyCB->GetCBV());
                cmd.Draw(3, 1, 0, 0);
                ++outDrawCount;
            }
        }

        recorder.EndRendering();
        return cmd.IsRecording();
    }

    bool DDGIPass::RecordSeedAndUpdate(
        RHICommandBuffer& cmd,
        const DDGIPlan& plan,
        PassRecorder& recorder,
        uint32_t& outDispatchCount) {
        if (!plan.Active) {
            return true;
        }
        auto* poolPtr = m_DescriptorRing.GetActivePool();
        auto* textureSet = m_DescriptorRing.GetActiveSet(0);
        auto* storageSet = m_DescriptorRing.GetActiveSet(1);
        if (!IsInitialized() || !poolPtr || !textureSet || !storageSet) {
            return false;
        }
        auto& pool = *poolPtr;

        if (plan.ResetSeed) {
            if (!recorder.BeginPass("DDGISeed") ||
                !recorder.Uniform().UpdateData(&plan.Constants, sizeof(plan.Constants))) {
                return false;
            }
            cmd.SetPipeline(m_SeedPipeline);
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
            cmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool.Bind(cmd.GetNative());
            if (!recorder.BindDescriptor(0, textureSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1, storageSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            cmd.Dispatch((plan.AtlasExtent.DistanceWidth + 7u) / 8u,
                         (plan.AtlasExtent.DistanceHeight + 7u) / 8u, 1u);
            ++outDispatchCount;
        }

        if (!recorder.BeginPass("DDGIUpdate") ||
            !recorder.Uniform().UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
        cmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool.Bind(cmd.GetNative());
        if (!recorder.BindDescriptor(0, textureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, storageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }

        cmd.SetPipeline(m_IrradiancePipeline);
        cmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        cmd.SetPipeline(m_DistancePipeline);
        cmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        return cmd.IsRecording();
    }
}
