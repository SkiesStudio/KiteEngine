#pragma once

#include "DDGIPass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "ShadowPass.hpp"
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GIService.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {
    class ClusterLightCuller;
    class CustomProgramCache;
    class MaterialTextureCache;
    class PerspectiveCamera;
    class RenderGraph;
    class RenderWorld;
    class ViewContext;
    class VirtualGeometryStreamer;
    class VirtualShadowMapManager;
    struct BlackboardAtmosphere;
    struct GIFrame;
    struct RenderViewOverrides;
    struct SceneRenderSettings;
    struct TemporalHistorySelection;
    namespace RHI {
        class RHIDevice;
        class RHIViewTargets;
    }
}

namespace Kite::Passes {
    class EnvironmentCoordinator;
    class ForwardOpaquePass;
    class SkyboxAndResolvePass;
    class VFXSimulationPass;
    class VFXViewPreparePass;
    class VFXTranslucentPass;

    struct SceneFrameState {
        SceneDrawList DrawList;
        bool QueuesPrepared = false;
        bool QueuesPrepareSucceeded = false;
        std::string QueuesPrepareError;
        bool MaterialGenerationObserved = false;

        ShadowResources Shadows{};
        LightingFrame Lighting{};
        RHI::RHISceneConstants SceneConstants{};
        ReflectionPublication ReflectionPub{};
        DDGIPlan DDGIPlanData{};
        SkinningFrameData Skinning{};

        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        RHI::RHIDevice* Device = nullptr;
        ViewContext* ViewCtx = nullptr;
        std::shared_ptr<RHI::RHIViewTargets> ViewTargets;
        MaterialTextureCache* MaterialTextures = nullptr;
        CustomProgramCache* ProgramCache = nullptr;
        SceneDrawListBuilder* DrawListBuilder = nullptr;
        ForwardOpaquePass* ForwardPass = nullptr;
        SkyboxAndResolvePass* SkyboxPass = nullptr;
        ShadowPass* ShadowsPass = nullptr;
        EnvironmentCoordinator* EnvCoordinator = nullptr;
        VFXSimulationPass* VFXSimPass = nullptr;
        VFXViewPreparePass* VFXViewPass = nullptr;
        VFXTranslucentPass* VFXPass = nullptr;
        uint64_t ActiveVFXViewKey = 0ull;
        GIFrame* LastGIFrame = nullptr;
        TemporalHistorySelection* TemporalSelection = nullptr;
        const RenderViewOverrides* ViewOverrides = nullptr;

        uint64_t DDGIHash = 0;
        uint64_t DDGIStartMatGen = 0;
        bool DDGIResetSeed = false;
        bool DDGINeedsClearPass = false;
        DDGIContract::DDGIScrollStep DDGIScrollStep{};
        GIFrame CurrentGIFrame{};

        RHI::RHITexture* OpaqueSceneColor = nullptr;
        RHI::RHITexture* OpaqueSceneDepth = nullptr;
        RHI::RHITexture* FroxelIntegratedTex = nullptr;
        RHI::RHITexture* ResolvedFogMediaTex = nullptr;
        RHI::RHITexture* DDGIIrradTex = nullptr;
        RHI::RHITexture* DDGIDistTex = nullptr;

        nri::Descriptor* ActiveForwardDDGICBV = nullptr;
        nri::Descriptor* TransparentFogCBV = nullptr;
        nri::Descriptor* AdditiveFogCBV = nullptr;
        nri::DescriptorSet* TransparentFogSet = nullptr;
        RHIVolumetricFogConstants ActiveFogConstants{};

        ClusterLightCuller* ClusterCuller = nullptr;
        bool UseClusteredLighting = false;
        nri::DescriptorSet* ActiveClusteredLightSet = nullptr;
        nri::DescriptorSet* ClusteredLightFallbackSet = nullptr;
        nri::Descriptor* ClusterHeaderSRV = nullptr;
        nri::Descriptor* ClusterGridSRV = nullptr;
        nri::Descriptor* ClusterIndicesSRV = nullptr;
        nri::Descriptor* ClusterLightsSRV = nullptr;

