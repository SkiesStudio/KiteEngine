#include <Kite/RHISceneRenderer.hpp>
#include "RHISceneRendererPasses.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include <Kite/VirtualShadowMapManager.hpp>
#include "Passes/DDGIPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PhysicalAtmospherePass.hpp"
#include "Passes/VolumetricCloudPass.hpp"
#include "Passes/WaterCausticsPass.hpp"
#include "Passes/WaterReflectionPass.hpp"
#include "Passes/WaterRenderPass.hpp"
#include "Passes/WaterSimulationPass.hpp"
#include "Passes/UnderwaterPass.hpp"
#include "Passes/TerrainDeformationPass.hpp"
#include "Passes/TerrainHeightfieldPass.hpp"
#include "Passes/TerrainShadowPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PassShaderUtils.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/RayTracedShadowPass.hpp"
#include "Passes/RayTracedReflectionPass.hpp"
#include "Passes/RTDebugViewPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/RayTracingASManager.hpp>
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXParticleLightPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include <Kite/Log.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

namespace Kite {
    using namespace Kite::RHI;

    namespace {
        Passes::CaptureHostFrameRefs MakeCaptureHostRefs(
            nri::Format& colorFormat,
            nri::Format& depthFormat,
            uint8_t& msaaSamples,
            std::weak_ptr<RHIViewTargets>& activeViewTargets,
            RHITexture*& msaaColorTarget,
            RHITexture*& msaaDepthTarget,
            RHITexture*& intermediateHDRTarget,
            RHITexture*& intermediateFXAATarget,
            RHITexture*& opaqueSceneColor,
            RHITexture*& opaqueSceneDepth,
            RHITexture*& particleSceneDepth,
            RHITexture*& opaqueSceneNormal,
            RHITexture*& screenStorageTarget,
            const RHITexture*& lastStage1ReceiverNormal,
            const RHITexture*& lastStage1ReceiverMask,
            const RHITexture*& lastDecalDBufferBaseColor,
            const RHITexture*& lastDecalDBufferNormal,
            const RHITexture*& lastDecalDBufferRoughMetal,
            const RHITexture*& lastDecalCorrespondence,
            const RHITexture*& lastPrevDecalCorrespondence,
            RHIResourceLayout& lastDecalDBufferLayout,
            uint32_t& lastDecalDispatchWidth,
            uint32_t& lastDecalDispatchHeight,
            EffectiveViewRouteDecision& lastEffectiveViewRoute,
            LightingFrame& lastLightingFrame,
            ReflectionFrame& lastReflectionFrame,
            GIFrame& lastGIFrame,
            uint32_t& lastDrawCallCount,
            uint32_t& lastRenderedEntityCount,
            uint64_t& lastStreamedTransformBytes,
            bool& lastRenderSucceeded,
            RHICompletionToken& lastCompletion,
            const RHICompletionToken& lastProductViewCompletion,
            const bool& initialized) {
            Passes::CaptureHostFrameRefs refs;
            refs.CurrentColorFormat = &colorFormat;
            refs.CurrentDepthFormat = &depthFormat;
            refs.CurrentMSAASamples = &msaaSamples;
            refs.ActiveViewTargets = &activeViewTargets;
            refs.MSAAColorTarget = &msaaColorTarget;
            refs.MSAADepthTarget = &msaaDepthTarget;
            refs.IntermediateHDRTarget = &intermediateHDRTarget;
            refs.IntermediateFXAATarget = &intermediateFXAATarget;
            refs.OpaqueSceneColor = &opaqueSceneColor;
            refs.OpaqueSceneDepth = &opaqueSceneDepth;
            refs.ParticleSceneDepth = &particleSceneDepth;
            refs.OpaqueSceneNormal = &opaqueSceneNormal;
            refs.ScreenStorageTarget = &screenStorageTarget;
            refs.LastStage1ReceiverNormal = &lastStage1ReceiverNormal;
            refs.LastStage1ReceiverMask = &lastStage1ReceiverMask;
            refs.LastDecalDBufferBaseColor = &lastDecalDBufferBaseColor;
            refs.LastDecalDBufferNormal = &lastDecalDBufferNormal;
            refs.LastDecalDBufferRoughMetal = &lastDecalDBufferRoughMetal;
            refs.LastDecalCorrespondence = &lastDecalCorrespondence;
            refs.LastPrevDecalCorrespondence = &lastPrevDecalCorrespondence;
            refs.LastDecalDBufferLayout = &lastDecalDBufferLayout;
            refs.LastDecalDispatchWidth = &lastDecalDispatchWidth;
            refs.LastDecalDispatchHeight = &lastDecalDispatchHeight;
            refs.LastEffectiveViewRoute = &lastEffectiveViewRoute;
            refs.LastLightingFrame = &lastLightingFrame;
            refs.LastReflectionFrame = &lastReflectionFrame;
            refs.LastGIFrame = &lastGIFrame;
            refs.LastDrawCallCount = &lastDrawCallCount;
            refs.LastRenderedEntityCount = &lastRenderedEntityCount;
            refs.LastStreamedTransformBytes = &lastStreamedTransformBytes;
            refs.LastRenderSucceeded = &lastRenderSucceeded;
            refs.LastCompletion = &lastCompletion;
            refs.LastProductViewCompletion = &lastProductViewCompletion;
            refs.Initialized = &initialized;
            return refs;
        }
    } // namespace

