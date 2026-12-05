#include "RHISceneRendererPasses.hpp"
#include "RHISceneRendererFrameState.hpp"
#include "Passes/CaptureCoordinator.hpp"
#include "Passes/ClusterLightCullPass.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/VSMRenderPass.hpp"
#include "Passes/VSMClusterCull.hpp"
#include "Passes/VSMShadowRaster.hpp"
#include "Passes/DDGIPass.hpp"
#include "Passes/EnvironmentCoordinator.hpp"
#include "Passes/ForwardOpaquePass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/GTAOPass.hpp"
#include "Passes/GeometrySurfacePass.hpp"
#include "Passes/HiZGenerationPass.hpp"
#include "Passes/PlanarReflectionPass.hpp"
#include "Passes/PostProcessPass.hpp"
#include "Passes/ReflectionCapturePass.hpp"
#include "Passes/SceneDrawListBuilder.hpp"
#include "Passes/SceneFrameState.hpp"
#include "Passes/ScreenSpaceReflectionPass.hpp"
#include "Passes/ShadowPass.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/SubsurfaceScatteringPass.hpp"
#include "Passes/TransparentAndRefractionPass.hpp"
#include "Passes/VisibilityBufferScenePass.hpp"
#include "Passes/VFXSimulationPass.hpp"
#include "Passes/VFXViewPreparePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/SceneLighting.hpp>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>

namespace Kite {
    using namespace RHI;
    static_assert(MaxLightingPointLights == MAX_POINT_LIGHTS && MaxLightingSpotLights == MAX_SPOT_LIGHTS);
    static_assert(MaxLightingRectLights == sizeof(RHIMultiLightBufferData{}.RectLights) / sizeof(RHIGPURectLight));


