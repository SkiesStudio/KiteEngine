#include <Kite/RenderService.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include "Passes/SubsurfaceScatteringPass.hpp"
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/Log.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <cmath>
#include <string_view>

namespace Kite {
    RenderService& RenderService::Get() { static RenderService service; return service; }
    RenderService::RenderService() : m_StateSnapshot(PackState(RenderServiceState::Stopped, 1)) {}
    RenderService::~RenderService() { Shutdown(); m_Lifetime.reset(); }
    bool RenderService::ConfigureProductArguments(int argc, char* const* argv, std::string& error) {
        RenderFeatureRequests requests;
        if (!ParseRenderFeatureArguments(argc, argv, requests, error)) return false;
        auto policy = EvaluateRenderProductRollout(requests);
        std::lock_guard lock(m_OwnerMutex);
        if (m_Initialized || m_Owner != std::thread::id{}) { error = "Product render policy requires stopped service"; return false; }
        m_ProductRollout = std::move(policy);
        error.clear();
        if (!m_ProductRollout.CanStart) {
            for (const auto& reason : m_ProductRollout.Reasons) error += reason + "\n";
            return false;
        }
        return true;
    }
    RenderProductRollout RenderService::GetProductRollout() const {
        std::lock_guard lock(m_OwnerMutex); return m_ProductRollout;
    }

    uint64_t RenderService::PackState(RenderServiceState state, uint64_t epoch) {
        constexpr uint64_t stateMask = 0xffu;
        return (epoch << 8u) | (static_cast<uint64_t>(state) & stateMask);
    }
    RenderStateSnapshot RenderService::UnpackState(uint64_t packed) {
        return {static_cast<RenderServiceState>(packed & 0xffu), packed >> 8u};
    }

    void RenderService::SetState(RenderServiceState state) {
        auto current = m_StateSnapshot.load(std::memory_order_acquire);
        for (;;) {
            const auto previous = UnpackState(current);
            const auto epoch = previous.State == state ? previous.StateEpoch : previous.StateEpoch + 1;
            const auto desired = PackState(state, epoch);
            if (m_StateSnapshot.compare_exchange_weak(current, desired, std::memory_order_acq_rel)) return;
        }
    }

    void RenderService::SetInitProgressCallback(InitProgressCallback callback) {
        std::lock_guard lock(m_OwnerMutex);
        m_InitProgressCallback = std::move(callback);
    }