    RHISceneRenderer::RHISceneRenderer()
        : m_EnvironmentCoordinator(std::make_unique<Passes::EnvironmentCoordinator>()),
          m_CaptureCoordinator(std::make_unique<Passes::CaptureCoordinator>()),
          m_ForwardOpaquePass(std::make_unique<Passes::ForwardOpaquePass>()),
          m_TransparentAndRefractionPass(std::make_unique<Passes::TransparentAndRefractionPass>()),
          m_SkyboxAndResolvePass(std::make_unique<Passes::SkyboxAndResolvePass>()),
          m_GTAOPass(std::make_unique<Passes::GTAOPass>()),
          m_HiZPass(std::make_unique<Passes::HiZGenerationPass>()),
          m_SSRPass(std::make_unique<Passes::ScreenSpaceReflectionPass>()),
          m_PlanarReflectionPass(std::make_unique<Passes::PlanarReflectionPass>()),
          m_ReflectionCapturePass(std::make_unique<Passes::ReflectionCapturePass>()),
          m_SubsurfaceScatteringPass(std::make_unique<Passes::SubsurfaceScatteringPass>()),
          m_FroxelFogPass(std::make_unique<Passes::FroxelFogPass>()),
          m_PhysicalAtmospherePass(std::make_unique<Passes::PhysicalAtmospherePass>()),
          m_VolumetricCloudPass(std::make_unique<Passes::VolumetricCloudPass>()),
          m_DDGIPass(std::make_unique<Passes::DDGIPass>()),
          m_PostProcessPass(std::make_unique<Passes::PostProcessPass>()),
          m_ShadowPass(std::make_unique<Passes::ShadowPass>()),
          m_DrawListBuilder(std::make_unique<Passes::SceneDrawListBuilder>()),
          m_GeometrySurfacePass(std::make_unique<Passes::GeometrySurfacePass>()),
          m_ClusterLightCullPass(std::make_unique<Passes::ClusterLightCullPass>()),
          m_ClusterLightCuller(std::make_unique<ClusterLightCuller>()),
          m_DecalBufferPass(std::make_unique<Passes::DecalBufferPass>()),
          m_VSMRenderPass(std::make_unique<Passes::VSMRenderPass>()),
          m_VSMClusterCull(std::make_unique<Passes::VSMClusterCull>()),
          m_VSMShadowRaster(std::make_unique<Passes::VSMShadowRaster>()),
          m_ComputeSkinningArena(std::make_unique<ComputeSkinningArena>()),
          m_RayTracingASManager(std::make_unique<RayTracingASManager>()),
          m_RayTracedShadowPass(std::make_unique<Passes::RayTracedShadowPass>()),
          m_RayTracedReflectionPass(std::make_unique<Passes::RayTracedReflectionPass>()),
          m_RTDebugViewPass(std::make_unique<Passes::RTDebugViewPass>()),
          m_VisibilityBufferScenePass(std::make_unique<Passes::VisibilityBufferScenePass>()) {
        m_EnvironmentCoordinator->SetCaptureCoordinator(m_CaptureCoordinator.get());
        m_ForwardOpaquePass->SetDependencies(
            m_ShadowPass.get(), m_DrawListBuilder.get(),
            m_SkyboxAndResolvePass.get(), m_EnvironmentCoordinator.get());
        m_CaptureCoordinator->BindHost(
            *this, nullptr, *m_EnvironmentCoordinator, *m_ForwardOpaquePass,
            *m_SkyboxAndResolvePass, *m_DrawListBuilder,
            m_ReflectionCapturePass.get(), m_PlanarReflectionPass.get(),
            &m_ReflectionService, &m_CustomProgramCache,
            MakeCaptureHostRefs(
                m_CurrentColorFormat, m_CurrentDepthFormat, m_CurrentMSAASamples,
                m_ActiveViewTargets, m_MSAAColorTarget, m_MSAADepthTarget,
                m_IntermediateHDRTarget, m_IntermediateFXAATarget,
                m_OpaqueSceneColor, m_OpaqueSceneDepth, m_ParticleSceneDepth,
                m_OpaqueSceneNormal, m_ScreenStorageTarget,
                m_LastStage1ReceiverNormal, m_LastStage1ReceiverMask,
                m_LastDecalDBufferBaseColor, m_LastDecalDBufferNormal,
                m_LastDecalDBufferRoughMetal, m_LastDecalCorrespondence,
                m_LastPrevDecalCorrespondence, m_LastDecalDBufferLayout,
                m_LastDecalDispatchWidth, m_LastDecalDispatchHeight,
                m_LastEffectiveViewRoute,
                m_LastLightingFrame, m_LastReflectionFrame, m_LastGIFrame,
                m_LastDrawCallCount, m_LastRenderedEntityCount, m_LastStreamedTransformBytes,
                m_LastRenderSucceeded, m_LastCompletion, m_LastProductViewCompletion, m_Initialized));
    }

    RHISceneRenderer::~RHISceneRenderer() {
        Shutdown();
    }

    ViewContext& RHISceneRenderer::ActiveViewContext() {
        if (m_CaptureCoordinator && m_CaptureCoordinator->GetPlanarSession().Active) return m_PlanarViewContext;
        return (m_CaptureCoordinator && m_CaptureCoordinator->GetCaptureSession().Active)
            ? m_CaptureViewContext : *m_ProductViewContext;
    }

    const ViewContext& RHISceneRenderer::ActiveViewContext() const {
        if (m_CaptureCoordinator && m_CaptureCoordinator->GetPlanarSession().Active) return m_PlanarViewContext;
        return (m_CaptureCoordinator && m_CaptureCoordinator->GetCaptureSession().Active)
            ? m_CaptureViewContext : *m_ProductViewContext;
    }