    bool RHISceneRenderer::PlanFrameTransientIntermediates(FrameRecordState& s) {
        const auto& [
            world, reflectionFrame, physicsScene,
            colorTarget, colorRTV, useMSAA, useToneMap, useFXAA,
            activeSampleCount, sceneTargetTexture, sceneTargetRTV, sceneDepthTexture,
            sceneDepthDSV, sceneTargetFormat, activePipeline,
            projZO, viewProjZO, unjitteredViewProjZO, giFrame, capabilities,
            clearMode, viewportPixelRect, requestRayTracing
        ] = s.inputs;
        ViewContext& viewCtx = s.viewCtx;
        const auto& viewTargets = s.viewTargets;
        RenderGraph& graph = s.graph;
        const auto& view = viewCtx.GetInput();
        const auto& camera = view.Camera;
        const auto& settings = view.Settings;
        const auto width = view.Width;
        const auto height = view.Height;
        const auto jitterX = view.Jitter.x;
        const auto jitterY = view.Jitter.y;
        const auto& captureActive = s.captureActive;
        const auto& planarActive = s.planarActive;
        const auto& useTransientIntermediates = s.useTransientIntermediates;
        const auto& useDecals = s.useDecals;
        const auto& useGTAO = s.useGTAO;
        const auto& useSSS = s.useSSS;
        const auto& useSSR = s.useSSR;
        const auto& useHiZVisual = s.useHiZVisual;
        const auto& usePlanarResolve = s.usePlanarResolve;
        const auto& useFog = s.useFog;
        const auto& copyRefraction = s.copyRefraction;
        const auto& copyVFXDepth = s.copyVFXDepth;
        const auto& useBloom = s.useBloom;
        const auto& useAutoExposure = s.useAutoExposure;
        const auto& useTAA = s.useTAA;
        const auto& useSurfaceNormalPrepass = s.useSurfaceNormalPrepass;
        const auto& usePostOpaqueSurfaceNormal = s.usePostOpaqueSurfaceNormal;
        const auto& postOpaqueNeedsOwnDepth = s.postOpaqueNeedsOwnDepth;
        const auto& preTransparentSwaps = s.preTransparentSwaps;
        const auto& needsTransientOpaqueDepth = s.needsTransientOpaqueDepth;
        const auto& needsTransientOpaqueColor = s.needsTransientOpaqueColor;
        const auto& needsTransientFXAA = s.needsTransientFXAA;
        const auto& wantVisBufferGBuffer = s.wantVisBufferGBuffer;
        const auto& wantVisBufferSW = s.wantVisBufferSW;
        const auto& swUsesBufferFallback = s.swUsesBufferFallback;
        const auto& decalHashActiveThisFrame = s.decalHashActiveThisFrame;
        const auto& decalCorrespondenceTex = s.decalCorrespondenceTex;
        auto& stage1GeomNormalTex = s.stage1GeomNormalTex;
        auto& stage1LayerMaskTex = s.stage1LayerMaskTex;
        auto& decalDBufferBaseColorTex = s.decalDBufferBaseColorTex;
        auto& decalDBufferNormalTex = s.decalDBufferNormalTex;
        auto& decalDBufferRoughMetalTex = s.decalDBufferRoughMetalTex;
        auto& ssrColorTargets = s.ssrColorTargets;
        auto& bloomTargets = s.bloomTargets;
        auto& visGBufferTex = s.visGBufferTex;
        auto& visBuffer64ImageTex = s.visBuffer64ImageTex;
        auto& visBuffer64Buf = s.visBuffer64Buf;

        auto& activeTransientScope = s.activeTransientScope;
        auto& transientGuard = s.transientGuard;

        if (useTransientIntermediates) {
            using TGraph = RenderTransientGraph;
            using TUsage = TGraph::Usage;
            using TAccess = TGraph::Access;
            using TLoad = TGraph::Load;

            TGraph tgraph;
            const auto sceneColorFmt = FromNRIFormat(sceneTargetFormat);
            const auto depthFmt = FromNRIFormat(m_CurrentDepthFormat);
            const auto displayColorFmt = FromNRIFormat(m_CurrentColorFormat);
            const RHITextureUsage kAliasedHDRUsage =
                RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment | RHITextureUsage::Storage;

            constexpr TGraph::Resource kInvalidTRes = UINT32_MAX;
            TGraph::Resource resOpaqueColor = kInvalidTRes;
            TGraph::Resource resOpaqueDepth = kInvalidTRes;
            TGraph::Resource resStage1GeomNormal = kInvalidTRes;
            TGraph::Resource resStage1LayerMask = kInvalidTRes;
            TGraph::Resource resDBufferBaseColor = kInvalidTRes;
            TGraph::Resource resDBufferNormal = kInvalidTRes;
            TGraph::Resource resDBufferRoughMetal = kInvalidTRes;
            std::array<TGraph::Resource, 4> resVisGBuffers{ kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes };
            TGraph::Resource resVisBuffer64 = kInvalidTRes;
            TGraph::Resource resSSSTemp = kInvalidTRes;
            TGraph::Resource resScreenStorage = kInvalidTRes;
            TGraph::Resource resFXAA = kInvalidTRes;
            std::array<TGraph::Resource, 4> resSSRColors{kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes};
            std::array<TGraph::Resource, 6> resBloomLevels{kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes, kInvalidTRes};

            auto addTransientTex = [&](std::string name, RHITextureDesc desc, bool allowAlias = true) {
                const uint64_t bpp = (desc.Format == RHITextureFormat::RGBA16_FLOAT || desc.Format == RHITextureFormat::R64_UINT) ? 8ull :
                                     desc.Format == RHITextureFormat::RGBA32_FLOAT ? 16ull : 4ull;
                const uint64_t estBytes = static_cast<uint64_t>(std::max(desc.Width, 1u)) *
                                          static_cast<uint64_t>(std::max(desc.Height, 1u)) * bpp;
                return tgraph.AddResource({ std::move(name), TGraph::Kind::TransientTexture, std::move(desc), {estBytes, 1, 1, 0, false}, false, allowAlias });
            };

            if (useDecals) {
                auto normDesc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::RGBA16_FLOAT, "Transient_Stage1GeomNormal");
                normDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                                 RHITextureUsage::Storage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resStage1GeomNormal = addTransientTex("Stage1GeomNormal", std::move(normDesc), true);

                auto maskDesc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::R32_UINT, "Transient_Stage1LayerMask");
                maskDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                                 RHITextureUsage::Storage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resStage1LayerMask = addTransientTex("Stage1LayerMask", std::move(maskDesc), true);

                auto dbBaseDesc = RHITextureDesc::StorageTexture2D(width, height, kDBufferBaseColorFormat, "Transient_DBufferBaseColor");
                dbBaseDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                   RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resDBufferBaseColor = addTransientTex("DBufferBaseColor", std::move(dbBaseDesc), true);

                auto dbNormDesc = RHITextureDesc::StorageTexture2D(width, height, kDBufferNormalFormat, "Transient_DBufferNormal");
                dbNormDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                   RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resDBufferNormal = addTransientTex("DBufferNormal", std::move(dbNormDesc), true);

                auto dbRoughDesc = RHITextureDesc::StorageTexture2D(width, height, kDBufferRoughMetalWeightFormat, "Transient_DBufferRoughMetal");
                dbRoughDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                    RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resDBufferRoughMetal = addTransientTex("DBufferRoughMetal", std::move(dbRoughDesc), true);
            }

