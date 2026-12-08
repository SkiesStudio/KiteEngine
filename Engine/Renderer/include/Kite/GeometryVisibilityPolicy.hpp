#pragma once

#include <Kite/Export.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    // =========================================================================
    // Engine-Wide Root Signature Register Space ABI (space0..space9, < 64 DWORDs)
    // =========================================================================
    enum class ShaderRegisterSpace : uint32_t {
        PerDrawAndView         = 0, // space0: root constants, per-draw/view CBVs, static samplers
        MaterialFixedSlots     = 1, // space1: fixed-slot material textures & samplers
        SharedSceneOrPassLocal = 2, // space2: shared IBL/shadow snapshots or standalone compute UAV/SRVs
        ClusteredLights        = 3, // space3: MultiLightBuffer & M23 ClusteredLightCulling grid/indices
        SecondaryGIAndProbes   = 4, // space4: GTAO, reflection probes, LTC, DDGI
        VolumetricFroxelFog    = 5, // space5: froxel integrated/media 3D textures
        HardwareSkinning       = 6, // space6: M19 g_SkinBonePalette StructuredBuffer<float4>
        VFXVertexPulling       = 7, // space7: M20 particle/ribbon buffers
        GeometryAndVisibility  = 8, // space8: UnifiedGeometryArena, GPUInstanceData, ClusterCut, VisBuffer
        BindlessMaterials      = 9  // space9: RHIBindlessRegistry typed Texture2D/Cube, Sampler, material heap
    };

    inline constexpr uint32_t ShaderRegisterSpaceCount = 10u;
    inline constexpr uint32_t MaxD3D12RootSignatureDwords = 64u;

    struct ShaderRegisterSpaceInfo {
        ShaderRegisterSpace Space = ShaderRegisterSpace::PerDrawAndView;
        const char* Name = "";
        const char* DomainOwner = "";
        const char* KeyBindings = "";
    };

    KITE_API const ShaderRegisterSpaceInfo& GetShaderRegisterSpaceInfo(ShaderRegisterSpace space);

    enum class M23PipelineFamily : uint8_t {
        ForwardPlusOpaque = 0,
        ForwardPlusTransparent,
        ComputeCulling,
        VisibilityRasterIndexed,
        VisibilityRasterMeshShader,
        VisibilityResolveCompute,
        ClusterLightCullingCompute,
        DecalTileCullCompute,
        DecalProjectCompute,
        VSMMarkPagesCompute,
        VSMClusterCullCompute,
        VSMShadowRasterSW,
        VSMShadowRasterHW,
        ComputeSkeletalSkinning
    };

    struct RootSignatureValidationResult {
        bool Valid = false;
        uint32_t RootDwords = 0;
        uint32_t DescriptorSetCount = 0;
        uint32_t UsedSpaceMask = 0;
        std::string Diagnostic;
    };

    KITE_API uint32_t GetAllowedRegisterSpaceMask(M23PipelineFamily family);
    KITE_API RootSignatureValidationResult ValidateM23PipelineRootSignature(const RHI::RHIAutoPipelineLayout& layout,
                                                                            M23PipelineFamily family);
    KITE_API RHI::RHIAutoPipelineLayout BuildReferenceM23PipelineLayout(M23PipelineFamily family);

    // =========================================================================
    // Effective-View, Skeletal, Material, and RT Route Policy (C23-11.1)
    // =========================================================================
    enum class EffectiveGeometryRoute : uint8_t {
        CPUForward = 0,
        GPUCulledIndexedIndirectLOD,
        VisibilityIndexedIndirect,
        VisibilityTaskMesh
    };

    enum class EffectiveIndirectCountMode : uint8_t {
        None = 0,
        FixedCount,
        HardwareCountBuffer
    };

    enum class EffectiveClusterLightingRoute : uint8_t {
        LegacyFixedArray = 0,
        ClusteredForwardPlus
    };

    enum class EffectiveMaterialBindingRoute : uint8_t {
        FixedSlotSpace1 = 0,
        BindlessSpace9
    };

    enum class EffectiveSkinningRoute : uint8_t {
        VertexShaderSpace6ForwardSharedDepth = 0,
        ComputeDeformedArenaVisBuffer
    };

    enum class RayTracingIntegrationMode : uint8_t {
        OffRasterFallback = 0,
        DeferredPendingM16RT,
        ActiveM16RT
    };

    enum class EffectiveProbeStorageMode : uint8_t {
        Cubemap = 0,
        Octahedral
    };

    enum class EffectiveDecalRoute : uint8_t {
        BypassedIdle = 0,
        NativeDBuffer,
        FallbackBaseSurface
    };

    enum class EffectiveShadowRoute : uint8_t {
        M23CascadedAndLocal = 0,
        VirtualShadowMaps
    };

    enum class DecalRayTracingRayKind : uint8_t {
        PrimaryCameraVisible = 0,
        SecondaryReflectionOrGI
    };

    struct DecalRayTracingHitPolicy {
        bool UseCameraDBufferOnReceiver = false;
        bool EvaluateHitGeometryOwnMaterial = true;
        bool RayTracingActive = false;
        std::string PolicyReason;
    };

    enum class MaterialVisibilityEligibility : uint8_t {
        EligibleBuiltInOpaque = 0,
        EligibleSupportedMaterialGraph,
        EligibleBuiltInCutout,
        FallbackForwardCutout,
        FallbackForwardTransparent,
        FallbackForwardUnsupportedGraph,
        FallbackForwardSkeletal,
        FallbackForwardCustomHLSL,
        FallbackForwardMultisample,
        FallbackForwardViewKind,
        FallbackForwardSubsurface
    };

    struct EffectiveRouteReport;

    const char* GeometryRouteName(EffectiveGeometryRoute route);
    const char* IndirectCountModeName(EffectiveIndirectCountMode mode);
    const char* ClusterLightingRouteName(EffectiveClusterLightingRoute route);
    const char* MaterialBindingRouteName(EffectiveMaterialBindingRoute route);
    const char* EffectiveSkinningRouteName(EffectiveSkinningRoute route);
    const char* RayTracingModeName(RayTracingIntegrationMode mode);
    KITE_API const char* ProbeStorageModeName(EffectiveProbeStorageMode mode);
    KITE_API const char* DecalRouteName(EffectiveDecalRoute route);
    KITE_API const char* ShadowRouteName(EffectiveShadowRoute route);

    struct ViewRoutePolicyInput {
        RenderViewKind ViewKind = RenderViewKind::Main;
        uint8_t EffectiveMSAASamples = 1;
        bool HasDepth = true;
        bool IsSubCapture = false;
        bool HasAdmittedMeshletProducts = false;
        bool HasSkeletalMeshes = false;
        bool HasDeformedVertexArena = false;
        bool HasIsolatedVSMState = false;
        bool HasNaniteDeformationOptInSkins = false;
        bool RequestClusteredLighting = false;
        bool RequestBindlessMaterials = false;
        bool RequestRayTracing = false;
        uint32_t ActiveDecalCount = 0;
        uint32_t BindlessTier = 1;
    };

    struct EffectiveViewRouteDecision {
        EffectiveGeometryRoute GeometryRoute = EffectiveGeometryRoute::CPUForward;
        EffectiveIndirectCountMode IndirectCountMode = EffectiveIndirectCountMode::None;
        EffectiveClusterLightingRoute LightingRoute = EffectiveClusterLightingRoute::LegacyFixedArray;
        EffectiveMaterialBindingRoute MaterialRoute = EffectiveMaterialBindingRoute::FixedSlotSpace1;
        EffectiveSkinningRoute SkinningRoute = EffectiveSkinningRoute::VertexShaderSpace6ForwardSharedDepth;
        RayTracingIntegrationMode RayTracingMode = RayTracingIntegrationMode::OffRasterFallback;
        EffectiveProbeStorageMode ProbeStorageMode = EffectiveProbeStorageMode::Cubemap;
        EffectiveDecalRoute DecalRoute = EffectiveDecalRoute::BypassedIdle;
        EffectiveShadowRoute ShadowRoute = EffectiveShadowRoute::M23CascadedAndLocal;

        bool VisibilityBufferActive = false;
        bool SharedDepthForwardArbitrationRequired = false;
        bool ReceiverSurfacePrepRequired = false;
        bool ForwardDepthPrepassRequired = false;

        std::string GeometryReason;
        std::string IndirectCountReason;
        std::string LightingReason;
        std::string MaterialReason;
        std::string SkinningReason;
        std::string RayTracingReason;
        std::string ProbeStorageReason;
        std::string DecalRouteReason;
        std::string ShadowRouteReason;
        std::vector<std::string> Diagnostics;

        KITE_API std::string ToSummaryString() const;
    };

    // Resolves the complete effective rendering route strictly before pass recording
    // without mutating authored SceneRenderSettings.
    KITE_API EffectiveViewRouteDecision ResolveEffectiveViewRoute(const RenderBackendPolicy& backendPolicy,
                                                         const SceneRenderSettings& authoredSettings,
                                                         const ViewRoutePolicyInput& input);

    // Resolves whether an intersection may consume camera-visible DBuffer decals vs
    // evaluating the hit geometry's own material directly (M24-C2.1 / M16 RT boundary).
    KITE_API DecalRayTracingHitPolicy ResolveDecalRayTracingHitPolicy(const EffectiveViewRouteDecision& route,
                                                             DecalRayTracingRayKind rayKind);

    KITE_API EffectiveRouteReport BuildEffectiveRouteReport(const EffectiveViewRouteDecision& route,
                                                 std::string probeStorageSummary = {});

    KITE_API MaterialVisibilityEligibility ClassifyMaterialVisibilityEligibility(const EffectiveViewRouteDecision& route,
                                                                        SurfaceType surface,
                                                                        bool isSkeletal,
                                                                        bool isCustomHLSL,
                                                                        bool isMaterialGraph,
                                                                        bool isSupportedBindlessGraph,
                                                                        bool isSubsurface = false,
                                                                        bool isNaniteDeformationOptIn = false,
                                                                        bool allowDeformedCutout = false);

    // =========================================================================
    // M23 RenderGraph Resource & Hybrid Ordering Contracts (C23-18.1)
    // =========================================================================
    namespace M23GraphContract {
        enum class M23GraphResourceRole : uint8_t {
            VisibilityAttachment = 0,
            SceneDepth,
            ConservativeHiZ,
            InstanceStream,
            UnifiedGeometryArena,
            ClusterGridOffsetsCounts,
            ClusterLightIndices,
            IndirectArgumentBuffer,
            IndirectCountBuffer,
            BindlessMaterialTable,
            DiagnosticReadback
        };

        enum class M23PassKind : uint8_t {
            InstanceUploadAndAdmission = 0,
            ClusterLightCulling,
            ClusterCutAndPhase1Cull,
            Phase1VisibilityRaster,
            BuildConservativeHiZ,
            Phase2RetestDeferred,
            Phase2VisibilityRaster,
            SoftwareVisibilityRaster,
            VisibilityDepthExport,
            ForwardFallbackAndSkeletalCoverage,
            ReceiverSurfacePrep,
            GatedM16RTTrace,
            VisibilityResolve,
            SharedIndirectSpecularResolve,
            TransparentForward,
            PostProcess,
            DiagnosticReadback
        };

        const char* RoleName(M23GraphResourceRole role);
        std::vector<BackendFeature> RequiredFeaturesForPass(M23PassKind kind);

        bool ValidateVisibilityTextureDesc(const RHI::RHITextureDesc& desc, std::string* outError = nullptr);
        RenderGraph::Resource ImportVisibilityAttachment(RenderGraph& graph,
                                                         std::string name,
                                                         const RHI::RHITexture& texture,
                                                         bool contentsDefined = false,
                                                         std::string* outError = nullptr);

        bool ValidateBufferRoleAccess(M23GraphResourceRole role,
                                      RHI::RHIAccess access,
                                      RenderGraph::Access mode,
                                      std::string* outError = nullptr);

        bool DeclareBufferRole(RenderGraph& graph,
                               std::string_view pass,
                               M23GraphResourceRole role,
                               RHI::RHIResourceLease lease,
                               RHI::RHIAccess access,
                               RenderGraph::Access mode,
                               bool contentsDefined = true,
                               std::string* outError = nullptr);

        KITE_API bool ValidateHybridPassOrder(const std::vector<M23PassKind>& order,
                                              const EffectiveViewRouteDecision& route,
                                              std::string& outError);

        enum class M28PassKind : uint8_t {
            VisibilityDepthExport = 0,
            Stage1VisExtract,
            PreOpaqueReceiverPrep,
            GTAO,
            DecalTileCull,
            DecalProject,
            ForwardOpaque,
            VisMaterialEvaluate,
            VisDeferredLighting,
            VisibilityResolve,
            MotionVectors,
            MotionVectorsVisComposite,
            TransparentAndRefraction,
            PostProcess
        };

        KITE_API bool ValidateM28PassOrder(const std::vector<M28PassKind>& order,
                                           const EffectiveViewRouteDecision& route,
                                           std::string& outError);

        enum class M29PassKind : uint8_t {
            VisibilityDepthExport = 0,
            Stage1VisExtract,
            PreOpaqueReceiverPrep,
            ForwardDepthPrepass,
            VSMMarkPages,
            VSMDirtyPyramid,
            VSMClusterCull,
            VSMShadowRaster,
            ForwardOpaque,
            VisMaterialEvaluate,
            VisDeferredLighting,
            PostProcess
        };

        KITE_API bool ValidateM29PassOrder(const std::vector<M29PassKind>& order,
                                           const EffectiveViewRouteDecision& route,
                                           std::string& outError);
    }

} // namespace Kite
