#include <Kite/RenderBackendPolicy.hpp>
#include <algorithm>
#include <utility>

namespace Kite {
    namespace {
        size_t Index(BackendFeature feature) { return static_cast<size_t>(feature); }
    }

    const char* BackendFeatureName(BackendFeature feature) {
        switch (feature) {
            case BackendFeature::Compute:              return "Compute";
            case BackendFeature::StorageTextures:      return "StorageTextures";
            case BackendFeature::TimestampQueries:     return "TimestampQueries";
            case BackendFeature::DescriptorSets:       return "DescriptorSets";
            case BackendFeature::HDRFormats:           return "HDRFormats";
            case BackendFeature::MSAA:                 return "MSAA";
            case BackendFeature::FXAA:                 return "FXAA";
            case BackendFeature::RayTracing:           return "RayTracing";
            case BackendFeature::IndexedIndirect:      return "IndexedIndirect";
            case BackendFeature::DrawIndirectCount:    return "DrawIndirectCount";
            case BackendFeature::VisibilityBuffer:     return "VisibilityBuffer";
            case BackendFeature::BindlessMaterials:    return "BindlessMaterials";
            case BackendFeature::MeshShaders:          return "MeshShaders";
            case BackendFeature::ClusteredForwardPlus: return "ClusteredForwardPlus";
            case BackendFeature::ProjectedDecals:          return "ProjectedDecals";
            case BackendFeature::OctahedralProbes:         return "OctahedralProbes";
            case BackendFeature::SoftwareRasterizer64:     return "SoftwareRasterizer64";
            case BackendFeature::VirtualGeometryStreaming: return "VirtualGeometryStreaming";
            case BackendFeature::VirtualShadowMaps:        return "VirtualShadowMaps";
            case BackendFeature::ComputeSkeletalNanite:     return "ComputeSkeletalNanite";
            case BackendFeature::Count:
            default:                                   return "Unknown";
        }
    }

    void RenderBackendPolicy::Set(BackendFeature feature, BackendFeatureState state, std::string reason) {
        m_Features[Index(feature)] = { state, std::move(reason) };
    }

