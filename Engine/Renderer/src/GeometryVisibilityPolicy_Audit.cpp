#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <algorithm>
#include <array>
#include <sstream>

namespace Kite {
    namespace M23GraphContract {
        const char* RoleName(M23GraphResourceRole role) {
            switch (role) {
                case M23GraphResourceRole::VisibilityAttachment:     return "VisibilityAttachment";
                case M23GraphResourceRole::SceneDepth:               return "SceneDepth";
                case M23GraphResourceRole::ConservativeHiZ:          return "ConservativeHiZ";
                case M23GraphResourceRole::InstanceStream:           return "InstanceStream";
                case M23GraphResourceRole::UnifiedGeometryArena:     return "UnifiedGeometryArena";
                case M23GraphResourceRole::ClusterGridOffsetsCounts: return "ClusterGridOffsetsCounts";
                case M23GraphResourceRole::ClusterLightIndices:      return "ClusterLightIndices";
                case M23GraphResourceRole::IndirectArgumentBuffer:   return "IndirectArgumentBuffer";
                case M23GraphResourceRole::IndirectCountBuffer:      return "IndirectCountBuffer";
                case M23GraphResourceRole::BindlessMaterialTable:    return "BindlessMaterialTable";
                case M23GraphResourceRole::DiagnosticReadback:       return "DiagnosticReadback";
                default:                                             return "UnknownM23Resource";
            }
        }

        std::vector<BackendFeature> RequiredFeaturesForPass(M23PassKind kind) {
            switch (kind) {
                case M23PassKind::ClusterLightCulling:
                    return { BackendFeature::ClusteredForwardPlus };
                case M23PassKind::ClusterCutAndPhase1Cull:
                case M23PassKind::Phase2RetestDeferred:
                    return { BackendFeature::Compute, BackendFeature::IndexedIndirect };
                case M23PassKind::Phase1VisibilityRaster:
                case M23PassKind::Phase2VisibilityRaster:
                case M23PassKind::VisibilityDepthExport:
                    return { BackendFeature::IndexedIndirect, BackendFeature::VisibilityBuffer };
                case M23PassKind::SoftwareVisibilityRaster:
                    return { BackendFeature::Compute, BackendFeature::SoftwareRasterizer64, BackendFeature::VisibilityBuffer };
                case M23PassKind::BuildConservativeHiZ:
                    return { BackendFeature::Compute, BackendFeature::StorageTextures };
                case M23PassKind::ReceiverSurfacePrep:
                case M23PassKind::VisibilityResolve:
                    return { BackendFeature::VisibilityBuffer, BackendFeature::Compute, BackendFeature::StorageTextures };
                case M23PassKind::GatedM16RTTrace:
                    return { BackendFeature::RayTracing };
                default:
                    return {};
            }
        }

        bool ValidateVisibilityTextureDesc(const RHI::RHITextureDesc& desc, std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            if (desc.SampleCount != 1u) {
                return fail("Visibility attachment requires single-sample (SampleCount == 1) target");
            }
            if (desc.Format != RHI::RHITextureFormat::R32_UINT && desc.Format != RHI::RHITextureFormat::RG32_UINT) {
                return fail("Visibility attachment requires R32_UINT or RG32_UINT integer format");
            }
            if (!(desc.Usage & RHI::RHITextureUsage::ColorAttachment) || !(desc.Usage & RHI::RHITextureUsage::ShaderResource)) {
                return fail("Visibility attachment must support ColorAttachment and ShaderResource usages");
            }
            return true;
        }

        RenderGraph::Resource ImportVisibilityAttachment(RenderGraph& graph,
                                                         std::string name,
                                                         const RHI::RHITexture& texture,
                                                         bool contentsDefined,
                                                         std::string* outError) {
            if (!texture.IsValid() || !texture.GetNative()) {
                if (outError) *outError = "Visibility texture is invalid or uninitialized";
                return UINT32_MAX;
            }
            if (!ValidateVisibilityTextureDesc(texture.GetDesc(), outError)) {
                return UINT32_MAX;
            }
            return graph.Import(std::move(name), texture.GetNative(), contentsDefined);
        }

