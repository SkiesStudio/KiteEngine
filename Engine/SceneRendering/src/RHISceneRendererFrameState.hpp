#pragma once

#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/TemporalService.hpp>
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <NRI.h>
#include <cstdint>
#include <optional>
#include <vector>

namespace Kite {

    class ClusterLightCuller;
    class ComputeSkinningArena;
    class RayTracingASManager;
    class GPUInstanceStream;
    class LightingService;
    class LightTextureCache;
    class MaterialTextureCache;
    class PhysicsScene;
    class ReflectionService;
    class RHIPhysicsDebugRenderer;
    class UnifiedGeometryArena;
    class VirtualGeometryStreamer;
    class VirtualShadowMapManager;
    struct DecalOverflowTelemetry;
    struct EffectiveViewRouteDecision;
    struct LightingFrame;
    struct ReceiverSurfaceStats;
    struct ReflectionFrame;
    struct RenderViewOverrides;

    namespace RHI {
        class RHIDevice;
        class RHITexture;
        class RHIBuffer;
    }

    namespace Passes {
        class CaptureCoordinator;
        class ClusterLightCullPass;
        class DDGIPass;
        class DecalBufferPass;
        class EnvironmentCoordinator;
        class ForwardOpaquePass;
        class FroxelFogPass;
        class GeometrySurfacePass;
        class GTAOPass;
        class HiZGenerationPass;
        class PhysicalAtmospherePass;
        class VolumetricCloudPass;
        class PlanarReflectionPass;
        class PostProcessPass;
        class ReflectionCapturePass;
        class RayTracedShadowPass;
        class RayTracedReflectionPass;
        class RTDebugViewPass;
        class SceneDrawListBuilder;
        struct SceneFrameState;
        class ScreenSpaceReflectionPass;
        class ShadowPass;
        class SkyboxAndResolvePass;
        class SubsurfaceScatteringPass;
        class TransparentAndRefractionPass;
        class VFXSimulationPass;
        class VFXParticleLightPass;
        class VFXTranslucentPass;
        class VFXViewPreparePass;
        class VisibilityBufferScenePass;
        struct VisibilityBufferSceneBinding;
        class VSMClusterCull;
        class VSMRenderPass;
        class VSMShadowRaster;
        class WaterCausticsPass;
        class WaterReflectionPass;
        class WaterRenderPass;
        class WaterSimulationPass;
        class UnderwaterPass;
        class TerrainDeformationPass;
        class TerrainHeightfieldPass;
        class TerrainShadowPass;
    }

    struct BlackboardSceneBindings {
        // Non-owning subsystem references active during RecordFramePasses
        Passes::VFXSimulationPass* VFXSimulationPass = nullptr;
        Passes::VFXParticleLightPass* VFXParticleLightPass = nullptr;
        Passes::VFXViewPreparePass* VFXViewPreparePass = nullptr;
        Passes::VFXTranslucentPass* VFXTranslucentPass = nullptr;
        Passes::ForwardOpaquePass* ForwardOpaquePass = nullptr;
        Passes::ClusterLightCullPass* ClusterLightCullPass = nullptr;
        Passes::GeometrySurfacePass* GeometrySurfacePass = nullptr;
        Passes::GTAOPass* GTAOPass = nullptr;
        Passes::DDGIPass* DDGIPass = nullptr;
        ComputeSkinningArena* ComputeSkinningArenaPtr = nullptr;
        RayTracingASManager* RayTracingASManagerPtr = nullptr;
        Passes::RayTracedShadowPass* RayTracedShadowPass = nullptr;
        Passes::RayTracedReflectionPass* RayTracedReflectionPass = nullptr;
        Passes::RTDebugViewPass* RTDebugViewPass = nullptr;
        Passes::VisibilityBufferScenePass* VisibilityBufferScenePass = nullptr;
        Passes::DecalBufferPass* DecalBufferPass = nullptr;
        Passes::VSMRenderPass* VSMRenderPass = nullptr;
        Passes::VSMClusterCull* VSMClusterCull = nullptr;
        Passes::VSMShadowRaster* VSMShadowRaster = nullptr;
        Passes::SubsurfaceScatteringPass* SubsurfaceScatteringPass = nullptr;
        Passes::ScreenSpaceReflectionPass* SSRPass = nullptr;
        Passes::PlanarReflectionPass* PlanarReflectionPass = nullptr;
        Passes::FroxelFogPass* FroxelFogPass = nullptr;
        Passes::PhysicalAtmospherePass* PhysicalAtmospherePass = nullptr;
        Passes::VolumetricCloudPass* VolumetricCloudPass = nullptr;
        Passes::TransparentAndRefractionPass* TransparentAndRefractionPass = nullptr;
        Passes::SkyboxAndResolvePass* SkyboxAndResolvePass = nullptr;
        Passes::PostProcessPass* PostProcessPass = nullptr;
        Passes::ReflectionCapturePass* ReflectionCapturePass = nullptr;

