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
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PassShaderUtils.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include <Kite/ComputeSkinningArena.hpp>
#include "Passes/VFXSimulationPass.hpp"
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
        }
        if (m_ComputeSkinningArena && !m_ComputeSkinningArena->Init(device)) {
            KITE_CORE_WARN("RHISceneRenderer: ComputeSkinningArena init failed ({0})",
                           m_ComputeSkinningArena->GetDiagnostic());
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
        if (m_VFXViewPreparePass) {
            m_VFXViewPreparePass->Shutdown();
            m_VFXViewPreparePass.reset();
        }
        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->Shutdown();
            m_VFXSimulationPass.reset();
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
        if (m_ComputeSkinningArena) m_ComputeSkinningArena->Shutdown();
        if (m_ForwardOpaquePass) m_ForwardOpaquePass->Shutdown();
        if (m_ShadowPass) m_ShadowPass->Shutdown();
        if (m_EnvironmentCoordinator) m_EnvironmentCoordinator->Shutdown();
        if (m_DrawListBuilder) m_DrawListBuilder->Shutdown();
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
        if (flags.SSR && m_SSRPass) {
            m_SSRPass->Shutdown();
            if (!m_SSRPass->Init(*m_Device)) return false;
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
        if (flags.DDGI && m_DDGIPass) {
            m_DDGIPass->Shutdown();
            if (!m_DDGIPass->Init(*m_Device)) return false;
        }
        if (flags.Subsurface && m_SubsurfaceScatteringPass) {
            m_SubsurfaceScatteringPass->Shutdown();
            if (!m_SubsurfaceScatteringPass->Init(*m_Device)) return false;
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

    RHIPipelineLayout& RHISceneRenderer::GetPipelineLayout() {
        return m_ForwardOpaquePass->GetPipelineLayout();
    }

    nri::Pipeline* RHISceneRenderer::GetPipeline() const {
        return m_ForwardOpaquePass->GetPipeline();
    }

    nri::Pipeline* RHISceneRenderer::GetHDRPipeline() const {
        return m_ForwardOpaquePass->GetHDRPipeline();
    }

    const RHICascadedShadows& RHISceneRenderer::GetCascadedShadows() const {
        return m_ShadowPass->GetCascadedShadows();
    }

    RHICascadedShadows& RHISceneRenderer::GetCascadedShadows() {
        return m_ShadowPass->GetCascadedShadows();
    }

    RHILocalShadows& RHISceneRenderer::GetLocalShadows() {
        return m_ShadowPass->GetLocalShadows();
    }

    const RHIBuffer& RHISceneRenderer::GetReflectionProbeBuffer() const {
        return m_EnvironmentCoordinator->GetReflectionProbeBuffer();
    }

    const RHITexture& RHISceneRenderer::GetAreaLightLTC() const {
        return m_ForwardOpaquePass->GetAreaLightLTC();
    }

    uint32_t RHISceneRenderer::GetLastCameraGPUIndirectBatchCount() const {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetCameraIndirectBatchCount() : 0u;
    }

    uint32_t RHISceneRenderer::GetLastCameraGPUIndirectCandidateCount() const {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetCameraIndirectCandidateCount() : 0u;
    }

    bool RHISceneRenderer::WasLastVisibilityBinnedResolveUsed() const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->WasLastBinnedResolveUsed();
    }

    bool RHISceneRenderer::WasLastVisibilityTwoPhaseHiZUsed() const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->WasLastTwoPhaseHiZUsed();
    }

    uint32_t RHISceneRenderer::GetLastVisibilityDAGCandidateCount() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastDAGCandidateCount() : 0u;
    }

    bool RHISceneRenderer::ReadbackLastVisibilityBinnedTelemetry(VisBinTelemetry& outTelemetry) const {
        return m_VisibilityBufferScenePass && m_VisibilityBufferScenePass->GetPass().ReadbackBinnedTelemetry(outTelemetry);
    }

    bool RHISceneRenderer::ReadbackLastVisibilityWaveTelemetry(std::array<uint32_t, 4>& outCounters) const {
        outCounters = {};
        if (!m_VisibilityBufferScenePass) {
            return false;
        }
        uint32_t fastExec = 0u;
        uint32_t slowFallback = 0u;
        if (!m_VisibilityBufferScenePass->GetPass().ReadbackWaveTelemetry(fastExec, slowFallback)) {
            return false;
        }
        outCounters[0] = fastExec;
        outCounters[1] = slowFallback;
        return true;
    }

    bool RHISceneRenderer::WasLastPlanarCaptureSuccessful() const {
        return m_CaptureCoordinator->GetPlanarRenderSucceeded();
    }

    RHICompletionToken RHISceneRenderer::GetLastPlanarCaptureCompletion() const {
        return m_CaptureCoordinator->GetPlanarLastCompletion();
    }

    const PlanarReflectionCaptureResult& RHISceneRenderer::GetLastPlanarCaptureResult() const {
        return m_CaptureCoordinator->GetLastPlanarCaptureResult();
    }

    const std::unordered_map<uint32_t, std::string>& RHISceneRenderer::GetMaterialDiagnostics() const {
        return m_DrawListBuilder->GetMaterialDiagnostics();
    }

    void RHISceneRenderer::PublishMaterialFeedback(Scene& scene, const RenderWorld& world) const {
        if (m_DrawListBuilder) {
            m_DrawListBuilder->PublishMaterialFeedback(scene, world);
        }
    }

    RHISampler& RHISceneRenderer::GetSampler() {
        return m_ForwardOpaquePass->GetSampler();
    }

    RHIDescriptorPool& RHISceneRenderer::GetDescriptorPool() {
        return m_ForwardOpaquePass->GetDescriptorPool();
    }

    nri::DescriptorSet* RHISceneRenderer::GetDefaultDescriptorSet() const {
        return m_ForwardOpaquePass->GetDefaultDescriptorSet();
    }

    nri::DescriptorSet* RHISceneRenderer::GetForwardFogFallbackDescriptorSet() const {
        return m_ForwardOpaquePass->GetForwardFogFallbackDescriptorSet();
    }

    const RHIBuffer& RHISceneRenderer::GetDisabledFogConstantBuffer() const {
        return m_ForwardOpaquePass->GetDisabledFogConstantBuffer();
    }

    const RHIBuffer& RHISceneRenderer::GetDisabledDDGIConstantBuffer() const {
        return m_DDGIPass->GetDisabledConstantBuffer();
    }

    const RHIBuffer& RHISceneRenderer::GetDefaultInstanceBuffer() const {
        return m_ForwardOpaquePass->GetDefaultInstanceBuffer();
    }

    const RHITexture& RHISceneRenderer::GetDDGICaptureColor() const {
        return m_DDGIPass->GetCaptureColor();
    }

    const RHITexture& RHISceneRenderer::GetDDGICaptureDepth() const {
        return m_DDGIPass->GetCaptureDepth();
    }

    RHIMultiLightBuffer& RHISceneRenderer::GetLightBuffer() {
        return m_ForwardOpaquePass->GetLightBuffer();
    }

    const RHIMultiLightBuffer& RHISceneRenderer::GetLightBuffer() const {
        return m_ForwardOpaquePass->GetLightBuffer();
    }

    void RHISceneRenderer::SetRenderTargetFormat(RHITextureFormat colorFormat, RHITextureFormat depthFormat) {
        m_CurrentColorFormat = ToNRIFormat(colorFormat);
        m_CurrentDepthFormat = ToNRIFormat(depthFormat);
    }

    RHITextureFormat RHISceneRenderer::GetRenderTargetColorFormat() const {
        if (m_CurrentColorFormat == nri::Format::RGBA16_SFLOAT) return RHITextureFormat::RGBA16_FLOAT;
        if (m_CurrentColorFormat == nri::Format::BGRA8_UNORM) return RHITextureFormat::BGRA8_UNORM;
        return RHITextureFormat::RGBA8_UNORM;
    }

    RHITextureFormat RHISceneRenderer::GetRenderTargetDepthFormat() const {
        if (m_CurrentDepthFormat == nri::Format::D24_UNORM_S8_UINT) return RHITextureFormat::D24_UNORM_S8_UINT;
        return RHITextureFormat::D32_FLOAT;
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreatePipeline(
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount,
        SurfaceType surfaceType, CullMode cullMode,
        bool depthWrite, bool reflectionTerms,
        bool reverseWinding, bool sssTerms, bool skinned) {
        return m_ForwardOpaquePass->GetOrCreatePipeline(
            colorFormat, depthFormat, sampleCount, surfaceType, cullMode,
            depthWrite, reflectionTerms, reverseWinding, sssTerms, skinned);
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateSkyboxPipeline(
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount,
        bool reflectionTerms, bool sssTerms) {
        return m_SkyboxAndResolvePass->GetOrCreateSkyboxPipeline(
            colorFormat, depthFormat, sampleCount, reflectionTerms, sssTerms);
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateDDGICapturePipeline(bool skinned) {
        return m_ForwardOpaquePass ? m_ForwardOpaquePass->GetOrCreateDDGICapturePipeline(skinned) : nullptr;
    }

    void RHISceneRenderer::SetIBLMaps(const std::shared_ptr<RHITexture>& irradiance,
                                      const std::shared_ptr<RHITexture>& prefilter,
                                      const std::shared_ptr<RHITexture>& brdfLUT) {
        m_EnvironmentCoordinator->SetIBLMaps(irradiance, prefilter, brdfLUT);
        m_ForwardOpaquePass->InvalidateBoundIBL();
        if (m_ForwardOpaquePass->IsInitialized()) {
            auto& pool = m_ForwardOpaquePass->GetDescriptorPool();
            auto* defaultSet = m_ForwardOpaquePass->GetDefaultDescriptorSet();
            if (irradiance && prefilter && brdfLUT && defaultSet && pool.IsValid() && !pool.IsInUse()) {
                std::vector<nri::Descriptor*> descriptors = {
                    irradiance->GetSRV(),
                    prefilter->GetSRV(),
                    brdfLUT->GetSRV()
                };
                m_DrawListBuilder->UpdateAllMaterialTextures(pool, defaultSet, 0, 6, descriptors);
            }
        }
    }

    void RHISceneRenderer::SetUseIBL(bool useIBL) {
        m_EnvironmentCoordinator->SetUseIBL(useIBL);
    }

    bool RHISceneRenderer::IsIBLEnabled() const {
        return m_EnvironmentCoordinator->IsIBLEnabled();
    }

    RHIEnvironment& RHISceneRenderer::GetEnvironment() {
        return m_EnvironmentCoordinator->GetEnvironment();
    }

    const RHIEnvironment& RHISceneRenderer::GetEnvironment() const {
        return m_EnvironmentCoordinator->GetEnvironment();
    }

    std::shared_ptr<RHITexture> RHISceneRenderer::GetIrradianceMap() const {
        return m_EnvironmentCoordinator->GetIrradianceMap();
    }

    std::shared_ptr<RHITexture> RHISceneRenderer::GetPrefilterMap() const {
        return m_EnvironmentCoordinator->GetPrefilterMap();
    }

    std::shared_ptr<RHITexture> RHISceneRenderer::GetBRDFLUT() const {
        return m_EnvironmentCoordinator->GetBRDFLUT();
    }

    std::string RHISceneRenderer::ResolveDynamicProbeKey(const RenderReflectionProbe& probe) {
        return Passes::CaptureCoordinator::ResolveDynamicProbeKey(probe);
    }

    std::string RHISceneRenderer::ResolveDynamicProbeKey(uint64_t entityID, UUID stableUUID) {
        return Passes::CaptureCoordinator::ResolveDynamicProbeKey(entityID, stableUUID);
    }

    ReflectionCaptureDomainStamps RHISceneRenderer::ComputeDynamicCaptureDomainStamps(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings) const {
        return m_CaptureCoordinator->ComputeDynamicCaptureDomainStamps(world, probe, settings);
    }

    DynamicReflectionCaptureResult RHISceneRenderer::CaptureDynamicReflectionProbe(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings,
        const ReflectionCaptureContract::ReflectionCapturePolicy* policyOverride) {
        return m_CaptureCoordinator->CaptureDynamicReflectionProbe(world, probe, settings, policyOverride);
    }

    void RHISceneRenderer::RequestDynamicReflectionCapture(const std::string& probeKey) {
        m_CaptureCoordinator->RequestDynamicReflectionCapture(probeKey);
    }

    void RHISceneRenderer::RequestDynamicReflectionCapture(uint64_t entityID, UUID stableUUID) {
        m_CaptureCoordinator->RequestDynamicReflectionCapture(ResolveDynamicProbeKey(entityID, stableUUID));
    }

    void RHISceneRenderer::RequestDynamicReflectionCapture(const RenderReflectionProbe& probe) {
        m_CaptureCoordinator->RequestDynamicReflectionCapture(ResolveDynamicProbeKey(probe));
    }

    void RHISceneRenderer::InvalidateDynamicReflectionProbe(const std::string& probeKey, const std::string& reason) {
        m_CaptureCoordinator->InvalidateDynamicReflectionProbe(probeKey, reason);
    }

    void RHISceneRenderer::InvalidateDynamicReflectionProbe(uint64_t entityID, UUID stableUUID, const std::string& reason) {
        m_CaptureCoordinator->InvalidateDynamicReflectionProbe(ResolveDynamicProbeKey(entityID, stableUUID), reason);
    }

    void RHISceneRenderer::InvalidateDynamicReflectionProbe(const RenderReflectionProbe& probe, const std::string& reason) {
        m_CaptureCoordinator->InvalidateDynamicReflectionProbe(ResolveDynamicProbeKey(probe), reason);
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> RHISceneRenderer::GetDynamicReflectionProbe(
        const std::string& probeKey) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbe(probeKey);
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> RHISceneRenderer::GetDynamicReflectionProbe(
        uint64_t entityID, UUID stableUUID) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbe(ResolveDynamicProbeKey(entityID, stableUUID));
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> RHISceneRenderer::GetDynamicReflectionProbe(
        const RenderReflectionProbe& probe) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbe(ResolveDynamicProbeKey(probe));
    }

    std::optional<DynamicReflectionProbeStatus> RHISceneRenderer::GetDynamicReflectionProbeStatus(
        const std::string& probeKey) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbeStatus(probeKey);
    }

    std::optional<DynamicReflectionProbeStatus> RHISceneRenderer::GetDynamicReflectionProbeStatus(
        uint64_t entityID, UUID stableUUID) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbeStatus(ResolveDynamicProbeKey(entityID, stableUUID));
    }

    std::optional<DynamicReflectionProbeStatus> RHISceneRenderer::GetDynamicReflectionProbeStatus(
        const RenderReflectionProbe& probe) const {
        return m_CaptureCoordinator->GetDynamicReflectionProbeStatus(ResolveDynamicProbeKey(probe));
    }

    DynamicReflectionCaptureCacheStats RHISceneRenderer::GetDynamicReflectionCaptureCacheStats() const {
        return m_CaptureCoordinator->GetDynamicReflectionCaptureCacheStats();
    }

    OctahedralPrefilterStats RHISceneRenderer::GetOctahedralPrefilterStats() const {
        OctahedralPrefilterStats stats = m_CaptureCoordinator ? m_CaptureCoordinator->GetOctahedralPrefilterStats() : OctahedralPrefilterStats{};
        if (m_EnvironmentCoordinator) {
            const auto staticStats = m_EnvironmentCoordinator->GetActiveStaticOctahedralStats();
            stats.OctahedralProbeCount += staticStats.OctahedralProbeCount;
            stats.CubemapFallbackCount += staticStats.CubemapFallbackCount;
            stats.TotalOctahedralBytes += staticStats.TotalOctahedralBytes;
            stats.SavedVsCubemapBytes += staticStats.SavedVsCubemapBytes;
        }
        return stats;
    }

    std::string RHISceneRenderer::GetActiveProbeStorageSummary(ReflectionProbeStorageMode policyDefault) const {
        return m_EnvironmentCoordinator
            ? m_EnvironmentCoordinator->DescribeActiveProbeStorageSummary(policyDefault)
            : std::string(ReflectionProbeStorageModeToString(policyDefault));
    }

    void RHISceneRenderer::SetDynamicReflectionCaptureCacheBudget(uint64_t budgetBytes) {
        m_CaptureCoordinator->SetDynamicReflectionCaptureCacheBudget(budgetBytes);
    }

    void RHISceneRenderer::ClearDynamicCaptureBudgetOverride() {
        m_CaptureCoordinator->ClearDynamicCaptureBudgetOverride();
    }

    void RHISceneRenderer::ClearDynamicReflectionProbes() {
        m_CaptureCoordinator->ClearDynamicReflectionProbes();
    }

    const DynamicReflectionCaptureResult& RHISceneRenderer::GetLastDynamicCaptureResult() const {
        return m_CaptureCoordinator->GetLastDynamicCaptureResult();
    }

    PlanarReflectionCaptureResult RHISceneRenderer::CapturePlanarReflection(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHITexture* targetColor,
        RHITexture* targetDepth,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        return m_CaptureCoordinator->CapturePlanarReflection(
            world, mainCamera, reflector, targetColor, targetDepth, settings, policyOverride);
    }

    PlanarReflectionCaptureResult RHISceneRenderer::CapturePlanarReflectionToTargets(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHIViewTargets& viewTargets,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        return m_CaptureCoordinator->CapturePlanarReflectionToTargets(
            world, mainCamera, reflector, viewTargets, settings, policyOverride);
    }

    std::string RHISceneRenderer::ResolvePlanarReflectorKey(const RenderPlanarReflector& reflector) {
        return Passes::CaptureCoordinator::ResolvePlanarReflectorKey(reflector);
    }

    std::string RHISceneRenderer::ResolvePlanarReflectorKey(uint64_t entityID, UUID stableUUID) {
        return Passes::CaptureCoordinator::ResolvePlanarReflectorKey(entityID, stableUUID);
    }

    void RHISceneRenderer::RequestPlanarReflectionCapture(const std::string& reflectorKey) {
        m_CaptureCoordinator->RequestPlanarReflectionCapture(reflectorKey);
    }

    void RHISceneRenderer::RequestPlanarReflectionCapture(uint64_t entityID, UUID stableUUID) {
        m_CaptureCoordinator->RequestPlanarReflectionCapture(ResolvePlanarReflectorKey(entityID, stableUUID));
    }

    void RHISceneRenderer::RequestPlanarReflectionCapture(const RenderPlanarReflector& reflector) {
        m_CaptureCoordinator->RequestPlanarReflectionCapture(ResolvePlanarReflectorKey(reflector));
    }

    void RHISceneRenderer::InvalidatePlanarReflection(const std::string& reflectorKey, const std::string& reason) {
        m_CaptureCoordinator->InvalidatePlanarReflection(reflectorKey, reason);
    }

    void RHISceneRenderer::InvalidatePlanarReflection(uint64_t entityID, UUID stableUUID, const std::string& reason) {
        m_CaptureCoordinator->InvalidatePlanarReflection(ResolvePlanarReflectorKey(entityID, stableUUID), reason);
    }

    void RHISceneRenderer::InvalidatePlanarReflection(const RenderPlanarReflector& reflector, const std::string& reason) {
        m_CaptureCoordinator->InvalidatePlanarReflection(ResolvePlanarReflectorKey(reflector), reason);
    }

    std::optional<PlanarReflectionCaptureStatus> RHISceneRenderer::GetPlanarReflectionStatus(
        const std::string& reflectorKey) const {
        return m_CaptureCoordinator->GetPlanarReflectionStatus(reflectorKey);
    }

    std::optional<PlanarReflectionCaptureStatus> RHISceneRenderer::GetPlanarReflectionStatus(
        uint64_t entityID, UUID stableUUID) const {
        return m_CaptureCoordinator->GetPlanarReflectionStatus(ResolvePlanarReflectorKey(entityID, stableUUID));
    }

    std::optional<PlanarReflectionCaptureStatus> RHISceneRenderer::GetPlanarReflectionStatus(
        const RenderPlanarReflector& reflector) const {
        return m_CaptureCoordinator->GetPlanarReflectionStatus(ResolvePlanarReflectorKey(reflector));
    }

    PlanarReflectionCacheStats RHISceneRenderer::GetPlanarReflectionCacheStats() const {
        return m_CaptureCoordinator->GetPlanarReflectionCacheStats();
    }

    void RHISceneRenderer::ClearPlanarReflectionCaptures() {
        m_CaptureCoordinator->ClearPlanarReflectionCaptures();
    }

    PlanarReflectionDomainStamps RHISceneRenderer::ComputePlanarCaptureDomainStamps(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const SceneRenderSettings& settings) const {
        return m_CaptureCoordinator->ComputePlanarCaptureDomainStamps(
            world, mainCamera, reflector, targetWidth, targetHeight, settings);
    }

    bool RHISceneRenderer::InspectVFXGpuPoolCountersForTest(uint64_t poolKey, VFXGpuPoolCountersReadback& out) const {
        if (!m_VFXSimulationPass || !m_VFXSimulationPass->IsInitialized()) {
            out = {};
            return false;
        }
        return m_VFXSimulationPass->ReadbackPoolDiagnosticsForTest(poolKey, out);
    }

    bool RHISceneRenderer::InspectVFXRenderParticlesForTest(uint64_t poolKey, std::vector<VFXRenderParticle>& outParticles) const {
        if (!m_VFXSimulationPass || !m_VFXSimulationPass->IsInitialized()) {
            outParticles.clear();
            return false;
        }
        return m_VFXSimulationPass->ReadbackRenderParticlesForTest(poolKey, outParticles);
    }

    uint32_t RHISceneRenderer::GetLastVFXSimulationBarrierCount() const {
        return (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized())
            ? m_VFXSimulationPass->GetLastFrameBarrierCount()
            : 0u;
    }

    uint32_t RHISceneRenderer::GetLastVFXSimulationDispatchCount() const {
        return (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized())
            ? m_VFXSimulationPass->GetLastFrameDispatchCount()
            : 0u;
    }

    bool RHISceneRenderer::InspectVFXViewSortForTest(uint64_t viewKey,
                                                   uint64_t poolKey,
                                                   VFXGpuViewSortReadback& out) const {
        if (!m_VFXViewPreparePass || !m_VFXViewPreparePass->IsInitialized()) {
            out = {};
            return false;
        }
        return m_VFXViewPreparePass->ReadbackViewSortDiagnosticsForTest(viewKey, poolKey, out);
    }

    void RHISceneRenderer::SetSkyboxParameters(const SkyboxComponent& skybox) {
        m_SkyboxAndResolvePass->SetSkyboxParameters(skybox);
    }

    const SkyboxComponent& RHISceneRenderer::GetSkyboxParameters() const {
        return m_SkyboxAndResolvePass->GetSkyboxParameters();
    }

    SkyboxComponent& RHISceneRenderer::GetSkyboxParameters() {
        return m_SkyboxAndResolvePass->GetSkyboxParameters();
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastVisBufferTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastVisBufferTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastReceiverNormalTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastReceiverNormalTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastReceiverMaterialTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastReceiverMaterialTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastReceiverMotionValidityTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastReceiverMotionValidityTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastCorrespondenceTexture() const {
        return m_VisibilityBufferScenePass ? m_VisibilityBufferScenePass->GetLastCorrespondenceTexture() : nullptr;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastStage1ReceiverNormalTexture() const {
        return m_LastStage1ReceiverNormal;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastStage1ReceiverLayerMaskTexture() const {
        return m_LastStage1ReceiverMask;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalDBufferBaseColorTexture() const {
        return m_LastDecalDBufferBaseColor;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalDBufferNormalTexture() const {
        return m_LastDecalDBufferNormal;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalDBufferRoughMetalTexture() const {
        return m_LastDecalDBufferRoughMetal;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastDecalCorrespondenceTexture() const {
        return m_LastDecalCorrespondence;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastPrevDecalCorrespondenceTexture() const {
        return m_LastPrevDecalCorrespondence;
    }

    uint32_t RHISceneRenderer::GetDecalCachedMaterialGenerationForTest(const std::string& materialPath) const {
        return m_DecalBufferPass ? m_DecalBufferPass->GetCachedMaterialGeneration(materialPath) : 0u;
    }

    size_t RHISceneRenderer::GetDecalPendingRetiredLeaseCountForTest() const {
        return m_DecalBufferPass ? m_DecalBufferPass->GetPendingRetiredLeaseCount() : 0u;
    }

    RHI::RHIResourceLayout RHISceneRenderer::GetLastDecalDBufferResourceLayout() const {
        return m_LastDecalDBufferLayout;
    }

    DecalOverflowTelemetry RHISceneRenderer::GetLastDecalOverflowTelemetry() const {
        return m_DecalBufferPass ? m_DecalBufferPass->GetLatestTelemetry() : DecalOverflowTelemetry{};
    }

    VSMRenderTelemetry RHISceneRenderer::GetVSMTelemetryForView(uint64_t viewKey) const {
        if (const auto it = m_VSMManagersByView.find(viewKey); it != m_VSMManagersByView.end() && it->second) {
            const_cast<VirtualShadowMapManager*>(it->second.get())->PollCompletedReadbacks();
            return it->second->GetTelemetry();
        }
        return {};
    }

    VSMCullTelemetry RHISceneRenderer::GetVSMCullTelemetry() const {
        if (m_VSMClusterCull) {
            m_VSMClusterCull->PollCompletedTelemetry();
            return m_VSMClusterCull->GetLastTelemetry();
        }
        return {};
    }

    bool RHISceneRenderer::ReadbackLastVSMCullTelemetryForTest(VSMCullTelemetry& outTelemetry) const {
        return m_VSMClusterCull && m_VSMClusterCull->ReadbackLastTelemetryNowForTest(outTelemetry);
    }

    VirtualShadowMapManager* RHISceneRenderer::GetVSMManagerForTest(uint64_t viewKey) {
        if (const auto it = m_VSMManagersByView.find(viewKey); it != m_VSMManagersByView.end()) {
            return it->second.get();
        }
        return nullptr;
    }

    size_t RHISceneRenderer::GetVSMViewManagerCountForTest() const {
        return m_VSMManagersByView.size();
    }

    bool RHISceneRenderer::ReadbackLastDecalTileCullForTest(std::vector<uint32_t>& outTileCounts,
                                                          std::vector<uint32_t>& outTileIndices,
                                                          DecalOverflowTelemetry& outTelemetry,
                                                          uint32_t* outTileCountX,
                                                          uint32_t* outTileCountY) const {
        outTileCounts.clear();
        outTileIndices.clear();
        outTelemetry = {};
        if (!m_DecalBufferPass || m_LastDecalDispatchWidth == 0u || m_LastDecalDispatchHeight == 0u) {
            return false;
        }
        if (outTileCountX) {
            *outTileCountX = std::max(1u, (m_LastDecalDispatchWidth + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        }
        if (outTileCountY) {
            *outTileCountY = std::max(1u, (m_LastDecalDispatchHeight + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        }
        return m_DecalBufferPass->ReadbackLastDispatchForTest(
            m_LastDecalDispatchWidth, m_LastDecalDispatchHeight, outTileCounts, outTileIndices, outTelemetry);
    }

    uint32_t RHISceneRenderer::GetPhysicsDebugLineCount() const {
        static_assert(MaxGPUTimestampQueries == 512,
                      "M24-C3.2: MaxGPUTimestampQueries must be 512 (255 pass pairs per frame slot)");
        return m_PhysicsDebugRenderer
            ? (std::max(m_PhysicsDebugRenderer->GetPreparedVertexCount(), m_PhysicsDebugRenderer->GetFlushedVertexCount()) / 2u)
            : 0u;
    }

    const RHI::RHITexture* RHISceneRenderer::GetLastOpaqueSceneNormalTexture() const {
        return m_LastOpaqueSceneNormal;
    }

    nri::Pipeline* RHISceneRenderer::GetSkyboxPipeline() const {
        return m_SkyboxAndResolvePass->GetSkyboxPipeline();
    }

    nri::Pipeline* RHISceneRenderer::GetHDRSkyboxPipeline() const {
        return m_SkyboxAndResolvePass->GetHDRSkyboxPipeline();
    }

    RHIPipelineLayout& RHISceneRenderer::GetSkyboxPipelineLayout() {
        return m_SkyboxAndResolvePass->GetSkyboxPipelineLayout();
    }

    RHIBuffer& RHISceneRenderer::GetSkyboxConstantBuffer() {
        return m_SkyboxAndResolvePass->GetSkyboxConstantBuffer();
    }

    void RHISceneRenderer::ConsumeReadyGPUTimestamps() {
        if (!m_Device) return;
        m_Device->PollCompletedSubmissions();
        GPUTimingFrame newest;
        bool hasNewResult = false;
        for (auto& slot : m_GPUTimestampSlots) {
            if (!slot.Pending || m_Device->GetResources().IsInUse(slot.Readback.AcquireLease())) continue;
            GPUTimingFrame result;
            result.ProfilerFrameIndex = slot.ProfilerFrameIndex;
            result.Completion = slot.Completion;
            result.Passes.reserve(slot.Passes.size());
            const auto frequency = m_Device->GetCapabilities().TimestampFrequencyHz;
            auto* values = slot.Readback.IsValid() && frequency
                ? static_cast<const uint64_t*>(slot.Readback.Map()) : nullptr;
            const auto duration = [frequency](uint64_t start, uint64_t end) {
                return frequency && end > start
                    ? static_cast<double>(end - start) * 1000.0 / static_cast<double>(frequency) : 0.0;
            };
            if (values && slot.QueryCount >= 2) {
                result.Milliseconds = duration(values[0], values[1]);
                result.Validity = result.Milliseconds > 0.0 ? DiagnosticValidity::Valid : DiagnosticValidity::Unknown;
                for (const auto& meta : slot.Passes) {
                    if (!meta.HasQuery) {
                        result.Passes.push_back({meta.Name, 0.0, DiagnosticValidity::Unavailable});
                        continue;
                    }
                    const bool measured = result.Validity == DiagnosticValidity::Valid &&
                        meta.EndQuery < slot.QueryCount &&
                        values[meta.StartQuery] >= values[0] &&
                        values[meta.EndQuery] <= values[1] &&
                        values[meta.EndQuery] >= values[meta.StartQuery];
                    result.Passes.push_back({meta.Name,
                        measured ? duration(values[meta.StartQuery], values[meta.EndQuery]) : 0.0,
                        measured ? DiagnosticValidity::Valid : DiagnosticValidity::Unknown});
                }
                slot.Readback.Unmap();
            } else {
                result.Validity = DiagnosticValidity::Invalid;
                for (const auto& meta : slot.Passes) {
                    result.Passes.push_back({meta.Name, 0.0, DiagnosticValidity::Invalid});
                }
            }
            if (slot.Context) {
                slot.Context->Diagnostics().SetFrameGPUTime(result.Milliseconds, result.Validity, slot.ProfilerFrameIndex);
            }
#if KITE_ENABLE_PROFILER
            if (ProfilerSession::IsEnabledFast() && slot.ProfilerFrameIndex != 0) {
                ProfilerGPUTimingFrame profFrame{};
                profFrame.FrameIndex = slot.ProfilerFrameIndex;
                profFrame.TotalGPUTimeMs = result.Milliseconds;
                profFrame.Valid = (result.Validity == DiagnosticValidity::Valid);
                profFrame.VRAMCommittedBytes = slot.VRAMCommittedBytes;
                profFrame.VRAMBudgetBytes = slot.VRAMBudgetBytes;
                profFrame.TransientAliasingRatio = slot.TransientAliasingRatio;
                profFrame.Passes.reserve(slot.Passes.size());
                for (size_t index = 0; index < slot.Passes.size(); ++index) {
                    const auto& meta = slot.Passes[index];
                    const auto& timing = result.Passes[index];
                    ProfilerGPUTimingPass profPass{};
                    profPass.Name = meta.Name;
                    profPass.Group = meta.Group;
                    profPass.CPUTimeMs = meta.CPUTimeMs;
                    profPass.GPUTimeMs = timing.Milliseconds;
                    profPass.DrawCalls = meta.DrawCalls;
                    profPass.IndirectDrawCalls = meta.IndirectDrawCalls;
                    profPass.Dispatches = meta.Dispatches;
                    profPass.TrianglesSubmitted = meta.TrianglesSubmitted;
                    profPass.GPUValid = (timing.Validity == DiagnosticValidity::Valid);
                    profFrame.Passes.push_back(std::move(profPass));
                }
                ProfilerSession::Get().AttachGPUTimingFrame(profFrame);
            }
#endif
            if (!hasNewResult || result.Completion.Value > newest.Completion.Value) {
                newest = std::move(result);
                hasNewResult = true;
            }
            slot.Pending = false;
            slot.ProfilerFrameIndex = 0;
            slot.Completion = {};
            slot.Context = nullptr;
            slot.QueryCount = 0;
            slot.Passes.clear();
            slot.VRAMCommittedBytes = 0;
            slot.VRAMBudgetBytes = 0;
            slot.TransientAliasingRatio = 1.0f;
        }
        if (hasNewResult) {
            m_LastGPUTimestampMilliseconds = newest.Validity == DiagnosticValidity::Valid ? newest.Milliseconds : 0.0;
            m_LastGPUTimingFrame = std::move(newest);
        }
    }

    void RHISceneRenderer::BeginGPUTimestampFrame(uint64_t profilerFrameIndex) {
        m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
        m_ActivePassEndQuery = UINT32_MAX;
        for (size_t attempt = 0; attempt < m_GPUTimestampSlots.size(); ++attempt) {
            const auto index = (m_NextGPUTimestampSlot + attempt) % m_GPUTimestampSlots.size();
            auto& slot = m_GPUTimestampSlots[index];
            if (slot.Pending || !slot.Pool || !slot.Readback.IsValid()) continue;
            slot.ProfilerFrameIndex = profilerFrameIndex;
            slot.Passes.clear();
            slot.VRAMCommittedBytes = 0;
            slot.VRAMBudgetBytes = 0;
            slot.TransientAliasingRatio = 1.0f;
            slot.QueryCount = 2;
            m_Device->GetNRICore().ResetQueries(*slot.Pool, 0, MaxGPUTimestampQueries);
            m_Device->GetNRICore().CmdEndQuery(*Commands().GetNative(), *slot.Pool, 0);
            m_ActiveGPUTimestampSlot = index;
            m_NextGPUTimestampSlot = (index + 1) % m_GPUTimestampSlots.size();
            return;
        }
        ActiveViewContext().Diagnostics().SetFrameGPUTime(0.0, DiagnosticValidity::Unknown);
    }

    void RHISceneRenderer::EndGPUTimestampPass(double cpuMs,
                                               uint32_t drawCalls,
                                               uint32_t indirectDrawCalls,
                                               uint32_t dispatches,
                                               uint64_t trianglesSubmitted,
                                               uint64_t primitivesSubmitted) {
        if (m_ActiveGPUTimestampSlot == static_cast<size_t>(-1)) {
            m_ActivePassEndQuery = UINT32_MAX;
            return;
        }
        auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
        if (!slot.Passes.empty()) {
            auto& activeMeta = slot.Passes.back();
            activeMeta.CPUTimeMs = cpuMs;
            activeMeta.DrawCalls = drawCalls;
            activeMeta.IndirectDrawCalls = indirectDrawCalls;
            activeMeta.Dispatches = dispatches;
            activeMeta.TrianglesSubmitted = trianglesSubmitted;
            activeMeta.PrimitivesSubmitted = primitivesSubmitted;
        }
        if (m_ActivePassEndQuery != UINT32_MAX) {
            m_Device->GetNRICore().CmdEndQuery(*Commands().GetNative(), *slot.Pool, m_ActivePassEndQuery);
            m_ActivePassEndQuery = UINT32_MAX;
        }
    }

    void RHISceneRenderer::BeginGPUTimestampPass(std::string_view name) {
        if (m_ActiveGPUTimestampSlot == static_cast<size_t>(-1)) return;
        auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
        GPUTimestampPassMeta meta{};
        meta.Name = std::string(name);
        meta.Group = ClassifyRenderPassGroup(name);
        if (slot.QueryCount + 2 <= MaxGPUTimestampQueries) {
            meta.HasQuery = true;
            meta.StartQuery = slot.QueryCount;
            meta.EndQuery = slot.QueryCount + 1;
            slot.QueryCount += 2;
            m_Device->GetNRICore().CmdEndQuery(*Commands().GetNative(), *slot.Pool, meta.StartQuery);
            m_ActivePassEndQuery = meta.EndQuery;
        } else {
            meta.HasQuery = false;
            m_ActivePassEndQuery = UINT32_MAX;
        }
        slot.Passes.push_back(std::move(meta));
    }

    void RHISceneRenderer::RenderScene(const std::shared_ptr<Scene>& scene,
                                       const PerspectiveCamera& camera,
                                       RHITexture* colorTarget,
                                       RHITexture* depthTarget,
                                       const SceneRenderSettings& settings,
                                       PhysicsScene* physicsScene,
                                       std::shared_ptr<RHIViewTargets> viewTargets) {
        m_LastRenderSucceeded = false;
        m_LastCompletion = {};
        if (!colorTarget || !colorTarget->IsValid()) return;

        m_CurrentColorFormat = ToNRIFormat(colorTarget->GetFormat());
        if (depthTarget && depthTarget->IsValid()) {
            m_CurrentDepthFormat = ToNRIFormat(depthTarget->GetFormat());
        }

        struct RestoreExternalDepth {
            RHITexture*& Target;
            RHITexture* Previous;
            ~RestoreExternalDepth() { Target = Previous; }
        } restoreDepth{m_ExternalDepthTarget, m_ExternalDepthTarget};
        m_ExternalDepthTarget = (depthTarget && depthTarget->IsValid()) ? depthTarget : nullptr;

        RenderScene(scene, camera,
                    colorTarget->GetNative(),
                    colorTarget->GetRTV(),
                    depthTarget ? depthTarget->GetNative() : nullptr,
                    depthTarget ? depthTarget->GetDSV() : nullptr,
                    colorTarget->GetWidth(), colorTarget->GetHeight(),
                    settings, physicsScene, std::move(viewTargets));
    }

    void RHISceneRenderer::RenderScene(const std::shared_ptr<Scene>& scene,
                                       const PerspectiveCamera& camera,
                                       nri::Texture* colorTarget,
                                       nri::Descriptor* colorRTV,
                                       nri::Texture* depthTarget,
                                       nri::Descriptor* depthDSV,
                                       uint32_t width, uint32_t height,
                                       const SceneRenderSettings& settings,
                                       PhysicsScene* physicsScene,
                                       std::shared_ptr<RHIViewTargets> viewTargets) {
        ConsumeReadyGPUTimestamps();
        m_LastRenderSucceeded = false;
        m_LastCompletion = {};
        if (!scene) return;
        SceneExtractionOptions options;
        options.CameraOverride = &camera;
        auto world = ExtractRenderWorld(*scene, options);
        if (!ResolveRenderWorldResources(world)) return;
        RenderWorldView(world, camera, colorTarget, colorRTV, depthTarget, depthDSV,
                        width, height, settings, physicsScene, std::move(viewTargets));
        if (m_LastRenderSucceeded) {
            PublishMaterialFeedback(*scene, world);
            for (const auto& gpuStep : world.VFX.GpuEmitters) {
                if (gpuStep.SimulateStep) {
                    scene->GetVFXSystem().AcknowledgeGpuSimulatedTick(
                        gpuStep.PersistentPoolKey, gpuStep.LogicalTickID);
                }
            }
            if (m_VFXSimulationPass) {
                scene->GetVFXSystem().PublishGpuTelemetry(
                    m_VFXSimulationPass->GetLatestAsyncTelemetry(), 0.0, 0.0, 0.0);
            }
        }
    }

    void RHISceneRenderer::RenderWorldView(const RenderWorld& world,
                                           const PerspectiveCamera& camera,
                                           RHITexture* colorTarget,
                                           RHITexture* depthTarget,
                                           const SceneRenderSettings& settings,
                                           PhysicsScene* physicsScene,
                                           std::shared_ptr<RHIViewTargets> viewTargets,
                                           bool cameraCut,
                                           RenderViewKind viewKind,
                                           float deltaTime,
                                           const RenderViewOverrides* overrides) {
        ConsumeReadyGPUTimestamps();
        m_LastRenderSucceeded = false;
        m_LastCompletion = {};
        if (!colorTarget || !colorTarget->IsValid()) return;

        m_CurrentColorFormat = ToNRIFormat(colorTarget->GetFormat());
        m_CurrentDepthFormat = depthTarget ? ToNRIFormat(depthTarget->GetFormat()) : nri::Format::D32_SFLOAT;

        struct RestoreExternalDepth {
            RHITexture*& Target;
            RHITexture* Previous;
            ~RestoreExternalDepth() { Target = Previous; }
        } restoreDepth{m_ExternalDepthTarget, m_ExternalDepthTarget};
        m_ExternalDepthTarget = (depthTarget && depthTarget->IsValid()) ? depthTarget : nullptr;

        RenderWorldView(world, camera,
                        colorTarget->GetNative(), colorTarget->GetRTV(),
                        depthTarget ? depthTarget->GetNative() : nullptr,
                        depthTarget ? depthTarget->GetDSV() : nullptr,
                        colorTarget->GetWidth(), colorTarget->GetHeight(),
                        settings, physicsScene, std::move(viewTargets),
                        cameraCut, viewKind, deltaTime, overrides);
    }

    void RHISceneRenderer::RenderWorldView(const RenderWorld& world,
                                           const PerspectiveCamera& camera,
                                           nri::Texture* colorTarget,
                                           nri::Descriptor* colorRTV,
                                           nri::Texture* depthTarget,
                                           nri::Descriptor* depthDSV,
                                           uint32_t width, uint32_t height,
                                           const SceneRenderSettings& requestedSettings,
                                           PhysicsScene* physicsScene,
                                           std::shared_ptr<RHIViewTargets> viewTargets,
                                           bool cameraCut,
                                           RenderViewKind viewKind,
                                           float deltaTime,
                                           const RenderViewOverrides* overrides) {
        Passes::CaptureCoordinator::FrameCacheScope cacheScope(*m_CaptureCoordinator);
        struct RestoreViewOverrides {
            const RenderViewOverrides*& CurrentOverrides;
            const RenderViewOverrides* PreviousOverrides;
            ~RestoreViewOverrides() { CurrentOverrides = PreviousOverrides; }
        } restoreOverrides{m_ActiveViewOverrides, m_ActiveViewOverrides};
        m_ActiveViewOverrides = overrides;

        const std::string effectiveSkipTarget = (overrides && !overrides->SkipTargetTextureId.empty())
            ? RuntimeRenderTargetRegistry::NormalizeTargetId(overrides->SkipTargetTextureId)
            : world.SkipTargetTextureId;
        MaterialTextureCache::ScopedActiveTarget activeTargetGuard(m_MaterialTextures, effectiveSkipTarget);

        const size_t viewIndex = static_cast<size_t>(viewKind);
        if (viewIndex > SecondaryViewCount) return;

        auto& planarSession = m_CaptureCoordinator->GetPlanarSession();
        auto& captureSession = m_CaptureCoordinator->GetCaptureSession();
        const bool isSubCapture = captureSession.Active || planarSession.Active;
        const glm::vec4 viewportRect = (!isSubCapture && overrides)
            ? overrides->ViewportRect : glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
        const ViewClearMode clearMode = (!isSubCapture && overrides)
            ? overrides->ClearMode : ViewClearMode::ClearColorAndDepth;
        const uint64_t viewInstanceKey = (!isSubCapture && overrides)
            ? overrides->ViewInstanceKey : 0u;
        const ViewPixelRect pixelRect = ResolveViewportPixelRect(viewportRect, width, height);
        if (!isSubCapture && pixelRect.IsEmpty()) {
            m_LastRenderSucceeded = true;
            m_LastCompletion = {};
            return;
        }

        if (!m_Initialized || !m_Device || !m_Device->CanSubmit() || !colorTarget || !colorRTV || width == 0 || height == 0) {
            return;
        }

        if (!isSubCapture && !pixelRect.IsFullTarget(width, height) && clearMode == ViewClearMode::ClearColorAndDepth) {
            const uint64_t rectSignature =
                (static_cast<uint64_t>(pixelRect.X) << 48u) ^
                (static_cast<uint64_t>(pixelRect.Y) << 32u) ^
                (static_cast<uint64_t>(pixelRect.Width) << 16u) ^
                static_cast<uint64_t>(pixelRect.Height);
            const uint64_t scratchKey = (static_cast<uint64_t>(viewKind) << 56u) ^
                (viewInstanceKey != 0 ? viewInstanceKey : rectSignature);
            const uint64_t epoch = m_Device->GetEpoch();
            const RHITextureFormat colorFmt = FromNRIFormat(m_CurrentColorFormat);
            const RHITextureFormat depthFmt = FromNRIFormat(m_CurrentDepthFormat);
            const bool wantDepth = (depthTarget != nullptr);
            if (m_SubRectScratches.size() >= 32u && m_SubRectScratches.find(scratchKey) == m_SubRectScratches.end()) {
                m_SubRectScratches.clear();
            }
            auto& scratch = m_SubRectScratches[scratchKey];
            const bool colorValid = scratch.Color && scratch.Color->IsValid() &&
                scratch.DeviceEpoch == epoch &&
                scratch.Color->GetWidth() == pixelRect.Width &&
                scratch.Color->GetHeight() == pixelRect.Height &&
                scratch.Color->GetFormat() == colorFmt;
            const bool depthValid = !wantDepth
                ? (!scratch.Depth)
                : (scratch.Depth && scratch.Depth->IsValid() &&
                   scratch.DeviceEpoch == epoch &&
                   scratch.Depth->GetWidth() == pixelRect.Width &&
                   scratch.Depth->GetHeight() == pixelRect.Height &&
                   scratch.Depth->GetFormat() == depthFmt);
            if (!colorValid || !depthValid) {
                scratch = {};
                RHITextureDesc cDesc = RHITextureDesc::RenderTarget2D(
                    pixelRect.Width, pixelRect.Height, colorFmt, "SubRectScratch_Color");
                cDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                    RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                auto colorTex = std::make_shared<RHITexture>();
                if (!colorTex->Init(cDesc)) return;
                std::shared_ptr<RHITexture> depthTex;
                if (wantDepth) {
                    RHITextureDesc dDesc = RHITextureDesc::DepthStencil2D(
                        pixelRect.Width, pixelRect.Height, depthFmt, "SubRectScratch_Depth");
                    depthTex = std::make_shared<RHITexture>();
                    if (!depthTex->Init(dDesc)) return;
                }
                scratch.Color = std::move(colorTex);
                scratch.Depth = std::move(depthTex);
                scratch.DeviceEpoch = epoch;
            }
            RenderViewOverrides subOverrides = overrides ? *overrides : RenderViewOverrides{};
            subOverrides.ViewportRect = { 0.0f, 0.0f, 1.0f, 1.0f };
            subOverrides.ClearMode = ViewClearMode::ClearColorAndDepth;
            subOverrides.ViewInstanceKey = scratchKey;
            subOverrides.SkipTargetTextureId = effectiveSkipTarget;
            RenderWorldView(world, camera, scratch.Color.get(), wantDepth ? scratch.Depth.get() : nullptr,
                            requestedSettings, physicsScene, nullptr, cameraCut, viewKind, deltaTime, &subOverrides);
            if (!m_LastRenderSucceeded) return;
            if (m_SubRectCopyFrame.GetSlotCount() == 0) {
                if (!m_SubRectCopyFrame.Init(4096, 4096, 3)) {
                    m_LastRenderSucceeded = false;
                    m_LastCompletion = {};
                    return;
                }
            }
            if (!m_SubRectCopyFrame.Begin()) {
                m_LastRenderSucceeded = false;
                m_LastCompletion = {};
                return;
            }
            auto* copyCmd = m_SubRectCopyFrame.GetCommands();
            if (!copyCmd) {
                m_SubRectCopyFrame.Abandon();
                m_LastRenderSucceeded = false;
                m_LastCompletion = {};
                return;
            }
            const auto dimW = static_cast<nri::Dim_t>(pixelRect.Width);
            const auto dimH = static_cast<nri::Dim_t>(pixelRect.Height);
            const auto targetLease = m_Device->GetResources().AcquireNative(colorTarget);
            const auto targetState = targetLease
                ? m_Device->GetResources().GetTextureState(targetLease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                : std::nullopt;
            if (!targetState.has_value() || targetState->layout == nri::Layout::UNDEFINED) {
                copyCmd->TransitionTexture(colorTarget, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc initColor{};
                initColor.descriptor = colorRTV;
                initColor.loadOp = nri::LoadOp::CLEAR;
                initColor.storeOp = nri::StoreOp::STORE;
                initColor.clearValue.color.f = {
                    requestedSettings.ClearColor.r,
                    requestedSettings.ClearColor.g,
                    requestedSettings.ClearColor.b,
                    requestedSettings.ClearColor.a
                };
                nri::RenderingDesc initDesc{};
                initDesc.colors = &initColor;
                initDesc.colorNum = 1;
                copyCmd->BeginRendering(initDesc);
                copyCmd->EndRendering();
            }
            nri::TextureRegionDesc srcRegion{};
            srcRegion.x = 0; srcRegion.y = 0; srcRegion.z = 0;
            srcRegion.width = dimW; srcRegion.height = dimH; srcRegion.depth = 1;
            srcRegion.planes = nri::PlaneBits::COLOR;
            nri::TextureRegionDesc dstRegion{};
            dstRegion.x = static_cast<nri::Dim_t>(pixelRect.X);
            dstRegion.y = static_cast<nri::Dim_t>(pixelRect.Y);
            dstRegion.z = 0;
            dstRegion.width = dimW; dstRegion.height = dimH; dstRegion.depth = 1;
            dstRegion.planes = nri::PlaneBits::COLOR;
            copyCmd->CopyTexture(*colorTarget, &dstRegion, *scratch.Color->GetNative(), &srcRegion);
            copyCmd->TransitionTexture(colorTarget, RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
            copyCmd->TransitionTexture(scratch.Color->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
            if (!m_SubRectCopyFrame.End() || !m_SubRectCopyFrame.Submit()) {
                m_SubRectCopyFrame.Abandon();
                m_LastRenderSucceeded = false;
                m_LastCompletion = {};
                return;
            }
            m_LastCompletion = m_SubRectCopyFrame.GetCompletion();
            m_LastProductViewCompletion = m_LastCompletion;
            m_LastRenderSucceeded = static_cast<bool>(m_LastCompletion);
            return;
        }

        const bool useKeyedViewSlot = !isSubCapture && viewInstanceKey != 0 &&
            (viewKind == RenderViewKind::CameraPiP || viewKind == RenderViewKind::SecondaryCamera);
        const uint64_t keyedSlotId = (static_cast<uint64_t>(viewKind) << 56u) ^ viewInstanceKey;

        if (planarSession.Active) {
            m_CaptureCoordinator->GetPlanarRenderSucceeded() = false;
            m_CaptureCoordinator->GetPlanarLastCompletion() = {};
        } else if (captureSession.Active) {
            m_CaptureCoordinator->GetCaptureRenderSucceeded() = false;
            m_CaptureCoordinator->GetCaptureLastCompletion() = {};
        } else {
            ConsumeReadyGPUTimestamps();
            m_LastRenderSucceeded = false;
            m_LastCompletion = {};
            ViewContext* nextContext = nullptr;
            if (useKeyedViewSlot) {
                if (m_KeyedViewContexts.size() >= 32u && m_KeyedViewContexts.find(keyedSlotId) == m_KeyedViewContexts.end()) {
                    for (auto& [k, ctx] : m_KeyedViewContexts) {
                        std::erase_if(m_DecalViewHistories, [k](const auto& kv) {
                            return kv.first.ViewKey == k;
                        });
                        if (m_VisibilityBufferScenePass) {
                            m_VisibilityBufferScenePass->RetireView(k);
                        }
                        if (ctx) {
                            const uint64_t ctxPtrKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ctx.get()));
                            std::erase_if(m_DecalViewHistories, [ctxPtrKey](const auto& kv) {
                                return kv.first.ViewKey == ctxPtrKey;
                            });
                            if (m_VisibilityBufferScenePass) {
                                m_VisibilityBufferScenePass->RetireView(ctxPtrKey);
                            }
                            ctx->Shutdown();
                        }
                    }
                    m_KeyedViewContexts.clear();
                    m_KeyedImplicitViews.clear();
                }
                auto& entry = m_KeyedViewContexts[keyedSlotId];
                if (!entry) entry = std::make_unique<ViewContext>();
                nextContext = entry.get();
            } else {
                nextContext = viewIndex == 0 ? &m_ViewContext : &m_SecondaryViewContexts[viewIndex - 1];
            }
            m_ProductViewContext = nextContext;
            if (!m_ProductViewContext->Init()) return;
            if (viewIndex != 0) {
                cacheScope.SelectSecondaryView(viewIndex, static_cast<bool>(EffectiveReflectionCaptureSource(world)));
            }
        }

        SceneRenderSettings effectiveRequestedSettings = requestedSettings;
        if (!isSubCapture && clearMode != ViewClearMode::ClearColorAndDepth) {
            // Non-destructive overlay onto existing color target must bypass MSAA/HDR/post chains
            // so forward and debug passes draw directly into the preserved color target.
            effectiveRequestedSettings.MSAASamples = 1;
            effectiveRequestedSettings.EnableToneMapping = false;
            effectiveRequestedSettings.EnableFXAA = false;
            effectiveRequestedSettings.EnableTAA = false;
            effectiveRequestedSettings.EnableBloom = false;
            effectiveRequestedSettings.EnableAutoExposure = false;
            effectiveRequestedSettings.EnableGTAO = false;
            effectiveRequestedSettings.EnableContactShadows = false;
            effectiveRequestedSettings.EnableSSR = false;
            effectiveRequestedSettings.EnablePlanarReflections = false;
            effectiveRequestedSettings.EnableVolumetricFog = false;
            effectiveRequestedSettings.EnableSubsurfaceScattering = false;
            effectiveRequestedSettings.EnableSkybox = false;
        }
        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        const auto* fog = world.VolumetricFog ? &*world.VolumetricFog : nullptr;
        SceneRenderSettings settings = ViewTargetContract::ResolveEffectiveSettings(
            backendPolicy.ResolveSettings(effectiveRequestedSettings), isSubCapture, depthTarget != nullptr, fog);
        m_DrawListBuilder->BeginView(true);

        const bool useMSAA = (settings.MSAASamples > 1);
        const uint8_t activeSampleCount = useMSAA ? settings.MSAASamples : 1;
        nri::Texture* sceneDepthTexture = depthTarget;

        ViewTargetContract::ViewTargetPolicyInput targetInput;
        targetInput.Width = width;
        targetInput.Height = height;
        targetInput.ColorFormat = FromNRIFormat(m_CurrentColorFormat);
        targetInput.DepthFormat = FromNRIFormat(m_CurrentDepthFormat);
        targetInput.EnableDepth = sceneDepthTexture != nullptr;
        targetInput.OwnPrimary = false;
        targetInput.IsSubCapture = isSubCapture;
        targetInput.WantsSubsurface = !isSubCapture &&
            Passes::SubsurfaceScatteringPass::SceneRequiresSubsurfacePass(world, settings, activeSampleCount);
        targetInput.VolumetricFog = fog;
        targetInput.DDGIProbeGrid = world.DDGIProbeGrid ? &*world.DDGIProbeGrid : nullptr;
        const RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(settings, targetInput);
        const bool useToneMap = settings.EnableToneMapping;
        const bool useFXAA = targetDesc.FXAA;

        if (!world.ErrorMessage.empty()) {
            KITE_CORE_ERROR("View frame acquisition failed: {0}", world.ErrorMessage);
            return;
        }
        auto& implicit = useKeyedViewSlot ? m_KeyedImplicitViews[keyedSlotId] : m_ImplicitViews[viewIndex];
        if (viewTargets) {
            const RHIViewTargetDesc expected =
                ViewTargetContract::DeriveExpectedViewTargetDesc(targetDesc, viewTargets->GetDesc());
            if (!viewTargets->IsValid() || viewTargets->GetDesc() != expected ||
                (viewTargets->Get(RHIViewTarget::Color) && viewTargets->Get(RHIViewTarget::Color)->GetNative() != colorTarget) ||
                (viewTargets->Get(RHIViewTarget::Depth) && viewTargets->Get(RHIViewTarget::Depth)->GetNative() != depthTarget)) {
                KITE_CORE_ERROR("View target configuration does not match canonical ViewTargetContract policy");
                return;
            }
            if (!isSubCapture) {
                implicit = {};
            }
        } else {
            const auto identity = m_Device->GetResources().AcquireNative(colorTarget).GetHandle();
            if (!implicit.Targets || !implicit.Targets->IsValid() ||
                implicit.Targets->GetDesc() != targetDesc || implicit.Color != identity) {
                auto candidate = std::make_shared<RHIViewTargets>();
                if (!candidate->Configure(targetDesc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) {
                    KITE_CORE_ERROR("Implicit view target configuration failed");
                    return;
                }
                implicit = {std::move(candidate), identity};
            }
            viewTargets = implicit.Targets;
        }

        if (!isSubCapture) {
            if (!EffectiveReflectionCaptureSource(world)) {
                m_CaptureCoordinator->ScheduleDynamicReflectionCaptures(world, camera.GetPosition(), settings);
            }
            m_CaptureCoordinator->SchedulePlanarReflectionCaptures(world, camera, settings, viewTargets.get());
        }

        ViewContext& viewCtx = ActiveViewContext();
        if (!isSubCapture) {
            const auto resetSharedHistory = [&](ViewContext& other) {
                if (&other != &viewCtx && other.ReferencesTargets(viewTargets.get()))
                    other.RequestReset(ViewResetReason::ViewSwitch);
            };
            resetSharedHistory(m_ViewContext);
            for (auto& secondary : m_SecondaryViewContexts) resetSharedHistory(secondary);
            for (auto& [k, keyedCtx] : m_KeyedViewContexts) {
                if (keyedCtx) resetSharedHistory(*keyedCtx);
            }
        }
        ViewContextInput viewInput;
        viewInput.Kind = viewKind;
        viewInput.Width = width;
        viewInput.Height = height;
        viewInput.Camera = camera;
        viewInput.Settings = settings;
        viewInput.Targets = viewTargets;
        viewInput.FeatureGeneration = HashViewFeaturePolicy(settings) ^
            (static_cast<uint64_t>(m_CurrentColorFormat) * 0x9e3779b97f4a7c15ull) ^
            (static_cast<uint64_t>(m_CurrentDepthFormat) * 0xbf58476d1ce4e5b9ull);
        viewInput.SceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
        viewInput.SceneInstanceID = world.SceneInstanceID;
        viewInput.ViewInstanceKey = viewInstanceKey;
        viewInput.CameraCut = cameraCut;
        viewInput.DeltaTime = (std::isfinite(deltaTime) && deltaTime > 0.0f) ? deltaTime : 0.0f;
        viewInput.MaterialGeneration = viewCtx.GetInput().MaterialGeneration;
        viewCtx.Observe(viewInput, m_Device->GetEpoch());
        if (!viewCtx.BeginFrame()) {
            KITE_CORE_ERROR("View frame acquisition failed");
            return;
        }
        const uint64_t profilerFrameIndex = (overrides && overrides->ProfilerFrameIndex != 0)
            ? overrides->ProfilerFrameIndex
            : viewCtx.GetFrameIndex();
        viewCtx.Diagnostics().SetFrameIndex(profilerFrameIndex);
        if (!isSubCapture && viewKind == RenderViewKind::Main) {
            ConsumeReadyGPUTimestamps();
        }
        for (const auto& fallback : backendPolicy.CollectFallbacks(requestedSettings)) {
            viewCtx.Diagnostics().AddFallback(fallback);
        }
        if (!isSubCapture && requestedSettings.EnableVolumetricFog && activeSampleCount != 1) {
            viewCtx.Diagnostics().AddFallback("froxel_targets_disabled:multisampled_depth");
        }
        if (settings.EnableVolumetricFog && !isSubCapture) {
            if (!targetDesc.EnableVolumetricFog) {
                if (!targetDesc.EnableDepth) viewCtx.Diagnostics().AddFallback("froxel_targets_disabled:missing_depth");
                else viewCtx.Diagnostics().AddFallback("froxel_targets_disabled:invalid_depth_range");
            } else if (targetDesc.FroxelQuality != static_cast<uint8_t>(settings.FogQuality)) {
                viewCtx.Diagnostics().AddFallback("froxel_quality_fallback:high");
            }
        }
        const auto reflectionSamplePoints = isSubCapture
            ? std::vector<ReflectionSampleBounds>{}
            : Passes::EnvironmentCoordinator::CollectReflectionSampleBounds(world);
        const auto reflectionFrame = m_ReflectionService.PrepareView(
            world, camera.GetPosition(), {}, settings.EnableSSR, world.SceneRevision, reflectionSamplePoints);
        m_LastReflectionFrame = reflectionFrame;
        const auto giFrame = m_GIService.Prepare(
            world, settings, backendPolicy.Supports(BackendFeature::Compute), world.SceneRevision);
        m_LastGIFrame = giFrame;
        if (giFrame.Status == GIFrameStatus::Fallback && !giFrame.Diagnostic.empty()) {
            viewCtx.Diagnostics().AddFallback(giFrame.Diagnostic);
        }

        struct FrameRollbackGuard {
            RHISceneRenderer& Self;
            Passes::CaptureCoordinator& Capture;
            ViewContext& Ctx;
            ~FrameRollbackGuard() {
                const bool succeeded = Capture.GetPlanarSession().Active
                    ? Capture.GetPlanarRenderSucceeded()
                    : (Capture.GetCaptureSession().Active ? Capture.GetCaptureRenderSucceeded() : Self.m_LastRenderSucceeded);
                if (!succeeded) {
                    Ctx.AbandonFrame();
                }
            }
        } rollback{*this, *m_CaptureCoordinator, viewCtx};

        if (!isSubCapture && viewKind == RenderViewKind::Main) {
            BeginGPUTimestampFrame(profilerFrameIndex);
        } else {
            m_ActiveGPUTimestampSlot = static_cast<size_t>(-1);
            m_ActivePassEndQuery = UINT32_MAX;
        }
        if (HasAnyDebugLines(world)) {
            std::vector<std::shared_ptr<void>> owners;
            ForEachDebugLine(world, [&](const RenderDebugLine& line) {
                if (line.OwnerLease) owners.push_back(line.OwnerLease);
            });
            if (!owners.empty()) {
                auto lease = m_Device->GetResources().Publish(RHIResourceKind::Memory, "Scene extension owners", {},
                    [owners = std::move(owners)] {});
                if (!lease || !Commands().KeepAlive(lease)) return;
            }
        }
        m_LastDrawCallCount = 0;
        m_LastVFXViewKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&viewCtx));
        if (!m_EnvironmentCoordinator->BeginFrame() || !m_ForwardOpaquePass->BeginFrame() ||
            !m_SkyboxAndResolvePass->BeginFrame() || !m_DDGIPass->BeginFrame() ||
            !m_SkinningPalettePool.BeginFrame() ||
            !m_DrawListBuilder->ResetCustomDescriptorPool() ||
            (m_VFXSimulationPass && !m_VFXSimulationPass->PrepareFrame(world)) ||
            (m_VFXViewPreparePass && m_VFXSimulationPass &&
             !m_VFXViewPreparePass->PrepareView(world, camera, m_LastVFXViewKey, *m_VFXSimulationPass))) {
            viewCtx.AbandonFrame();
            return;
        }
        m_LastRenderedEntityCount = 0;
        m_LastStreamedTransformBytes = 0;

        nri::Texture* sceneTargetTexture = colorTarget;
        nri::Descriptor* sceneTargetRTV = colorRTV;
        nri::Descriptor* sceneDepthDSV = depthDSV;
        nri::Format sceneTargetFormat = m_CurrentColorFormat;

        m_ActiveViewTargets = viewTargets;
        m_MSAAColorTarget = viewTargets->Get(RHIViewTarget::MSAAColor);
        m_MSAADepthTarget = viewTargets->Get(RHIViewTarget::MSAADepth);
        m_IntermediateHDRTarget = viewTargets->Get(RHIViewTarget::HDR);
        m_IntermediateFXAATarget = viewTargets->Get(RHIViewTarget::FXAA);
        m_OpaqueSceneColor = viewTargets->Get(RHIViewTarget::OpaqueColor);
        m_OpaqueSceneDepth = viewTargets->Get(RHIViewTarget::OpaqueDepth);
        m_ParticleSceneDepth = viewTargets->Get(RHIViewTarget::ParticleDepth);
        m_OpaqueSceneNormal = viewTargets->Get(RHIViewTarget::ScreenNormal);
        m_ScreenStorageTarget = viewTargets->Get(RHIViewTarget::ScreenStorage);
        if (!isSubCapture) {
            m_SubsurfaceTempTarget = nullptr;
            m_LastFullResCopyCount = 0;
        }
        viewCtx.ObserveTargets(viewTargets);
        viewCtx.PostProcess().BeginFrame(viewCtx.GetInput().Settings,
            m_CurrentColorFormat == nri::Format::RGBA16_SFLOAT);

        static const float s_Halton2[8] = { 0.5f, 0.25f, 0.75f, 0.125f, 0.625f, 0.375f, 0.875f, 0.0625f };
        static const float s_Halton3[8] = { 0.333333f, 0.666667f, 0.111111f, 0.444444f, 0.777778f, 0.222222f, 0.555556f, 0.888889f };
        const auto overlayPolicy = TAAContract::ResolveTemporalOverlayPolicy(settings);
        const bool jitterScene = overlayPolicy.ApplySceneJitter && sceneDepthTexture && sceneDepthDSV &&
            viewTargets->Get(RHIViewTarget::TAAHistoryDepth);
        float jitterX = 0.0f;
        float jitterY = 0.0f;
        if (jitterScene) {
            jitterX = (s_Halton2[viewCtx.GetFrameIndex() % 8] - 0.5f) / static_cast<float>(width) * settings.TAAJitterSpread;
            jitterY = (s_Halton3[viewCtx.GetFrameIndex() % 8] - 0.5f) / static_cast<float>(height) * settings.TAAJitterSpread;
        }
        viewCtx.SetJitter({ jitterX, jitterY });
        const glm::mat4 unjitteredProjZO = camera.GetProjectionMatrixZO();
        const glm::mat4 unjitteredViewProjZO = unjitteredProjZO * camera.GetViewMatrix();
        const glm::mat4 projZO = TAAContract::ApplyProjectionJitter(unjitteredProjZO, {jitterX, jitterY});
        const glm::mat4 viewProjZO = projZO * camera.GetViewMatrix();
        if (useMSAA) sceneTargetFormat = useToneMap ? nri::Format::RGBA16_SFLOAT : m_CurrentColorFormat;
        if (useMSAA) {
            m_CurrentMSAASamples = activeSampleCount;
            sceneTargetTexture = m_MSAAColorTarget->GetNative();
            sceneTargetRTV = m_MSAAColorTarget->GetRTV();
            sceneDepthTexture = m_MSAADepthTarget ? m_MSAADepthTarget->GetNative() : nullptr;
            sceneDepthDSV = m_MSAADepthTarget ? m_MSAADepthTarget->GetDSV() : nullptr;
        } else if (useToneMap) {
            sceneTargetTexture = m_IntermediateHDRTarget->GetNative();
            sceneTargetRTV = m_IntermediateHDRTarget->GetRTV();
            sceneTargetFormat = nri::Format::RGBA16_SFLOAT;
        } else if (useFXAA && m_IntermediateFXAATarget) {
            sceneTargetTexture = m_IntermediateFXAATarget->GetNative();
            sceneTargetRTV = m_IntermediateFXAATarget->GetRTV();
        }
        const bool reverseCaptureWinding = planarSession.Active && planarSession.ReverseWinding;
        nri::Pipeline* fallbackPipeline = GetHDRPipeline();
        nri::Pipeline* sdrPipeline = GetPipeline();
        nri::Pipeline* activePipeline = (!reverseCaptureWinding && sceneTargetFormat == nri::Format::RGBA16_SFLOAT && fallbackPipeline && activeSampleCount == 1)
                                            ? fallbackPipeline
                                            : (!reverseCaptureWinding && sceneTargetFormat == nri::Format::RGBA8_UNORM && sdrPipeline && activeSampleCount == 1)
                                                  ? sdrPipeline
                                                  : GetOrCreatePipeline(sceneTargetFormat, m_CurrentDepthFormat, activeSampleCount,
                                                                        SurfaceType::Opaque, CullMode::None, true, false,
                                                                        reverseCaptureWinding);
        if (!activePipeline) {
            viewCtx.AbandonFrame();
            return;
        }

        const auto passCapabilities = backendPolicy.GetPassCapabilities();
        RecordFramePasses({
            world, reflectionFrame, physicsScene,
            colorTarget, colorRTV, useMSAA, useToneMap, useFXAA,
            activeSampleCount, sceneTargetTexture, sceneTargetRTV, sceneDepthTexture,
            sceneDepthDSV, sceneTargetFormat, activePipeline,
            projZO, viewProjZO, unjitteredViewProjZO, giFrame,
            {passCapabilities.NativeRHI, passCapabilities.Compute,
             passCapabilities.StorageTextures, passCapabilities.Timestamps, passCapabilities.RayTracing,
             passCapabilities.IndexedIndirect, passCapabilities.DrawIndirectCount,
             passCapabilities.VisibilityBuffer, passCapabilities.BindlessMaterials,
             passCapabilities.MeshShaders, passCapabilities.ClusteredForwardPlus},
            clearMode, pixelRect, effectiveRequestedSettings.EnableRayTracing
        });
    }

    nri::Pipeline* RHISceneRenderer::GetToneMappingPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetToneMappingPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetHDRToneMappingPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetHDRToneMappingPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateToneMappingPipeline(nri::Format colorFormat) {
        return m_PostProcessPass ? m_PostProcessPass->GetOrCreateToneMappingPipeline(colorFormat) : nullptr;
    }

    RHIPipelineLayout& RHISceneRenderer::GetToneMappingPipelineLayout() {
        return m_PostProcessPass->GetToneMappingPipelineLayout();
    }

    RHIBuffer& RHISceneRenderer::GetToneMappingConstantBuffer() {
        return m_PostProcessPass->GetToneMappingConstantBuffer();
    }

    nri::Pipeline* RHISceneRenderer::GetFXAAPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetFXAAPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetHDRFXAAPipeline() const {
        return m_PostProcessPass ? m_PostProcessPass->GetHDRFXAAPipeline() : nullptr;
    }

    nri::Pipeline* RHISceneRenderer::GetOrCreateFXAAPipeline(nri::Format colorFormat) {
        return m_PostProcessPass ? m_PostProcessPass->GetOrCreateFXAAPipeline(colorFormat) : nullptr;
    }

    RHIPipelineLayout& RHISceneRenderer::GetFXAAPipelineLayout() {
        return m_PostProcessPass->GetFXAAPipelineLayout();
    }

    RHIBuffer& RHISceneRenderer::GetFXAAConstantBuffer() {
        return m_PostProcessPass->GetFXAAConstantBuffer();
    }

    bool RHISceneRenderer::RenderToneMapping(RHICommandBuffer& cmd,
                                             RHITexture* inputHDR,
                                             RHITexture* outputTarget,
                                             const RHIToneMappingConstants& constants) {
        if (!inputHDR || !inputHDR->IsValid() || !outputTarget || !outputTarget->IsValid()) return false;
        return RenderToneMapping(cmd,
                                 inputHDR->GetSRV(),
                                 outputTarget->GetNative(),
                                 outputTarget->GetRTV(),
                                 outputTarget->GetWidth(),
                                 outputTarget->GetHeight(),
                                 ToNRIFormat(outputTarget->GetFormat()),
                                 constants);
    }

    bool RHISceneRenderer::RenderToneMapping(RHICommandBuffer& cmd,
                                             RHITexture* inputHDR,
                                             RHITexture* outputTarget,
                                             const SceneRenderSettings& settings) {
        RHIToneMappingConstants constants{};
        constants.Params = glm::vec4(settings.Exposure, settings.Gamma, static_cast<float>(settings.ToneMappingMode), settings.WhitePoint);
        constants.ColorGrading = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
        return RenderToneMapping(cmd, inputHDR, outputTarget, constants);
    }

    bool RHISceneRenderer::RenderToneMapping(RHICommandBuffer& cmd,
                                             nri::Descriptor* inputHDR_SRV,
                                             nri::Texture* outputTarget,
                                             nri::Descriptor* outputRTV,
                                             uint32_t width, uint32_t height,
                                             nri::Format outFormat,
                                             const RHIToneMappingConstants& constants,
                                             RHIBuffer* frameConstants,
                                             nri::Descriptor* exposureSRV) {
        if (!m_Initialized || !m_PostProcessPass) return false;
        if (!m_PostProcessPass->RenderToneMapping(cmd, inputHDR_SRV, outputTarget, outputRTV,
                width, height, outFormat, constants, frameConstants, exposureSRV)) {
            return false;
        }
        m_LastDrawCallCount++;
        return true;
    }

    bool RHISceneRenderer::RenderFXAA(RHICommandBuffer& cmd,
                                      RHITexture* inputTexture,
                                      RHITexture* outputTarget,
                                      const RHIFXAAConstants& constants) {
        if (!inputTexture || !inputTexture->IsValid() || !outputTarget || !outputTarget->IsValid()) return false;
        return RenderFXAA(cmd,
                          inputTexture->GetSRV(),
                          outputTarget->GetNative(),
                          outputTarget->GetRTV(),
                          outputTarget->GetWidth(),
                          outputTarget->GetHeight(),
                          ToNRIFormat(outputTarget->GetFormat()),
                          constants);
    }

    bool RHISceneRenderer::RenderFXAA(RHICommandBuffer& cmd,
                                      RHITexture* inputTexture,
                                      RHITexture* outputTarget,
                                      const SceneRenderSettings& settings) {
        if (!outputTarget || !outputTarget->IsValid()) return false;
        RHIFXAAConstants constants{};
        constants.ScreenSize = glm::vec4(
            static_cast<float>(outputTarget->GetWidth()),
            static_cast<float>(outputTarget->GetHeight()),
            1.0f / static_cast<float>(outputTarget->GetWidth()),
            1.0f / static_cast<float>(outputTarget->GetHeight()));
        constants.FXAAParams = glm::vec4(settings.FXAASubpixQuality, settings.FXAAEdgeThreshold, settings.FXAAEdgeThresholdMin, 0.0f);
        return RenderFXAA(cmd, inputTexture, outputTarget, constants);
    }

    bool RHISceneRenderer::RenderFXAA(RHICommandBuffer& cmd,
                                      nri::Descriptor* inputSRV,
                                      nri::Texture* outputTarget,
                                      nri::Descriptor* outputRTV,
                                      uint32_t width, uint32_t height,
                                      nri::Format outFormat,
                                      const RHIFXAAConstants& constants,
                                      nri::Descriptor* depthSRV,
                                      RHIBuffer* frameConstants) {
        if (!m_Initialized || !m_PostProcessPass) return false;
        if (!m_PostProcessPass->RenderFXAA(cmd, inputSRV, outputTarget, outputRTV,
                width, height, outFormat, constants, depthSRV, frameConstants)) {
            return false;
        }
        m_LastDrawCallCount++;
        return true;
    }

    uint32_t RHISceneRenderer::PickEntity(const RenderWorld& world, const PerspectiveCamera& camera,
                                          uint32_t width, uint32_t height, uint32_t x, uint32_t y) {
        if (!m_ObjectPicker || !m_ObjectPicker->IsInitialized()) {
            return RHIObjectPicker::InvalidEntityID;
        }
        return m_ObjectPicker->Pick(world, camera, width, height, x, y, &m_MaterialTextures);
    }

    uint32_t RHISceneRenderer::PickEntity(const std::shared_ptr<Scene>& scene, const PerspectiveCamera& camera,
                                          uint32_t width, uint32_t height, uint32_t x, uint32_t y) {
        if (!m_ObjectPicker || !m_ObjectPicker->IsInitialized() || !scene) {
            return RHIObjectPicker::InvalidEntityID;
        }
        const uint64_t deviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
        const auto sceneLifetime = scene->GetLifetime();
        const uint64_t lifetimeEpoch = sceneLifetime ? sceneLifetime->Epoch.load(std::memory_order_relaxed) : 0ull;
        const uint64_t sceneGen = scene->GetSceneGeneration();
        const uint64_t transformRev = scene->GetEffectiveTransformRevision();

        auto matNear = [](const glm::mat4& a, const glm::mat4& b) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (std::abs(a[c][r] - b[c][r]) > 1e-5f) return false;
                }
            }
            return true;
        };

        const RenderWorld* targetWorld = nullptr;
        RenderWorld fallbackWorld;
        if (m_HasLastPresentedPickWorld &&
            m_LastPresentedPickDeviceEpoch == deviceEpoch &&
            m_LastPresentedPickWorld.SceneInstanceID == scene->GetInstanceId() &&
            m_LastPresentedPickWorld.SceneLifetimeEpoch == lifetimeEpoch &&
            m_LastPresentedPickWorld.ViewSceneRevision.has_value() &&
            *m_LastPresentedPickWorld.ViewSceneRevision == sceneGen &&
            m_LastPresentedPickWorld.SceneRevision == transformRev &&
            m_LastPresentedPickWidth == width &&
            m_LastPresentedPickHeight == height &&
            matNear(m_LastPresentedPickCamera.GetViewMatrix(), camera.GetViewMatrix()) &&
            matNear(m_LastPresentedPickCamera.GetProjectionMatrix(), camera.GetProjectionMatrix())) {
            targetWorld = &m_LastPresentedPickWorld;
        } else {
            SceneExtractionOptions opts;
            opts.CameraOverride = &camera;
            opts.UpdateTransforms = true;
            opts.FallbackAspectRatio = height > 0
                ? (static_cast<float>(width) / static_cast<float>(height))
                : 1.0f;
            fallbackWorld = ExtractRenderWorld(*scene, opts);
            if (!fallbackWorld.ErrorMessage.empty() || !ResolveRenderWorldResources(fallbackWorld)) {
                return RHIObjectPicker::InvalidEntityID;
            }
            targetWorld = &fallbackWorld;
        }

        const ObjectPickResult pick = m_ObjectPicker->PickDetailed(
            *targetWorld,
            camera,
            width,
            height,
            x,
            y,
            &m_MaterialTextures,
            (targetWorld == &m_LastPresentedPickWorld) ? &m_LastPresentedPickLODs : nullptr);
        if (!pick.Valid || pick.EntityID == RHIObjectPicker::InvalidEntityID) {
            return RHIObjectPicker::InvalidEntityID;
        }
        const auto& registry = scene->GetRegistry();
        const auto ent = static_cast<entt::entity>(pick.EntityID);
        if (!registry.valid(ent)) {
            return RHIObjectPicker::InvalidEntityID;
        }
        if (pick.StableUUID != 0) {
            const auto* idComp = registry.try_get<IDComponent>(ent);
            if (!idComp || idComp->ID != pick.StableUUID) {
                return RHIObjectPicker::InvalidEntityID;
            }
        }
        return pick.EntityID;
    }

    ComputeSkinningTelemetry RHISceneRenderer::GetComputeSkinningTelemetry() const {
        return m_ComputeSkinningArena ? m_ComputeSkinningArena->GetTelemetry() : ComputeSkinningTelemetry{};
    }

    const RHI::RHIPipelineLayout* RHISceneRenderer::GetVFXSimulationPipelineLayout() const {
        return (m_VFXSimulationPass && m_VFXSimulationPass->IsInitialized())
            ? &m_VFXSimulationPass->GetPipelineLayout()
            : nullptr;
    }

    void RHISceneRenderer::RegisterVFXCustomGeneration(uint64_t customKey,
                                                       std::shared_ptr<const VFXReadyGeneration> generation) {
        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->RegisterCustomGeneration(customKey, std::move(generation));
        }
    }

    void RHISceneRenderer::UnregisterVFXCustomGeneration(uint64_t customKey) {
        if (m_VFXSimulationPass) {
            m_VFXSimulationPass->UnregisterCustomGeneration(customKey);
        }
    }

    void RHISceneRenderer::SetClusterLimitsOverrideForTest(std::optional<uint32_t> maxPerCluster,
                                                           std::optional<uint32_t> maxTotalIndices) {
        m_TestClusterMaxPerClusterOverride = maxPerCluster;
        m_TestClusterMaxTotalIndicesOverride = maxTotalIndices;
    }

    bool RHISceneRenderer::GetVFXRootSignatureAuditForTest(uint32_t& outRootConstants,
                                                           uint32_t& outRootDescriptors,
                                                           uint32_t& outDescriptorSets,
                                                           uint32_t& outTotalDwords) const {
        if (!m_VFXTranslucentPass || !m_VFXTranslucentPass->IsInitialized()) {
            return false;
        }
        const auto& audit = m_VFXTranslucentPass->GetReflectionAudit();
        outRootConstants = audit.RootConstantCount;
        outRootDescriptors = audit.RootDescriptorCount;
        outDescriptorSets = audit.DescriptorSetCount;
        outTotalDwords = audit.TotalRootSignatureDwords;
        return audit.Valid;
    }
}