        bool ValidateBufferRoleAccess(M23GraphResourceRole role,
                                      RHI::RHIAccess access,
                                      RenderGraph::Access mode,
                                      std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            if (access == RHI::RHIAccess::None) {
                return fail("Buffer role access cannot be None");
            }
            const bool isReadOnly = (mode == RenderGraph::Access::Read);
            switch (role) {
                case M23GraphResourceRole::UnifiedGeometryArena: {
                    const auto allowed = RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer |
                                         RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::CopyDest;
                    if ((access & ~allowed) != RHI::RHIAccess::None) {
                        return fail("UnifiedGeometryArena cannot be mutated as ShaderResourceStorage UAV during pass execution");
                    }
                    if (!isReadOnly && (access & RHI::RHIAccess::CopyDest) == RHI::RHIAccess::None) {
                        return fail("UnifiedGeometryArena write requires CopyDest admission");
                    }
                    return true;
                }
                case M23GraphResourceRole::IndirectArgumentBuffer:
                case M23GraphResourceRole::IndirectCountBuffer: {
                    if (isReadOnly) {
                        const auto allowed = RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::CopySource;
                        if ((access & ~allowed) != RHI::RHIAccess::None) {
                            return fail("Read of indirect buffer role requires ArgumentBuffer, ShaderResourceRead, or CopySource");
                        }
                    } else {
                        const auto allowed = RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest;
                        if ((access & ~allowed) != RHI::RHIAccess::None) {
                            return fail("Write to indirect buffer role requires ShaderResourceStorage or CopyDest");
                        }
                    }
                    return true;
                }
                case M23GraphResourceRole::ClusterGridOffsetsCounts:
                case M23GraphResourceRole::ClusterLightIndices:
                case M23GraphResourceRole::InstanceStream:
                case M23GraphResourceRole::BindlessMaterialTable: {
                    if (isReadOnly && (access & (RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest)) != RHI::RHIAccess::None) {
                        return fail("Read-only buffer role access cannot include Storage/CopyDest");
                    }
                    if (!isReadOnly && (access & (RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopyDest)) == RHI::RHIAccess::None) {
                        return fail("Writable buffer role requires ShaderResourceStorage or CopyDest");
                    }
                    return true;
                }
                case M23GraphResourceRole::DiagnosticReadback: {
                    if (mode == RenderGraph::Access::Read) {
                        const auto allowed = RHI::RHIAccess::HostRead | RHI::RHIAccess::CopySource;
                        if ((access & ~allowed) != RHI::RHIAccess::None) {
                            return fail("Read of DiagnosticReadback requires HostRead or CopySource");
                        }
                    } else if ((access & (RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceStorage)) == RHI::RHIAccess::None) {
                        return fail("Write to DiagnosticReadback requires CopyDest or ShaderResourceStorage");
                    }
                    return true;
                }
                default:
                    return fail("Texture-backed M23 resource role cannot be declared as a buffer");
            }
        }

        bool DeclareBufferRole(RenderGraph& graph,
                               std::string_view pass,
                               M23GraphResourceRole role,
                               RHI::RHIResourceLease lease,
                               RHI::RHIAccess access,
                               RenderGraph::Access mode,
                               bool contentsDefined,
                               std::string* outError) {
            if (!ValidateBufferRoleAccess(role, access, mode, outError)) {
                return false;
            }
            const bool ok = graph.DeclareBuffer(pass, std::move(lease), access, mode, contentsDefined, RoleName(role));
            if (!ok && outError) {
                *outError = graph.GetError();
            }
            return ok;
        }