        CaptureFeedbackFilter FeedbackFilter{};
        bool CaptureActive = false;
        bool PlanarActive = false;
        bool ReverseWinding = false;
        bool CaptureLinearHdr = false;
        bool AllowCaptureTransparent = true;
        bool CopyRefraction = false;
        bool UseSSR = false;
        bool UsePlanarResolve = false;
        bool UseSSS = false;
        bool UseFog = false;
        bool UseGTAO = false;
        bool UseDDGI = false;
        bool UseVisibilityBuffer = false;
        bool UseRTShadows = false;
        RenderGraph::Resource RTShadowMaskRes = UINT32_MAX;
        uint32_t RTShadowMaskFlags = 0u;
        uint32_t RTShadowLocalKey0 = 0xFFFFFFFFu;
        uint32_t RTShadowLocalKey1 = 0xFFFFFFFFu;
        nri::Descriptor* RTShadowMaskSRV = nullptr;
        bool UseTAA = false;
        bool UseDecals = false;
        bool UseVSM = false;
        bool VFXDepthHistoryCopied = false;
        const BlackboardAtmosphere* Atmosphere = nullptr;
        VirtualShadowMapManager* ActiveVSMManager = nullptr;
        bool UseForwardDepthPrepass = false;
        bool ClearStage1Targets = false;
        bool DeferOpaqueBatchPrep = false;
        bool OpaqueBatchesPrepared = false;
        uint32_t OpaqueBatchPrepCount = 0u;
        RHI::RHITexture* Stage1ReceiverGeomNormal = nullptr;
        RHI::RHITexture* Stage1ReceiverLayerMask = nullptr;
        RenderGraph::Resource Stage1ReceiverGeomNormalRes = UINT32_MAX;
        RenderGraph::Resource Stage1ReceiverLayerMaskRes = UINT32_MAX;
        const RHI::RHITexture* DecalDBufferBaseColor = nullptr;
        const RHI::RHITexture* DecalDBufferNormal = nullptr;
        const RHI::RHITexture* DecalDBufferRoughMetal = nullptr;
        RenderGraph::Resource DecalDBufferBaseColorRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferNormalRes = UINT32_MAX;
        RenderGraph::Resource DecalDBufferRoughMetalRes = UINT32_MAX;

        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        uint32_t Width = 1;
        uint32_t Height = 1;
        float JitterX = 0.0f;
        float JitterY = 0.0f;

        uint32_t* DrawCallCount = nullptr;
        uint32_t* RenderedEntityCount = nullptr;
        uint64_t* StreamedTransformBytes = nullptr;
        uint32_t DispatchCount = 0;
        bool EnableBindlessMaterials = false;
        bool AnyBindlessGraphDraws = false;
        uint32_t BindlessGraphDrawCount = 0;
        uint32_t BindlessGraphFallbackCount = 0;
        const UnifiedGeometryArena* GeometryArena = nullptr;
        GPUInstanceStream* InstanceStream = nullptr;
        GPUInstanceStreamSlice InstanceSlice{};
        ComputeSkinningFrameSlice DeformedSkinSlice{};
        std::vector<uint8_t> HandledInstancedBatches;
        VirtualGeometrySceneBindings VGBindings{};
        const VirtualGeometryStreamer* VGStreamer = nullptr;

        BuiltinMaterialBindContext BuildBuiltinBindContext() const;
        SceneDrawPrepareContext BuildDrawPrepareContext() const;
        bool PrepareSceneQueues(RenderGraph& graph);
        bool DeclareForwardPassReads(RenderGraph& graph, const char* passName) const;
        bool PrepareDDGI(RenderGraph& graph,
                         DDGIPass& ddgiPass,
                         DDGICaptureRecordInputs& outCaptureInputs,
                         DDGIGraphBindingInputs& outGraphBindings);
        void ObserveMaterialGenerationOnce();
    };
}