    bool RenderService::Init() {
        bool initialized = false;
        bool canStart = false;
        std::thread::id owner;
        InitProgressCallback progressCallback;
        {
            std::lock_guard lock(m_OwnerMutex);
            initialized = m_Initialized.load(std::memory_order_acquire);
            owner = m_Owner;
            canStart = m_ProductRollout.CanStart;
            progressCallback = m_InitProgressCallback;
        }
        if (!canStart) { SetState(RenderServiceState::Failed); return false; }
        auto& device = RHI::RHIDevice::Get();
        if (initialized && owner == std::this_thread::get_id() &&
            m_RHIRenderer && m_Epoch == device.GetEpoch() && device.CanCreateResources()) return true;
        if (owner != std::thread::id{} && owner != std::this_thread::get_id()) {
            KITE_CORE_ERROR("RenderService::Init rejected on a non-owner thread");
            return false;
        }
        Shutdown();
        SetState(RenderServiceState::Starting);
        {
            std::lock_guard lock(m_OwnerMutex);
            m_Owner = std::this_thread::get_id();
        }
        auto failInitialization = [&] {
            SetState(RenderServiceState::Failed);
            std::lock_guard lock(m_OwnerMutex);
            m_Owner = {};
            return false;
        };
        if (device.IsNativeReady()) {
            if (!device.CanCreateResources()) return failInitialization();
            auto candidate = std::make_unique<RHISceneRenderer>();
            candidate->SetInitProgressCallback(std::move(progressCallback));
            if (!candidate->Init()) return failInitialization();
            m_RHIRenderer = std::move(candidate); m_Epoch = device.GetEpoch();
            std::weak_ptr<int> alive = m_Lifetime;
            device.GetResources().BeforeDeviceClose([this, alive] { if (alive.lock()) Shutdown(); });
        } else return failInitialization();
        m_Initialized.store(true, std::memory_order_release); SetState(RenderServiceState::Running); return true;
    }
    void RenderService::Shutdown() {
        std::thread::id owner;
        {
            std::lock_guard lock(m_OwnerMutex);
            owner = m_Owner;
        }
        if (owner != std::thread::id{} && owner != std::this_thread::get_id()) {
            KITE_CORE_ERROR("RenderService::Shutdown rejected on a non-owner thread");
            return;
        }
        if (m_Initialized.load(std::memory_order_acquire)) SetState(RenderServiceState::Draining);
        if (m_RHIRenderer) RuntimeRenderTargetRegistry::Get().ReleaseAllNative();
        m_DefaultMainTargets.reset(); m_NativeSourceMeshes.clear();
        m_RHIRenderer.reset();
        m_ScratchWorld.ResetForReuse();
        m_LastRenderResult = {};
        m_LastBudgetReport = {};
        {
            std::lock_guard<std::mutex> diagLock(m_DiagnosticsMutex);
            m_PublishedMainDiagnostics = {};
        }
        m_Initialized.store(false, std::memory_order_release); m_Epoch = 0;
        m_LastPhysicsDebugLineCount.store(0, std::memory_order_release);
        {
            std::lock_guard lock(m_OwnerMutex);
            m_Owner = {};
        }
        SetState(RenderServiceState::Stopped);
    }
    bool RenderService::IsOwnerThread() const {
        std::thread::id owner;
        {
            std::lock_guard lock(m_OwnerMutex);
            owner = m_Owner;
        }
        if (owner == std::thread::id{} || owner != std::this_thread::get_id()) return false;
        const auto& device = RHI::RHIDevice::Get();
        return !device.IsNativeReady() || device.IsOwnerThread();
    }
    bool RenderService::TransferOwnerThread(std::thread::id newOwner) {
        if (newOwner == std::thread::id{}) return false;
        std::thread::id prevOwner;
        {
            std::lock_guard lock(m_OwnerMutex);
            prevOwner = m_Owner;
            if (prevOwner != std::thread::id{} && prevOwner != std::this_thread::get_id()) {
                return false;
            }
        }
        auto& device = RHI::RHIDevice::Get();
        if (device.IsInitialized() && !device.TransferOwnerThread(newOwner)) {
            return false;
        }
        std::lock_guard lock(m_OwnerMutex);
        m_Owner = newOwner;
        return true;
    }
    RenderServiceState RenderService::GetState() const {
        return GetStateSnapshot().State;
    }
    RenderStateSnapshot RenderService::GetStateSnapshot() const {
        const auto& device = RHI::RHIDevice::Get();
        for (;;) {
            const auto serviceBefore = UnpackState(m_StateSnapshot.load(std::memory_order_acquire));
            const auto rhiBefore = device.GetStateSnapshot();
            const auto serviceAfter = UnpackState(m_StateSnapshot.load(std::memory_order_acquire));
            const auto rhiAfter = device.GetStateSnapshot();
            if (serviceBefore.StateEpoch != serviceAfter.StateEpoch || rhiBefore.StateEpoch != rhiAfter.StateEpoch) continue;

            RenderServiceState state = serviceBefore.State;
            switch (rhiBefore.State) {
                case RHI::RHIDeviceState::SurfaceRebuildRequired: state = RenderServiceState::SurfaceRebuildRequired; break;
                case RHI::RHIDeviceState::Lost: state = RenderServiceState::DeviceLost; break;
                case RHI::RHIDeviceState::Stopping: state = RenderServiceState::Draining; break;
                default: break;
            }
            // Both domains are monotonic. Packing them keeps the producer-visible
            // epoch monotonic while preserving which domain advanced it.
            const auto epoch = (serviceBefore.StateEpoch << 32u) | (rhiBefore.StateEpoch & 0xffffffffu);
            return {state, epoch};
        }
    }
    uint64_t RenderService::GetStateEpoch() const {
        return GetStateSnapshot().StateEpoch;
    }
    bool RenderService::RequireOwner(std::string_view operation) const {
        if (IsOwnerThread()) return true;
        KITE_CORE_ERROR("RenderService operation '{0}' rejected on a non-owner thread", operation);
        return false;
    }
    RenderOwnershipReport RenderService::GetOwnershipReport() const {
        const auto& device = RHI::RHIDevice::Get();
        RenderOwnershipReport report;
        const auto state = GetStateSnapshot();
        report.State = state.State;
        report.StateEpoch = state.StateEpoch;
        {
            std::lock_guard lock(m_OwnerMutex);
            report.OwnerBound = m_Owner != std::thread::id{};
        }
        report.IsOwnerThread = IsOwnerThread();
        report.NativeReady = device.IsNativeReady();
        report.ContextReady = device.IsContextReady();
        report.RHIIsOwnerThread = device.IsOwnerThread();
        report.RHIState = device.GetStateSnapshot();
        report.OwnershipAligned = report.OwnerBound && report.IsOwnerThread &&
            (!report.NativeReady || report.RHIIsOwnerThread);
        report.Backend = device.GetBackend();
        report.DeviceCapabilities = device.GetCapabilities();

        if (!report.OwnerBound) report.OwnerDiagnostic = "RenderService has no bound owner thread";
        else if (!report.OwnershipAligned) report.OwnerDiagnostic = "RenderService and RHI resource ownership are not aligned";
        else if (!report.NativeReady) report.OwnerDiagnostic = "Native RHI device is not ready";
        else if (report.RHIState.State == RHI::RHIDeviceState::Lost) report.OwnerDiagnostic = "Native RHI device is lost";
        else if (report.RHIState.State == RHI::RHIDeviceState::SurfaceRebuildRequired) report.OwnerDiagnostic = "Native RHI surface rebuild is required";
        else if (!report.DeviceCapabilities.SupportsRenderWorkerOwnership) report.OwnerDiagnostic = "Native render-worker ownership requires the C11-03 probe";
        else report.OwnerDiagnostic = "Native render-worker ownership is enabled";
        return report;
    }
    std::optional<DynamicReflectionProbeStatus> RenderService::GetDynamicReflectionProbeStatus(
        uint64_t entityID, UUID stableUUID) const {
        if (!IsOwnerThread() || !m_RHIRenderer) return std::nullopt;
        return m_RHIRenderer->GetDynamicReflectionProbeStatus(entityID, stableUUID);
    }