    RenderBackendPolicy RenderBackendPolicy::FromBackend(RendererBackendType backend) {
        RenderBackendPolicy policy;
        switch (backend) {
            case RendererBackendType::ModernRHI_D3D12:
                policy.m_Backend = RHI::RHIType::Direct3D12;
                policy.m_BackendName = "Direct3D 12";
                policy.m_QualityTier = BackendQualityTier::Standard;
                break;
            case RendererBackendType::ModernRHI_Vulkan:
                policy.m_Backend = RHI::RHIType::Vulkan;
                policy.m_BackendName = "Vulkan 1.3";
                policy.m_QualityTier = BackendQualityTier::Standard;
                break;
            case RendererBackendType::None:
            default:
                policy.m_Backend = RHI::RHIType::None;
                policy.m_BackendName = "None";
                policy.m_QualityTier = BackendQualityTier::None;
                break;
        }

        const bool modern = policy.m_Backend == RHI::RHIType::Direct3D12 || policy.m_Backend == RHI::RHIType::Vulkan;
        policy.Set(BackendFeature::Compute, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "native compute path" : "compatibility backend has no renderer compute contract");
        policy.Set(BackendFeature::StorageTextures, modern ? BackendFeatureState::Native : BackendFeatureState::Disabled,
                   modern ? "native UAV/storage texture path" : "storage textures unavailable on compatibility backend");
        policy.Set(BackendFeature::TimestampQueries, modern ? BackendFeatureState::Native : BackendFeatureState::Unavailable,
                   modern ? "native timestamp query path" : "GPU timestamps unavailable on compatibility backend");
        policy.Set(BackendFeature::DescriptorSets, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "native descriptor-set path" : "legacy descriptor binding path");
        policy.Set(BackendFeature::HDRFormats, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "floating-point HDR targets" : "SDR framebuffer only");
        policy.Set(BackendFeature::MSAA, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "native multisample targets" : "single-sample compatibility target");
        policy.Set(BackendFeature::FXAA, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "native post-process FXAA" : "FXAA pass unavailable on compatibility renderer");
        policy.Set(BackendFeature::RayTracing, BackendFeatureState::Fallback,
                   "RT Off + raster fallback active; M16 RT pass deferred");
        policy.Set(BackendFeature::IndexedIndirect, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "native indexed indirect draw path" : "CPU indexed forward draw path");
        policy.Set(BackendFeature::DrawIndirectCount, modern ? BackendFeatureState::Native : BackendFeatureState::Unavailable,
                   modern ? "native DrawIndexedIndirectCount path" : "indirect count buffer unavailable on compatibility backend");
        policy.Set(BackendFeature::VisibilityBuffer, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "native integer visibility buffer and compute resolve" : "forward raster shading");
        policy.Set(BackendFeature::BindlessMaterials, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "space9 bindless descriptor table" : "fixed-slot material bindings");
        policy.Set(BackendFeature::MeshShaders, BackendFeatureState::Fallback,
                   modern ? "hardware mesh shaders gated until M23-H2 interface probe; indexed indirect visibility active"
                          : "mesh shaders unavailable on compatibility backend");
        policy.Set(BackendFeature::ClusteredForwardPlus, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "space3 clustered forward+ light grid" : "legacy fixed-array forward light list");
        policy.Set(BackendFeature::ProjectedDecals, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "tiled compute projected DBuffer decals" : "base surface fallback without DBuffer");
        policy.Set(BackendFeature::OctahedralProbes, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "octahedral reflection probe atlas cache" : "cubemap probe fallback");
        policy.Set(BackendFeature::SoftwareRasterizer64, modern ? BackendFeatureState::Fallback : BackendFeatureState::Unavailable,
                   modern ? "device probe required for SM 6.6 R64_UINT image vs buffer int64 atomics"
                          : "64-bit compute software rasterizer unavailable on compatibility backend");
        policy.Set(BackendFeature::VirtualGeometryStreaming, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "async VPAG virtual geometry page streaming" : "resident compatibility geometry only");
        policy.Set(BackendFeature::VirtualShadowMaps, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "R32_UINT storage atomics virtual shadow maps" : "M23 cascaded and local shadow fallback");
        policy.Set(BackendFeature::ComputeSkeletalNanite, modern ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   modern ? "compute-deformed skeletal VisBuffer arena" : "space6 forward skeletal skinning");

        policy.m_PassCapabilities.NativeRHI = modern;
        policy.m_PassCapabilities.Compute = modern;
        policy.m_PassCapabilities.StorageTextures = modern;
        policy.m_PassCapabilities.Timestamps = modern;
        policy.m_PassCapabilities.RayTracing = false;
        policy.m_PassCapabilities.IndexedIndirect = modern;
        policy.m_PassCapabilities.DrawIndirectCount = modern;
        policy.m_PassCapabilities.VisibilityBuffer = modern;
        policy.m_PassCapabilities.BindlessMaterials = modern;
        policy.m_PassCapabilities.MeshShaders = false;
        policy.m_PassCapabilities.ClusteredForwardPlus = modern;
        policy.m_PassCapabilities.ProjectedDecals = modern;
        policy.m_PassCapabilities.OctahedralProbes = modern;
        policy.m_PassCapabilities.SoftwareRasterizer64 = false;
        policy.m_PassCapabilities.VirtualGeometryStreaming = modern;
        policy.m_PassCapabilities.VirtualShadowMaps = modern;
        policy.m_PassCapabilities.ComputeSkeletalNanite = modern;
        return policy;
    }