        bool ValidateHybridPassOrder(const std::vector<M23PassKind>& order,
                                     const EffectiveViewRouteDecision& route,
                                     std::string& outError) {
            outError.clear();
            auto indexOf = [&](M23PassKind kind) -> int {
                for (size_t i = 0; i < order.size(); ++i) {
                    if (order[i] == kind) return static_cast<int>(i);
                }
                return -1;
            };
            const int uploadIdx = indexOf(M23PassKind::InstanceUploadAndAdmission);
            const int clusterIdx = indexOf(M23PassKind::ClusterLightCulling);
            const int cull1Idx = indexOf(M23PassKind::ClusterCutAndPhase1Cull);
            const int vis1Idx = indexOf(M23PassKind::Phase1VisibilityRaster);
            const int hizIdx = indexOf(M23PassKind::BuildConservativeHiZ);
            const int cull2Idx = indexOf(M23PassKind::Phase2RetestDeferred);
            const int vis2Idx = indexOf(M23PassKind::Phase2VisibilityRaster);
            const int swVisIdx = indexOf(M23PassKind::SoftwareVisibilityRaster);
            const int depthExportIdx = indexOf(M23PassKind::VisibilityDepthExport);
            const int fwdCovIdx = indexOf(M23PassKind::ForwardFallbackAndSkeletalCoverage);
            const int prepIdx = indexOf(M23PassKind::ReceiverSurfacePrep);
            const int rtIdx = indexOf(M23PassKind::GatedM16RTTrace);
            const int resolveIdx = indexOf(M23PassKind::VisibilityResolve);
            const int specIdx = indexOf(M23PassKind::SharedIndirectSpecularResolve);
            const int transIdx = indexOf(M23PassKind::TransparentForward);
            const int postIdx = indexOf(M23PassKind::PostProcess);

            if (rtIdx >= 0 && route.RayTracingMode != RayTracingIntegrationMode::ActiveM16RT) {
                outError = "GatedM16RTTrace cannot execute while RayTracingMode is Off or DeferredPendingM16RT";
                return false;
            }
            if (route.VisibilityBufferActive) {
                if (uploadIdx < 0 || resolveIdx < 0) {
                    outError = "Visibility route requires InstanceUploadAndAdmission and VisibilityResolve passes";
                    return false;
                }
                if (vis1Idx < 0 && vis2Idx < 0) {
                    outError = "Visibility route requires at least one visibility raster phase";
                    return false;
                }
                if (route.ReceiverSurfacePrepRequired && prepIdx < 0) {
                    outError = "Visibility route requires mandatory ReceiverSurfacePrep before resolve";
                    return false;
                }
                if (route.SharedDepthForwardArbitrationRequired && fwdCovIdx < 0) {
                    outError = "Skeletal space6 shared-depth view requires ForwardFallbackAndSkeletalCoverage pass";
                    return false;
                }
            }
            auto requireBefore = [&](int first, int second, const char* msg) -> bool {
                if (first >= 0 && second >= 0 && first >= second) {
                    outError = msg;
                    return false;
                }
                return true;
            };
            if (!requireBefore(uploadIdx, cull1Idx, "InstanceUploadAndAdmission must precede ClusterCutAndPhase1Cull") ||
                !requireBefore(cull1Idx, vis1Idx, "ClusterCutAndPhase1Cull must precede Phase1VisibilityRaster") ||
                !requireBefore(vis1Idx, hizIdx, "Phase1VisibilityRaster must precede BuildConservativeHiZ") ||
                !requireBefore(hizIdx, cull2Idx, "BuildConservativeHiZ must precede Phase2RetestDeferred") ||
                !requireBefore(cull2Idx, vis2Idx, "Phase2RetestDeferred must precede Phase2VisibilityRaster") ||
                !requireBefore(vis1Idx, prepIdx, "Visibility raster must precede ReceiverSurfacePrep") ||
                !requireBefore(vis2Idx, prepIdx, "Phase2VisibilityRaster must precede ReceiverSurfacePrep") ||
                !requireBefore(vis2Idx, swVisIdx, "Phase2VisibilityRaster must precede SoftwareVisibilityRaster") ||
                !requireBefore(swVisIdx, depthExportIdx, "SoftwareVisibilityRaster must precede VisibilityDepthExport") ||
                !requireBefore(depthExportIdx, fwdCovIdx, "VisibilityDepthExport must precede ForwardFallbackAndSkeletalCoverage") ||
                !requireBefore(depthExportIdx, prepIdx, "VisibilityDepthExport must precede ReceiverSurfacePrep") ||
                !requireBefore(depthExportIdx, resolveIdx, "VisibilityDepthExport must precede VisibilityResolve") ||
                !requireBefore(fwdCovIdx, prepIdx, "ForwardFallbackAndSkeletalCoverage must precede ReceiverSurfacePrep") ||
                !requireBefore(prepIdx, rtIdx, "ReceiverSurfacePrep must precede GatedM16RTTrace") ||
                !requireBefore(prepIdx, resolveIdx, "ReceiverSurfacePrep must precede VisibilityResolve") ||
                !requireBefore(clusterIdx, resolveIdx, "ClusterLightCulling must precede VisibilityResolve") ||
                !requireBefore(clusterIdx, transIdx, "ClusterLightCulling must precede TransparentForward") ||
                !requireBefore(rtIdx, resolveIdx, "GatedM16RTTrace must precede VisibilityResolve/shading") ||
                !requireBefore(resolveIdx, specIdx, "VisibilityResolve must precede SharedIndirectSpecularResolve") ||
                !requireBefore(specIdx, transIdx, "SharedIndirectSpecularResolve must precede TransparentForward") ||
                !requireBefore(resolveIdx, transIdx, "VisibilityResolve must precede TransparentForward") ||
                !requireBefore(transIdx, postIdx, "TransparentForward must precede PostProcess")) {
                return false;
            }
            if (route.LightingRoute == EffectiveClusterLightingRoute::ClusteredForwardPlus &&
                (resolveIdx >= 0 || transIdx >= 0) && clusterIdx < 0) {
                outError = "ClusteredForwardPlus route requires ClusterLightCulling producer before consumers";
                return false;
            }
            return true;
        }