            if (needsTransientOpaqueColor) {
                auto desc = RHITextureDesc::RenderTarget2D(width, height, sceneColorFmt, "Transient_OpaqueColor");
                desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                             RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resOpaqueColor = addTransientTex("OpaqueColor", std::move(desc));
            }
            if (needsTransientOpaqueDepth) {
                auto desc = RHITextureDesc::DepthStencil2D(width, height, depthFmt, "Transient_OpaqueDepth");
                desc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource |
                             RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                resOpaqueDepth = addTransientTex("OpaqueDepth", std::move(desc));
            }
            if (wantVisBufferGBuffer) {
                const std::array<RHITextureFormat, 4> gbFmts = {
                    kVisGBuffer0Format, kVisGBuffer1Format, kVisGBuffer2Format, kVisGBuffer3Format
                };
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    auto gbDesc = RHITextureDesc::StorageTexture2D(
                        width, height, gbFmts[gi],
                        "Transient_VisGBuffer" + std::to_string(gi));
                    gbDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                                   RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                    resVisGBuffers[gi] = addTransientTex("VisGBuffer" + std::to_string(gi), std::move(gbDesc));
                }
            }
            if (wantVisBufferSW) {
                if (swUsesBufferFallback) {
                    auto bufDesc = VisBufferSWRasterizer::MakeTransientBufferDesc(
                        width, height, "Transient_VisBuffer64Buf");
                    const uint64_t estBytes = ComputeVisBuffer64SwizzledElementCount(width, height) * sizeof(uint64_t);
                    resVisBuffer64 = tgraph.AddResource({
                        "VisBuffer64",
                        TGraph::Kind::TransientBuffer,
                        std::move(bufDesc),
                        { estBytes, 1, 1, 0, false },
                        false,
                        true
                    });
                } else {
                    auto imgDesc = VisBufferSWRasterizer::MakeTransientImageDesc(
                        width, height, "Transient_VisBuffer64");
                    resVisBuffer64 = addTransientTex("VisBuffer64", std::move(imgDesc), true);
                }
            }
            if (useSSS) {
                auto desc = RHITextureDesc::RenderTarget2D(width, height, RHITextureFormat::RGBA16_FLOAT, "Transient_SSSTemp");
                desc.Usage = kAliasedHDRUsage;
                resSSSTemp = addTransientTex("SubsurfaceTemp", std::move(desc));
            }
            if (useSSR) {
                auto desc = RHITextureDesc::StorageTexture2D(
                    width, height,
                    viewTargets->GetDesc().HDR ? RHITextureFormat::RGBA16_FLOAT : displayColorFmt,
                    "Transient_ScreenStorage");
                desc.Usage = kAliasedHDRUsage;
                resScreenStorage = addTransientTex("ScreenStorage", std::move(desc));
                for (uint32_t level = 0; level < 4u; ++level) {
                    const uint32_t lw = std::max(1u, width >> (level + 1u));
                    const uint32_t lh = std::max(1u, height >> (level + 1u));
                    auto cDesc = RHITextureDesc::StorageTexture2D(lw, lh, RHITextureFormat::RGBA16_FLOAT,
                        "Transient_SSRColor" + std::to_string(level));
                    cDesc.Usage = kAliasedHDRUsage;
                    resSSRColors[level] = addTransientTex("SSRColor" + std::to_string(level), std::move(cDesc));
                }
            }
            if (useBloom) {
                for (uint32_t level = 0; level < 6u; ++level) {
                    uint32_t bw = 1u, bh = 1u;
                    RHIViewTargets::ComputeBloomExtent(width, height, level, bw, bh);
                    auto bDesc = RHITextureDesc::StorageTexture2D(bw, bh, RHITextureFormat::RGBA16_FLOAT,
                        "Transient_Bloom" + std::to_string(level));
                    bDesc.Usage = kAliasedHDRUsage;
                    resBloomLevels[level] = addTransientTex("Bloom" + std::to_string(level), std::move(bDesc));
                }
            }
            if (needsTransientFXAA) {
                const auto outputExtent = view.OutputDisplayExtent();
                auto desc = RHITextureDesc::RenderTarget2D(outputExtent.x, outputExtent.y, displayColorFmt, "Transient_FXAA");
                resFXAA = addTransientTex("FXAA", std::move(desc));
            }

            TGraph::PassId lastPass = UINT32_MAX;
            auto addSeqPass = [&](std::string name, std::vector<TGraph::Use> uses) {
                if (uses.empty()) return;
                std::vector<TGraph::PassId> deps;
                if (lastPass != UINT32_MAX) deps.push_back(lastPass);
                lastPass = tgraph.AddPass({ std::move(name), std::move(uses), std::move(deps) });
            };

            const bool canPingPongPreTransp = useToneMap || (useFXAA && needsTransientFXAA && !useBloom && !useTAA && !useAutoExposure);
            const bool forwardWritesOpaqueColor = needsTransientOpaqueColor &&
                (canPingPongPreTransp ? (preTransparentSwaps % 2u == 1u) : (preTransparentSwaps >= 1u));

            if (wantVisBufferSW && resVisBuffer64 != kInvalidTRes) {
                addSeqPass("VisBufferSWRaster", {
                    { resVisBuffer64, TUsage::Storage, TAccess::Write, TLoad::None }
                });
                addSeqPass("VisBufferDepthExport", {
                    { resVisBuffer64,
                      swUsesBufferFallback ? TUsage::ShaderResource : TUsage::Storage,
                      swUsesBufferFallback ? TAccess::Read : TAccess::ReadWrite,
                      TLoad::None }
                });
            }

            if (useDecals && resStage1GeomNormal != kInvalidTRes && resStage1LayerMask != kInvalidTRes) {
                addSeqPass("Stage1Write", {
                    { resStage1GeomNormal, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear },
                    { resStage1LayerMask, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear }
                });
                if (useGTAO) {
                    if (resOpaqueDepth != kInvalidTRes) {
                        addSeqPass("Stage1GTAODepthCopy", {
                            { resOpaqueDepth, TUsage::CopyDest, TAccess::Write, TLoad::None }
                        });
                    }
                    std::vector<TGraph::Use> gtaoReadUses{
                        { resStage1GeomNormal, TUsage::ShaderResource, TAccess::Read }
                    };
                    if (resOpaqueDepth != kInvalidTRes) {
                        gtaoReadUses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                    }
                    addSeqPass("Stage1GTAORead", std::move(gtaoReadUses));
                }
                if (resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                    resDBufferRoughMetal != kInvalidTRes) {
                    std::vector<TGraph::Use> s2Uses{
                        { resStage1GeomNormal, TUsage::ShaderResource, TAccess::Read },
                        { resStage1LayerMask, TUsage::ShaderResource, TAccess::Read },
                        { resDBufferBaseColor, TUsage::Storage, TAccess::Write, TLoad::None },
                        { resDBufferNormal, TUsage::Storage, TAccess::Write, TLoad::None },
                        { resDBufferRoughMetal, TUsage::Storage, TAccess::Write, TLoad::None }
                    };
                    if (useGTAO && resOpaqueDepth != kInvalidTRes) {
                        s2Uses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                    }
                    addSeqPass("Stage2DecalProject", std::move(s2Uses));
                }
            }
            if (useSurfaceNormalPrepass && resOpaqueDepth != kInvalidTRes) {
                addSeqPass("PreOpaqueDepthWrite", { { resOpaqueDepth, TUsage::DepthAttachment, TAccess::Write, TLoad::Clear } });
                addSeqPass("PreOpaqueDepthRead", { { resOpaqueDepth, TUsage::ShaderResource, TAccess::Read } });
            }

            bool simFXAAWritten = false;
            {
                std::vector<TGraph::Use> opqUses;
                if ((useSurfaceNormalPrepass || (useDecals && useGTAO)) && resOpaqueDepth != kInvalidTRes) {
                    opqUses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                }
                if (useDecals && resStage1GeomNormal != kInvalidTRes && resStage1LayerMask != kInvalidTRes) {
                    opqUses.push_back({ resStage1GeomNormal, TUsage::ShaderResource, TAccess::Read });
                    opqUses.push_back({ resStage1LayerMask, TUsage::ShaderResource, TAccess::Read });
                    if (resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                        resDBufferRoughMetal != kInvalidTRes) {
                        opqUses.push_back({ resDBufferBaseColor, TUsage::ShaderResource, TAccess::Read });
                        opqUses.push_back({ resDBufferNormal, TUsage::ShaderResource, TAccess::Read });
                        opqUses.push_back({ resDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read });
                    }
                }
                if (forwardWritesOpaqueColor && resOpaqueColor != kInvalidTRes) {
                    opqUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                } else if (!useToneMap && resFXAA != kInvalidTRes) {
                    opqUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                addSeqPass("Opaque", std::move(opqUses));
            }

            if (wantVisBufferGBuffer && resVisGBuffers[0] != kInvalidTRes) {
                addSeqPass("VisBinClassify", {
                    { resVisGBuffers[2], TUsage::Storage, TAccess::Write, TLoad::None }
                });
                std::vector<TGraph::Use> matUses = {
                    { resVisGBuffers[0], TUsage::Storage, TAccess::Write, TLoad::None },
                    { resVisGBuffers[1], TUsage::Storage, TAccess::Write, TLoad::None },
                    { resVisGBuffers[2], TUsage::Storage, TAccess::ReadWrite, TLoad::None },
                    { resVisGBuffers[3], TUsage::Storage, TAccess::Write, TLoad::None }
                };
                if (useDecals && resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                    resDBufferRoughMetal != kInvalidTRes) {
                    matUses.push_back({ resDBufferBaseColor, TUsage::ShaderResource, TAccess::Read });
                    matUses.push_back({ resDBufferNormal, TUsage::ShaderResource, TAccess::Read });
                    matUses.push_back({ resDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("VisMaterialEvaluate", std::move(matUses));

                std::vector<TGraph::Use> lightUses;
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    lightUses.push_back({ resVisGBuffers[gi], TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("VisDeferredLighting", std::move(lightUses));
            }
            if (usePostOpaqueSurfaceNormal && useDecals &&
                resDBufferBaseColor != kInvalidTRes && resDBufferNormal != kInvalidTRes &&
                resDBufferRoughMetal != kInvalidTRes) {
                addSeqPass("SurfaceNormalPostVis", {
                    { resDBufferBaseColor, TUsage::ShaderResource, TAccess::Read },
                    { resDBufferNormal, TUsage::ShaderResource, TAccess::Read },
                    { resDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read }
                });
            }

            bool depthPopulatedAfterOpaque = false;
            auto ensurePostOpaqueDepthReady = [&](const char* tag) {
                if (resOpaqueDepth == kInvalidTRes || !postOpaqueNeedsOwnDepth || depthPopulatedAfterOpaque) return;
                depthPopulatedAfterOpaque = true;
                addSeqPass(std::string(tag) + "_DepthCopy", { { resOpaqueDepth, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            };
            auto pushPostOpaqueDepthRead = [&](std::vector<TGraph::Use>& uses) {
                if (resOpaqueDepth != kInvalidTRes && postOpaqueNeedsOwnDepth) {
                    uses.push_back({ resOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                }
            };

            bool simInSlotB = forwardWritesOpaqueColor;
            bool simSSROpaqueInputWasB = false;

            if (useSSS) {
                ensurePostOpaqueDepthReady("SSS");
                bool readsOpaque = false;
                bool writesOpaque = false;
                if (resOpaqueColor != kInvalidTRes) {
                    if (simInSlotB) {
                        readsOpaque = true;
                    } else if (canPingPongPreTransp) {
                        writesOpaque = true;
                    } else {
                        addSeqPass("SSS_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        readsOpaque = true;
                    }
                }
                if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                std::vector<TGraph::Use> blurHUses{ { resSSSTemp, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear } };
                if (readsOpaque) blurHUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                pushPostOpaqueDepthRead(blurHUses);
                addSeqPass("SSSBlurH", std::move(blurHUses));

                std::vector<TGraph::Use> blurVUses{ { resSSSTemp, TUsage::ShaderResource, TAccess::Read } };
                if (writesOpaque) blurVUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                else if (readsOpaque) blurVUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                else if (!useToneMap && !simFXAAWritten && resFXAA != kInvalidTRes) {
                    blurVUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                pushPostOpaqueDepthRead(blurVUses);
                addSeqPass("SSSBlurV", std::move(blurVUses));
            }

            if (useSSR || useHiZVisual) {
                ensurePostOpaqueDepthReady("SSR");
                if (useSSR) {
                    bool readsOpaque = false;
                    bool writesOpaque = false;
                    if (resOpaqueColor != kInvalidTRes) {
                        if (simInSlotB) {
                            readsOpaque = true;
                            simSSROpaqueInputWasB = true;
                        } else if (canPingPongPreTransp) {
                            writesOpaque = true;
                            simSSROpaqueInputWasB = false;
                        } else {
                            addSeqPass("SSR_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                            readsOpaque = true;
                            simSSROpaqueInputWasB = true;
                        }
                    }
                    if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                    std::vector<TGraph::Use> ssrGenUses;
                    for (uint32_t level = 0; level < 4u; ++level) {
                        ssrGenUses.push_back({ resSSRColors[level], TUsage::Storage, TAccess::Write, TLoad::None });
                    }
                    if (readsOpaque) ssrGenUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    addSeqPass("SSRColorPyramid", std::move(ssrGenUses));

                    std::vector<TGraph::Use> ssrCompUses{ { resScreenStorage, TUsage::Storage, TAccess::Write, TLoad::None } };
                    if (readsOpaque) ssrCompUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    pushPostOpaqueDepthRead(ssrCompUses);
                    addSeqPass("SSRCompute", std::move(ssrCompUses));

                    std::vector<TGraph::Use> ssrApplyUses{ { resScreenStorage, TUsage::ShaderResource, TAccess::Read } };
                    for (uint32_t level = 0; level < 4u; ++level) {
                        ssrApplyUses.push_back({ resSSRColors[level], TUsage::ShaderResource, TAccess::Read });
                    }
                    if (writesOpaque) ssrApplyUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    else if (readsOpaque) ssrApplyUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    else if (!useToneMap && !simFXAAWritten && resFXAA != kInvalidTRes) {
                        ssrApplyUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                        simFXAAWritten = true;
                    }
                    pushPostOpaqueDepthRead(ssrApplyUses);
                    addSeqPass("SSRApply", std::move(ssrApplyUses));
                } else {
                    std::vector<TGraph::Use> hizUses;
                    pushPostOpaqueDepthRead(hizUses);
                    addSeqPass("HiZVis", std::move(hizUses));
                }
            }

            if (usePlanarResolve) {
                ensurePostOpaqueDepthReady("Planar");
                std::vector<TGraph::Use> planarUses;
                if (resOpaqueColor != kInvalidTRes) {
                    if (useSSR) {
                        if (simSSROpaqueInputWasB) planarUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    } else {
                        addSeqPass("Planar_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        planarUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    }
                }
                pushPostOpaqueDepthRead(planarUses);
                addSeqPass("PlanarResolve", std::move(planarUses));
            }

            if (useFog) {
                ensurePostOpaqueDepthReady("Fog");
                bool readsOpaque = false;
                bool writesOpaque = false;
                if (resOpaqueColor != kInvalidTRes) {
                    if (simInSlotB) {
                        readsOpaque = true;
                    } else if (canPingPongPreTransp) {
                        writesOpaque = true;
                    } else {
                        addSeqPass("Fog_ColorCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        readsOpaque = true;
                    }
                }
                if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                std::vector<TGraph::Use> fogUses;
                if (writesOpaque) fogUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                else if (readsOpaque) fogUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                pushPostOpaqueDepthRead(fogUses);
                addSeqPass("FogApply", std::move(fogUses));
            }

            if (copyRefraction) {
                ensurePostOpaqueDepthReady("Refraction");
                if (resOpaqueColor != kInvalidTRes) {
                    addSeqPass("RefractionCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                }
                std::vector<TGraph::Use> refrUses;
                if (resOpaqueColor != kInvalidTRes) refrUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                pushPostOpaqueDepthRead(refrUses);
                addSeqPass("TransparentRefraction", std::move(refrUses));
            }

            if (copyVFXDepth) {
                ensurePostOpaqueDepthReady("VFX");
                std::vector<TGraph::Use> vfxUses;
                pushPostOpaqueDepthRead(vfxUses);
                addSeqPass("VFXTranslucent", std::move(vfxUses));
            }

            if (useAutoExposure && !useToneMap && !useFXAA && resOpaqueColor != kInvalidTRes) {
                addSeqPass("AutoExposureCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                addSeqPass("AutoExposureHistogram", { { resOpaqueColor, TUsage::ShaderResource, TAccess::Read } });
            }

            if (useBloom) {
                if (!useToneMap && resOpaqueColor != kInvalidTRes) {
                    addSeqPass("BloomCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                }
                std::vector<TGraph::Use> bloomDownUses;
                for (uint32_t level = 0; level < 6u; ++level) {
                    bloomDownUses.push_back({ resBloomLevels[level], TUsage::Storage, TAccess::Write, TLoad::None });
                }
                if (!useToneMap && resOpaqueColor != kInvalidTRes) {
                    bloomDownUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("BloomDown", std::move(bloomDownUses));

                std::vector<TGraph::Use> bloomApplyUses;
                for (uint32_t level = 0; level < 6u; ++level) {
                    bloomApplyUses.push_back({ resBloomLevels[level], TUsage::ShaderResource, TAccess::Read });
                }
                if (useToneMap && resOpaqueColor != kInvalidTRes) {
                    bloomApplyUses.push_back({ resOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                } else if (!useToneMap && resOpaqueColor != kInvalidTRes) {
                    bloomApplyUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("BloomApply", std::move(bloomApplyUses));
            }

            if (useTAA) {
                ensurePostOpaqueDepthReady("Post");
                if (!useToneMap && !useFXAA && resOpaqueColor != kInvalidTRes) {
                    addSeqPass("TAASourceCopy", { { resOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                }
                std::vector<TGraph::Use> taaUses;
                if ((!useToneMap && !useFXAA && resOpaqueColor != kInvalidTRes) ||
                    (useToneMap && useBloom && resOpaqueColor != kInvalidTRes)) {
                    taaUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                pushPostOpaqueDepthRead(taaUses);
                addSeqPass("TAAResolve", std::move(taaUses));
            }

            if (useToneMap) {
                std::vector<TGraph::Use> toneUses;
                if (!useTAA && useBloom && resOpaqueColor != kInvalidTRes) {
                    toneUses.push_back({ resOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
                if (resFXAA != kInvalidTRes) {
                    toneUses.push_back({ resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                addSeqPass("ToneMapping", std::move(toneUses));
            }

            if (useFXAA && !useTAA && resFXAA != kInvalidTRes) {
                if (!simFXAAWritten) {
                    addSeqPass("PreFXAA", { { resFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear } });
                }
                addSeqPass("FXAA", { { resFXAA, TUsage::ShaderResource, TAccess::Read } });
            }

            const bool anyTransientResource = (resOpaqueColor != kInvalidTRes || resOpaqueDepth != kInvalidTRes ||
                resVisGBuffers[0] != kInvalidTRes || resVisBuffer64 != kInvalidTRes ||
                resStage1GeomNormal != kInvalidTRes || resStage1LayerMask != kInvalidTRes ||
                resDBufferBaseColor != kInvalidTRes || resDBufferNormal != kInvalidTRes ||
                resDBufferRoughMetal != kInvalidTRes ||
                resSSSTemp != kInvalidTRes || resScreenStorage != kInvalidTRes || resFXAA != kInvalidTRes ||
                useSSR || useBloom);
            if (anyTransientResource) {
                TGraph::Plan transientPlan;
                std::string transientCompileError;
                if (!tgraph.Compile(transientPlan, TGraph::Options{true, m_Device->GetCapabilities().MemoryHeapTier}, &transientCompileError)) {
                    KITE_CORE_ERROR("Transient frame graph compile failed: {0}", transientCompileError);
                    return false;
                }
                uint64_t sig = 0x5511d200ull;
                auto mixFlag = [&](bool b, uint32_t bit) { if (b) sig |= (1ull << bit); };
                mixFlag(useGTAO, 0); mixFlag(useSSS, 1); mixFlag(useSSR, 2);
                mixFlag(usePlanarResolve, 3); mixFlag(useFog, 4); mixFlag(copyRefraction, 5);
                mixFlag(useBloom, 6); mixFlag(useAutoExposure, 7); mixFlag(useTAA, 8);
                mixFlag(useToneMap, 9); mixFlag(useFXAA, 10); mixFlag(useHiZVisual, 11);
                mixFlag(postOpaqueNeedsOwnDepth, 12); mixFlag(useDecals, 13); mixFlag(useSurfaceNormalPrepass, 14);
                mixFlag(wantVisBufferGBuffer, 15); mixFlag(wantVisBufferSW, 16); mixFlag(swUsesBufferFallback, 17);
                sig ^= static_cast<uint64_t>(sceneTargetFormat) << 24;
                sig ^= static_cast<uint64_t>(m_CurrentColorFormat) << 32;
                sig ^= static_cast<uint64_t>(m_CurrentDepthFormat) << 40;

                if (!m_TransientScope.Prepare(
                        m_TransientCache, viewTargets->GetDesc(), viewTargets->GetGeneration(),
                        transientPlan, RenderTransientFrame::AllocationMode::AliasingIfValidated, sig) ||
                    !m_TransientScope.KeepAliveAll(Commands())) {
                    KITE_CORE_ERROR("Transient frame graph preparation failed: {0}", m_TransientScope.GetError());
                    return false;
                }
                activeTransientScope = &m_TransientScope;
                transientGuard.Scope = activeTransientScope;

                if (resOpaqueColor != kInvalidTRes) m_OpaqueSceneColor = m_TransientScope.GetTexture(resOpaqueColor);
                if (resOpaqueDepth != kInvalidTRes) m_OpaqueSceneDepth = m_TransientScope.GetTexture(resOpaqueDepth);
                for (size_t gi = 0u; gi < 4u; ++gi) {
                    if (resVisGBuffers[gi] != kInvalidTRes) {
                        visGBufferTex[gi] = m_TransientScope.GetTexture(resVisGBuffers[gi]);
                    }
                }
                if (resVisBuffer64 != kInvalidTRes) {
                    if (swUsesBufferFallback) {
                        visBuffer64Buf = m_TransientScope.GetBuffer(resVisBuffer64);
                    } else {
                        visBuffer64ImageTex = m_TransientScope.GetTexture(resVisBuffer64);
                    }
                }
                if (resStage1GeomNormal != kInvalidTRes) stage1GeomNormalTex = m_TransientScope.GetTexture(resStage1GeomNormal);
                if (resStage1LayerMask != kInvalidTRes) stage1LayerMaskTex = m_TransientScope.GetTexture(resStage1LayerMask);
                if (resDBufferBaseColor != kInvalidTRes) decalDBufferBaseColorTex = m_TransientScope.GetTexture(resDBufferBaseColor);
                if (resDBufferNormal != kInvalidTRes) decalDBufferNormalTex = m_TransientScope.GetTexture(resDBufferNormal);
                if (resDBufferRoughMetal != kInvalidTRes) decalDBufferRoughMetalTex = m_TransientScope.GetTexture(resDBufferRoughMetal);
                if (resSSSTemp != kInvalidTRes) m_SubsurfaceTempTarget = m_TransientScope.GetTexture(resSSSTemp);
                if (resScreenStorage != kInvalidTRes) m_ScreenStorageTarget = m_TransientScope.GetTexture(resScreenStorage);
                if (resFXAA != kInvalidTRes) m_IntermediateFXAATarget = m_TransientScope.GetTexture(resFXAA);
                for (uint32_t level = 0; level < 4u; ++level) {
                    if (resSSRColors[level] != kInvalidTRes) ssrColorTargets[level] = m_TransientScope.GetTexture(resSSRColors[level]);
                }
                for (uint32_t level = 0; level < 6u; ++level) {
                    if (resBloomLevels[level] != kInvalidTRes) bloomTargets[level] = m_TransientScope.GetTexture(resBloomLevels[level]);
                }

                graph.SetPrePassAliasHook([this](std::string_view,
                                                 const std::vector<nri::Texture*>& textures,
                                                 const std::vector<RHIResourceLayout>& layouts,
                                                 RHICommandBuffer& cmds) {
                    return m_TransientScope.EmitAliasesForTextures(cmds, textures, layouts);
                });
                graph.SetPrePassBufferAliasHook([this](std::string_view,
                                                       const std::vector<nri::Buffer*>& buffers,
                                                       const std::vector<RHIAccess>& accesses,
                                                       RHICommandBuffer& cmds) {
                    return m_TransientScope.EmitAliasesForBuffers(cmds, buffers, accesses);
                });
            }
        }

        if (useDecals && !useTransientIntermediates) {
            const uint64_t curEpoch = m_Device->GetEpoch();
            auto ensureFallbackTex = [&](RHITexture& tex, RHITextureFormat fmt, const char* name) -> bool {
                if (tex.IsValid() && tex.GetWidth() == width && tex.GetHeight() == height &&
                    tex.GetFormat() == fmt && tex.GetHandle().Epoch == curEpoch) {
                    return true;
                }
                tex.Shutdown();
                auto desc = RHITextureDesc::RenderTarget2D(width, height, fmt, name);
                desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment |
                             RHITextureUsage::Storage | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                return tex.Init(desc);
            };
            if (!ensureFallbackTex(m_Stage1ReceiverNormalFallback, RHITextureFormat::RGBA16_FLOAT, "Stage1ReceiverGeomNormalFallback") ||
                !ensureFallbackTex(m_Stage1ReceiverMaskFallback, RHITextureFormat::R32_UINT, "Stage1ReceiverLayerMaskFallback") ||
                !ensureFallbackTex(m_DecalDBufferBaseColorFallback, kDBufferBaseColorFormat, "DecalDBufferBaseColorFallback") ||
                !ensureFallbackTex(m_DecalDBufferNormalFallback, kDBufferNormalFormat, "DecalDBufferNormalFallback") ||
                !ensureFallbackTex(m_DecalDBufferRoughMetalFallback, kDBufferRoughMetalWeightFormat, "DecalDBufferRoughMetalFallback")) {
                return false;
            }
            stage1GeomNormalTex = &m_Stage1ReceiverNormalFallback;
            stage1LayerMaskTex = &m_Stage1ReceiverMaskFallback;
            decalDBufferBaseColorTex = &m_DecalDBufferBaseColorFallback;
            decalDBufferNormalTex = &m_DecalDBufferNormalFallback;
            decalDBufferRoughMetalTex = &m_DecalDBufferRoughMetalFallback;
        }
        if (useDecals && (!stage1GeomNormalTex || !stage1GeomNormalTex->IsValid() || !stage1LayerMaskTex || !stage1LayerMaskTex->IsValid() ||
                          !decalDBufferBaseColorTex || !decalDBufferBaseColorTex->IsValid() ||
                          !decalDBufferNormalTex || !decalDBufferNormalTex->IsValid() ||
                          !decalDBufferRoughMetalTex || !decalDBufferRoughMetalTex->IsValid())) {
            return false;
        }
        if (decalHashActiveThisFrame && (!decalCorrespondenceTex || !decalCorrespondenceTex->IsValid())) {
            return false;
        }

        return true;
    }

}