    RenderBackendPolicy RenderBackendPolicy::FromDevice(const RHI::RHIDeviceCapabilities& capabilities) {
        RendererBackendType backend = RendererBackendType::None;
        switch (capabilities.ActiveBackend) {
            case RHI::RHIType::Direct3D12: backend = RendererBackendType::ModernRHI_D3D12; break;
            case RHI::RHIType::Vulkan: backend = RendererBackendType::ModernRHI_Vulkan; break;
            case RHI::RHIType::None: default: break;
        }
        auto policy = FromBackend(backend);
        const bool modern = policy.m_Backend == RHI::RHIType::Direct3D12 || policy.m_Backend == RHI::RHIType::Vulkan;
        const bool compute = modern && capabilities.SupportsComputeShaders;
        const bool timestamps = modern && capabilities.SupportsTimestampQueries;
        const bool descriptors = modern && capabilities.SupportsDescriptorSets;
        const bool storage = modern && capabilities.SupportsStorageTextures;
        policy.Set(BackendFeature::Compute, compute ? BackendFeatureState::Native : BackendFeatureState::Disabled,
                   compute ? "device exposes compute workgroups" : "device exposes no usable compute workgroups");
        policy.Set(BackendFeature::StorageTextures, storage ? BackendFeatureState::Native : BackendFeatureState::Disabled,
                   storage ? "device exposes compute UAV/storage path" : "device exposes no usable storage texture path");
        policy.Set(BackendFeature::TimestampQueries, timestamps ? BackendFeatureState::Native : BackendFeatureState::Unavailable,
                   timestamps ? "timestamp frequency is available" : "timestamp frequency is unavailable");
        policy.Set(BackendFeature::DescriptorSets, descriptors ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   descriptors ? "native descriptor sets are available" : "descriptor sets use compatibility bindings");
        policy.Set(BackendFeature::HDRFormats, capabilities.SupportsHDRFormats ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   capabilities.SupportsHDRFormats ? "device exposes floating-point HDR formats" : "device exposes SDR formats only");
        policy.Set(BackendFeature::MSAA, capabilities.SupportsMSAATargets ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   capabilities.SupportsMSAATargets ? "device exposes multisample targets" : "device exposes single-sample targets only");
        const bool indexedIndirect = modern && compute && capabilities.MaxDrawIndirectCount > 0;
        const bool drawIndirectCount = indexedIndirect && capabilities.SupportsDrawIndirectCount;
        const bool visibilityBuffer = modern && compute && storage && descriptors && capabilities.SupportsVisibilityBufferFormats;
        const bool bindlessMaterials = modern && descriptors && capabilities.IsBindlessSupported && capabilities.BindlessTier >= 1;
        const bool meshShaders = modern && capabilities.IsMeshShaderSupported && capabilities.SupportsMeshShaderInterface;
        const bool rayQueryReady = modern && compute && descriptors && bindlessMaterials &&
                                   capabilities.IsRayTracingSupported &&
                                   capabilities.SupportsRayQuery &&
                                   capabilities.SupportsShaderModel66 &&
                                   (capabilities.RayTracingTier >= 2u);
        const bool clusteredForwardPlus = modern && compute && descriptors;
        const bool projectedDecals = modern && compute && storage && descriptors;
        const bool octahedralProbes = modern && compute && storage && descriptors;
        const bool swRasterImage64 = modern && compute && storage && capabilities.SupportsShaderModel66 &&
                                     capabilities.SupportsInt64ImageAtomics && capabilities.SupportsR64UIntStorageTexture;
        const bool swRasterBuffer64 = modern && compute && capabilities.SupportsInt64BufferAtomics;
        const bool virtualGeoStreaming = modern && compute && storage && visibilityBuffer;
        const bool virtualShadowMaps = modern && compute && storage && descriptors &&
                                       capabilities.SupportsR32UIntStorageAtomics &&
                                       (capabilities.MaxTextureDimension2D >= 4096u);
        const bool computeSkeletalNanite = modern && compute && descriptors &&
                                           capabilities.SupportsVisibilityBufferFormats;

        policy.Set(BackendFeature::IndexedIndirect,
                   indexedIndirect ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   indexedIndirect ? "device supports compute-to-indexed-indirect command batches"
                                   : "indirect culling/commands unavailable; using CPU indexed forward");
        policy.Set(BackendFeature::DrawIndirectCount,
                   drawIndirectCount ? BackendFeatureState::Native
                                     : (indexedIndirect ? BackendFeatureState::Fallback : BackendFeatureState::Unavailable),
                   drawIndirectCount ? "device supports GPU DrawIndexedIndirectCount"
                                     : (indexedIndirect ? "GPU count buffer unavailable; using bounded FixedCount indirect mode"
                                                        : "indexed indirect unavailable"));
        policy.Set(BackendFeature::VisibilityBuffer,
                   visibilityBuffer ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   visibilityBuffer ? "device supports R32_UINT/RG32_UINT visibility targets and compute resolve"
                                    : "integer visibility buffer or compute resolve unavailable; using forward shading");
        policy.Set(BackendFeature::BindlessMaterials,
                   bindlessMaterials ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   bindlessMaterials ? "device supports bindless material tables (space9)"
                                     : "bindless descriptor indexing unavailable; using space1 fixed-slot bindings");
        policy.Set(BackendFeature::MeshShaders,
                   meshShaders ? BackendFeatureState::Native
                               : ((modern && capabilities.IsMeshShaderSupported) ? BackendFeatureState::Fallback : BackendFeatureState::Unavailable),
                   meshShaders ? "device and nri::MeshShaderInterface support Task/Mesh rasterization"
                               : ((modern && capabilities.IsMeshShaderSupported)
                                      ? "hardware mesh shaders present; indexed indirect visibility active until M23-H2 interface probe"
                                      : "hardware mesh shaders unavailable; using indexed indirect visibility"));
        policy.Set(BackendFeature::RayTracing,
                   rayQueryReady ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   rayQueryReady
                       ? "hardware SM 6.6 RayQuery Tier >= 2 active (D3D12/Vulkan NRI)"
                       : (capabilities.IsRayTracingSupported
                              ? "hardware RT present but RayQuery Tier >= 2 / SM 6.6 / bindless unmet; using raster fallback"
                              : "hardware RT unavailable; using raster fallback"));
        policy.Set(BackendFeature::ClusteredForwardPlus,
                   clusteredForwardPlus ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   clusteredForwardPlus ? "device supports compute clustered light culling (space3)"
                                        : "clustered light compute unavailable; using legacy fixed-array forward lights");
        policy.Set(BackendFeature::ProjectedDecals,
                   projectedDecals ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   projectedDecals ? "device supports compute tiled DBuffer decal projection"
                                   : "projected decals unavailable; using base surface fallback");
        policy.Set(BackendFeature::OctahedralProbes,
                   octahedralProbes ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   octahedralProbes ? "device supports octahedral probe prefiltering and sampling"
                                    : "octahedral probe storage unavailable; using cubemap probes");
        policy.Set(BackendFeature::SoftwareRasterizer64,
                   swRasterImage64 ? BackendFeatureState::Native
                                   : (swRasterBuffer64 ? BackendFeatureState::Fallback
                                                       : (modern ? BackendFeatureState::Unavailable : BackendFeatureState::Disabled)),
                   swRasterImage64 ? "device supports SM 6.6 native R64_UINT image atomic software rasterization"
                                   : (swRasterBuffer64 ? "R64_UINT image atomics unavailable; 64-bit RWByteAddressBuffer atomic fallback active"
                                                       : "64-bit integer atomics unavailable; hardware VisBuffer rasterization active"));
        policy.Set(BackendFeature::VirtualGeometryStreaming,
                   virtualGeoStreaming ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   virtualGeoStreaming ? "device supports async VPAG FixedSlotPagePool virtual geometry streaming"
                                       : "virtual geometry page streaming unavailable; using resident mesh fallback");
        policy.Set(BackendFeature::VirtualShadowMaps,
                   virtualShadowMaps ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   virtualShadowMaps ? "device supports R32_UINT storage atomics and >= 4K textures for Virtual Shadow Maps"
                                     : "R32_UINT storage atomics or >= 4K storage texture support unavailable; using M23 shadows");
        policy.Set(BackendFeature::ComputeSkeletalNanite,
                   computeSkeletalNanite ? BackendFeatureState::Native : BackendFeatureState::Fallback,
                   computeSkeletalNanite ? "device supports compute-deformed skeletal Nanite arena"
                                         : "compute skeletal VisBuffer arena unavailable; using space6 Forward+ skinning");

        policy.m_PassCapabilities.Compute = compute;
        policy.m_PassCapabilities.StorageTextures = storage;
        policy.m_PassCapabilities.Timestamps = timestamps;
        policy.m_PassCapabilities.RayTracing = rayQueryReady;
        policy.m_PassCapabilities.IndexedIndirect = indexedIndirect;
        policy.m_PassCapabilities.DrawIndirectCount = drawIndirectCount;
        policy.m_PassCapabilities.VisibilityBuffer = visibilityBuffer;
        policy.m_PassCapabilities.BindlessMaterials = bindlessMaterials;
        policy.m_PassCapabilities.MeshShaders = meshShaders;
        policy.m_PassCapabilities.ClusteredForwardPlus = clusteredForwardPlus;
        policy.m_PassCapabilities.ProjectedDecals = projectedDecals;
        policy.m_PassCapabilities.OctahedralProbes = octahedralProbes;
        policy.m_PassCapabilities.SoftwareRasterizer64 = swRasterImage64 || swRasterBuffer64;
        policy.m_PassCapabilities.VirtualGeometryStreaming = virtualGeoStreaming;
        policy.m_PassCapabilities.VirtualShadowMaps = virtualShadowMaps;
        policy.m_PassCapabilities.ComputeSkeletalNanite = computeSkeletalNanite;
        if (!modern) policy.m_QualityTier = BackendQualityTier::None;
        else if (compute && storage) policy.m_QualityTier = BackendQualityTier::Standard;
        return policy;
    }