        Passes::EnvironmentCoordinator* EnvCoordinator = nullptr;
        Passes::CaptureCoordinator* CaptureCoordinator = nullptr;
        Passes::ShadowPass* ShadowPass = nullptr;
        Passes::SceneDrawListBuilder* DrawListBuilder = nullptr;
        Passes::HiZGenerationPass* HiZPass = nullptr;
        ClusterLightCuller* ClusterCuller = nullptr;
        UnifiedGeometryArena* GeometryArena = nullptr;
        GPUInstanceStream* InstanceStream = nullptr;
        RHIPhysicsDebugRenderer* PhysicsDebugRenderer = nullptr;
        VirtualShadowMapManager* ActiveVSMManager = nullptr;

        MaterialTextureCache* MaterialTextures = nullptr;
        LightTextureCache* LightTextures = nullptr;
        LightingService* LightingSvc = nullptr;
        ReflectionService* ReflectionSvc = nullptr;
        LightingFrame* OutLightingFrame = nullptr;
        ReflectionFrame* OutReflectionFrame = nullptr;

        Passes::SceneFrameState* SceneFrame = nullptr;
        Passes::VisibilityBufferSceneBinding* VisBinding = nullptr;
        const RenderViewOverrides* ViewOverrides = nullptr;
        PhysicsScene* Physics = nullptr;
        const ReflectionFrame* Reflection = nullptr;
        const TemporalHistorySelection* TemporalSelection = nullptr;
        const RHIVolumetricFogConstants* ActiveFogConstants = nullptr;
        const std::vector<uint32_t>* ActiveDecalIndices = nullptr;
        const DecalOverflowTelemetry* DecalTelemetry = nullptr;
        const EffectiveViewRouteDecision* EffectiveRoute = nullptr;
        const ReceiverSurfaceStats* LastReceiverSurfaceStats = nullptr;

        RHI::RHITexture* OpaqueSceneNormal = nullptr;
        RHI::RHITexture* IntermediateHDRTarget = nullptr;
        RHI::RHITexture* MSAAColorTarget = nullptr;
        nri::Texture* ColorTarget = nullptr;
        nri::Descriptor* ColorRTV = nullptr;
        nri::Texture* SceneDepthTexture = nullptr;
        nri::Descriptor* SceneDepthDSV = nullptr;
        nri::Pipeline* ActivePipeline = nullptr;

        glm::mat4 ProjZO{ 1.0f };
        glm::mat4 ViewProjZO{ 1.0f };
        glm::mat4 UnjitteredViewProjZO{ 1.0f };
        ViewPixelRect ViewportPixelRect{};

        uint32_t* LastDrawCallCount = nullptr;
        bool ForceVSMHWIndexedFallback = false;
        bool HasPhysicsDebug = false;
        bool DeferPhysicsDebugOverlay = false;

        std::optional<RenderWorld::SceneIdentity> EffectiveReflectionSource{};
        nri::QueryPool* TimestampPool = nullptr;
        RHI::RHIBuffer* TimestampReadback = nullptr;
        const uint32_t* TimestampQueryCount = nullptr;
        RHI::RHIDevice* TimestampDevice = nullptr;

        IRenderPass* VGUpdatePass = nullptr;
        IRenderPass* VGFeedbackPass = nullptr;
        Passes::WaterSimulationPass* WaterSimulationPass = nullptr;
        Passes::WaterCausticsPass* WaterCausticsPass = nullptr;
        Passes::WaterReflectionPass* WaterReflectionPass = nullptr;
        Passes::WaterRenderPass* WaterRenderPass = nullptr;
        Passes::UnderwaterPass* UnderwaterPass = nullptr;
        Passes::TerrainDeformationPass* TerrainDeformationPass = nullptr;
        Passes::TerrainHeightfieldPass* TerrainHeightfieldPass = nullptr;
        Passes::TerrainShadowPass* TerrainShadowPass = nullptr;
        uint32_t RegisteredPassCount = 0u;
    };

} // namespace Kite