    bool RHISceneRenderer::Init(RHIDevice& device, bool enablePhysicsDebug) {
        if (m_Initialized) return true;
        if (!device.IsNativeReady()) {
            KITE_CORE_ERROR("RHISceneRenderer::Init failed: RHIDevice is not initialized!");
            return false;
        }

        m_Device = &device;

        auto reportProgress = [this](float fraction, std::string_view label) {
            if (m_InitProgressCallback) {
                m_InitProgressCallback(fraction, label);
            }
        };

        reportProgress(0.02f, "Initializing mesh registry & view contexts...");
        if (!RHIMeshRegistry::Get().Init()) {
            Shutdown();
            return false;
        }

        if (!m_ViewContext.Init() || !m_CaptureViewContext.Init(65536u, 1048576u, 6u) || !m_PlanarViewContext.Init()) {
            Shutdown();
            return false;
        }
        reportProgress(0.06f, "Loading shadow pass shaders...");
        if (!m_ShadowPass->Init(device)) {
            Shutdown();
            return false;
        }

        if (device.GetCapabilities().TimestampFrequencyHz && device.GetNRICore().CreateQueryPool) {
            nri::QueryPoolDesc timestampDesc{};
            timestampDesc.queryType = nri::QueryType::TIMESTAMP;
            timestampDesc.capacity = MaxGPUTimestampQueries;
            bool ready = true;
            for (size_t index = 0; index < m_GPUTimestampSlots.size(); ++index) {
                auto& slot = m_GPUTimestampSlots[index];
                RHIBufferDesc readbackDesc{};
                readbackDesc.Size = MaxGPUTimestampQueries * sizeof(uint64_t);
                readbackDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                readbackDesc.DebugName = "RendererGPUTimestampReadback" + std::to_string(index);
                if (ScopedRHIFault::Invoke("CreateRendererTimestampPool", [&] {
                        return device.GetNRICore().CreateQueryPool(*device.GetNRIDevice(), timestampDesc, slot.Pool);
                    }) != nri::Result::SUCCESS ||
                    !slot.Pool || !slot.Readback.Init(readbackDesc)) {
                    ready = false;
                    break;
                }
            }
            if (!ready) {
                for (auto& slot : m_GPUTimestampSlots) {
                    slot.Readback.Shutdown();
                    if (slot.Pool) device.GetNRICore().DestroyQueryPool(slot.Pool);
                    slot.Pool = nullptr;
                }
                KITE_CORE_WARN("RHISceneRenderer: GPU timing is unavailable; scene rendering continues without timestamp queries.");
            }
        }

        reportProgress(0.10f, "Loading Forward PBR shader permutations...");
        if (!m_EnvironmentCoordinator->Init() ||
            !m_ForwardOpaquePass->Init(device, *m_ShadowPass, *m_EnvironmentCoordinator) ||
            !m_SkyboxAndResolvePass->Init(device, m_ForwardOpaquePass->GetDescriptorPool()) ||
            !m_DrawListBuilder->Init(device)) {
            KITE_CORE_ERROR("RHISceneRenderer: Core scene pass initialization failed");
            Shutdown();
            return false;
        }
        reportProgress(0.48f, "Initializing cluster light culler...");
        if (!m_ClusterLightCuller || !m_ClusterLightCuller->Init() ||
            !m_ForwardOpaquePass->SetClusteredLightFallbackSRVs(
                m_ClusterLightCuller->GetDisabledHeaderSRV(),
                m_ClusterLightCuller->GetDisabledGridSRV(),
                m_ClusterLightCuller->GetDisabledIndicesSRV(),
                m_ClusterLightCuller->GetDisabledLightsSRV())) {
            KITE_CORE_ERROR("RHISceneRenderer: ClusterLightCuller init failed ({0})",
                            m_ClusterLightCuller ? m_ClusterLightCuller->GetDiagnostic() : std::string("null"));
            Shutdown();
            return false;
        }
        m_ForwardOpaquePass->SetDependencies(
            m_ShadowPass.get(), m_DrawListBuilder.get(),
            m_SkyboxAndResolvePass.get(), m_EnvironmentCoordinator.get());

        reportProgress(0.54f, "Initializing GTAO, SSR & Hi-Z passes...");
        if (!m_GTAOPass->Init(device) ||
            !m_SSRPass->Init(device) ||
            !m_PlanarReflectionPass->Init(device) ||
            !m_HiZPass->Init(device) ||
            !m_ReflectionCapturePass->Init(device)) {
            Shutdown();
            return false;
        }

        m_CaptureCoordinator->BindHost(
            *this, &device, *m_EnvironmentCoordinator, *m_ForwardOpaquePass,
            *m_SkyboxAndResolvePass, *m_DrawListBuilder,
            m_ReflectionCapturePass.get(), m_PlanarReflectionPass.get(),
            &m_ReflectionService, &m_CustomProgramCache,
            MakeCaptureHostRefs(
                m_CurrentColorFormat, m_CurrentDepthFormat, m_CurrentMSAASamples,
                m_ActiveViewTargets, m_MSAAColorTarget, m_MSAADepthTarget,
                m_IntermediateHDRTarget, m_IntermediateFXAATarget,
                m_OpaqueSceneColor, m_OpaqueSceneDepth, m_ParticleSceneDepth,
                m_OpaqueSceneNormal, m_ScreenStorageTarget,
                m_LastStage1ReceiverNormal, m_LastStage1ReceiverMask,
                m_LastDecalDBufferBaseColor, m_LastDecalDBufferNormal,
                m_LastDecalDBufferRoughMetal, m_LastDecalCorrespondence,
                m_LastPrevDecalCorrespondence, m_LastDecalDBufferLayout,
                m_LastDecalDispatchWidth, m_LastDecalDispatchHeight,
                m_LastEffectiveViewRoute,
                m_LastLightingFrame, m_LastReflectionFrame, m_LastGIFrame,
                m_LastDrawCallCount, m_LastRenderedEntityCount, m_LastStreamedTransformBytes,
                m_LastRenderSucceeded, m_LastCompletion, m_LastProductViewCompletion, m_Initialized));
        reportProgress(0.60f, "Initializing Post-Process & Volumetric Fog...");
        if (!m_CaptureCoordinator->Init(device)) {
            Shutdown();
            return false;
        }

        if (!m_PostProcessPass->Init(device)) {
            Shutdown();
            return false;
        }
        if (m_PhysicalAtmospherePass && !m_PhysicalAtmospherePass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Physical atmosphere GPU resources are unavailable");
        }
        if (m_VolumetricCloudPass && !m_VolumetricCloudPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Volumetric cloud GPU resources are unavailable");
        }
        m_WaterSimulationPass = std::make_unique<Passes::WaterSimulationPass>();
        if (!m_WaterSimulationPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: WaterSimulationPass GPU resources are unavailable");
        }
        m_WaterCausticsPass = std::make_unique<Passes::WaterCausticsPass>();
        if (!m_WaterCausticsPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: WaterCausticsPass GPU resources are unavailable");
        }
        m_WaterReflectionPass = std::make_unique<Passes::WaterReflectionPass>();
        if (!m_WaterReflectionPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: WaterReflectionPass GPU resources are unavailable");
        }
        m_WaterRenderPass = std::make_unique<Passes::WaterRenderPass>();
        if (!m_WaterRenderPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: WaterRenderPass GPU resources are unavailable");
        }
        m_UnderwaterPass = std::make_unique<Passes::UnderwaterPass>();
        if (!m_UnderwaterPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: UnderwaterPass GPU resources are unavailable");
        }
        m_TerrainDeformationPass = std::make_unique<Passes::TerrainDeformationPass>();
        if (!m_TerrainDeformationPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: TerrainDeformationPass GPU resources are unavailable");
        }
        m_TerrainHeightfieldPass = std::make_unique<Passes::TerrainHeightfieldPass>();
        if (!m_TerrainHeightfieldPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: TerrainHeightfieldPass GPU resources are unavailable");
        }
        m_TerrainShadowPass = std::make_unique<Passes::TerrainShadowPass>();
        if (!m_TerrainShadowPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: TerrainShadowPass GPU resources are unavailable");
        }
        if (!m_FroxelFogPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Froxel fog GPU resources are unavailable");
        }
        reportProgress(0.64f, "Initializing DDGI, SSS & Geometry passes...");
        if (!m_DDGIPass->Init(device) ||
            !m_SubsurfaceScatteringPass->Init(device) ||
            !m_GeometrySurfacePass->Init(device, m_ForwardOpaquePass->GetPipelineLayout(),
                                         m_ForwardOpaquePass->GetVertexShader(),
                                         m_ForwardOpaquePass->GetSkinnedVertexShader())) {
            Shutdown();
            return false;
        }
        reportProgress(0.66f, "Loading Visibility Buffer & Deferred Lighting shaders...");
        if (!m_VisibilityBufferScenePass || !m_VisibilityBufferScenePass->Init()) {
            KITE_CORE_WARN("RHISceneRenderer: VisibilityBuffer GPU resources are unavailable; using Forward fallback");
        }
        reportProgress(0.88f, "Initializing Decal & Virtual Shadow Maps...");
        if (m_DecalBufferPass && !m_DecalBufferPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: DecalBufferPass init failed ({0}); projected decals will fall back to base surface",
                           m_DecalBufferPass->GetDiagnostic());
        }
        if (m_VSMRenderPass && !m_VSMRenderPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: VSMRenderPass init failed ({0}); VSM will fall back to M23 shadows",
                           m_VSMRenderPass->GetDiagnostic());
        }
        if (m_VSMClusterCull && !m_VSMClusterCull->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: VSMClusterCull init failed ({0})", m_VSMClusterCull->GetDiagnostic());
        }
        if (m_VSMShadowRaster && !m_VSMShadowRaster->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: VSMShadowRaster init failed ({0})", m_VSMShadowRaster->GetDiagnostic());
        }
        {
            RHI::RHISkinningPalettePoolDesc skinPoolDesc{};
            skinPoolDesc.DebugName = "SceneRendererSkinningPool";
            if (!m_SkinningPalettePool.Init(skinPoolDesc)) {
                Shutdown();
                return false;
            }
            if (!m_MorphDeltaArena.Init(256u, "SceneRendererMorphDeltaArena")) {
                Shutdown();
                return false;
            }
        }
        if (m_ComputeSkinningArena && !m_ComputeSkinningArena->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: ComputeSkinningArena init failed ({0})",
                           m_ComputeSkinningArena->GetDiagnostic());
        }
        if (m_RayTracingASManager && device.HasRayTracingInterface() && device.GetCapabilities().SupportsRayQuery) {
            if (!m_RayTracingASManager->Init(device)) {
                KITE_CORE_WARN("RHISceneRenderer: RayTracingASManager init failed ({0})",
                               m_RayTracingASManager->GetDiagnostic());
            } else {
                if (m_RayTracedShadowPass && !m_RayTracedShadowPass->Init(device)) {
                    KITE_CORE_WARN("RHISceneRenderer: RayTracedShadowPass init failed");
                }
                if (m_RayTracedReflectionPass && !m_RayTracedReflectionPass->Init(device)) {
                    KITE_CORE_WARN("RHISceneRenderer: RayTracedReflectionPass init failed");
                }
            }
        }
        if (m_RTDebugViewPass && !m_RTDebugViewPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: RTDebugViewPass init failed");
        }

        reportProgress(0.92f, "Initializing GPU VFX simulation & translucent passes...");
        m_VFXSimulationPass = std::make_unique<Passes::VFXSimulationPass>();
        if (!m_VFXSimulationPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize VFXSimulationPass!");
            Shutdown();
            return false;
        }

        m_VFXViewPreparePass = std::make_unique<Passes::VFXViewPreparePass>();
        if (!m_VFXViewPreparePass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize VFXViewPreparePass!");
            Shutdown();
            return false;
        }

        m_VFXTranslucentPass = std::make_unique<Passes::VFXTranslucentPass>();
        if (!m_VFXTranslucentPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize Unified space7 VFXTranslucentPass!");
            Shutdown();
            return false;
        }

        m_VFXParticleLightPass = std::make_unique<Passes::VFXParticleLightPass>();
        if (!m_VFXParticleLightPass->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize VFXParticleLightPass!");
            Shutdown();
            return false;
        }

        reportProgress(0.96f, "Initializing GPU picker & geometry arena...");
        (void)enablePhysicsDebug;
        m_PhysicsDebugRenderer = std::make_unique<RHIPhysicsDebugRenderer>();
        if (!m_PhysicsDebugRenderer->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize RHI Debug Line Renderer!");
            Shutdown();
            return false;
        }

        m_ObjectPicker = std::make_unique<RHIObjectPicker>();
        if (!m_ObjectPicker->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize GPU Integer Object ID Picker!");
            Shutdown();
            return false;
        }

        m_GeometryArena = std::make_unique<UnifiedGeometryArena>();
        if (!m_GeometryArena->Init()) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize UnifiedGeometryArena!");
            Shutdown();
            return false;
        }
        m_DrawListBuilder->SetGeometryArena(m_GeometryArena.get());

        m_InstanceStream = std::make_unique<GPUInstanceStream>();
        if (!m_InstanceStream->Init()) {
            KITE_CORE_WARN("RHISceneRenderer: Failed to initialize GPUInstanceStream!");
            Shutdown();
            return false;
        }

        if (device.GetCapabilities().HasPlacedResourcePrimitives &&
            device.GetCapabilities().HasResourceAliasingFeature &&
            !device.GetCapabilities().SupportsTransientResourceAliasing &&
            device.CanSubmit()) {
            (void)RHITransientResources::ProbeAliasing();
        }

        RegisterBuiltInRenderFeatures(m_FeatureRegistry);
        m_Initialized = true;
        reportProgress(1.0f, "Render pipeline ready");
        KITE_CORE_INFO("RHISceneRenderer: Successfully initialized with PushConstant transform streaming, 16x Anisotropic Filtering, Descriptor Pools, Forward+ Multi-Light Buffer, Film-Grade Tone Mapping & Anti-Aliasing (FXAA/MSAA).");
        return true;
    }

    void RHISceneRenderer::Shutdown() {
        m_PassScheduler.Clear();
        m_FeatureRegistry.Clear();
        m_TransientScope.ClearPublished();
        m_TransientCache.Clear();
        m_TransientGenerationByView.fill(0);
        ResetVirtualGeometryStreaming();

        if (m_DrawListBuilder) {
            m_DrawListBuilder->SetGeometryArena(nullptr);
        }
        if (m_InstanceStream) {
            m_InstanceStream->Shutdown();
            m_InstanceStream.reset();
        }
        if (m_GeometryArena) {
            m_GeometryArena->Shutdown();
            m_GeometryArena.reset();
        }
        if (m_ObjectPicker) {
            m_ObjectPicker->Shutdown();
            m_ObjectPicker.reset();
        }
        if (m_PhysicsDebugRenderer) {
            m_PhysicsDebugRenderer->Shutdown();
            m_PhysicsDebugRenderer.reset();
        }
        if (m_VFXTranslucentPass) {
            m_VFXTranslucentPass->Shutdown();
            m_VFXTranslucentPass.reset();
        }
        if (m_VFXParticleLightPass) {
            m_VFXParticleLightPass->Shutdown();
            m_VFXParticleLightPass.reset();
        }
        if (m_VFXViewPreparePass) {
            m_VFXViewPreparePass->Shutdown();
            m_VFXViewPreparePass.reset();
        }
        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->Shutdown();
            m_VFXSimulationPass.reset();
        }

        if (m_TerrainShadowPass) {
            m_TerrainShadowPass->Shutdown();
            m_TerrainShadowPass.reset();
        }
        if (m_TerrainHeightfieldPass) {
            m_TerrainHeightfieldPass->Shutdown();
            m_TerrainHeightfieldPass.reset();
        }
        if (m_TerrainDeformationPass) {
            m_TerrainDeformationPass->Shutdown();
            m_TerrainDeformationPass.reset();
        }
        if (m_UnderwaterPass) {
            m_UnderwaterPass->Shutdown();
            m_UnderwaterPass.reset();
        }
        if (m_WaterRenderPass) {
            m_WaterRenderPass->Shutdown();
            m_WaterRenderPass.reset();
        }
        if (m_WaterReflectionPass) {
            m_WaterReflectionPass->Shutdown();
            m_WaterReflectionPass.reset();
        }
        if (m_WaterCausticsPass) {
            m_WaterCausticsPass->Shutdown();
            m_WaterCausticsPass.reset();
        }
        if (m_WaterSimulationPass) {
            m_WaterSimulationPass->Shutdown();
            m_WaterSimulationPass.reset();
        }

        if (m_PostProcessPass) m_PostProcessPass->Shutdown();
        m_IntermediateFXAATarget = nullptr;

        if (m_GTAOPass) m_GTAOPass->Shutdown();
        if (m_SSRPass) m_SSRPass->Shutdown();
        if (m_HiZPass) m_HiZPass->Shutdown();
        if (m_CaptureCoordinator) {
            m_CaptureCoordinator->Shutdown();
            m_CaptureCoordinator->BindDevice(nullptr);
        }
        if (m_PlanarReflectionPass) m_PlanarReflectionPass->Shutdown();
        if (m_ReflectionCapturePass) m_ReflectionCapturePass->Shutdown();
        if (m_FroxelFogPass) m_FroxelFogPass->Shutdown();
        if (m_PhysicalAtmospherePass) m_PhysicalAtmospherePass->Shutdown();
        if (m_VolumetricCloudPass) m_VolumetricCloudPass->Shutdown();
        if (m_DDGIPass) m_DDGIPass->Shutdown();
        if (m_GeometrySurfacePass) m_GeometrySurfacePass->Shutdown();
        if (m_SubsurfaceScatteringPass) m_SubsurfaceScatteringPass->Shutdown();
        if (m_TransparentAndRefractionPass) m_TransparentAndRefractionPass->ClearFrameInputs();
        if (m_SkyboxAndResolvePass) m_SkyboxAndResolvePass->Shutdown();
        if (m_ClusterLightCullPass) m_ClusterLightCullPass->SetFrameInputs({});
        if (m_ClusterLightCuller) m_ClusterLightCuller->Shutdown();
        if (m_DecalBufferPass) m_DecalBufferPass->Shutdown();
        m_VSMManagersByView.clear();
        if (m_VSMRenderPass) m_VSMRenderPass->Shutdown();
        if (m_VSMClusterCull) m_VSMClusterCull->Shutdown();
        if (m_VSMShadowRaster) m_VSMShadowRaster->Shutdown();
        if (m_VisibilityBufferScenePass) m_VisibilityBufferScenePass->Shutdown();
        m_LastEffectiveViewRoute = {};
        m_LastReceiverSurfaceStats = {};
        if (m_RTDebugViewPass) m_RTDebugViewPass->Shutdown();
        if (m_RayTracedReflectionPass) m_RayTracedReflectionPass->Shutdown();
        if (m_RayTracedShadowPass) m_RayTracedShadowPass->Shutdown();
        if (m_RayTracingASManager) m_RayTracingASManager->Shutdown();
        if (m_ComputeSkinningArena) m_ComputeSkinningArena->Shutdown();
        if (m_ForwardOpaquePass) m_ForwardOpaquePass->Shutdown();
        if (m_ShadowPass) m_ShadowPass->Shutdown();
        if (m_EnvironmentCoordinator) m_EnvironmentCoordinator->Shutdown();
        if (m_DrawListBuilder) m_DrawListBuilder->Shutdown();
        m_MorphDeltaArena.Shutdown();
        m_SkinningPalettePool.Shutdown();

        m_MSAAColorTarget = nullptr;
        m_MSAADepthTarget = nullptr;
        m_CurrentMSAASamples = 1;
        m_IntermediateHDRTarget = nullptr;
        m_ActiveViewTargets.reset();
        for (auto& implicit : m_ImplicitViews) implicit = {};
        m_KeyedImplicitViews.clear();
        m_SubRectScratches.clear();
        m_SubRectCopyFrame = RHIFrameContext{};

        m_CustomProgramCache.Clear();
        m_LastPresentedPickWorld.Clear();
        m_LastPresentedPickCamera = PerspectiveCamera{};
        m_LastPresentedPickWidth = 0;
        m_LastPresentedPickHeight = 0;
        m_LastPresentedOutputWidth = 0;
        m_LastPresentedOutputHeight = 0;
        m_LastPresentedRenderScale = 1.0f;
        m_LastPresentedPickDeviceEpoch = 0;
        m_HasLastPresentedPickWorld = false;
        m_LastLoggedSkinningRTEpoch = 0;
        m_LastLoggedSkinningRTRevision = UINT64_MAX;
        m_OpaqueSceneColor = nullptr;
        m_OpaqueSceneDepth = nullptr;
        m_ParticleSceneDepth = nullptr;
        m_OpaqueSceneNormal = nullptr;
        m_ScreenStorageTarget = nullptr;
        m_SubsurfaceTempTarget = nullptr;
        m_ExternalDepthTarget = nullptr;
        m_Stage1ReceiverNormalFallback.Shutdown();
        m_Stage1ReceiverMaskFallback.Shutdown();
        m_DecalDBufferBaseColorFallback.Shutdown();
        m_DecalDBufferNormalFallback.Shutdown();
        m_DecalDBufferRoughMetalFallback.Shutdown();
        m_DecalCorrespondenceFallback.Shutdown();
        m_LastStage1ReceiverNormal = nullptr;
        m_LastStage1ReceiverMask = nullptr;
        m_LastDecalDBufferBaseColor = nullptr;
        m_LastDecalDBufferNormal = nullptr;
        m_LastDecalDBufferRoughMetal = nullptr;
        m_LastDecalCorrespondence = nullptr;
        m_LastPrevDecalCorrespondence = nullptr;
        m_DecalViewHistories.clear();
        m_SubCaptureDecalHash.Shutdown();
        m_LastDecalDBufferLayout = RHIResourceLayout::ShaderResourceStorage;
        m_LastDecalDispatchWidth = 0u;
        m_LastDecalDispatchHeight = 0u;
        m_SimulateBindlessTierZeroForTest = false;
        m_ForceVSMHWIndexedFallbackForTest = false;
        m_LastOpaqueSceneNormal = nullptr;
        m_LastFullResCopyCount = 0;
        m_MaterialTextures.Clear();
        m_LightTextures.Shutdown();

        for (auto& slot : m_GPUTimestampSlots) {
            slot.Readback.Shutdown();
            if (slot.Pool && m_Device && m_Device->GetNRICore().DestroyQueryPool)
                m_Device->GetNRICore().DestroyQueryPool(slot.Pool);
            slot.Pool = nullptr;
            slot.Pending = false;
            slot.Completion = {};
            slot.Context = nullptr;
            slot.Passes.clear();
            slot.VRAMCommittedBytes = 0;
            slot.VRAMBudgetBytes = 0;
            slot.TransientAliasingRatio = 1.0f;
            slot.DeferredTileBinning = {};
            slot.QueryCount = 0;
        }
        m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        m_ActivePassEndQuery = UINT32_MAX;
        m_NextGPUTimestampSlot = 0;
        m_LastGPUTimingFrame = {};
        m_LastGPUTimestampMilliseconds = 0.0;

        m_PlanarViewContext.Shutdown();
        m_CaptureViewContext.Shutdown();
        m_ViewContext.Shutdown();
        for (auto& context : m_SecondaryViewContexts) context.Shutdown();
        for (auto& [key, ctx] : m_KeyedViewContexts) {
            if (ctx) ctx->Shutdown();
        }
        m_KeyedViewContexts.clear();
        m_ProductViewContext = &m_ViewContext;
        m_LastProductViewCompletion = {};
        m_LastCompletion = {};
        m_LastRenderSucceeded = false;
        m_LastDrawCallCount = 0;
        m_LastRenderedEntityCount = 0;
        m_LastStreamedTransformBytes = 0;
        m_LastDrawBatchStats = {};
        m_LastViewKey = 0ull;
        m_Device = nullptr;
        m_Initialized = false;
    }

    void RHISceneRenderer::RetireView(uint64_t viewKey) {
        std::erase_if(m_DecalViewHistories, [viewKey](const auto& kv) {
            return kv.first.ViewKey == viewKey;
        });
        m_VSMManagersByView.erase(viewKey);
        if (m_VisibilityBufferScenePass) {
            m_VisibilityBufferScenePass->RetireView(viewKey);
        }
        if (m_DrawListBuilder) {
            m_DrawListBuilder->SetGeometryArena(nullptr);
        }
        if (m_InstanceStream) {
            m_InstanceStream->RetireView(viewKey);
        }
        if (m_WaterReflectionPass) {
            m_WaterReflectionPass->RetireView(viewKey);
        }
        if (m_WaterSimulationPass) {
            m_WaterSimulationPass->RetireView(viewKey);
        }
        if (m_TerrainDeformationPass) {
            m_TerrainDeformationPass->RetireView(viewKey);
        }
        if (auto it = m_KeyedViewContexts.find(viewKey); it != m_KeyedViewContexts.end()) {
            if (it->second) {
                const uint64_t ctxPtrKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(it->second.get()));
                std::erase_if(m_DecalViewHistories, [ctxPtrKey](const auto& kv) {
                    return kv.first.ViewKey == ctxPtrKey;
                });
                m_VSMManagersByView.erase(ctxPtrKey);
                if (m_VisibilityBufferScenePass) {
                    m_VisibilityBufferScenePass->RetireView(ctxPtrKey);
                }
                if (m_DrawListBuilder) {
            m_DrawListBuilder->SetGeometryArena(nullptr);
        }
        if (m_InstanceStream) {
                    m_InstanceStream->RetireView(ctxPtrKey);
                }
                if (m_WaterReflectionPass) {
                    m_WaterReflectionPass->RetireView(ctxPtrKey);
                }
                if (m_WaterSimulationPass) {
                    m_WaterSimulationPass->RetireView(ctxPtrKey);
                }
                if (m_TerrainDeformationPass) {
                    m_TerrainDeformationPass->RetireView(ctxPtrKey);
                }
                it->second->Shutdown();
            }
            m_KeyedViewContexts.erase(it);
        }
    }

    size_t RHISceneRenderer::GetDecalViewHistoryCountForTest() const {
        return m_DecalViewHistories.size();
    }

    bool RHISceneRenderer::ReloadShaders(const std::vector<std::string>& modifiedShaders) {
        if (!m_Initialized || !m_Device || !m_Device->IsNativeReady()) {
            return false;
        }
        if (modifiedShaders.empty()) {
            return true;
        }

        m_Device->WaitIdle();
        RHI::RHIPipelineCache::Get().InvalidateByShaders(modifiedShaders);

        struct ReloadFlags {
            bool PhysicsDebug = false;
            bool Decal = false;
            bool VSM = false;
            bool ClusterLightCull = false;
            bool VisibilityBuffer = false;
            bool HiZ = false;
            bool GTAO = false;
            bool SSR = false;
            bool Planar = false;
            bool ReflectionCapture = false;
            bool FroxelFog = false;
            bool PhysicalAtmosphere = false;
            bool VolumetricClouds = false;
            bool Water = false;
            bool TerrainClipmap = false;
            bool DDGI = false;
            bool Subsurface = false;
            bool PostProcess = false;
            bool GeometrySurface = false;
            bool VFX = false;
            bool ObjectPicker = false;
            bool SkyboxAndResolve = false;
            bool Shadow = false;
            bool ForwardOpaque = false;
            bool CustomPrograms = false;
            bool Unknown = false;
        } flags;

        for (const auto& raw : modifiedShaders) {
            std::string name = std::filesystem::path(raw).filename().generic_string();
            for (char& ch : name) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            const auto contains = [&name](std::string_view token) {
                return name.find(token) != std::string::npos;
            };
            bool matched = false;
            auto matchIf = [&](bool cond, bool& flag) {
                if (cond) {
                    flag = true;
                    matched = true;
                }
            };
            matchIf(contains("physicswireframe"), flags.PhysicsDebug);
            matchIf(contains("decal"), flags.Decal);
            matchIf(contains("vsm"), flags.VSM);
            matchIf(contains("clusterlightcull"), flags.ClusterLightCull);
            matchIf(contains("visbuffer") || contains("gpucluster") || contains("clusterdag") || contains("gpufrustum") || contains("skinningcommon"), flags.VisibilityBuffer);
            matchIf(contains("hiz"), flags.HiZ);
            matchIf(contains("gtao"), flags.GTAO);
            matchIf(contains("ssr") || contains("screenspacereflection"), flags.SSR);
            matchIf(contains("planarreflection"), flags.Planar);
            matchIf(contains("octahedral") || contains("cubemap") || contains("reflectioncapture"), flags.ReflectionCapture);
            matchIf(contains("froxel") || contains("fog"), flags.FroxelFog);
            matchIf(contains("ddgi"), flags.DDGI);
            matchIf(contains("subsurface") || contains("sss"), flags.Subsurface);
            matchIf(contains("postprocess") || contains("taa") || contains("bloom") || contains("tonemap") || contains("fxaa"), flags.PostProcess);
            matchIf(contains("velocity") || contains("surfacenormal") || contains("reactivemask"), flags.GeometrySurface);
            matchIf(contains("vfx"), flags.VFX);
            matchIf(contains("pick") || contains("objectid"), flags.ObjectPicker);
            matchIf(contains("skybox"), flags.SkyboxAndResolve);
            matchIf(contains("physicalatmosphere") || contains("skybox"), flags.PhysicalAtmosphere);
            matchIf(contains("volumetriccloud") || contains("cloud"), flags.VolumetricClouds);
            matchIf(contains("water"), flags.Water);
            matchIf(contains("terrain"), flags.TerrainClipmap);
            matchIf(contains("shadow"), flags.Shadow);
            matchIf(contains("forwardpbr") || contains("materialsurface"), flags.ForwardOpaque);
            if (contains("materialsurface")) {
                flags.CustomPrograms = true;
            }
            if (!matched) {
                flags.Unknown = true;
            }
        }

        if (flags.Unknown) {
            return false;
        }
        if (flags.CustomPrograms) {
            m_CustomProgramCache.Clear();
        }
        if (flags.Shadow && m_ShadowPass) {
            m_ShadowPass->Shutdown();
            if (!m_ShadowPass->Init(*m_Device)) return false;
            flags.ForwardOpaque = true;
        }
        if (flags.ForwardOpaque && m_ForwardOpaquePass) {
            m_ForwardOpaquePass->Shutdown();
            if (!m_ForwardOpaquePass->Init(*m_Device, *m_ShadowPass, *m_EnvironmentCoordinator)) return false;
            if (m_ClusterLightCuller) {
                m_ForwardOpaquePass->SetClusteredLightFallbackSRVs(
                    m_ClusterLightCuller->GetDisabledHeaderSRV(),
                    m_ClusterLightCuller->GetDisabledGridSRV(),
                    m_ClusterLightCuller->GetDisabledIndicesSRV(),
                    m_ClusterLightCuller->GetDisabledLightsSRV());
            }
            m_ForwardOpaquePass->SetDependencies(
                m_ShadowPass.get(), m_DrawListBuilder.get(),
                m_SkyboxAndResolvePass.get(), m_EnvironmentCoordinator.get());
            flags.SkyboxAndResolve = true;
            flags.GeometrySurface = true;
            flags.ReflectionCapture = true;
        }
        if (flags.ClusterLightCull && m_ClusterLightCuller) {
            m_ClusterLightCuller->Shutdown();
            if (!m_ClusterLightCuller->Init()) return false;
            if (m_ForwardOpaquePass) {
                m_ForwardOpaquePass->SetClusteredLightFallbackSRVs(
                    m_ClusterLightCuller->GetDisabledHeaderSRV(),
                    m_ClusterLightCuller->GetDisabledGridSRV(),
                    m_ClusterLightCuller->GetDisabledIndicesSRV(),
                    m_ClusterLightCuller->GetDisabledLightsSRV());
            }
        }
        if (flags.SkyboxAndResolve && m_SkyboxAndResolvePass && m_ForwardOpaquePass) {
            m_SkyboxAndResolvePass->Shutdown();
            if (!m_SkyboxAndResolvePass->Init(*m_Device, m_ForwardOpaquePass->GetDescriptorPool())) return false;
        }
        if (flags.GeometrySurface && m_GeometrySurfacePass && m_ForwardOpaquePass) {
            m_GeometrySurfacePass->Shutdown();
            if (!m_GeometrySurfacePass->Init(*m_Device,
                                             m_ForwardOpaquePass->GetPipelineLayout(),
                                             m_ForwardOpaquePass->GetVertexShader(),
                                             m_ForwardOpaquePass->GetSkinnedVertexShader())) {
                return false;
            }
        }
        if (flags.Decal && m_DecalBufferPass) {
            m_DecalBufferPass->Shutdown();
            (void)m_DecalBufferPass->Init(*m_Device);
        }
        if (flags.VSM && m_VSMRenderPass) {
            (void)m_VSMRenderPass->ReloadShaders(*m_Device);
        }
        if (flags.VSM && m_VSMClusterCull) {
            (void)m_VSMClusterCull->ReloadShaders(*m_Device);
        }
        if (flags.VSM && m_VSMShadowRaster) {
            (void)m_VSMShadowRaster->ReloadShaders(*m_Device);
        }
        if (flags.VisibilityBuffer && m_ComputeSkinningArena) {
            (void)m_ComputeSkinningArena->ReloadShaders(*m_Device);
        }
        if (flags.VisibilityBuffer && m_VisibilityBufferScenePass) {
            m_VisibilityBufferScenePass->Shutdown();
            (void)m_VisibilityBufferScenePass->Init();
        }
        if (flags.HiZ && m_HiZPass) {
            m_HiZPass->Shutdown();
            if (!m_HiZPass->Init(*m_Device)) return false;
        }
        if (flags.GTAO && m_GTAOPass) {
            m_GTAOPass->Shutdown();
            if (!m_GTAOPass->Init(*m_Device)) return false;
        }
        if (flags.SSR) {
            if (m_SSRPass) {
                m_SSRPass->Shutdown();
                if (!m_SSRPass->Init(*m_Device)) return false;
            }
            if (m_RayTracedReflectionPass) {
                m_RayTracedReflectionPass->Shutdown();
                if (!m_RayTracedReflectionPass->Init(*m_Device)) return false;
            }
        }
        if (flags.Planar && m_PlanarReflectionPass) {
            m_PlanarReflectionPass->Shutdown();
            if (!m_PlanarReflectionPass->Init(*m_Device)) return false;
            flags.ReflectionCapture = true;
        }
        if (flags.ReflectionCapture) {
            if (m_ReflectionCapturePass) {
                m_ReflectionCapturePass->Shutdown();
                if (!m_ReflectionCapturePass->Init(*m_Device)) return false;
            }
            if (m_CaptureCoordinator) {
                m_CaptureCoordinator->Shutdown();
                if (!m_CaptureCoordinator->Init(*m_Device)) return false;
            }
        }
        if (flags.FroxelFog && m_FroxelFogPass) {
            m_FroxelFogPass->Shutdown();
            (void)m_FroxelFogPass->Init(*m_Device);
        }
        if (flags.PhysicalAtmosphere && m_PhysicalAtmospherePass) {
            (void)m_PhysicalAtmospherePass->ReloadShaders(*m_Device);
        }
        if (flags.VolumetricClouds && m_VolumetricCloudPass) {
            (void)m_VolumetricCloudPass->ReloadShaders(*m_Device);
        }
        if (flags.Water) {
            if (m_WaterSimulationPass) (void)m_WaterSimulationPass->ReloadShaders(*m_Device);
            if (m_WaterCausticsPass) (void)m_WaterCausticsPass->ReloadShaders(*m_Device);
            if (m_WaterReflectionPass) (void)m_WaterReflectionPass->ReloadShaders(*m_Device);
            if (m_WaterRenderPass) (void)m_WaterRenderPass->ReloadShaders(*m_Device);
            if (m_UnderwaterPass) (void)m_UnderwaterPass->ReloadShaders(*m_Device);
        }
        if (flags.TerrainClipmap) {
            if (m_TerrainDeformationPass) (void)m_TerrainDeformationPass->ReloadShaders(*m_Device);
            if (m_TerrainHeightfieldPass) (void)m_TerrainHeightfieldPass->ReloadShaders(*m_Device);
            if (m_TerrainShadowPass) (void)m_TerrainShadowPass->ReloadShaders(*m_Device);
        }
        if (flags.DDGI && m_DDGIPass) {
            m_DDGIPass->Shutdown();
            if (!m_DDGIPass->Init(*m_Device)) return false;
        }
        if (flags.Subsurface && m_SubsurfaceScatteringPass) {
            m_SubsurfaceScatteringPass->Shutdown();
            if (!m_SubsurfaceScatteringPass->Init(*m_Device)) return false;
        }
        if (flags.PostProcess && m_RTDebugViewPass) {
            m_RTDebugViewPass->Shutdown();
            if (!m_RTDebugViewPass->Init(*m_Device)) return false;
        }
        if (flags.PostProcess && m_PostProcessPass) {
            m_PostProcessPass->Shutdown();
            if (!m_PostProcessPass->Init(*m_Device)) return false;
        }
        if (flags.PhysicsDebug && m_PhysicsDebugRenderer) {
            m_PhysicsDebugRenderer->Shutdown();
            if (!m_PhysicsDebugRenderer->Init(*m_Device)) return false;
        }
        if (flags.ObjectPicker && m_ObjectPicker) {
            m_ObjectPicker->Shutdown();
            if (!m_ObjectPicker->Init(*m_Device)) return false;
        }
        if (flags.VFX) {
            if (m_VFXSimulationPass) {
                m_VFXSimulationPass->Shutdown();
                if (!m_VFXSimulationPass->Init(*m_Device)) return false;
            }
            if (m_VFXViewPreparePass) {
                m_VFXViewPreparePass->Shutdown();
                if (!m_VFXViewPreparePass->Init(*m_Device)) return false;
            }
            if (m_VFXTranslucentPass) {
                m_VFXTranslucentPass->Shutdown();
                if (!m_VFXTranslucentPass->Init(*m_Device)) return false;
            }
        }

        return true;
    }
}