    BackendFeatureDecision RenderBackendPolicy::GetDecision(BackendFeature feature) const { return m_Features[Index(feature)]; }
    bool RenderBackendPolicy::Supports(BackendFeature feature) const { return GetDecision(feature).State == BackendFeatureState::Native; }

    SceneRenderSettings RenderBackendPolicy::ResolveSettings(const SceneRenderSettings& authored) const {
        SceneRenderSettings resolved = authored;
        if (resolved.MSAASamples != 1u && resolved.MSAASamples != 2u &&
            resolved.MSAASamples != 4u && resolved.MSAASamples != 8u) {
            resolved.MSAASamples = 1u;
        }
        resolved.GTAOSliceCount = std::clamp(resolved.GTAOSliceCount, 2u, 8u);
        resolved.GTAOStepCount = std::clamp(resolved.GTAOStepCount, 2u, 8u);
        resolved.ContactShadowSteps = std::clamp(resolved.ContactShadowSteps, 8u, 32u);
        resolved.SSRMaxSteps = std::clamp(resolved.SSRMaxSteps, 16u, 96u);
        if (!Supports(BackendFeature::MSAA)) resolved.MSAASamples = 1;
        if (!Supports(BackendFeature::HDRFormats)) {
            resolved.EnableToneMapping = false;
            resolved.EnableBloom = false;
            resolved.EnableAutoExposure = false;
            resolved.EnableSSR = false;
            resolved.EnablePlanarReflections = false;
            resolved.EnableVolumetricFog = false;
            resolved.EnableSubsurfaceScattering = false;
        }
        if (!Supports(BackendFeature::FXAA)) resolved.EnableFXAA = false;
        if (!Supports(BackendFeature::Compute) || !Supports(BackendFeature::StorageTextures)) {
            resolved.EnableGTAO = false;
            resolved.EnableContactShadows = false;
            resolved.EnableSSR = false;
            resolved.HiZVisualizationLevel = -1;
            resolved.EnableVolumetricFog = false;
            resolved.EnableDDGI = false;
            resolved.EnableBloom = false;
            resolved.EnableAutoExposure = false;
        }
        if (resolved.MSAASamples > 1) {
            resolved.EnableGTAO = false;
            resolved.EnableContactShadows = false;
            resolved.EnableSSR = false;
            resolved.HiZVisualizationLevel = -1;
            resolved.EnablePlanarReflections = false;
            resolved.EnableVolumetricFog = false;
            resolved.EnableDDGI = false;
            resolved.EnableSubsurfaceScattering = false;
            resolved.EnableTAA = false;
        }
        if (resolved.EnableTAA) {
            resolved.EnableFXAA = false;
        }
        if (!Supports(BackendFeature::ClusteredForwardPlus)) resolved.EnableClusteredLighting = false;
        if (!Supports(BackendFeature::BindlessMaterials)) resolved.EnableBindlessMaterials = false;
        if (!Supports(BackendFeature::RayTracing) || resolved.ForceRayTracingRasterFallback) resolved.EnableRayTracing = false;
        resolved.MaxDecalsPerView = std::min(resolved.MaxDecalsPerView, 256u);
        if (!Supports(BackendFeature::ProjectedDecals)) resolved.EnableDecals = false;
        if (!Supports(BackendFeature::OctahedralProbes) &&
            resolved.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral) {
            resolved.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;
        }
        const bool canVis = Supports(BackendFeature::VisibilityBuffer) && Supports(BackendFeature::IndexedIndirect) && resolved.MSAASamples == 1u;
        const bool canInd = Supports(BackendFeature::IndexedIndirect);
        if (resolved.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader && !Supports(BackendFeature::MeshShaders)) {
            resolved.GeometryRouteMode = canVis ? GeometryVisibilityMode::VisibilityIndexed
                                                : (canInd ? GeometryVisibilityMode::GPUIndirectLOD : GeometryVisibilityMode::CPUForward);
        } else if (resolved.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed && !canVis) {
            resolved.GeometryRouteMode = canInd ? GeometryVisibilityMode::GPUIndirectLOD : GeometryVisibilityMode::CPUForward;
        } else if (resolved.GeometryRouteMode == GeometryVisibilityMode::GPUIndirectLOD && !canInd) {
            resolved.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        }
        resolved.VSMDirectionalClipmapCount = std::clamp(resolved.VSMDirectionalClipmapCount, 1u, 6u);
        resolved.VSMPhysicalPoolBudgetMB = std::clamp(resolved.VSMPhysicalPoolBudgetMB, 16u, 256u);
        resolved.VSMClipmap0WorldExtent = std::clamp(resolved.VSMClipmap0WorldExtent, 4.0f, 128.0f);
        resolved.VSMClipmapTransitionFraction = std::clamp(resolved.VSMClipmapTransitionFraction, 0.0f, 0.25f);
        resolved.VSMLocalLightMaxResolution = std::clamp(resolved.VSMLocalLightMaxResolution, 512u, kVSMLocalMaxVirtualDim);
        if (static_cast<uint32_t>(resolved.VSMFilter) > static_cast<uint32_t>(VSMFilterMode::SMRT)) {
            resolved.VSMFilter = VSMFilterMode::SoftPCF;
        }
        if (resolved.ForceM23Shadows || !resolved.EnableShadows || resolved.MSAASamples > 1u ||
            !Supports(BackendFeature::VirtualShadowMaps)) {
            resolved.EnableVirtualShadowMaps = false;
        }
        return resolved;
    }

