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
#include <Kite/MaterialFrameTrace.hpp>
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
        thread_local std::vector<std::string> s_RecycledTimestampPassNames;

        void RecycleTimestampPassName(std::string& s) {
            if (s.capacity() > 15u && s_RecycledTimestampPassNames.size() < 256u) {
                s_RecycledTimestampPassNames.push_back(std::move(s));
            }
            s.clear();
        }

        std::string AcquireTimestampPassName(std::string_view name) {
            if (!s_RecycledTimestampPassNames.empty()) {
                std::string s = std::move(s_RecycledTimestampPassNames.back());
                s_RecycledTimestampPassNames.pop_back();
                s.assign(name);
                return s;
            }
            return std::string(name);
        }
    } // namespace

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
                    // A compute duration uses two ticks on its own queue. The
                    // graphics frame boundaries have a different time origin.
                    const bool measured = result.Validity == DiagnosticValidity::Valid &&
                        meta.EndQuery < slot.QueryCount &&
                        values[meta.EndQuery] >= values[meta.StartQuery] &&
                        (meta.Queue == "AsyncCompute" ? values[meta.EndQuery] != 0 :
                         values[meta.StartQuery] >= values[0] && values[meta.EndQuery] <= values[1]);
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
            const bool preview = slot.Context && slot.Context->GetInput().Kind == RenderViewKind::AssetPreview;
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
                profFrame.TransientUnaliasedBytes = slot.TransientUnaliasedBytes;
                profFrame.TransientAliasedBytes = slot.TransientAliasedBytes;
                profFrame.AsyncQueueOverlapRatio = slot.AsyncQueueOverlapRatio;
                profFrame.CommandRecordMs = slot.CommandRecordMs;
                profFrame.DeferredTileBinning.TotalTiles = slot.DeferredTileBinning.TotalTiles;
                profFrame.DeferredTileBinning.SimpleTiles = slot.DeferredTileBinning.SimpleTiles;
                profFrame.DeferredTileBinning.ExtendedTiles = slot.DeferredTileBinning.ExtendedTiles;
                profFrame.DeferredTileBinning.SkippedTiles = slot.DeferredTileBinning.SkippedTiles;
                profFrame.DeferredTileBinning.OverflowTiles = slot.DeferredTileBinning.OverflowTiles;
                profFrame.DeferredTileBinning.MaxTileCapacity = slot.DeferredTileBinning.MaxTileCapacity;
                profFrame.DeferredTileBinning.Flags = slot.DeferredTileBinning.Flags;
                profFrame.DeferredTileBinning.Active = slot.DeferredTileBinning.Active;
                profFrame.DeferredTileBinning.FallbackToFullExtended = slot.DeferredTileBinning.FallbackToFullExtended;
                profFrame.DeferredTileBinning.Valid = slot.DeferredTileBinning.TelemetryValid;
                profFrame.Passes.reserve(slot.Passes.size());
                for (size_t index = 0; index < slot.Passes.size(); ++index) {
                    const auto& meta = slot.Passes[index];
                    const auto& timing = result.Passes[index];
                    ProfilerGPUTimingPass profPass{};
                    profPass.Name = meta.Name;
                    profPass.Group = meta.Group;
                    profPass.Queue = meta.Queue.empty() ? std::string("Graphics") : meta.Queue;
                    profPass.CPUTimeMs = meta.CPUTimeMs;
                    profPass.GPUTimeMs = timing.Milliseconds;
                    profPass.DrawCalls = meta.DrawCalls;
                    profPass.IndirectDrawCalls = meta.IndirectDrawCalls;
                    profPass.Dispatches = meta.Dispatches;
                    profPass.TrianglesSubmitted = meta.TrianglesSubmitted;
                    profPass.GPUValid = (timing.Validity == DiagnosticValidity::Valid);
                    profFrame.Passes.push_back(std::move(profPass));
                }
                if (preview) MaterialFrameTrace::RecordPreview(std::move(profFrame));
                else ProfilerSession::Get().AttachGPUTimingFrame(profFrame);
            }