        bool ValidateM28PassOrder(const std::vector<M28PassKind>& order,
                                  const EffectiveViewRouteDecision& route,
                                  std::string& outError) {
            outError.clear();
            auto indexOf = [&](M28PassKind kind) -> int {
                for (size_t i = 0; i < order.size(); ++i) {
                    if (order[i] == kind) return static_cast<int>(i);
                }
                return -1;
            };
            const int depthExportIdx = indexOf(M28PassKind::VisibilityDepthExport);
            const int stage1VisIdx = indexOf(M28PassKind::Stage1VisExtract);
            const int preIdx = indexOf(M28PassKind::PreOpaqueReceiverPrep);
            const int gtaoIdx = indexOf(M28PassKind::GTAO);
            const int tileCullIdx = indexOf(M28PassKind::DecalTileCull);
            const int decalProjIdx = indexOf(M28PassKind::DecalProject);
            const int fwdIdx = indexOf(M28PassKind::ForwardOpaque);
            const int visMatIdx = indexOf(M28PassKind::VisMaterialEvaluate);
            const int visLightIdx = indexOf(M28PassKind::VisDeferredLighting);
            const int resolveIdx = indexOf(M28PassKind::VisibilityResolve);
            const int velIdx = indexOf(M28PassKind::MotionVectors);
            const int mvCompIdx = indexOf(M28PassKind::MotionVectorsVisComposite);
            const int transIdx = indexOf(M28PassKind::TransparentAndRefraction);
            const int postIdx = indexOf(M28PassKind::PostProcess);

            auto requireBefore = [&](int first, int second, const char* msg) -> bool {
                if (first >= 0 && second >= 0 && first >= second) {
                    outError = msg;
                    return false;
                }
                return true;
            };

            if (route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
                if (preIdx < 0 || tileCullIdx < 0 || decalProjIdx < 0) {
                    outError = "NativeDBuffer decal route requires PreOpaqueReceiverPrep, DecalTileCull, and DecalProject";
                    return false;
                }
                if (route.VisibilityBufferActive && stage1VisIdx < 0) {
                    outError = "NativeDBuffer visibility route requires Stage1VisExtract";
                    return false;
                }
            } else if (stage1VisIdx >= 0 || tileCullIdx >= 0 || decalProjIdx >= 0) {
                outError = "Stage1VisExtract, DecalTileCull, and DecalProject must be bypassed when DecalRoute != NativeDBuffer";
                return false;
            }

            if (visMatIdx >= 0 || visLightIdx >= 0 || resolveIdx >= 0 || fwdIdx >= 0 ||
                gtaoIdx >= 0 || tileCullIdx >= 0 || decalProjIdx >= 0) {
                if (preIdx < 0 && route.VisibilityBufferActive && route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
                    outError = "Visibility decal route requires PreOpaqueReceiverPrep before resolve or screen-space passes";
                    return false;
                }
            }

            if (!requireBefore(depthExportIdx, stage1VisIdx, "VisibilityDepthExport must precede Stage1VisExtract") ||
                !requireBefore(depthExportIdx, preIdx, "VisibilityDepthExport must precede PreOpaqueReceiverPrep (post-M28 ordering)") ||
                !requireBefore(depthExportIdx, gtaoIdx, "VisibilityDepthExport must precede GTAO") ||
                !requireBefore(depthExportIdx, tileCullIdx, "VisibilityDepthExport must precede DecalTileCull") ||
                !requireBefore(depthExportIdx, decalProjIdx, "VisibilityDepthExport must precede DecalProject") ||
                !requireBefore(depthExportIdx, fwdIdx, "VisibilityDepthExport must precede ForwardOpaque") ||
                !requireBefore(depthExportIdx, visMatIdx, "VisibilityDepthExport must precede VisMaterialEvaluate") ||
                !requireBefore(depthExportIdx, resolveIdx, "VisibilityDepthExport must precede VisibilityResolve") ||
                !requireBefore(stage1VisIdx, gtaoIdx, "Stage1VisExtract must precede GTAO") ||
                !requireBefore(stage1VisIdx, tileCullIdx, "Stage1VisExtract must precede DecalTileCull") ||
                !requireBefore(stage1VisIdx, decalProjIdx, "Stage1VisExtract must precede DecalProject") ||
                !requireBefore(preIdx, gtaoIdx, "PreOpaqueReceiverPrep must precede GTAO") ||
                !requireBefore(preIdx, tileCullIdx, "PreOpaqueReceiverPrep must precede DecalTileCull") ||
                !requireBefore(preIdx, decalProjIdx, "PreOpaqueReceiverPrep must precede DecalProject") ||
                !requireBefore(preIdx, visMatIdx, "PreOpaqueReceiverPrep must precede VisMaterialEvaluate") ||
                !requireBefore(preIdx, resolveIdx, "PreOpaqueReceiverPrep must precede VisibilityResolve") ||
                !requireBefore(preIdx, fwdIdx, "PreOpaqueReceiverPrep must precede ForwardOpaque") ||
                !requireBefore(gtaoIdx, visMatIdx, "GTAO must precede VisMaterialEvaluate") ||
                !requireBefore(gtaoIdx, resolveIdx, "GTAO must precede VisibilityResolve") ||
                !requireBefore(gtaoIdx, fwdIdx, "GTAO must precede ForwardOpaque") ||
                !requireBefore(tileCullIdx, decalProjIdx, "DecalTileCull must precede DecalProject") ||
                !requireBefore(decalProjIdx, fwdIdx, "DecalProject must precede ForwardOpaque") ||
                !requireBefore(decalProjIdx, visMatIdx, "DecalProject must precede VisMaterialEvaluate") ||
                !requireBefore(decalProjIdx, resolveIdx, "DecalProject must precede VisibilityResolve") ||
                !requireBefore(decalProjIdx, velIdx, "DecalProject must precede MotionVectors") ||
                !requireBefore(visMatIdx, visLightIdx, "VisMaterialEvaluate must precede VisDeferredLighting") ||
                !requireBefore(visLightIdx, velIdx, "VisDeferredLighting must precede MotionVectors") ||
                !requireBefore(visLightIdx, mvCompIdx, "VisDeferredLighting must precede MotionVectorsVisComposite") ||
                !requireBefore(visLightIdx, transIdx, "VisDeferredLighting must precede TransparentAndRefraction") ||
                !requireBefore(resolveIdx, velIdx, "VisibilityResolve must precede MotionVectors") ||
                !requireBefore(fwdIdx, velIdx, "ForwardOpaque must precede MotionVectors") ||
                !requireBefore(velIdx, mvCompIdx, "MotionVectors must precede MotionVectorsVisComposite") ||
                !requireBefore(resolveIdx, transIdx, "VisibilityResolve must precede TransparentAndRefraction") ||
                !requireBefore(fwdIdx, transIdx, "ForwardOpaque must precede TransparentAndRefraction") ||
                !requireBefore(velIdx, postIdx, "MotionVectors must precede PostProcess") ||
                !requireBefore(mvCompIdx, postIdx, "MotionVectorsVisComposite must precede PostProcess") ||
                !requireBefore(transIdx, postIdx, "TransparentAndRefraction must precede PostProcess")) {
                return false;
            }
            return true;
        }