    std::vector<std::string> RenderBackendPolicy::CollectFallbacks(const SceneRenderSettings& authored) const {
        const auto resolved = ResolveSettings(authored);
        std::vector<std::string> reasons;
        if (authored.MSAASamples != resolved.MSAASamples) {
            reasons.push_back(Supports(BackendFeature::MSAA)
                ? "msaa_clamped:unsupported_sample_count"
                : "msaa_disabled:single_sample_target");
        }
        if (authored.EnableToneMapping && !resolved.EnableToneMapping) reasons.push_back("tone_mapping_disabled:sdr_output");
        if (authored.EnableBloom && !resolved.EnableBloom) reasons.push_back("bloom_disabled:compute_or_hdr_unavailable");
        if (authored.EnableAutoExposure && !resolved.EnableAutoExposure) reasons.push_back("auto_exposure_disabled:compute_or_hdr_unavailable");
        const bool multisampled = resolved.MSAASamples > 1;
        const bool hasScreenCompute = Supports(BackendFeature::Compute) && Supports(BackendFeature::StorageTextures);
        const bool hasHDR = Supports(BackendFeature::HDRFormats);
        if (authored.EnableTAA && !resolved.EnableTAA) {
            reasons.push_back(multisampled ? "taa_motion_vectors_disabled:msaa_requires_single_sample" :
                                             "taa_disabled:compatibility_backend");
        }
        if (authored.EnableFXAA && !resolved.EnableFXAA) {
            reasons.push_back(resolved.EnableTAA
                ? "fxaa_suppressed_by_taa: mutual_exclusion_prevents_silent_stacking"
                : "fxaa_disabled:backend_unsupported");
        }
        if (authored.EnableGTAO && !resolved.EnableGTAO)
            reasons.push_back(hasScreenCompute ? "gtao_disabled:msaa_requires_single_sample" :
                                                 "gtao_disabled:compute_or_storage_unavailable");
        if (authored.EnableContactShadows && !resolved.EnableContactShadows)
            reasons.push_back(hasScreenCompute ? "contact_shadows_disabled:msaa_requires_single_sample" :
                                                 "contact_shadows_disabled:compute_or_storage_unavailable");
        if (multisampled && ((authored.EnableSSR && hasScreenCompute && hasHDR) ||
                            (authored.EnablePlanarReflections && hasHDR)))
            reasons.push_back("screen_reflections_disabled:msaa_requires_single_sample");
        if (authored.EnableSSR && !resolved.EnableSSR) {
            if (!hasScreenCompute) reasons.push_back("ssr_disabled:compute_or_storage_unavailable");
            else if (!hasHDR) reasons.push_back("ssr_disabled:linear_hdr_unavailable");
        }
        if (authored.EnablePlanarReflections && !resolved.EnablePlanarReflections && !hasHDR)
            reasons.push_back("planar_reflections_disabled:linear_hdr_unavailable");
        if (authored.HiZVisualizationLevel >= 0 && resolved.HiZVisualizationLevel < 0)
            reasons.push_back(hasScreenCompute ? "hiz_visualization_disabled:msaa_requires_single_sample" :
                                                 "hiz_visualization_disabled:compute_or_storage_unavailable");
        if (authored.EnableVolumetricFog && !resolved.EnableVolumetricFog)
            reasons.push_back(!hasHDR ? "volumetric_fog_disabled:linear_hdr_unavailable" :
                (hasScreenCompute ? "volumetric_fog_disabled:msaa_requires_single_sample" :
                                    "volumetric_fog_disabled:compute_or_storage_unavailable"));
        if (authored.EnableDDGI && !resolved.EnableDDGI)
            reasons.push_back(hasScreenCompute ? "ddgi_disabled:msaa_requires_single_sample" :
                                                 "ddgi_disabled:compute_or_storage_unavailable");
        if (authored.EnableSubsurfaceScattering && !resolved.EnableSubsurfaceScattering) {
            reasons.push_back(hasHDR ? "subsurface_scattering_disabled:msaa_requires_single_sample" :
                                       "subsurface_scattering_disabled:hdr_unavailable");
        }
        if (authored.EnableClusteredLighting && !resolved.EnableClusteredLighting) {
            reasons.push_back("clustered_lighting_disabled:compute_or_descriptors_unavailable");
        }
        if (authored.EnableBindlessMaterials && !resolved.EnableBindlessMaterials) {
            reasons.push_back("bindless_materials_disabled:bindless_unavailable");
        }
        if (authored.EnableRayTracing && !resolved.EnableRayTracing) {
            reasons.push_back((Supports(BackendFeature::RayTracing) && authored.ForceRayTracingRasterFallback)
                ? "ray_tracing_forced_raster_fallback"
                : "ray_tracing_deferred:m16_rt_gated_using_raster_fallback");
        }
        if (authored.EnableDecals && !resolved.EnableDecals) {
            reasons.push_back("projected_decals_disabled:compute_or_storage_unavailable");
        }
        if (authored.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral &&
            resolved.ProbeStorageMode != ReflectionProbeStorageMode::Octahedral) {
            reasons.push_back("octahedral_probes_downgraded:cubemap_fallback");
        }
        if (authored.GeometryRouteMode != resolved.GeometryRouteMode) {
            if (resolved.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed) {
                reasons.push_back("mesh_shaders_unavailable:using_visibility_indexed_indirect");
            } else if (resolved.GeometryRouteMode == GeometryVisibilityMode::GPUIndirectLOD) {
                reasons.push_back(multisampled ? "visibility_buffer_disabled:msaa_requires_single_sample"
                                               : "visibility_buffer_unavailable:using_gpu_indirect_lod");
            } else {
                reasons.push_back("gpu_indirect_unavailable:using_cpu_forward");
            }
        }
        if (authored.EnableVirtualShadowMaps && !resolved.EnableVirtualShadowMaps) {
            reasons.push_back("virtual_shadow_maps_downgraded:using_m23_csm_and_local");
        }
        return reasons;
    }

