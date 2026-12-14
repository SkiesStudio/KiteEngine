#include "RHISceneRendererPasses.hpp"
#include <Kite/Log.hpp>
#include <Kite/Profiler.hpp>

namespace Kite {
    using namespace RHI;

    bool RHISceneRenderer::ScheduleTransientLifetimes(FrameRecordState& s, RenderTransientGraph& tgraph) {
        KITE_PROFILE_SCOPE_CAT("RenderGraph::ScheduleTransientLifetimes", "Render");
        using TGraph = RenderTransientGraph;
        using TUsage = TGraph::Usage;
        using TAccess = TGraph::Access;
        using TLoad = TGraph::Load;

        const auto& tp = s.transient;
        const auto& base = s.base;
        const auto& vis = s.vis;
        const auto& lt = s.lighting;
        const auto& pp = s.post;
        constexpr TGraph::Resource kInvalidTRes = UINT32_MAX;

        TGraph::PassId lastPass = UINT32_MAX;
        auto addSeqPass = [&](std::string name, std::vector<TGraph::Use> uses) {
            if (uses.empty()) return;
            std::vector<TGraph::PassId> deps;
            if (lastPass != UINT32_MAX) deps.push_back(lastPass);
            lastPass = tgraph.AddPass({ std::move(name), std::move(uses), std::move(deps) });
        };

        const bool canPingPongPreTransp = base.UseToneMap ||
            (base.UseFXAA && base.NeedsTransientFXAA && !pp.UseBloom && !pp.UseTAA && !pp.UseAutoExposure);
        const bool forwardWritesOpaqueColor = base.NeedsTransientOpaqueColor &&
            (canPingPongPreTransp ? (base.PreTransparentSwaps % 2u == 1u) : (base.PreTransparentSwaps >= 1u));

        if (vis.WantVisBufferSW && tp.ResVisBuffer64 != kInvalidTRes) {
            addSeqPass("VisBufferSWRaster", {
                { tp.ResVisBuffer64, TUsage::Storage, TAccess::Write, TLoad::None }
            });
            addSeqPass("VisBufferDepthExport", {
                { tp.ResVisBuffer64,
                  vis.SWUsesBufferFallback ? TUsage::ShaderResource : TUsage::Storage,
                  vis.SWUsesBufferFallback ? TAccess::Read : TAccess::ReadWrite,
                  TLoad::None }
            });
        }

        if (vis.UseDecals && tp.ResStage1GeomNormal != kInvalidTRes && tp.ResStage1LayerMask != kInvalidTRes) {
            addSeqPass("Stage1Write", {
                { tp.ResStage1GeomNormal, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear },
                { tp.ResStage1LayerMask, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear }
            });
            if (lt.UseGTAO) {
                if (tp.ResOpaqueDepth != kInvalidTRes) {
                    addSeqPass("Stage1GTAODepthCopy", {
                        { tp.ResOpaqueDepth, TUsage::CopyDest, TAccess::Write, TLoad::None }
                    });
                }
                std::vector<TGraph::Use> gtaoReadUses{
                    { tp.ResStage1GeomNormal, TUsage::ShaderResource, TAccess::Read }
                };
                if (tp.ResOpaqueDepth != kInvalidTRes) {
                    gtaoReadUses.push_back({ tp.ResOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("Stage1GTAORead", std::move(gtaoReadUses));
            }
            if (tp.ResDBufferBaseColor != kInvalidTRes && tp.ResDBufferNormal != kInvalidTRes &&
                tp.ResDBufferRoughMetal != kInvalidTRes) {
                std::vector<TGraph::Use> s2Uses{
                    { tp.ResStage1GeomNormal, TUsage::ShaderResource, TAccess::Read },
                    { tp.ResStage1LayerMask, TUsage::ShaderResource, TAccess::Read },
                    { tp.ResDBufferBaseColor, TUsage::Storage, TAccess::Write, TLoad::None },
                    { tp.ResDBufferNormal, TUsage::Storage, TAccess::Write, TLoad::None },
                    { tp.ResDBufferRoughMetal, TUsage::Storage, TAccess::Write, TLoad::None }
                };
                if (lt.UseGTAO && tp.ResOpaqueDepth != kInvalidTRes) {
                    s2Uses.push_back({ tp.ResOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
                }
                addSeqPass("Stage2DecalProject", std::move(s2Uses));
            }
        }
        if (vis.UseSurfaceNormalPrepass && tp.ResOpaqueDepth != kInvalidTRes) {
            addSeqPass("PreOpaqueDepthWrite", { { tp.ResOpaqueDepth, TUsage::DepthAttachment, TAccess::Write, TLoad::Clear } });
            addSeqPass("PreOpaqueDepthRead", { { tp.ResOpaqueDepth, TUsage::ShaderResource, TAccess::Read } });
        }

        bool simFXAAWritten = false;
        {
            std::vector<TGraph::Use> opqUses;
            if ((vis.UseSurfaceNormalPrepass || (vis.UseDecals && lt.UseGTAO)) && tp.ResOpaqueDepth != kInvalidTRes) {
                opqUses.push_back({ tp.ResOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
            }
            if (vis.UseDecals && tp.ResStage1GeomNormal != kInvalidTRes && tp.ResStage1LayerMask != kInvalidTRes) {
                opqUses.push_back({ tp.ResStage1GeomNormal, TUsage::ShaderResource, TAccess::Read });
                opqUses.push_back({ tp.ResStage1LayerMask, TUsage::ShaderResource, TAccess::Read });
                if (tp.ResDBufferBaseColor != kInvalidTRes && tp.ResDBufferNormal != kInvalidTRes &&
                    tp.ResDBufferRoughMetal != kInvalidTRes) {
                    opqUses.push_back({ tp.ResDBufferBaseColor, TUsage::ShaderResource, TAccess::Read });
                    opqUses.push_back({ tp.ResDBufferNormal, TUsage::ShaderResource, TAccess::Read });
                    opqUses.push_back({ tp.ResDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read });
                }
            }
            if (forwardWritesOpaqueColor && tp.ResOpaqueColor != kInvalidTRes) {
                opqUses.push_back({ tp.ResOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
            } else if (!base.UseToneMap && tp.ResFXAA != kInvalidTRes) {
                opqUses.push_back({ tp.ResFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                simFXAAWritten = true;
            }
            addSeqPass("Opaque", std::move(opqUses));
        }

        if (vis.WantVisBufferGBuffer && tp.ResVisGBuffers[0] != kInvalidTRes) {
            addSeqPass("VisBinClassify", {
                { tp.ResVisGBuffers[2], TUsage::Storage, TAccess::Write, TLoad::None }
            });
            std::vector<TGraph::Use> matUses = {
                { tp.ResVisGBuffers[0], TUsage::Storage, TAccess::Write, TLoad::None },
                { tp.ResVisGBuffers[1], TUsage::Storage, TAccess::Write, TLoad::None },
                { tp.ResVisGBuffers[2], TUsage::Storage, TAccess::ReadWrite, TLoad::None },
                { tp.ResVisGBuffers[3], TUsage::Storage, TAccess::Write, TLoad::None }
            };
            if (vis.UseDecals && tp.ResDBufferBaseColor != kInvalidTRes && tp.ResDBufferNormal != kInvalidTRes &&
                tp.ResDBufferRoughMetal != kInvalidTRes) {
                matUses.push_back({ tp.ResDBufferBaseColor, TUsage::ShaderResource, TAccess::Read });
                matUses.push_back({ tp.ResDBufferNormal, TUsage::ShaderResource, TAccess::Read });
                matUses.push_back({ tp.ResDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read });
            }
            addSeqPass("VisMaterialEvaluate", std::move(matUses));
            addSeqPass("VisDeferredTileClassify", {
                { tp.ResVisGBuffers[2], TUsage::ShaderResource, TAccess::Read }
            });

            std::vector<TGraph::Use> lightUses;
            for (size_t gi = 0u; gi < 4u; ++gi) {
                lightUses.push_back({ tp.ResVisGBuffers[gi], TUsage::ShaderResource, TAccess::Read });
            }
            addSeqPass("VisDeferredLighting", std::move(lightUses));
        }
        if (vis.UsePostOpaqueSurfaceNormal && vis.UseDecals &&
            tp.ResDBufferBaseColor != kInvalidTRes && tp.ResDBufferNormal != kInvalidTRes &&
            tp.ResDBufferRoughMetal != kInvalidTRes) {
            addSeqPass("SurfaceNormalPostVis", {
                { tp.ResDBufferBaseColor, TUsage::ShaderResource, TAccess::Read },
                { tp.ResDBufferNormal, TUsage::ShaderResource, TAccess::Read },
                { tp.ResDBufferRoughMetal, TUsage::ShaderResource, TAccess::Read }
            });
        }

        bool depthPopulatedAfterOpaque = false;
        auto ensurePostOpaqueDepthReady = [&](const char* tag) {
            if (tp.ResOpaqueDepth == kInvalidTRes || !base.PostOpaqueNeedsOwnDepth || depthPopulatedAfterOpaque) return;
            depthPopulatedAfterOpaque = true;
            addSeqPass(std::string(tag) + "_DepthCopy", { { tp.ResOpaqueDepth, TUsage::CopyDest, TAccess::Write, TLoad::None } });
        };
        auto pushPostOpaqueDepthRead = [&](std::vector<TGraph::Use>& uses) {
            if (tp.ResOpaqueDepth != kInvalidTRes && base.PostOpaqueNeedsOwnDepth) {
                uses.push_back({ tp.ResOpaqueDepth, TUsage::ShaderResource, TAccess::Read });
            }
        };

        bool simInSlotB = forwardWritesOpaqueColor;
        bool simSSROpaqueInputWasB = false;

        if (lt.UseSSS) {
            ensurePostOpaqueDepthReady("SSS");
            bool readsOpaque = false;
            bool writesOpaque = false;
            if (tp.ResOpaqueColor != kInvalidTRes) {
                if (simInSlotB) {
                    readsOpaque = true;
                } else if (canPingPongPreTransp) {
                    writesOpaque = true;
                } else {
                    addSeqPass("SSS_ColorCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                    readsOpaque = true;
                }
            }
            if (canPingPongPreTransp) simInSlotB = !simInSlotB;

            std::vector<TGraph::Use> blurHUses{ { tp.ResSSSTemp, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear } };
            if (readsOpaque) blurHUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            pushPostOpaqueDepthRead(blurHUses);
            addSeqPass("SSSBlurH", std::move(blurHUses));

            std::vector<TGraph::Use> blurVUses{ { tp.ResSSSTemp, TUsage::ShaderResource, TAccess::Read } };
            if (writesOpaque) blurVUses.push_back({ tp.ResOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
            else if (readsOpaque) blurVUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            else if (!base.UseToneMap && !simFXAAWritten && tp.ResFXAA != kInvalidTRes) {
                blurVUses.push_back({ tp.ResFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                simFXAAWritten = true;
            }
            pushPostOpaqueDepthRead(blurVUses);
            addSeqPass("SSSBlurV", std::move(blurVUses));
        }

        if (lt.UseSSR || lt.UseRTReflections || lt.UseHiZVisual) {
            ensurePostOpaqueDepthReady(lt.UseRTReflections ? "RTRefl" : "SSR");
            if (lt.UseSSR || lt.UseRTReflections) {
                bool readsOpaque = false;
                bool writesOpaque = false;
                if (tp.ResOpaqueColor != kInvalidTRes) {
                    if (simInSlotB) {
                        readsOpaque = true;
                        simSSROpaqueInputWasB = true;
                    } else if (canPingPongPreTransp) {
                        writesOpaque = true;
                        simSSROpaqueInputWasB = false;
                    } else {
                        addSeqPass(lt.UseRTReflections ? "RTRefl_ColorCopy" : "SSR_ColorCopy",
                                   { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                        readsOpaque = true;
                        simSSROpaqueInputWasB = true;
                    }
                }
                if (canPingPongPreTransp) simInSlotB = !simInSlotB;

                if (lt.UseSSR) {
                    std::vector<TGraph::Use> ssrGenUses;
                    for (uint32_t level = 0; level < 4u; ++level) {
                        ssrGenUses.push_back({ tp.ResSSRColors[level], TUsage::Storage, TAccess::Write, TLoad::None });
                    }
                    if (readsOpaque) ssrGenUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    addSeqPass("SSRColorPyramid", std::move(ssrGenUses));

                    std::vector<TGraph::Use> ssrCompUses{ { tp.ResScreenStorage, TUsage::Storage, TAccess::Write, TLoad::None } };
                    if (readsOpaque) ssrCompUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                    pushPostOpaqueDepthRead(ssrCompUses);
                    addSeqPass("SSRCompute", std::move(ssrCompUses));
                } else {
                    std::vector<TGraph::Use> rtReflTraceUses;
                    pushPostOpaqueDepthRead(rtReflTraceUses);
                    addSeqPass("RTReflTrace", std::move(rtReflTraceUses));
                }

                std::vector<TGraph::Use> ssrApplyUses;
                if (lt.UseSSR) {
                    ssrApplyUses.push_back({ tp.ResScreenStorage, TUsage::ShaderResource, TAccess::Read });
                    for (uint32_t level = 0; level < 4u; ++level) {
                        ssrApplyUses.push_back({ tp.ResSSRColors[level], TUsage::ShaderResource, TAccess::Read });
                    }
                }
                if (writesOpaque) ssrApplyUses.push_back({ tp.ResOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                else if (readsOpaque) ssrApplyUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                else if (!base.UseToneMap && !simFXAAWritten && tp.ResFXAA != kInvalidTRes) {
                    ssrApplyUses.push_back({ tp.ResFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                    simFXAAWritten = true;
                }
                pushPostOpaqueDepthRead(ssrApplyUses);
                addSeqPass(lt.UseSSR ? "SSRApply" : "RTReflApply", std::move(ssrApplyUses));
            } else {
                std::vector<TGraph::Use> hizUses;
                pushPostOpaqueDepthRead(hizUses);
                addSeqPass("HiZVis", std::move(hizUses));
            }
        }

        if (lt.UsePlanarResolve) {
            ensurePostOpaqueDepthReady("Planar");
            std::vector<TGraph::Use> planarUses;
            if (tp.ResOpaqueColor != kInvalidTRes) {
                if (lt.UseSSR || lt.UseRTReflections) {
                    if (simSSROpaqueInputWasB) planarUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                } else {
                    addSeqPass("Planar_ColorCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                    planarUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
                }
            }
            pushPostOpaqueDepthRead(planarUses);
            addSeqPass("PlanarResolve", std::move(planarUses));
        }

        if (pp.UseFog) {
            ensurePostOpaqueDepthReady("Fog");
            bool readsOpaque = false;
            bool writesOpaque = false;
            if (tp.ResOpaqueColor != kInvalidTRes) {
                if (simInSlotB) {
                    readsOpaque = true;
                } else if (canPingPongPreTransp) {
                    writesOpaque = true;
                } else {
                    addSeqPass("Fog_ColorCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
                    readsOpaque = true;
                }
            }
            if (canPingPongPreTransp) simInSlotB = !simInSlotB;

            std::vector<TGraph::Use> fogUses;
            if (writesOpaque) fogUses.push_back({ tp.ResOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
            else if (readsOpaque) fogUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            pushPostOpaqueDepthRead(fogUses);
            addSeqPass("FogApply", std::move(fogUses));
        }

        const auto& water = s.water;
        if (water.UseWater) {
            ensurePostOpaqueDepthReady("Water");
            if (water.UseCaustics && tp.ResOpaqueDepth != kInvalidTRes) {
                addSeqPass("WaterCaustics", { { tp.ResOpaqueDepth, TUsage::ShaderResource, TAccess::Read } });
            }
            if (tp.ResOpaqueColor != kInvalidTRes) {
                addSeqPass("WaterBackdropCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            }
            std::vector<TGraph::Use> waterUses;
            if (tp.ResOpaqueColor != kInvalidTRes) waterUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            pushPostOpaqueDepthRead(waterUses);
            addSeqPass("WaterRender", std::move(waterUses));
        }

        if (base.CopyRefraction && base.TransparentNeedsRefraction) {
            ensurePostOpaqueDepthReady("Refraction");
            if (tp.ResOpaqueColor != kInvalidTRes) {
                addSeqPass("RefractionCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            }
            std::vector<TGraph::Use> refrUses;
            if (tp.ResOpaqueColor != kInvalidTRes) refrUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            pushPostOpaqueDepthRead(refrUses);
            addSeqPass("TransparentRefraction", std::move(refrUses));
        }

        if (base.CopyVFXDepth) {
            ensurePostOpaqueDepthReady("VFX");
            std::vector<TGraph::Use> vfxUses;
            pushPostOpaqueDepthRead(vfxUses);
            addSeqPass("VFXTranslucent", std::move(vfxUses));
        }

        if (water.UseWater && water.UseUnderwater && tp.ResOpaqueColor != kInvalidTRes) {
            addSeqPass("UnderwaterCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            std::vector<TGraph::Use> uwUses{
                { tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read }
            };
            pushPostOpaqueDepthRead(uwUses);
            addSeqPass("UnderwaterPost", std::move(uwUses));
        }

        if (pp.UseAutoExposure && !base.UseToneMap && !base.UseFXAA && tp.ResOpaqueColor != kInvalidTRes) {
            addSeqPass("AutoExposureCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            addSeqPass("AutoExposureHistogram", { { tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read } });
        }

        if (pp.UseBloom) {
            if (!base.UseToneMap && tp.ResOpaqueColor != kInvalidTRes) {
                addSeqPass("BloomCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            }
            std::vector<TGraph::Use> bloomDownUses;
            for (uint32_t level = 0; level < 6u; ++level) {
                bloomDownUses.push_back({ tp.ResBloomLevels[level], TUsage::Storage, TAccess::Write, TLoad::None });
            }
            if (!base.UseToneMap && tp.ResOpaqueColor != kInvalidTRes) {
                bloomDownUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            }
            addSeqPass("BloomDown", std::move(bloomDownUses));

            std::vector<TGraph::Use> bloomApplyUses;
            for (uint32_t level = 0; level < 6u; ++level) {
                bloomApplyUses.push_back({ tp.ResBloomLevels[level], TUsage::ShaderResource, TAccess::Read });
            }
            if (base.UseToneMap && tp.ResOpaqueColor != kInvalidTRes) {
                bloomApplyUses.push_back({ tp.ResOpaqueColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
            } else if (!base.UseToneMap && tp.ResOpaqueColor != kInvalidTRes) {
                bloomApplyUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            }
            addSeqPass("BloomApply", std::move(bloomApplyUses));
        }

        if (pp.UseTAA) {
            ensurePostOpaqueDepthReady("Post");
            if (!base.UseToneMap && !base.UseFXAA && tp.ResOpaqueColor != kInvalidTRes) {
                addSeqPass("TAASourceCopy", { { tp.ResOpaqueColor, TUsage::CopyDest, TAccess::Write, TLoad::None } });
            }
            std::vector<TGraph::Use> taaUses;
            if ((!base.UseToneMap && !base.UseFXAA && tp.ResOpaqueColor != kInvalidTRes) ||
                (base.UseToneMap && pp.UseBloom && tp.ResOpaqueColor != kInvalidTRes)) {
                taaUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            }
            pushPostOpaqueDepthRead(taaUses);
            addSeqPass("TAAResolve", std::move(taaUses));
        }

        if (pp.UseDOF) {
            ensurePostOpaqueDepthReady("Post");
            std::vector<TGraph::Use> dofUses;
            if (!pp.UseTAA && pp.UseBloom && tp.ResOpaqueColor != kInvalidTRes) {
                dofUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            }
            pushPostOpaqueDepthRead(dofUses);
            if (tp.ResDOFColor != kInvalidTRes) {
                dofUses.push_back({ tp.ResDOFColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
            }
            addSeqPass("DepthOfField", std::move(dofUses));
        }

        if (pp.UseMotionBlur) {
            ensurePostOpaqueDepthReady("Post");
            std::vector<TGraph::Use> mbUses;
            if (pp.UseDOF && tp.ResDOFColor != kInvalidTRes) {
                mbUses.push_back({ tp.ResDOFColor, TUsage::ShaderResource, TAccess::Read });
            } else if (!pp.UseTAA && pp.UseBloom && tp.ResOpaqueColor != kInvalidTRes) {
                mbUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            }
            pushPostOpaqueDepthRead(mbUses);
            if (tp.ResMotionBlurColor != kInvalidTRes) {
                mbUses.push_back({ tp.ResMotionBlurColor, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
            }
            addSeqPass("MotionBlur", std::move(mbUses));
        }

        if (base.UseToneMap) {
            std::vector<TGraph::Use> toneUses;
            if (pp.UseMotionBlur && tp.ResMotionBlurColor != kInvalidTRes) {
                toneUses.push_back({ tp.ResMotionBlurColor, TUsage::ShaderResource, TAccess::Read });
            } else if (pp.UseDOF && tp.ResDOFColor != kInvalidTRes) {
                toneUses.push_back({ tp.ResDOFColor, TUsage::ShaderResource, TAccess::Read });
            } else if (!pp.UseTAA && pp.UseBloom && tp.ResOpaqueColor != kInvalidTRes) {
                toneUses.push_back({ tp.ResOpaqueColor, TUsage::ShaderResource, TAccess::Read });
            }
            if (tp.ResFXAA != kInvalidTRes) {
                toneUses.push_back({ tp.ResFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear });
                simFXAAWritten = true;
            }
            addSeqPass("ToneMapping", std::move(toneUses));
        }

        if (base.UseFXAA && !pp.UseTAA && tp.ResFXAA != kInvalidTRes) {
            if (!simFXAAWritten) {
                addSeqPass("PreFXAA", { { tp.ResFXAA, TUsage::ColorAttachment, TAccess::Write, TLoad::Clear } });
            }
            addSeqPass("FXAA", { { tp.ResFXAA, TUsage::ShaderResource, TAccess::Read } });
        }

        if (tp.AnyDeclared) {
            TGraph::Plan transientPlan;
            std::string transientCompileError;
            if (!tgraph.Compile(transientPlan, TGraph::Options{ true, m_Device->GetCapabilities().MemoryHeapTier }, &transientCompileError)) {
                KITE_CORE_ERROR("Transient frame graph compile failed: {0}", transientCompileError);
                return false;
            }
            uint64_t sig = 0x5511d200ull;
            auto mixFlag = [&](bool b, uint32_t bit) { if (b) sig |= (1ull << bit); };
            mixFlag(lt.UseGTAO, 0); mixFlag(lt.UseSSS, 1); mixFlag(lt.UseSSR, 2);
            mixFlag(lt.UsePlanarResolve, 3); mixFlag(pp.UseFog, 4); mixFlag(base.CopyRefraction, 5);
            mixFlag(pp.UseBloom, 6); mixFlag(pp.UseAutoExposure, 7); mixFlag(pp.UseTAA, 8);
            mixFlag(base.UseToneMap, 9); mixFlag(base.UseFXAA, 10); mixFlag(lt.UseHiZVisual, 11);
            mixFlag(base.PostOpaqueNeedsOwnDepth, 12); mixFlag(vis.UseDecals, 13); mixFlag(vis.UseSurfaceNormalPrepass, 14);
            mixFlag(vis.WantVisBufferGBuffer, 15); mixFlag(vis.WantVisBufferSW, 16); mixFlag(vis.SWUsesBufferFallback, 17);
            mixFlag(pp.UseDOF, 18); mixFlag(pp.UseMotionBlur, 19); mixFlag(lt.UseRTReflections, 20);
            mixFlag(water.UseWater, 21); mixFlag(base.TransparentNeedsRefraction, 22);
            sig ^= static_cast<uint64_t>(s.inputs.sceneTargetFormat) << 24;
            sig ^= static_cast<uint64_t>(m_CurrentColorFormat) << 32;
            sig ^= static_cast<uint64_t>(m_CurrentDepthFormat) << 40;

            if (!m_TransientScope.Prepare(
                    m_TransientCache, s.viewTargets->GetDesc(), s.viewTargets->GetGeneration(),
                    transientPlan, RenderTransientFrame::AllocationMode::AliasingIfValidated, sig) ||
                !m_TransientScope.KeepAliveAll(Commands())) {
                KITE_CORE_ERROR("Transient frame graph preparation failed: {0}", m_TransientScope.GetError());
                return false;
            }
            s.activeTransientScope = &m_TransientScope;
            s.transientGuard.Scope = s.activeTransientScope;

            m_FeatureRegistry.BindAllTransients(s.featureCtx);

            if (s.base.OpaqueSceneColorTex) m_OpaqueSceneColor = s.base.OpaqueSceneColorTex;
            if (s.base.OpaqueSceneDepthTex) m_OpaqueSceneDepth = s.base.OpaqueSceneDepthTex;
            if (s.lighting.SubsurfaceTempTex) m_SubsurfaceTempTarget = s.lighting.SubsurfaceTempTex;
            if (s.lighting.ScreenStorageTex) m_ScreenStorageTarget = s.lighting.ScreenStorageTex;
            if (s.base.IntermediateFXAATex) m_IntermediateFXAATarget = s.base.IntermediateFXAATex;

            s.graph.SetPrePassAliasHook([this](std::string_view,
                                               const std::vector<nri::Texture*>& textures,
                                               const std::vector<RHIResourceLayout>& layouts,
                                               RHICommandBuffer& cmds) {
                return m_TransientScope.EmitAliasesForTextures(cmds, textures, layouts);
            });
            s.graph.SetPrePassBufferAliasHook([this](std::string_view,
                                                     const std::vector<nri::Buffer*>& buffers,
                                                     const std::vector<RHIAccess>& accesses,
                                                     RHICommandBuffer& cmds) {
                return m_TransientScope.EmitAliasesForBuffers(cmds, buffers, accesses);
            });
        }
        return true;
    }

}