#endif
            if (!preview && (!hasNewResult || result.Completion.Value > newest.Completion.Value)) {
                newest = std::move(result);
                hasNewResult = true;
            }
            slot.Pending = false;
            slot.ProfilerFrameIndex = 0;
            slot.Completion = {};
            slot.Context = nullptr;
            slot.QueryCount = 0;
            for (auto& p : slot.Passes) {
                RecycleTimestampPassName(p.Name);
            }
            slot.Passes.clear();
            if (slot.Passes.capacity() < 64u) {
                slot.Passes.reserve(64u);
            }
            slot.VRAMCommittedBytes = 0;
            slot.VRAMBudgetBytes = 0;
            slot.TransientAliasingRatio = 1.0f;
            slot.TransientUnaliasedBytes = 0;
            slot.TransientAliasedBytes = 0;
            slot.AsyncQueueOverlapRatio = 0.0;
            slot.CommandRecordMs = 0.0;
            slot.DeferredTileBinning = {};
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
            for (auto& p : slot.Passes) {
                RecycleTimestampPassName(p.Name);
            }
            slot.Passes.clear();
            if (slot.Passes.capacity() < 64u) {
                slot.Passes.reserve(64u);
            }
            slot.VRAMCommittedBytes = 0;
            slot.VRAMBudgetBytes = 0;
            slot.TransientAliasingRatio = 1.0f;
            slot.TransientUnaliasedBytes = 0;
            slot.TransientAliasedBytes = 0;
            slot.AsyncQueueOverlapRatio = 0.0;
            slot.CommandRecordMs = 0.0;
            slot.DeferredTileBinning = {};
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

    void RHISceneRenderer::RecordNonGraphicsPassTiming(std::string_view name,
                                                       std::string_view queueName,
                                                       double cpuMs,
                                                       uint32_t dispatches) {
        if (m_ActiveGPUTimestampSlot == static_cast<size_t>(-1)) {
            return;
        }
        auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
        auto& meta = slot.Passes.emplace_back();
        meta.Name = AcquireTimestampPassName(name);
        meta.Group = ClassifyRenderPassGroup(name);
        meta.Queue = std::string(queueName);
        meta.CPUTimeMs = cpuMs;
        meta.Dispatches = dispatches;
        meta.HasQuery = false;
    }

    void RHISceneRenderer::BeginGPUTimestampPass(std::string_view name) {
        if (m_ActiveGPUTimestampSlot == static_cast<size_t>(-1)) return;
        auto& slot = m_GPUTimestampSlots[m_ActiveGPUTimestampSlot];
        auto& meta = slot.Passes.emplace_back();
        meta.Name = AcquireTimestampPassName(name);
        meta.Group = ClassifyRenderPassGroup(name);
        if (Commands().GetQueueType() == RHIQueueType::AsyncCompute) meta.Queue = "AsyncCompute";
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
        options.Settings = &settings;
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
        m_MaterialTextures.BeginFrame();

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
        struct AcceptCoverage {
            const RHISceneRenderer& Renderer;
            const RenderWorld& Snapshot;
            bool Main;
            int Exceptions = std::uncaught_exceptions();
            ~AcceptCoverage() {
                if (Main && Snapshot.CoverageReceipt && std::uncaught_exceptions() == Exceptions &&
                    Renderer.WasLastRenderSuccessful() && Renderer.GetLastCompletion())
                    Snapshot.CoverageReceipt->Accept();
            }
        } coverage{*this, world, !isSubCapture && !pixelRect.IsEmpty()};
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
            if (m_Device) {
                (void)m_CustomProgramCache.PollAsyncMaterialGraphCompiles(*m_Device);
            }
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
                        if (m_InstanceStream) {
                            m_InstanceStream->RetireView(k);
                        }
                        if (m_TerrainDeformationPass) {
                            m_TerrainDeformationPass->RetireView(k);
                        }
                        if (ctx) {
                            const uint64_t ctxPtrKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ctx.get()));
                            std::erase_if(m_DecalViewHistories, [ctxPtrKey](const auto& kv) {
                                return kv.first.ViewKey == ctxPtrKey;
                            });
                            if (m_VisibilityBufferScenePass) {
                                m_VisibilityBufferScenePass->RetireView(ctxPtrKey);
                            }
                            if (m_InstanceStream) {
                                m_InstanceStream->RetireView(ctxPtrKey);
                            }
                            if (m_TerrainDeformationPass) {
                                m_TerrainDeformationPass->RetireView(ctxPtrKey);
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
        if (isSubCapture || clearMode != ViewClearMode::ClearColorAndDepth) {
            effectiveRequestedSettings.RenderScale = 1.0f;
        }
        bool renderScaleClamped = false;
        uint32_t internalWidth = width;
        uint32_t internalHeight = height;
        RHIViewTargets::ComputeInternalRenderExtent(
            width, height, effectiveRequestedSettings.RenderScale,
            internalWidth, internalHeight, &renderScaleClamped);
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

        const PerspectiveCamera activeCamera = (world.HasViewOrigin && world.ViewOriginD != glm::dvec3(0.0))
            ? camera.MakeRelativeToOrigin(world.ViewOriginD)
            : camera;

        if (!isSubCapture) {
            if (!EffectiveReflectionCaptureSource(world)) {
                m_CaptureCoordinator->ScheduleDynamicReflectionCaptures(world, activeCamera.GetPosition(), settings);
            }
            m_CaptureCoordinator->SchedulePlanarReflectionCaptures(world, activeCamera, settings, viewTargets.get());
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
        viewInput.Width = internalWidth;
        viewInput.Height = internalHeight;
        viewInput.OutputWidth = width;
        viewInput.OutputHeight = height;
        viewInput.RenderScale = settings.RenderScale;
        viewInput.Camera = activeCamera;
        viewInput.Settings = settings;
        viewInput.Targets = viewTargets;
        viewInput.FeatureGeneration = HashViewFeaturePolicy(settings) ^
            (static_cast<uint64_t>(m_CurrentColorFormat) * 0x9e3779b97f4a7c15ull) ^
            (static_cast<uint64_t>(m_CurrentDepthFormat) * 0xbf58476d1ce4e5b9ull);
        viewInput.SceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
        viewInput.SceneInstanceID = world.SceneInstanceID;
        viewInput.ViewInstanceKey = viewInstanceKey;
        viewInput.ViewOriginD = world.ViewOriginD;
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
        if (renderScaleClamped) {
            viewCtx.Diagnostics().AddFallback("render_scale_clamped:[0.50,1.00]");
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
            world, activeCamera.GetPosition(), {}, settings.EnableSSR, world.SceneRevision, reflectionSamplePoints);
        m_LastReflectionFrame = reflectionFrame;
        const bool rtDDGICapable = !isSubCapture &&
            backendPolicy.Supports(BackendFeature::RayTracing) &&
            m_Device->GetCapabilities().SupportsRayQuery &&
            m_RayTracingASManager && m_RayTracingASManager->IsInitialized() &&
            m_DDGIPass && m_DDGIPass->SupportsRayTracing();
        const auto giFrame = m_GIService.Prepare(
            world, settings, backendPolicy.Supports(BackendFeature::Compute), world.SceneRevision, rtDDGICapable);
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
#if KITE_ENABLE_PROFILER
        } else if (!isSubCapture && viewKind == RenderViewKind::AssetPreview &&
                   overrides && overrides->ProfilerFrameIndex && MaterialFrameTrace::WantsPreview()) {
            BeginGPUTimestampFrame(overrides->ProfilerFrameIndex);
#endif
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
        Passes::VFXDepthCollisionViewContext vfxDepthCtx{};
        if (!isSubCapture && activeSampleCount == 1u) {
            const VFXDepthHistoryFrame prevVfxDepth = viewCtx.GetVFXDepthHistory();
            if (prevVfxDepth.Valid &&
                prevVfxDepth.Width == internalWidth &&
                prevVfxDepth.Height == internalHeight) {
                const RHI::RHITexture* prevTex = prevVfxDepth.UsesTAAHistoryTarget
                    ? (viewTargets ? viewTargets->Get(RHIViewTarget::TAAHistoryDepth) : nullptr)
                    : (m_VFXSimulationPass
                           ? m_VFXSimulationPass->FindFallbackDepthHistory(
                                 m_LastVFXViewKey, internalWidth, internalHeight,
                                 RHI::FromNRIFormat(m_CurrentDepthFormat))
                           : nullptr);
                if (prevTex && prevTex->IsValid() && prevTex->GetSRV()) {
                    const glm::mat4 rebasedPrevVP = LWCContract::RebaseViewProjectionForOriginShift(
                        prevVfxDepth.UnjitteredViewProj, prevVfxDepth.ViewOriginD, world.ViewOriginD);
                    vfxDepthCtx.PrevDepthTexture = prevTex;
                    vfxDepthCtx.PrevViewProj = rebasedPrevVP;
                    vfxDepthCtx.PrevInvViewProj = glm::inverse(rebasedPrevVP);
                    vfxDepthCtx.PrevProj = prevVfxDepth.Proj;
                    vfxDepthCtx.PrevCamPosLocal = prevVfxDepth.CameraPosLocal -
                        glm::vec3(world.ViewOriginD - prevVfxDepth.ViewOriginD);
                    vfxDepthCtx.Width = prevVfxDepth.Width;
                    vfxDepthCtx.Height = prevVfxDepth.Height;
                    vfxDepthCtx.Valid = true;
                }
            }
        }
        if (!m_EnvironmentCoordinator->BeginFrame() || !m_ForwardOpaquePass->BeginFrame() ||
            !m_SkyboxAndResolvePass->BeginFrame() || !m_DDGIPass->BeginFrame() ||
            !m_SkinningPalettePool.BeginFrame() ||
            !m_DrawListBuilder->ResetCustomDescriptorPool() ||
            (m_VFXSimulationPass && !m_VFXSimulationPass->PrepareFrame(world, &vfxDepthCtx)) ||
            (m_VFXViewPreparePass && m_VFXSimulationPass &&
             !m_VFXViewPreparePass->PrepareView(world, activeCamera, m_LastVFXViewKey, *m_VFXSimulationPass))) {
            viewCtx.AbandonFrame();
            return;
        }
        m_LastRenderedEntityCount = 0;
        m_LastStreamedTransformBytes = 0;

        nri::Texture* sceneTargetTexture = colorTarget;
        nri::Descriptor* sceneTargetRTV = colorRTV;
        nri::Descriptor* sceneDepthDSV = depthDSV;
        nri::Format sceneTargetFormat = m_CurrentColorFormat;
        if (viewTargets->GetDesc().IsScaled() && sceneDepthTexture) {
            if (auto* internalDepth = viewTargets->Get(RHIViewTarget::InternalDepth);
                internalDepth && internalDepth->IsValid()) {
                sceneDepthTexture = internalDepth->GetNative();
                sceneDepthDSV = internalDepth->GetDSV();
                m_ExternalDepthTarget = internalDepth;
            }
        }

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
            jitterX = (s_Halton2[viewCtx.GetFrameIndex() % 8] - 0.5f) / static_cast<float>(internalWidth) * settings.TAAJitterSpread;
            jitterY = (s_Halton3[viewCtx.GetFrameIndex() % 8] - 0.5f) / static_cast<float>(internalHeight) * settings.TAAJitterSpread;
        }
        viewCtx.SetJitter({ jitterX, jitterY });
        const glm::mat4 unjitteredProjZO = activeCamera.GetProjectionMatrixZO();
        const glm::mat4 unjitteredViewProjZO = unjitteredProjZO * activeCamera.GetViewMatrix();
        const glm::mat4 projZO = TAAContract::ApplyProjectionJitter(unjitteredProjZO, {jitterX, jitterY});
        const glm::mat4 viewProjZO = projZO * activeCamera.GetViewMatrix();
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
        const ViewPixelRect internalPixelRect = pixelRect.IsFullTarget(width, height)
            ? ViewPixelRect{0u, 0u, internalWidth, internalHeight}
            : pixelRect;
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
            clearMode, internalPixelRect, effectiveRequestedSettings.EnableRayTracing
        });
        m_MaterialTextures.RetireCompleted(m_LastCompletion);
    }
}