    std::vector<std::string> RenderBackendPolicy::CollectMaterialFeatureDiagnostics(
        const SceneRenderSettings& resolved,
        bool usesCustomShader,
        bool usesRefraction,
        bool usesSubsurface,
        bool usesAbsorptionOrDispersion) const {
        std::vector<std::string> diagnostics;
        const bool hasNative = (m_Backend == RHI::RHIType::Direct3D12 || m_Backend == RHI::RHIType::Vulkan);
        if (usesCustomShader) {
            if (!hasNative) {
                diagnostics.push_back("No active RHI device: Custom HLSL shaders require Direct3D 12 or Vulkan.");
            }
        }
        if (usesRefraction) {
            if (!hasNative) {
                diagnostics.push_back("Screen-space refraction requires Direct3D 12 or Vulkan.");
            } else if (resolved.MSAASamples > 1) {
                diagnostics.push_back("Screen-space refraction copy is disabled while viewport MSAA > 1x; falls back to alpha blending.");
            }
        }
        if (usesSubsurface) {
            if (!hasNative) {
                diagnostics.push_back("Separable subsurface scattering requires Direct3D 12 or Vulkan.");
            } else if (resolved.MSAASamples > 1) {
                diagnostics.push_back("Subsurface scattering requires single-sample rendering; disabled while viewport MSAA > 1x.");
            } else if (!resolved.EnableSubsurfaceScattering) {
                diagnostics.push_back("Subsurface scattering pass is disabled by the view's feature policy.");
            }
        }
        if (usesAbsorptionOrDispersion && !hasNative) {
            diagnostics.push_back("Volumetric Beer-Lambert absorption & dispersion require Direct3D 12 or Vulkan refraction.");
        }
        return diagnostics;
    }
}