        bool ValidateM29PassOrder(const std::vector<M29PassKind>& order,
                                  const EffectiveViewRouteDecision& route,
                                  std::string& outError) {
            outError.clear();
            auto indexOf = [&](M29PassKind kind) -> int {
                for (size_t i = 0; i < order.size(); ++i) {
                    if (order[i] == kind) return static_cast<int>(i);
                }
                return -1;
            };
            const int depthExportIdx = indexOf(M29PassKind::VisibilityDepthExport);
            const int stage1VisIdx = indexOf(M29PassKind::Stage1VisExtract);
            const int preIdx = indexOf(M29PassKind::PreOpaqueReceiverPrep);
            const int fwdPreIdx = indexOf(M29PassKind::ForwardDepthPrepass);
            const int vsmMarkIdx = indexOf(M29PassKind::VSMMarkPages);
            const int vsmPyrIdx = indexOf(M29PassKind::VSMDirtyPyramid);
            const int vsmCullIdx = indexOf(M29PassKind::VSMClusterCull);
            const int vsmRastIdx = indexOf(M29PassKind::VSMShadowRaster);
            const int fwdIdx = indexOf(M29PassKind::ForwardOpaque);
            const int visMatIdx = indexOf(M29PassKind::VisMaterialEvaluate);
            const int visLightIdx = indexOf(M29PassKind::VisDeferredLighting);
            const int postIdx = indexOf(M29PassKind::PostProcess);

            auto requireBefore = [&](int first, int second, const char* msg) -> bool {
                if (first >= 0 && second >= 0 && first >= second) {
                    outError = msg;
                    return false;
                }
                return true;
            };

            if (route.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps) {
                if (vsmMarkIdx < 0) {
                    outError = "VirtualShadowMaps route requires VSMMarkPages";
                    return false;
                }
                if (route.DecalRoute == EffectiveDecalRoute::NativeDBuffer) {
                    if (fwdPreIdx >= 0) {
                        outError = "ForwardDepthPrepass must be disabled when NativeDBuffer PreOpaqueReceiverPrep runs";
                        return false;
                    }
                    if (preIdx < 0) {
                        outError = "NativeDBuffer VSM route requires PreOpaqueReceiverPrep before VSMMarkPages";
                        return false;
                    }
                } else if (fwdPreIdx < 0) {
                    outError = "Non-decal VSM route requires decoupled ForwardDepthPrepass before VSMMarkPages";
                    return false;
                }
                if (!requireBefore(depthExportIdx, fwdPreIdx, "VisibilityDepthExport must precede ForwardDepthPrepass") ||
                    !requireBefore(depthExportIdx, preIdx, "VisibilityDepthExport must precede PreOpaqueReceiverPrep") ||
                    !requireBefore(depthExportIdx, vsmMarkIdx, "VisibilityDepthExport must precede VSMMarkPages") ||
                    !requireBefore(stage1VisIdx, vsmMarkIdx, "Stage1VisExtract must precede VSMMarkPages") ||
                    !requireBefore(preIdx, vsmMarkIdx, "PreOpaqueReceiverPrep must precede VSMMarkPages") ||
                    !requireBefore(fwdPreIdx, vsmMarkIdx, "ForwardDepthPrepass must precede VSMMarkPages") ||
                    !requireBefore(vsmMarkIdx, vsmPyrIdx, "VSMMarkPages must precede VSMDirtyPyramid") ||
                    !requireBefore(vsmPyrIdx, vsmCullIdx, "VSMDirtyPyramid must precede VSMClusterCull") ||
                    !requireBefore(vsmCullIdx, vsmRastIdx, "VSMClusterCull must precede VSMShadowRaster") ||
                    !requireBefore(vsmMarkIdx, fwdIdx, "VSMMarkPages must precede ForwardOpaque") ||
                    !requireBefore(vsmRastIdx, fwdIdx, "VSMShadowRaster must precede ForwardOpaque") ||
                    !requireBefore(vsmMarkIdx, visLightIdx, "VSMMarkPages must precede VisDeferredLighting") ||
                    !requireBefore(vsmRastIdx, visLightIdx, "VSMShadowRaster must precede VisDeferredLighting") ||
                    !requireBefore(visMatIdx, visLightIdx, "VisMaterialEvaluate must precede VisDeferredLighting") ||
                    !requireBefore(visLightIdx, postIdx, "VisDeferredLighting must precede PostProcess") ||
                    !requireBefore(fwdIdx, postIdx, "ForwardOpaque must precede PostProcess")) {
                    return false;
                }
            } else if (fwdPreIdx >= 0 || vsmMarkIdx >= 0 || vsmPyrIdx >= 0 || vsmCullIdx >= 0 || vsmRastIdx >= 0) {
                outError = "VSM passes and ForwardDepthPrepass must be bypassed when ShadowRoute != VirtualShadowMaps";
                return false;
            }
            return true;
        }
    } // namespace M23GraphContract

} // namespace Kite
