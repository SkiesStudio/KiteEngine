#pragma once

#include <cstdint>

namespace Kite {

    class ComputeSkinningArena;
    namespace Passes {
        class ClusterLightCullPass;
        class DDGIPass;
        class DecalBufferPass;
        class ForwardOpaquePass;
        class FroxelFogPass;
        class GeometrySurfacePass;
        class GTAOPass;
        class PlanarReflectionPass;
        class PostProcessPass;
        class ReflectionCapturePass;
        class ScreenSpaceReflectionPass;
        class SkyboxAndResolvePass;
        class SubsurfaceScatteringPass;
        class TransparentAndRefractionPass;
        class VFXSimulationPass;
        class VFXTranslucentPass;
        class VFXViewPreparePass;
        class VisibilityBufferScenePass;
        class VSMClusterCull;
        class VSMRenderPass;
        class VSMShadowRaster;
    }

    struct RHISceneRendererFeatureFrameState {
        // Feature toggles for the current view
        bool UseDecals = false;
        bool UseGTAO = false;
        bool UseVisibilityBuffer = false;
        bool UseForwardDepthPrepass = false;
        bool NeedDecalZeroClear = false;
        bool UseVSM = false;
        bool UseSurfaceNormalPrepass = false;
        bool UseVelocity = false;
        bool EnableNaniteVisualize = false;

        // Non-owning subsystem references active during RecordFramePasses
        Passes::VFXSimulationPass* VFXSimulationPass = nullptr;
        Passes::VFXViewPreparePass* VFXViewPreparePass = nullptr;
        Passes::VFXTranslucentPass* VFXTranslucentPass = nullptr;
        Passes::ForwardOpaquePass* ForwardOpaquePass = nullptr;
        Passes::ClusterLightCullPass* ClusterLightCullPass = nullptr;
        Passes::GeometrySurfacePass* GeometrySurfacePass = nullptr;
        Passes::GTAOPass* GTAOPass = nullptr;
        Passes::DDGIPass* DDGIPass = nullptr;
        ComputeSkinningArena* ComputeSkinningArenaPtr = nullptr;
        Passes::VisibilityBufferScenePass* VisibilityBufferScenePass = nullptr;
        Passes::DecalBufferPass* DecalBufferPass = nullptr;
        Passes::VSMRenderPass* VSMRenderPass = nullptr;
        Passes::VSMClusterCull* VSMClusterCull = nullptr;
        Passes::VSMShadowRaster* VSMShadowRaster = nullptr;
        Passes::SubsurfaceScatteringPass* SubsurfaceScatteringPass = nullptr;
        Passes::ScreenSpaceReflectionPass* SSRPass = nullptr;
        Passes::PlanarReflectionPass* PlanarReflectionPass = nullptr;
        Passes::FroxelFogPass* FroxelFogPass = nullptr;
        Passes::TransparentAndRefractionPass* TransparentAndRefractionPass = nullptr;
        Passes::SkyboxAndResolvePass* SkyboxAndResolvePass = nullptr;
        Passes::PostProcessPass* PostProcessPass = nullptr;
        Passes::ReflectionCapturePass* ReflectionCapturePass = nullptr;

        uint32_t RegisteredPassCount = 0;
    };

} // namespace Kite
