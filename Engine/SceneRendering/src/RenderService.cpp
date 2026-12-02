#include <Kite/RenderService.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include "Passes/SubsurfaceScatteringPass.hpp"
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/Log.hpp>
#include <Kite/Window.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/ImageSource.hpp>
#include <GLFW/glfw3.h>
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

    bool RenderService::Init() {
        bool initialized = false;
        bool canStart = false;
        std::thread::id owner;
        {
            std::lock_guard lock(m_OwnerMutex);
            initialized = m_Initialized.load(std::memory_order_acquire);
            owner = m_Owner;
            canStart = m_ProductRollout.CanStart;
        }
        if (!canStart) { SetState(RenderServiceState::Failed); return false; }
        auto& device = RHI::RHIDevice::Get();
        void* context = Window::HasActiveContext() ? glfwGetCurrentContext() : nullptr;
        if (initialized && owner == std::this_thread::get_id() &&
            ((m_RHIRenderer && m_Epoch == device.GetEpoch() && device.CanCreateResources()) ||
             (m_GLRenderer && m_GLContext == context && context))) return true;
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
            if (!candidate->Init()) return failInitialization();
            m_RHIRenderer = std::move(candidate); m_Epoch = device.GetEpoch();
            std::weak_ptr<int> alive = m_Lifetime;
            device.GetResources().BeforeDeviceClose([this, alive] { if (alive.lock()) Shutdown(); });
        } else if (context) {
            auto candidate = std::make_unique<SceneRenderer>();
            if (!candidate->IsReady()) return failInitialization();
            m_GLRenderer = std::move(candidate); m_GLContext = context;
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
        if (m_GLRenderer) RuntimeRenderTargetRegistry::Get().ReleaseAllGL();
        m_DefaultMainTargets.reset(); m_GLMeshes.clear(); m_ResolvedGLMaterials.clear(); m_NativeSourceMeshes.clear();
        m_RHIRenderer.reset(); m_GLRenderer.reset();
        m_LastRenderResult = {};
        m_LastBudgetReport = {};
        m_GLDiagnostics = {};
        m_Initialized.store(false, std::memory_order_release); m_Epoch = 0; m_GLContext = nullptr;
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
        else if (report.Backend == RHI::RHIType::OpenGL) report.OwnerDiagnostic = "OpenGL remains synchronous until context transfer is proven";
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
            auto caps=QueryRendererCapabilities(device.GetBackend() == RHI::RHIType::Vulkan ?
                RendererBackendType::ModernRHI_Vulkan : RendererBackendType::ModernRHI_D3D12);
            caps.SupportsCascadedShadows=m_RHIRenderer->GetCascadedShadows().IsSupported();
            caps.SupportsLocalLightShadows=m_RHIRenderer->GetLocalShadows().IsSupported();
            return caps;
        }
        if (m_GLRenderer && Window::HasActiveContext() && m_GLContext == glfwGetCurrentContext())
            return QueryRendererCapabilities(RendererBackendType::OpenGL_Compatibility);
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
        overrides.SkipTargetTextureId = !request.SkipTargetTextureId.empty()
            ? RuntimeRenderTargetRegistry::NormalizeTargetId(request.SkipTargetTextureId)
            : sourceWorld.SkipTargetTextureId;

        std::optional<RenderWorld> localPrepared;
        auto ensureMutablePrepared = [&]() -> RenderWorld& {
            if (ownedWorld) return *ownedWorld;
            if (!localPrepared) localPrepared.emplace(sourceWorld);
            return *localPrepared;
        };
        auto meshKey = [](const RenderMeshInstance& mesh) {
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
            const auto& readMeshes = (localPrepared ? *localPrepared : sourceWorld).Meshes;
            for (size_t i = 0; i < readMeshes.size(); ++i) {
                if (readMeshes[i].Source && !readMeshes[i].NativeMesh) {
                    if (auto found = m_NativeSourceMeshes.find(meshKey(readMeshes[i])); found != m_NativeSourceMeshes.end()) {
                        ensureMutablePrepared().Meshes[i].NativeMesh = found->second;
                    }
                }
            }
        }
        if (m_GLRenderer) {
            const auto& readMeshes = (localPrepared ? *localPrepared : sourceWorld).Meshes;
            for (size_t i = 0; i < readMeshes.size(); ++i) {
                if (!readMeshes[i].GLMesh) {
                    if (const auto found = m_GLMeshes.find(meshKey(readMeshes[i])); found != m_GLMeshes.end()) {
                        ensureMutablePrepared().Meshes[i].GLMesh = found->second;
                    }
                }
            }
        }
        {
            const RenderWorld& checkWorld = localPrepared ? *localPrepared : sourceWorld;
            if (RenderWorldNeedsResourceResolution(checkWorld, m_RHIRenderer != nullptr, m_GLRenderer != nullptr)) {
                auto& dst = ensureMutablePrepared();
                if (!ResolveRenderWorldResources(dst)) return fail(dst.ErrorMessage);
            }
        }
        if (m_RHIRenderer) {
            const auto& readMeshes = (localPrepared ? *localPrepared : sourceWorld).Meshes;
            for (const auto& mesh : readMeshes) if (mesh.Source && mesh.NativeMesh) {
                if (m_NativeSourceMeshes.size() >= 256) m_NativeSourceMeshes.clear();
                m_NativeSourceMeshes[meshKey(mesh)] = mesh.NativeMesh;
            }
        }
        if (m_GLRenderer) {
            auto glMaterialMissingLoadedMap = [](const Material& m) {
                return (m.IsAlbedoMapEnabled() && !m.GetAlbedoMap() && !m.GetAlbedoPath().empty()) ||
                       (m.IsNormalMapEnabled() && !m.GetNormalMap() && !m.GetNormalPath().empty()) ||
                       (m.IsRoughnessMapEnabled() && !m.GetRoughnessMap() && !m.GetRoughnessPath().empty()) ||
                       (m.IsMetallicMapEnabled() && !m.GetMetallicMap() && !m.GetMetallicPath().empty()) ||
                       (m.IsORMMapEnabled() && !m.GetORMMap() && !m.GetORMPath().empty());
            };
            auto computeGLMatKey = [](const Material& m) {
                uint64_t h = 14695981039346656037ull;
                auto mix = [&](const auto& val) {
                    const auto* b = reinterpret_cast<const uint8_t*>(&val);
                    for (size_t i = 0; i < sizeof(val); ++i) { h ^= b[i]; h *= 1099511628211ull; }
                };
                auto mixStr = [&](const std::string& s) {
                    const size_t n = s.size(); mix(n);
                    for (unsigned char c : s) mix(c);
                };
                mix(FileSystem::GetSourceGeneration());
                mix(m.GetHandle());
                mix(m.GetAlbedoColor()); mix(m.GetRoughness()); mix(m.GetMetallic()); mix(m.GetAO());
                mix(m.GetNormalStrength()); mix(m.GetEmissionColor()); mix(m.GetEmissionIntensity());
                mix(m.GetUVScale()); mix(m.GetUVOffset());
                mix(m.GetSurfaceType()); mix(m.GetCullMode()); mix(m.GetAlphaCutoff()); mix(m.GetDepthWrite());
                mix(m.GetTextureMode()); mix(m.GetRenderQueue());
                mix(m.IsAlbedoMapEnabled()); mixStr(m.GetAlbedoPath());
                mix(m.IsNormalMapEnabled()); mixStr(m.GetNormalPath());
                mix(m.IsRoughnessMapEnabled()); mixStr(m.GetRoughnessPath());
                mix(m.IsMetallicMapEnabled()); mixStr(m.GetMetallicPath());
                mix(m.IsORMMapEnabled()); mixStr(m.GetORMPath());
                return h ? h : 1ull;
            };
            const auto& readMeshes = (localPrepared ? *localPrepared : sourceWorld).Meshes;
            for (size_t i = 0; i < readMeshes.size(); ++i) {
                const auto& mesh = readMeshes[i];
                if (!mesh.MeshURI.empty() && mesh.GLMesh) {
                    if (m_GLMeshes.size() >= 256) m_GLMeshes.clear();
                    m_GLMeshes[meshKey(mesh)] = mesh.GLMesh;
                }
                auto hasRuntimeTargetMap = [](const Material& m) {
                    return RuntimeRenderTargetRegistry::IsRuntimeTargetPath(m.GetAlbedoPath()) ||
                           RuntimeRenderTargetRegistry::IsRuntimeTargetPath(m.GetNormalPath()) ||
                           RuntimeRenderTargetRegistry::IsRuntimeTargetPath(m.GetRoughnessPath()) ||
                           RuntimeRenderTargetRegistry::IsRuntimeTargetPath(m.GetMetallicPath()) ||
                           RuntimeRenderTargetRegistry::IsRuntimeTargetPath(m.GetORMPath());
                };
                if (mesh.Material.MaterialAsset && (glMaterialMissingLoadedMap(*mesh.Material.MaterialAsset) || hasRuntimeTargetMap(*mesh.Material.MaterialAsset))) {
                    const bool usesRT = hasRuntimeTargetMap(*mesh.Material.MaterialAsset);
                    const uint64_t key = computeGLMatKey(*mesh.Material.MaterialAsset);
                    auto it = usesRT ? m_ResolvedGLMaterials.end() : m_ResolvedGLMaterials.find(key);
                    if (it == m_ResolvedGLMaterials.end() || !it->second.Resolved) {
                        auto material = std::make_shared<Material>(*mesh.Material.MaterialAsset);
                        auto load = [&](const std::string& path, bool srgb) {
                            if (RuntimeRenderTargetRegistry::IsRuntimeTargetPath(path)) {
                                const std::string rtId = RuntimeRenderTargetRegistry::NormalizeTargetId(path);
                                if (!overrides.SkipTargetTextureId.empty() && rtId == overrides.SkipTargetTextureId) {
                                    return Texture2D::GetWhiteTexture();
                                }
                                u32 rtW = 0, rtH = 0;
                                const u32 rtGLId = RuntimeRenderTargetRegistry::Get().FindGLColorRendererID(rtId, &rtW, &rtH);
                                return (rtGLId != 0 && rtW > 0 && rtH > 0)
                                    ? Texture2D::CreateFromRendererID(rtGLId, rtW, rtH)
                                    : Texture2D::GetWhiteTexture();
                            }
                            TextureSpecification specification; specification.sRGB = srgb; specification.FlipVertically = false;
                            return ImageTextureCache::GetGL(LoadImageSource(path, {}), specification);
                        };
                        if (material->IsAlbedoMapEnabled() && (!material->GetAlbedoMap() || RuntimeRenderTargetRegistry::IsRuntimeTargetPath(material->GetAlbedoPath())) && !material->GetAlbedoPath().empty())
                            material->SetAlbedoTexture(load(material->GetAlbedoPath(), true), material->GetAlbedoPath());
                        if (material->IsNormalMapEnabled() && (!material->GetNormalMap() || RuntimeRenderTargetRegistry::IsRuntimeTargetPath(material->GetNormalPath())) && !material->GetNormalPath().empty())
                            material->SetNormalTexture(load(material->GetNormalPath(), false), material->GetNormalPath());
                        if (material->IsRoughnessMapEnabled() && (!material->GetRoughnessMap() || RuntimeRenderTargetRegistry::IsRuntimeTargetPath(material->GetRoughnessPath())) && !material->GetRoughnessPath().empty())
                            material->SetRoughnessTexture(load(material->GetRoughnessPath(), false), material->GetRoughnessPath());
                        if (material->IsMetallicMapEnabled() && (!material->GetMetallicMap() || RuntimeRenderTargetRegistry::IsRuntimeTargetPath(material->GetMetallicPath())) && !material->GetMetallicPath().empty())
                            material->SetMetallicTexture(load(material->GetMetallicPath(), false), material->GetMetallicPath());
                        if (material->IsORMMapEnabled() && (!material->GetORMMap() || RuntimeRenderTargetRegistry::IsRuntimeTargetPath(material->GetORMPath())) && !material->GetORMPath().empty())
                            material->SetORMTexture(load(material->GetORMPath(), false), material->GetORMPath());
                        if (usesRT) {
                            ensureMutablePrepared().Meshes[i].Material.MaterialAsset = std::move(material);
                        } else {
                            if (m_ResolvedGLMaterials.size() >= 1024) m_ResolvedGLMaterials.clear();
                            it = m_ResolvedGLMaterials.insert_or_assign(key, ResolvedGLMaterialEntry{std::move(material)}).first;
                            ensureMutablePrepared().Meshes[i].Material.MaterialAsset = it->second.Resolved;
                        }
                    } else {
                        ensureMutablePrepared().Meshes[i].Material.MaterialAsset = it->second.Resolved;
                    }
                }
            }
        }
        const RenderWorld& prepared = localPrepared ? *localPrepared : sourceWorld;
        auto appendUnique = [](std::vector<std::string>& dst, const std::string& item) {
            if (!item.empty() && std::find(dst.begin(), dst.end(), item) == dst.end()) dst.push_back(item);
        };
        auto makeRouteReport = [](const EffectiveViewRouteDecision& route) {
            EffectiveRouteReport report;
            report.EffectiveGeometryRoute = GeometryRouteName(route.GeometryRoute);
            report.EffectiveIndirectCountMode = IndirectCountModeName(route.IndirectCountMode);
            report.EffectiveLightingRoute = ClusterLightingRouteName(route.LightingRoute);
            report.EffectiveMaterialRoute = MaterialBindingRouteName(route.MaterialRoute);
            report.EffectiveSkinningRoute = EffectiveSkinningRouteName(route.SkinningRoute);
            report.EffectiveRayTracingMode = RayTracingModeName(route.RayTracingMode);
            report.EffectiveProbeStorageMode = ProbeStorageModeName(route.ProbeStorageMode);
            report.EffectiveDecalRoute = DecalRouteName(route.DecalRoute);
            report.ProbeStorageSummary = ProbeStorageModeName(route.ProbeStorageMode);
            report.Summary = route.ToSummaryString();
            return report;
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
            for (const auto& mesh : prepared.Meshes) {
                inspectMaterial(mesh.Material);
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
            result.Success = true; result.CompletionToken = m_RHIRenderer->GetLastCompletion();
            result.DrawCallCount = m_RHIRenderer->GetDrawCallCount(); result.RenderedEntityCount = m_RHIRenderer->GetRenderedEntityCount();
            result.ResolvedSettings = settings;
            result.EffectiveRoute = makeRouteReport(routeDecision);
            result.EffectiveRoute.ProbeStorageSummary = m_RHIRenderer->GetActiveProbeStorageSummary(
                routeDecision.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral
                    ? ReflectionProbeStorageMode::Octahedral
                    : ReflectionProbeStorageMode::Cubemap);
            result.Fallbacks = m_RHIRenderer->GetDiagnostics().GetFrame().Fallbacks;
            for (const auto& rd : routeDecision.Diagnostics) {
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
        if (request.GLTargetFBO && (request.GLTargetFBO->GetSpecification().Width != request.Width || request.GLTargetFBO->GetSpecification().Height != request.Height))
            return finish(fail("GL view target extent does not match request"));
        const auto glPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::OpenGL_Compatibility);
        const auto resolvedGL = glPolicy.ResolveSettings(request.Settings);
        ViewRoutePolicyInput glRouteInput{};
        glRouteInput.ViewKind = request.Kind;
        glRouteInput.EffectiveMSAASamples = std::max<uint8_t>(1u, resolvedGL.MSAASamples);
        glRouteInput.HasDepth = true;
        glRouteInput.HasSkeletalMeshes = !prepared.Skins.empty();
        glRouteInput.RequestClusteredLighting = request.Settings.EnableClusteredLighting;
        glRouteInput.RequestBindlessMaterials = request.Settings.EnableBindlessMaterials;
        glRouteInput.RequestRayTracing = request.Settings.EnableRayTracing;
        const auto glRouteDecision = ResolveEffectiveViewRoute(glPolicy, request.Settings, glRouteInput);
        m_LastBudgetReport = ComputeRenderQualityBudgetReport(request.Width, request.Height, request.Settings, &glPolicy);
        m_GLRenderer->SetViewportSize(request.Width, request.Height);
        m_GLRenderer->RenderWorldView(prepared, request.Camera, request.GLTargetFBO, request.PhysicsScene, nullptr, request.Settings, &overrides);
        uint32_t glSkinDraws = 0;
        size_t glMaxSkinBones = 0;
        for (const auto& skin : prepared.Skins) {
            if (skin.Visible && skin.GLMesh) {
                ++glSkinDraws;
            }
            glMaxSkinBones = std::max(glMaxSkinBones, std::max(skin.BoneMatrices.size(), skin.CurrPalette.size()));
        }
        result.Success = true;
        result.DrawCallCount = static_cast<uint32_t>(prepared.Meshes.size()) + glSkinDraws;
        result.RenderedEntityCount = result.DrawCallCount;
        result.ResolvedSettings = resolvedGL;
        result.EffectiveRoute = makeRouteReport(glRouteDecision);
        // GL executes on the current context; an NRI completion token has no meaning here.
        bool customShader = false, usesMaterialGraph = false, refraction = false, subsurface = false, absorption = false;
        collectMeshFeatures(customShader, usesMaterialGraph, refraction, subsurface, absorption);
        result.Fallbacks = glPolicy.CollectFallbacks(request.Settings);
        for (const auto& md : glPolicy.CollectMaterialFeatureDiagnostics(resolvedGL, customShader, refraction, subsurface, absorption)) {
            appendUnique(result.Fallbacks, md);
        }
        if (usesMaterialGraph) {
            appendUnique(result.Fallbacks, "OpenGL Compatibility: MaterialGraph requires Direct3D 12 or Vulkan (MG_OPENGL_UNSUPPORTED); built-in fallback used.");
        }
        std::string glSkinClampDiag = m_GLRenderer->GetLastSkinningDiagnostic();
        if (glSkinClampDiag.empty() && glMaxSkinBones > SkinningPipeline::MAX_BONES) {
            glSkinClampDiag = "GL_SKINNING_BONE_LIMIT_CLAMPED: OpenGL compatibility clamps skeletal bone palette from " +
                std::to_string(glMaxSkinBones) + " to " + std::to_string(SkinningPipeline::MAX_BONES) +
                " joints; use D3D12 or Vulkan for up to 1024 joints.";
        }
        if (!glSkinClampDiag.empty()) {
            appendUnique(result.Fallbacks, glSkinClampDiag);
        }
        result.UsedFallback = !result.Fallbacks.empty();
        if (request.Settings.EnableFXAA || request.Settings.EnableToneMapping || request.Settings.MSAASamples > 1 ||
            request.Settings.EnableVolumetricFog || request.Settings.EnableDDGI ||
            request.Settings.EnableGTAO || request.Settings.EnableContactShadows ||
            request.Settings.EnableSSR || request.Settings.EnablePlanarReflections ||
            request.Settings.EnableBloom || request.Settings.EnableAutoExposure ||
            request.Settings.EnableTAA || request.Settings.EnableSubsurfaceScattering ||
            customShader || refraction || subsurface || absorption) {
            result.ErrorMessage = GetActiveCapabilities().AdvancedFeatureDiagnostic;
        }
        if (!glSkinClampDiag.empty()) {
            if (!result.ErrorMessage.empty()) result.ErrorMessage += " ";
            result.ErrorMessage += glSkinClampDiag;
        }
        if (request.Settings.EnableVolumetricFog) {
            if (!result.ErrorMessage.empty()) result.ErrorMessage += " ";
            result.ErrorMessage += "VOLUMETRIC_FOG_UNSUPPORTED: OpenGL compatibility omits 3D froxel volumetric fog; use D3D12 or Vulkan.";
        }
        if (request.Settings.EnableDDGI) {
            if (!result.ErrorMessage.empty()) result.ErrorMessage += " ";
            result.ErrorMessage += "DDGI_UNSUPPORTED: OpenGL compatibility uses ambient/environment diffuse lighting.";
        }
        if(request.Settings.EnableShadows&&(
            std::any_of(prepared.PointLights.begin(),prepared.PointLights.end(),[](const auto& light){return light.Shadows.CastShadows&&light.Intensity>0;})||
            std::any_of(prepared.SpotLights.begin(),prepared.SpotLights.end(),[](const auto& light){return light.Shadows.CastShadows&&light.Intensity>0;}))) {
            const std::string localDiag = "LOCAL_SHADOW_UNSUPPORTED: OpenGL compatibility lights Point/Spot without shadows; use D3D12 or Vulkan for local shadows.";
            appendUnique(result.Fallbacks, localDiag);
            if(!result.ErrorMessage.empty())result.ErrorMessage+=" ";
            result.ErrorMessage += localDiag;
        }
        result.UsedFallback = !result.Fallbacks.empty();
        m_GLDiagnostics.BeginFrame(++m_GLFrameIndex, 0);
        m_GLDiagnostics.BeginPass("CompatibilityForward");
        m_GLDiagnostics.EndPass(result.UsedFallback ? DiagnosticStatus::Fallback : DiagnosticStatus::Success,
                                0.0, 0.0, DiagnosticValidity::Unavailable, result.DrawCallCount, 0u, result.ErrorMessage);
        for (const auto& f : result.Fallbacks) m_GLDiagnostics.AddFallback(f);
        {
            const auto summary = prepared.SummarizeSkinningRouting();
            RenderSkinningRTDiagnostic rtDiag{};
            rtDiag.TotalVisibleSkins = summary.TotalVisibleSkins;
            rtDiag.VertexShaderSkinnedCount = summary.VertexShaderSkinnedCount;
            rtDiag.ComputePreDeformedCount = summary.ComputePreDeformedCount;
            rtDiag.DeferredRTOmittedCount = summary.DeferredRTOmittedCount;
            rtDiag.SkinnedDrawCount = glSkinDraws;
            rtDiag.OmissionReason = summary.OmissionReason;
            rtDiag.DDGICapturePolicy = "DDGI_UNSUPPORTED: OpenGL compatibility uses ambient/environment diffuse lighting.";
            m_GLDiagnostics.SetSkinningRTDiagnostic(std::move(rtDiag));
        }
        m_GLDiagnostics.SetFrameGPUTime(0.0, DiagnosticValidity::Unavailable);
        m_GLDiagnostics.SetEffectiveRoute(result.EffectiveRoute);
        m_GLDiagnostics.SetCounters(result.DrawCallCount, 0u);
        return finish(std::move(result));
    }
    RenderResult RenderService::RenderView(const RenderWorld& world, const ViewRequest& request) {
        return RenderViewInternal(&world, nullptr, request);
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
        auto world = ExtractRenderWorld(scene, options);
        auto result = RenderViewInternal(nullptr, &world, request);
        if (result.Success && m_RHIRenderer) m_RHIRenderer->PublishMaterialFeedback(scene, world);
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
        auto world = ExtractRenderWorld(scene, options);
        auto result = RenderViewInternal(nullptr, &world, request,
                                         std::static_pointer_cast<const void>(studioPreviewGeneration));
        if (result.Success && m_RHIRenderer) m_RHIRenderer->PublishMaterialFeedback(scene, world);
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
        if (!m_LastRenderResult.Success) return {};
        return m_RHIRenderer ? m_RHIRenderer->GetDiagnostics().GetFrame() : m_GLDiagnostics.GetFrame();
    }

    void RenderService::SetViewportSize(uint32_t width, uint32_t height) {
        if (m_GLRenderer) m_GLRenderer->SetViewportSize(width, height);
    }

    uint32_t RenderService::GetPhysicsDebugLineCount() const {
        return m_GLRenderer ? m_GLRenderer->GetPhysicsDebugLineCount() : 0;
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
}