    DynamicReflectionCaptureCacheStats RenderService::GetDynamicReflectionCaptureCacheStats() const {
        if (!IsOwnerThread() || !m_RHIRenderer) return {};
        return m_RHIRenderer->GetDynamicReflectionCaptureCacheStats();
    }

    OctahedralPrefilterStats RenderService::GetOctahedralPrefilterStats() const {
        if (!IsOwnerThread() || !m_RHIRenderer) return {};
        return m_RHIRenderer->GetOctahedralPrefilterStats();
    }

    void RenderService::RequestDynamicReflectionCapture(uint64_t entityID, UUID stableUUID) {
        if (RequireOwner("RequestDynamicReflectionCapture") && m_RHIRenderer) {
            m_RHIRenderer->RequestDynamicReflectionCapture(entityID, stableUUID);
        }
    }

    void RenderService::InvalidateDynamicReflectionProbe(
        uint64_t entityID, UUID stableUUID, const std::string& reason) {
        if (RequireOwner("InvalidateDynamicReflectionProbe") && m_RHIRenderer) {
            m_RHIRenderer->InvalidateDynamicReflectionProbe(entityID, stableUUID, reason);
        }
    }

    RendererCapabilities RenderService::GetActiveCapabilities() const {
        const auto& device = RHI::RHIDevice::Get();
        if (m_RHIRenderer && device.IsNativeReady() && m_Epoch == device.GetEpoch()) {
            auto caps = QueryRendererCapabilities(device.GetCapabilities());
            caps.SupportsCascadedShadows = m_RHIRenderer->GetCascadedShadows().IsSupported();
            caps.SupportsLocalLightShadows = m_RHIRenderer->GetLocalShadows().IsSupported();
            return caps;
        }
        return QueryRendererCapabilities(RendererBackendType::None);
    }
    RenderResult RenderService::RenderViewInternal(const RenderWorld* borrowedWorld, RenderWorld* ownedWorld, const ViewRequest& request,
                                                   const std::shared_ptr<const void>& materialGraphOverride) {
        const RenderWorld& sourceWorld = ownedWorld ? *ownedWorld : *borrowedWorld;
        auto fail = [&](std::string error) {
            RenderResult failure;
            failure.ErrorMessage = std::move(error);
            if (IsOwnerThread()) {
                m_LastRenderResult = failure;
                m_LastBudgetReport = {};
            }
            return failure;
        };
        if (!sourceWorld.ErrorMessage.empty()) return fail(sourceWorld.ErrorMessage);
        if (!request.Width || !request.Height) return fail("A minimized or empty view cannot record GPU work");
        if (!Init()) return fail("RenderService backend/context is unavailable");
        RenderResult result;
        // Resource resolution happens after extraction, on owned records only.
        RenderViewOverrides overrides;
        overrides.OverrideReflectionCaptureSource = true;
        overrides.ReflectionCaptureSource = request.ReflectionCaptureSource;
        overrides.ExtraDebugLines = &request.ExtraDebugLines;
        overrides.MaterialGraphGenerationOverride = materialGraphOverride;
        overrides.ViewportRect = request.ViewportRect;
        overrides.ClearMode = request.ClearMode;
        overrides.ViewInstanceKey = request.ViewInstanceKey;
        overrides.ProfilerFrameIndex = request.ProfilerFrameIndex;
        overrides.SkipTargetTextureId = !request.SkipTargetTextureId.empty()
            ? RuntimeRenderTargetRegistry::NormalizeTargetId(request.SkipTargetTextureId)
            : sourceWorld.SkipTargetTextureId;

        std::optional<RenderWorld> localPrepared;
        auto ensureMutablePrepared = [&]() -> RenderWorld& {
            if (ownedWorld) return *ownedWorld;
            if (!localPrepared) localPrepared.emplace(sourceWorld);
            return *localPrepared;
        };
        auto meshKey = [](const RenderMeshRecord& mesh) {
            auto key = std::to_string(FileSystem::GetSourceGeneration()) + ":" + mesh.MeshURI;
            if (mesh.Source) return key + ":source:" + std::to_string(MeshSourceRevision(*mesh.Source));
            if (!mesh.MeshURI.empty() && !ParseBuiltinMesh(mesh.MeshURI)) {
                std::error_code error;
                const auto path = FileSystem::ResolveAssetPath(mesh.MeshURI);
                const auto revision = std::filesystem::last_write_time(path,error);
                if (!error) key += ":" + std::to_string(revision.time_since_epoch().count());
            }
            return key;
        };
        if (m_RHIRenderer) {
            const auto& readMeshes = (localPrepared ? *localPrepared : sourceWorld).MeshTable;
            for (size_t i = 0; i < readMeshes.size(); ++i) {
                if (readMeshes[i].Source && !readMeshes[i].NativeMesh) {
                    if (auto found = m_NativeSourceMeshes.find(meshKey(readMeshes[i])); found != m_NativeSourceMeshes.end()) {
                        ensureMutablePrepared().MeshTable[i].NativeMesh = found->second;
                    }
                }
            }
        }
        {
            const RenderWorld& checkWorld = localPrepared ? *localPrepared : sourceWorld;
            if (RenderWorldNeedsResourceResolution(checkWorld, m_RHIRenderer != nullptr)) {
                auto& dst = ensureMutablePrepared();
                if (!ResolveRenderWorldResources(dst)) return fail(dst.ErrorMessage);
            }
        }
        if (m_RHIRenderer) {
            const auto& readMeshes = (localPrepared ? *localPrepared : sourceWorld).MeshTable;
            for (const auto& mesh : readMeshes) if (mesh.Source && mesh.NativeMesh) {
                if (m_NativeSourceMeshes.size() >= 256) m_NativeSourceMeshes.clear();
                m_NativeSourceMeshes[meshKey(mesh)] = mesh.NativeMesh;
            }
        }
        const RenderWorld& prepared = localPrepared ? *localPrepared : sourceWorld;
        auto appendUnique = [](std::vector<std::string>& dst, const std::string& item) {
            if (!item.empty() && std::find(dst.begin(), dst.end(), item) == dst.end()) dst.push_back(item);
        };
        auto makeRouteReport = [](const EffectiveViewRouteDecision& route) {
            return BuildEffectiveRouteReport(route);
        };
        auto finish = [&](RenderResult out) {
            m_LastRenderResult = out;
            return out;
        };
        auto collectMeshFeatures = [&](bool& customShader, bool& usesMaterialGraph, bool& refraction, bool& subsurface, bool& absorption) {
            const RHI::RHIType nativeBackend = m_RHIRenderer ? RHI::RHIDevice::Get().GetBackend() : RHI::RHIType::None;
            auto inspectMaterial = [&](const RenderMaterialData& mat) {
                customShader |= mat.UseCustomShader || mat.UseMaterialGraph;
                usesMaterialGraph |= mat.UseMaterialGraph;
                subsurface |= mat.SubsurfaceEnabled;
                absorption |= mat.AbsorptionEnabled || (mat.Dispersion > 1e-4f);
                if (mat.UseMaterialGraph) {
                    bool gRef = false, gSSS = false, gAbs = false;
                    if (materialGraphOverride) {
                        auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(materialGraphOverride);
                        if (directGen) {
                            gRef = directGen->Program.Graph.UsesRefraction;
                            gSSS = directGen->Program.Graph.UsesSubsurface;
                            gAbs = directGen->Program.Graph.UsesAbsorptionOrDispersion;
                        }
                    } else if (m_RHIRenderer) {
                        m_RHIRenderer->GetCustomProgramCache().PeekMaterialGraphFeatures(
                            mat.MaterialPath, nativeBackend, gRef, gSSS, gAbs);
                    }
                    refraction |= gRef;
                    subsurface |= gSSS;
                    absorption |= gAbs;
                }
                if (mat.RHIMaterialAsset) {
                    const auto& desc = mat.RHIMaterialAsset->GetDesc();
                    refraction |= desc.RefractionEnabled;
                    subsurface |= desc.SubsurfaceEnabled;
                    absorption |= desc.AbsorptionEnabled || (desc.Dispersion > 1e-4f);
                }
            };
            for (const auto& mat : prepared.MaterialTable) {
                inspectMaterial(mat);
            }
            for (const auto& skin : prepared.Skins) {
                for (const auto& subMat : skin.SubmeshMaterials) {
                    inspectMaterial(subMat);
                }
            }
        };
        if (m_RHIRenderer) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanSubmit()) return finish(fail("Render device cannot submit"));
            const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
            const auto* fog = prepared.VolumetricFog ? &*prepared.VolumetricFog : nullptr;
            const bool hasDepth = request.ViewTargets ? request.ViewTargets->GetDesc().EnableDepth :
                request.DepthTarget != nullptr || (!request.ColorTarget && request.Kind == RenderViewKind::Main);
            const auto settings = ViewTargetContract::ResolveEffectiveSettings(
                backendPolicy.ResolveSettings(request.Settings), false, hasDepth, fog);
            ViewRoutePolicyInput routeInput{};
            routeInput.ViewKind = request.Kind;
            routeInput.EffectiveMSAASamples = std::max<uint8_t>(1u, settings.MSAASamples);
            routeInput.HasDepth = hasDepth;
            routeInput.IsSubCapture = false;
            routeInput.HasAdmittedMeshletProducts = false;
            routeInput.HasSkeletalMeshes = !prepared.Skins.empty();
            routeInput.HasDeformedVertexArena = false;
            routeInput.RequestClusteredLighting = settings.EnableClusteredLighting;
            routeInput.RequestBindlessMaterials = settings.EnableBindlessMaterials;
            routeInput.RequestRayTracing = request.Settings.EnableRayTracing;
            const auto routeDecision = ResolveEffectiveViewRoute(backendPolicy, request.Settings, routeInput);
            m_LastBudgetReport = ComputeRenderQualityBudgetReport(request.Width, request.Height, request.Settings, &backendPolicy);
            auto targets = request.ViewTargets;
            auto* color = request.ColorTarget; auto* depth = request.DepthTarget;
            if (targets) {
                if (!targets->Validate()) return fail("Invalid or unsupported view target configuration");
                if (!color) color = targets->Get(RHI::RHIViewTarget::Color);
                if (!depth) depth = targets->Get(RHI::RHIViewTarget::Depth);
            }
            if (!color && !targets && request.Kind == RenderViewKind::Main) {
                ViewTargetContract::ViewTargetPolicyInput targetInput;
                targetInput.Width = request.Width;
                targetInput.Height = request.Height;
                targetInput.EnableDepth = true;
                targetInput.OwnPrimary = true;
                targetInput.IsSubCapture = false;
                targetInput.WantsSubsurface = Passes::SubsurfaceScatteringPass::SceneRequiresSubsurfacePass(
                    prepared, settings, std::max<uint8_t>(1u, settings.MSAASamples));
                targetInput.VolumetricFog = fog;
                targetInput.DDGIProbeGrid = prepared.DDGIProbeGrid ? &*prepared.DDGIProbeGrid : nullptr;
                const RHI::RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(settings, targetInput);
                if (!m_DefaultMainTargets || !m_DefaultMainTargets->IsValid() || m_DefaultMainTargets->GetDesc() != desc) {
                    auto candidate = std::make_shared<RHI::RHIViewTargets>();
                    if (!candidate->Configure(desc, nullptr, nullptr, RHI::FroxelHistoryPolicy::AllowStaticFog))
                        return finish(fail("Default view target creation failed; previous generation retained"));
                    m_DefaultMainTargets = std::move(candidate);
                }
                targets = m_DefaultMainTargets;
                color = targets->Get(RHI::RHIViewTarget::Color); depth = targets->Get(RHI::RHIViewTarget::Depth);
            } else if (!color && !targets && request.Kind == RenderViewKind::SecondaryCamera &&
                       m_DefaultMainTargets && m_DefaultMainTargets->IsValid()) {
                // Draw secondary overlay/split-screen directly into Main's color/depth with its own keyed policy
                color = m_DefaultMainTargets->Get(RHI::RHIViewTarget::Color);
                depth = m_DefaultMainTargets->Get(RHI::RHIViewTarget::Depth);
            }
            if (!color || !color->IsValid() || !color->GetRTV() || color->GetHandle().Epoch != m_Epoch ||
                color->GetWidth() != request.Width || color->GetHeight() != request.Height || color->GetDesc().SampleCount != 1)
                return finish(fail("Invalid, stale or mismatched view color target"));
            if (depth && (!depth->IsValid() || !depth->GetDSV() || depth->GetHandle().Epoch != m_Epoch ||
                depth->GetWidth() != request.Width || depth->GetHeight() != request.Height || depth->GetDesc().SampleCount != 1))
                return finish(fail("Invalid, stale or mismatched view depth target"));
            m_RHIRenderer->RenderWorldView(prepared, request.Camera, color, depth, request.Settings,
                                           request.PhysicsScene, targets, request.CameraCut, request.Kind,
                                           request.DeltaTime, &overrides);
            if (!m_RHIRenderer->WasLastRenderSuccessful()) {
                const auto& diagnostic=m_RHIRenderer->GetCascadedShadows().GetDiagnostic();
                return finish(fail(diagnostic.empty()?"View preparation, recording or submission failed":diagnostic));
            }
            const auto& effectiveRoute = m_RHIRenderer->GetLastEffectiveViewRoute();
            m_LastPhysicsDebugLineCount.store(m_RHIRenderer->GetPhysicsDebugLineCount(), std::memory_order_release);
            result.Success = true; result.CompletionToken = m_RHIRenderer->GetLastCompletion();
            result.DrawCallCount = m_RHIRenderer->GetDrawCallCount(); result.RenderedEntityCount = m_RHIRenderer->GetRenderedEntityCount();
            result.ResolvedSettings = settings;
            result.EffectiveRoute = makeRouteReport(effectiveRoute);
            result.EffectiveRoute.ProbeStorageSummary = m_RHIRenderer->GetActiveProbeStorageSummary(
                effectiveRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral
                    ? ReflectionProbeStorageMode::Octahedral
                    : ReflectionProbeStorageMode::Cubemap);
            if (request.Kind == RenderViewKind::Main) {
                RenderFrameDiagnostics snapshot = m_RHIRenderer->GetDiagnostics().GetFrame();
                snapshot.EffectiveRoute = result.EffectiveRoute;
                std::lock_guard<std::mutex> diagLock(m_DiagnosticsMutex);
                m_PublishedMainDiagnostics = std::move(snapshot);
            }
            result.Fallbacks = m_RHIRenderer->GetDiagnostics().GetFrame().Fallbacks;
            for (const auto& rd : effectiveRoute.Diagnostics) {
                appendUnique(result.Fallbacks, rd);
            }
            bool customShader = false, usesMaterialGraph = false, refraction = false, subsurface = false, absorption = false;
            collectMeshFeatures(customShader, usesMaterialGraph, refraction, subsurface, absorption);
            for (const auto& md : backendPolicy.CollectMaterialFeatureDiagnostics(settings, customShader, refraction, subsurface, absorption)) {
                appendUnique(result.Fallbacks, md);
            }
            (void)usesMaterialGraph;
            result.UsedFallback = !result.Fallbacks.empty();
            if (request.Settings.Wireframe)
                result.ErrorMessage = GetActiveCapabilities().AdvancedFeatureDiagnostic;
            const auto& shadowDiagnostic=m_RHIRenderer->GetCascadedShadows().GetDiagnostic();
            if (!shadowDiagnostic.empty()) {
                if (!result.ErrorMessage.empty()) result.ErrorMessage += " ";
                result.ErrorMessage += shadowDiagnostic;
            }
            const auto& localDiagnostic=m_RHIRenderer->GetLocalShadows().GetDiagnostic();
            if(!localDiagnostic.empty()) {
                if(!result.ErrorMessage.empty())result.ErrorMessage+=" ";
                result.ErrorMessage+=localDiagnostic;
            }
            return finish(std::move(result));
        }
        return finish(fail("Native RHI renderer is unavailable"));
    }
    RenderResult RenderService::RenderView(const RenderWorld& world, const ViewRequest& request) {
        return RenderViewInternal(&world, nullptr, request);
    }

    RenderResult RenderService::RenderView(RenderWorld&& world, const ViewRequest& request) {
        return RenderViewInternal(nullptr, &world, request);
    }

    RenderResult RenderService::RenderView(Scene& scene, const ViewRequest& request) {
        const ViewPixelRect pixelRect = ResolveViewportPixelRect(request.ViewportRect, request.Width, request.Height);
        SceneExtractionOptions options;
        options.CameraOverride = &request.Camera;
        options.UpdateTransforms = !request.TransformsCurrent;
        options.FallbackAspectRatio = (pixelRect.Height > 0)
            ? (static_cast<float>(pixelRect.Width) / static_cast<float>(pixelRect.Height))
            : (request.Height > 0 ? static_cast<float>(request.Width) / static_cast<float>(request.Height) : (16.0f / 9.0f));
        options.CullingMask = request.CullingMask;
        options.IsGameplayViewOverride = request.IsGameplayView ? std::optional<bool>(true) : std::nullopt;
        options.SkipTargetTextureId = request.SkipTargetTextureId;
        if (request.Kind == RenderViewKind::Main) {
            options.DebugDraw = request.Settings.DebugDraw;
            if (request.Settings.ShowPhysicsDebug) {
                options.DebugDraw.Enabled = true;
                options.DebugDraw.ShowPhysicsDebug = true;
            }
        } else {
            options.DebugDraw = ViewportDebugDrawSettings::Disabled();
        }
        std::optional<RenderWorld> fallbackWorld;
        RenderWorld* targetWorld = &m_ScratchWorld;
        bool usingScratch = false;
        if (IsOwnerThread() && !m_ScratchWorldInUse) {
            m_ScratchWorldInUse = true;
            usingScratch = true;
        } else {
            fallbackWorld.emplace();
            targetWorld = &*fallbackWorld;
        }
        struct ScratchGuard {
            bool& Flag;
            bool Active;
            ~ScratchGuard() {
                if (Active) Flag = false;
            }
        } scratchGuard{ m_ScratchWorldInUse, usingScratch };

        ExtractRenderWorldInto(scene, *targetWorld, options);
        auto result = RenderViewInternal(nullptr, targetWorld, request);
        if (result.Success && m_RHIRenderer) m_RHIRenderer->PublishMaterialFeedback(scene, *targetWorld);
        return result;
    }

    RenderResult RenderService::RenderView(Scene& scene, const ViewRequest& request,
                                           const std::shared_ptr<const MaterialGraphReadyGeneration>& studioPreviewGeneration) {
        const ViewPixelRect pixelRect = ResolveViewportPixelRect(request.ViewportRect, request.Width, request.Height);
        SceneExtractionOptions options;
        options.CameraOverride = &request.Camera;
        options.UpdateTransforms = !request.TransformsCurrent;
        options.FallbackAspectRatio = (pixelRect.Height > 0)
            ? (static_cast<float>(pixelRect.Width) / static_cast<float>(pixelRect.Height))
            : (request.Height > 0 ? static_cast<float>(request.Width) / static_cast<float>(request.Height) : (16.0f / 9.0f));
        options.CullingMask = request.CullingMask;
        options.IsGameplayViewOverride = request.IsGameplayView ? std::optional<bool>(true) : std::nullopt;
        options.SkipTargetTextureId = request.SkipTargetTextureId;
        if (request.Kind == RenderViewKind::Main) {
            options.DebugDraw = request.Settings.DebugDraw;
            if (request.Settings.ShowPhysicsDebug) {
                options.DebugDraw.Enabled = true;
                options.DebugDraw.ShowPhysicsDebug = true;
            }
        } else {
            options.DebugDraw = ViewportDebugDrawSettings::Disabled();
        }
        std::optional<RenderWorld> fallbackWorld;
        RenderWorld* targetWorld = &m_ScratchWorld;
        bool usingScratch = false;
        if (IsOwnerThread() && !m_ScratchWorldInUse) {
            m_ScratchWorldInUse = true;
            usingScratch = true;
        } else {
            fallbackWorld.emplace();
            targetWorld = &*fallbackWorld;
        }
        struct ScratchGuard {
            bool& Flag;
            bool Active;
            ~ScratchGuard() {
                if (Active) Flag = false;
            }
        } scratchGuard{ m_ScratchWorldInUse, usingScratch };

        ExtractRenderWorldInto(scene, *targetWorld, options);
        auto result = RenderViewInternal(nullptr, targetWorld, request,
                                         std::static_pointer_cast<const void>(studioPreviewGeneration));
        if (result.Success && m_RHIRenderer) m_RHIRenderer->PublishMaterialFeedback(scene, *targetWorld);
        return result;
    }

    void RenderService::PublishMaterialGraph(const std::filesystem::path& assetPath, const MaterialGraphDocument& document) {
        if (m_RHIRenderer && IsOwnerThread() && !assetPath.empty()) {
            m_RHIRenderer->GetCustomProgramCache().SetPublishedMaterialGraph(PathToUtf8(assetPath), document);
        }
    }

    void RenderService::ClearPublishedMaterialGraph(const std::filesystem::path& assetPath) {
        if (m_RHIRenderer && IsOwnerThread() && !assetPath.empty()) {
            m_RHIRenderer->GetCustomProgramCache().ClearPublishedMaterialGraph(PathToUtf8(assetPath));
        }
    }

    RenderFrameDiagnostics RenderService::GetLastFrameDiagnostics() const {
        std::lock_guard<std::mutex> diagLock(m_DiagnosticsMutex);
        return m_PublishedMainDiagnostics;
    }

    void RenderService::SetViewportSize(uint32_t, uint32_t) {
    }

    void RenderService::RetireView(uint64_t viewKey) {
        if (m_RHIRenderer) {
            m_RHIRenderer->RetireView(viewKey);
        }
    }

    uint32_t RenderService::GetPhysicsDebugLineCount() const {
        return m_LastPhysicsDebugLineCount.load(std::memory_order_acquire);
    }

    bool RenderService::CanPickEntity() const {
        return m_RHIRenderer && m_RHIRenderer->GetObjectPicker() && m_RHIRenderer->GetObjectPicker()->IsInitialized();
    }

    uint32_t RenderService::PickEntity(const RenderWorld& world, const PerspectiveCamera& camera,
                                       uint32_t width, uint32_t height, uint32_t x, uint32_t y) const {
        return CanPickEntity() ? m_RHIRenderer->PickEntity(world, camera, width, height, x, y) : RHIObjectPicker::InvalidEntityID;
    }

    uint32_t RenderService::PickEntity(const std::shared_ptr<Scene>& scene, const PerspectiveCamera& camera,
                                       uint32_t width, uint32_t height, uint32_t x, uint32_t y) const {
        return CanPickEntity() ? m_RHIRenderer->PickEntity(scene, camera, width, height, x, y) : RHIObjectPicker::InvalidEntityID;
    }

    void RenderService::SetUseIBL(bool enabled) {
        if (m_RHIRenderer) m_RHIRenderer->SetUseIBL(enabled);
    }

    std::optional<PlanarReflectionCaptureStatus> RenderService::GetPlanarReflectionStatus(
        uint64_t entityID, UUID stableUUID) const {
        if (!m_RHIRenderer) return std::nullopt;
        return m_RHIRenderer->GetPlanarReflectionStatus(entityID, stableUUID);
    }

    PlanarReflectionCacheStats RenderService::GetPlanarReflectionCacheStats() const {
        return m_RHIRenderer ? m_RHIRenderer->GetPlanarReflectionCacheStats() : PlanarReflectionCacheStats{};
    }

    void RenderService::RequestPlanarReflectionCapture(uint64_t entityID, UUID stableUUID) {
        if (m_RHIRenderer) m_RHIRenderer->RequestPlanarReflectionCapture(entityID, stableUUID);
    }

    void RenderService::InvalidatePlanarReflection(uint64_t entityID, UUID stableUUID, const std::string& reason) {
        if (m_RHIRenderer) m_RHIRenderer->InvalidatePlanarReflection(entityID, stableUUID, reason);
    }

    RHI::RHITexture* RenderService::GetDefaultMainColorTarget() const {
        return m_DefaultMainTargets && m_DefaultMainTargets->IsValid() ? m_DefaultMainTargets->Get(RHI::RHIViewTarget::Color) : nullptr;
    }

    const RHI::RHIPipelineLayout* RenderService::GetVFXSimulationPipelineLayout() const {
        return m_RHIRenderer ? m_RHIRenderer->GetVFXSimulationPipelineLayout() : nullptr;
    }

    void RenderService::RegisterVFXCustomGeneration(uint64_t customKey,
                                                    std::shared_ptr<const VFXReadyGeneration> generation) {
        if (m_RHIRenderer) {
            m_RHIRenderer->RegisterVFXCustomGeneration(customKey, std::move(generation));
        }
    }

    void RenderService::UnregisterVFXCustomGeneration(uint64_t customKey) {
        if (m_RHIRenderer) {
            m_RHIRenderer->UnregisterVFXCustomGeneration(customKey);
        }
    }

    size_t RenderService::ReloadModifiedShaders() {
        const bool initialized = m_Initialized.load(std::memory_order_acquire);
        if (initialized && !RequireOwner("ReloadModifiedShaders")) {
            return 0;
        }
        const auto modified = RHI::RHIShaderLibrary::Get().ReloadModifiedShaders();
        if (modified.empty()) {
            return 0;
        }
        KITE_CORE_INFO("Shader hot-reload: detected {} modified shader(s); applying selective pipeline reload.", modified.size());
        if (initialized) {
            if (m_RHIRenderer && m_RHIRenderer->ReloadShaders(modified)) {
                return modified.size();
            }
            KITE_CORE_WARN("RenderService::ReloadModifiedShaders: selective reload fell back to full RenderService restart.");
            Shutdown();
            if (!Init()) {
                KITE_CORE_ERROR("RenderService::ReloadModifiedShaders: failed to re-initialize RenderService after shader reload.");
            }
        }
        return modified.size();
    }
}
