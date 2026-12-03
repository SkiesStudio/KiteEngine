#include "CaptureCoordinatorInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::Passes::CaptureCoordinatorInternal;

    CaptureCoordinator::FrameCacheScope::FrameCacheScope(CaptureCoordinator& owner)
        : m_Owner(owner),
          m_PreviousDynamic(owner.m_DynamicViewCache),
          m_PreviousPlanar(owner.m_PlanarViewCache),
          m_PreviousMemo(owner.m_ActiveCaptureMemo),
          m_Memo(std::make_unique<CaptureFrameMemo>()) {
        m_Owner.m_ActiveCaptureMemo = m_Memo.get();
    }

    CaptureCoordinator::FrameCacheScope::~FrameCacheScope() {
        m_Owner.m_DynamicViewCache = m_PreviousDynamic;
        m_Owner.m_PlanarViewCache = m_PreviousPlanar;
        m_Owner.m_ActiveCaptureMemo = m_PreviousMemo;
    }

    void CaptureCoordinator::FrameCacheScope::SelectSecondaryView(size_t viewIndex, bool overrideDynamicCache) {
        if (viewIndex > 0 && viewIndex <= SecondaryViewCount) {
            if (!overrideDynamicCache) {
                m_Owner.m_DynamicViewCache = m_Owner.m_SecondaryDynamicCaches[viewIndex - 1].get();
            }
            m_Owner.m_PlanarViewCache = m_Owner.m_SecondaryPlanarCaches[viewIndex - 1].get();
        }
    }

    CaptureCoordinator::CaptureCoordinator()
        : m_CaptureTargets(std::make_unique<ReflectionCaptureTargets>()),
          m_MainDynamicCache(std::make_unique<DynamicCaptureViewCache>()),
          m_MainPlanarCache(std::make_unique<PlanarCaptureViewCache>()) {
        m_DynamicViewCache = m_MainDynamicCache.get();
        m_PlanarViewCache = m_MainPlanarCache.get();
        for (size_t i = 0; i < SecondaryViewCount; ++i) {
            m_SecondaryDynamicCaches[i] = std::make_unique<DynamicCaptureViewCache>();
            m_SecondaryPlanarCaches[i] = std::make_unique<PlanarCaptureViewCache>();
        }
    }

    CaptureCoordinator::~CaptureCoordinator() {
        Shutdown();
    }

    void CaptureCoordinator::BindHost(RHISceneRenderer& renderer,
                                      RHIDevice* device,
                                      EnvironmentCoordinator& envCoordinator,
                                      ForwardOpaquePass& forwardPass,
                                      SkyboxAndResolvePass& skyboxPass,
                                      SceneDrawListBuilder& drawListBuilder,
                                      ReflectionCapturePass* reflectionCapturePass,
                                      PlanarReflectionPass* planarReflectionPass,
                                      ReflectionService* reflectionService,
                                      CustomProgramCache* customProgramCache,
                                      const CaptureHostFrameRefs& hostRefs) {
        m_Renderer = &renderer;
        m_Device = device;
        m_Env = &envCoordinator;
        m_ForwardPass = &forwardPass;
        m_SkyboxPass = &skyboxPass;
        m_DrawListBuilder = &drawListBuilder;
        m_ReflectionCapturePass = reflectionCapturePass;
        m_PlanarReflectionPass = planarReflectionPass;
        m_ReflectionService = reflectionService;
        m_CustomProgramCache = customProgramCache;
        m_HostRefs = hostRefs;
    }

    bool CaptureCoordinator::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;
        if (!m_CaptureTargets) {
            m_CaptureTargets = std::make_unique<ReflectionCaptureTargets>();
        }
        if (!CompileCubemapPrefilterShaders(device) ||
            !CreateCubemapPrefilterPipelineLayout() ||
            !CreateCubemapPrefilterPipelines()) {
            Shutdown();
            return false;
        }
        if (CompileOctahedralPrefilterShaders(device)) {
            (void)CreateOctahedralPrefilterPipelines();
        }
        if (!m_CapturePrefilterSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc prefilterRingDesc{};
        prefilterRingDesc.PoolDesc.MaxDescriptorSets = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxTextures = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxSamplers = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxStorageTextures = ReflectionCaptureContract::MaxPrefilterMipCount * 4u;
        prefilterRingDesc.PoolDesc.MaxConstantBuffers = 0;
        prefilterRingDesc.MinSlots = 3;
        prefilterRingDesc.MaxSlots = 8;
        prefilterRingDesc.DebugName = "CapturePrefilterRing";
        if (!m_CapturePrefilterRing.Init(prefilterRingDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(ReflectionCaptureContract::MaxPrefilterMipCount * 4u, nullptr);
                for (uint32_t mip = 0; mip < ReflectionCaptureContract::MaxPrefilterMipCount; ++mip) {
                    const size_t base = static_cast<size_t>(mip) * 4u;
                    sets[base + 0u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 0);
                    sets[base + 1u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 1);
                    sets[base + 2u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 0);
                    sets[base + 3u] = pool.AllocateDescriptorSet(m_CapturePrefilterPipelineLayout, 1);
                    if (!sets[base + 0u] || !sets[base + 1u] || !sets[base + 2u] || !sets[base + 3u] ||
                        !pool.UpdateSampler(sets[base + 0u], 1, 0, m_CapturePrefilterSampler.GetNative()) ||
                        !pool.UpdateSampler(sets[base + 2u], 1, 0, m_CapturePrefilterSampler.GetNative())) {
                        return false;
                    }
                }
                return true;
            })) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc planarCopyRingDesc{};
        planarCopyRingDesc.PoolDesc.MaxDescriptorSets = 1;
        planarCopyRingDesc.PoolDesc.MaxTextures = 6;
        planarCopyRingDesc.PoolDesc.MaxSamplers = 1;
        planarCopyRingDesc.MinSlots = 3;
        planarCopyRingDesc.MaxSlots = 6;
        planarCopyRingDesc.LinearResetOnAcquire = true;
        planarCopyRingDesc.DebugName = "PlanarCopyDescriptorRing";
        RHIBufferRingDesc planarCopyCBDesc{};
        planarCopyCBDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIPlanarReflectionConstants), RHIMemoryLocation::HostUpload, "PlanarCopyConstants");
        planarCopyCBDesc.MinSlots = 3;
        planarCopyCBDesc.MaxSlots = 6;
        if (!m_PlanarCopyRing.Init(planarCopyRingDesc) ||
            !m_PlanarCopyConstantRing.Init(planarCopyCBDesc)) {
            Shutdown();
            return false;
        }
        m_CapturePrefilterConstantSlots.resize(m_CapturePrefilterRing.GetSlotCount());
        for (size_t s = 0; s < m_CapturePrefilterConstantSlots.size(); ++s) {
            if (!EnsureCapturePrefilterSlotBuffers(s)) {
                Shutdown();
                return false;
            }
        }
        m_LastPrefilterGpuMs = { 0.0, 0.0 };
        if (device.GetCapabilities().TimestampFrequencyHz > 0u && device.GetNRICore().CreateQueryPool) {
            nri::QueryPoolDesc qpDesc{};
            qpDesc.queryType = nri::QueryType::TIMESTAMP;
            qpDesc.capacity = 2u;
            for (size_t i = 0; i < m_PrefilterTimestampSlots.size(); ++i) {
                auto& slot = m_PrefilterTimestampSlots[i];
                RHIBufferDesc rbDesc{};
                rbDesc.Size = 2u * sizeof(uint64_t);
                rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                rbDesc.DebugName = (i == 0u) ? "CaptureCubePrefilterTimestampReadback" : "CaptureOctPrefilterTimestampReadback";
                if (device.GetNRICore().CreateQueryPool(*device.GetNRIDevice(), qpDesc, slot.Pool) != nri::Result::SUCCESS ||
                    !slot.Pool || !slot.Readback.Init(rbDesc)) {
                    slot.Readback.Shutdown();
                    if (slot.Pool && device.GetNRICore().DestroyQueryPool) {
                        device.GetNRICore().DestroyQueryPool(slot.Pool);
                    }
                    slot.Pool = nullptr;
                }
                slot.Pending = false;
                slot.PendingCompletion = {};
            }
        }
        m_Initialized = true;
        return true;
    }

    void CaptureCoordinator::Shutdown() {
        WaitForDeviceToken(m_PlanarLastCompletion);
        m_PlanarLastCompletion = {};
        m_PlanarRenderSucceeded = false;
        m_PlanarSession = {};
        m_PlanarScratchViewTargets.reset();
        for (auto& slot : m_PlanarScratchSlots) {
            WaitForDeviceToken(slot.LastCompletion);
            slot.Color.Shutdown();
            slot.Depth.Shutdown();
            slot.LastCompletion = {};
        }
        m_ActivePlanarScratchSlot = 0;
        m_PlanarCopyConstantRing.Shutdown();
        m_PlanarViewCache = m_MainPlanarCache.get();
        if (m_MainPlanarCache) *m_MainPlanarCache = {};
        for (auto& cache : m_SecondaryPlanarCaches) {
            if (cache) *cache = {};
        }
        m_NextPlanarGenerationID = 1;

        WaitForDeviceToken(m_CaptureLastCompletion);
        for (auto& slot : m_PrefilterTimestampSlots) {
            WaitForDeviceToken(slot.PendingCompletion);
            slot.Readback.Shutdown();
            if (slot.Pool && m_Device && m_Device->GetNRICore().DestroyQueryPool) {
                m_Device->GetNRICore().DestroyQueryPool(slot.Pool);
            }
            slot.Pool = nullptr;
            slot.PendingCompletion = {};
            slot.Pending = false;
        }
        m_LastPrefilterGpuMs = { 0.0, 0.0 };
        m_CaptureLastCompletion = {};
        m_CaptureRenderSucceeded = false;
        m_CaptureSession = {};
        m_DynamicViewCache = m_MainDynamicCache.get();
        if (m_MainDynamicCache) *m_MainDynamicCache = {};
        for (auto& cache : m_SecondaryDynamicCaches) {
            if (cache) *cache = {};
        }
        m_DynamicCaptureTextures.clear();
        m_CaptureLRUClock = 0;
        m_DynamicCaptureBudgetOverrideBytes = 0;
        m_HasDynamicCaptureBudgetOverride = false;
        m_ScheduledReflectionProbeKeys.clear();
        m_CaptureInProgress = false;
        if (m_CaptureTargets) {
            m_CaptureTargets->Reset();
        }

        m_CaptureDownsamplePipeline = nullptr;
        m_CapturePrefilterPipeline = nullptr;
        m_OctahedralPrefilterPipeline = nullptr;
        m_OctahedralBorderPipeline = nullptr;
        m_CapturePrefilterPipelineLayout.Shutdown();
        m_CapturePrefilterRing.Shutdown();
        m_PlanarCopyRing.Shutdown();
        m_CapturePrefilterSampler.Shutdown();
        m_CapturePrefilterConstantSlots.clear();
        m_CaptureDownsampleComputeShader = {};
        m_CapturePrefilterComputeShader = {};
        m_OctahedralPrefilterComputeShader = {};
        m_OctahedralBorderComputeShader = {};
        m_Initialized = false;
    }

    std::string CaptureCoordinator::ResolveDynamicProbeKey(const RenderReflectionProbe& probe) {
        if (probe.StableUUID != 0) {
            return "dynamic:uuid:" + std::to_string(static_cast<uint64_t>(probe.StableUUID));
        }
        if (probe.EntityID != 0) {
            return "dynamic:entity:" + std::to_string(probe.EntityID);
        }
        const auto px = std::bit_cast<uint32_t>(probe.Position.x);
        const auto py = std::bit_cast<uint32_t>(probe.Position.y);
        const auto pz = std::bit_cast<uint32_t>(probe.Position.z);
        return "dynamic:anon:" + std::to_string(px) + ":" + std::to_string(py) + ":" + std::to_string(pz);
    }

    std::string CaptureCoordinator::ResolveDynamicProbeKey(uint64_t entityID, UUID stableUUID) {
        RenderReflectionProbe key{};
        key.EntityID = entityID;
        key.StableUUID = stableUUID;
        return ResolveDynamicProbeKey(key);
    }

    std::string CaptureCoordinator::ResolvePlanarReflectorKey(const RenderPlanarReflector& reflector) {
        if (reflector.StableUUID != 0) {
            return "planar:uuid:" + std::to_string(static_cast<uint64_t>(reflector.StableUUID));
        }
        if (reflector.EntityID != 0) {
            return "planar:entity:" + std::to_string(reflector.EntityID);
        }
        const auto px = std::bit_cast<uint32_t>(reflector.Position.x);
        const auto py = std::bit_cast<uint32_t>(reflector.Position.y);
        const auto pz = std::bit_cast<uint32_t>(reflector.Position.z);
        return "planar:anon:" + std::to_string(px) + ":" + std::to_string(py) + ":" + std::to_string(pz);
    }

    std::string CaptureCoordinator::ResolvePlanarReflectorKey(uint64_t entityID, UUID stableUUID) {
        RenderPlanarReflector key{};
        key.EntityID = entityID;
        key.StableUUID = stableUUID;
        return ResolvePlanarReflectorKey(key);
    }

    bool CaptureCoordinator::WaitForDeviceToken(RHICompletionToken& token) {
        if (token) {
            if (m_Device && token.Epoch == m_Device->GetEpoch()) {
                if (!m_Device->WaitForCompletion(token)) return false;
            } else {
                return false;
            }
            token = {};
        }
        return true;
    }

    uint64_t CaptureCoordinator::EffectiveDynamicCaptureBudgetBytes(const SceneRenderSettings& settings) const {
        if (m_HasDynamicCaptureBudgetOverride) {
            return m_DynamicCaptureBudgetOverrideBytes;
        }
        return settings.ReflectionCaptureCacheBudgetBytes;
    }

    void CaptureCoordinator::SetDynamicReflectionCaptureCacheBudget(uint64_t budgetBytes) {
        m_HasDynamicCaptureBudgetOverride = true;
        m_DynamicCaptureBudgetOverrideBytes = budgetBytes;
    }

    void CaptureCoordinator::ClearDynamicCaptureBudgetOverride() {
        m_HasDynamicCaptureBudgetOverride = false;
        m_DynamicCaptureBudgetOverrideBytes = 0;
    }

    void CaptureCoordinator::RequestDynamicReflectionCapture(const std::string& probeKey) {
        m_DynamicViewCache->ManualRequests[probeKey] = true;
        m_DynamicViewCache->FailedRevisions.erase(probeKey);
        if (auto it = m_DynamicViewCache->Statuses.find(probeKey); it != m_DynamicViewCache->Statuses.end()) {
            it->second.ManualRefreshRequired = false;
            it->second.Failed = false;
            it->second.Pending = true;
            it->second.State = DynamicCaptureLifecycleState::Pending;
            it->second.LastDiagnostic = "DYNAMIC_PROBE_PENDING: manual capture requested";
        }
    }

    void CaptureCoordinator::InvalidateDynamicReflectionProbe(const std::string& probeKey, const std::string& reason) {
        m_DynamicViewCache->Invalidations[probeKey] = reason.empty() ? std::string("manual_invalidation") : reason;
        m_DynamicViewCache->FailedRevisions.erase(probeKey);
        m_DynamicViewCache->Pending.erase(probeKey);
        if (auto it = m_DynamicViewCache->Statuses.find(probeKey); it != m_DynamicViewCache->Statuses.end()) {
            it->second.Stale = true;
            it->second.Pending = false;
            it->second.CompletedFaces = 0;
            if (it->second.HasGeneration) {
                it->second.State = DynamicCaptureLifecycleState::Stale;
            }
            it->second.LastDiagnostic = reason;
        }
    }

    std::shared_ptr<const DynamicReflectionProbeGeneration> CaptureCoordinator::GetDynamicReflectionProbe(
        const std::string& probeKey) const {
        const auto it = m_DynamicViewCache->Captures.find(probeKey);
        if (it == m_DynamicViewCache->Captures.end() || !it->second) {
            return nullptr;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0;
        if (!it->second->IsValidForDevice(epoch)) {
            return nullptr;
        }
        return it->second;
    }

    std::optional<DynamicReflectionProbeStatus> CaptureCoordinator::GetDynamicReflectionProbeStatus(
        const std::string& probeKey) const {
        const auto it = m_DynamicViewCache->Statuses.find(probeKey);
        if (it == m_DynamicViewCache->Statuses.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    DynamicReflectionCaptureCacheStats CaptureCoordinator::GetDynamicReflectionCaptureCacheStats() const {
        DynamicReflectionCaptureCacheStats stats;
        stats.BudgetBytes = m_HasDynamicCaptureBudgetOverride
            ? m_DynamicCaptureBudgetOverrideBytes : m_DynamicViewCache->BudgetBytes;
        stats.EvictionCount = m_DynamicViewCache->EvictionCount;
        stats.LRUClock = m_CaptureLRUClock;
        stats.LastScheduledProbes = m_DynamicViewCache->LastScheduledProbes;
        stats.LastScheduledFaces = m_DynamicViewCache->LastScheduledFaces;

        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            if (gen && gen->IsValidForDevice(epoch)) {
                ++stats.CachedProbeCount;
                stats.UsedBytes += gen->CachedBytes;
            }
        }
        for (const auto& [key, job] : m_DynamicViewCache->Pending) {
            (void)key;
            if (!job) continue;
            ++stats.PendingJobCount;
            stats.UsedBytes += job->EstimatedCacheBytes;
        }
        for (const auto& [key, status] : m_DynamicViewCache->Statuses) {
            (void)key;
            if (status.Stale) ++stats.StaleProbeCount;
            if (status.Failed) ++stats.FailedProbeCount;
        }
        return stats;
    }

    const DynamicReflectionCaptureResult& CaptureCoordinator::GetLastDynamicCaptureResult() const {
        return m_DynamicViewCache->LastResult;
    }

    void CaptureCoordinator::ClearDynamicReflectionProbes() {
        WaitForDeviceToken(m_PlanarLastCompletion);
        m_PlanarLastCompletion = {};
        m_PlanarRenderSucceeded = false;
        m_PlanarSession = {};
        m_PlanarScratchViewTargets.reset();
        m_PlanarViewCache->LastResult = {};
        ClearPlanarReflectionCaptures();
        WaitForDeviceToken(m_CaptureLastCompletion);
        for (auto& slot : m_PrefilterTimestampSlots) {
            WaitForDeviceToken(slot.PendingCompletion);
            slot.PendingCompletion = {};
            slot.Pending = false;
        }
        m_CaptureLastCompletion = {};
        m_DynamicViewCache->Captures.clear();
        m_DynamicViewCache->Pending.clear();
        m_DynamicViewCache->Statuses.clear();
        m_DynamicViewCache->ManualRequests.clear();
        m_DynamicViewCache->Invalidations.clear();
        m_DynamicViewCache->FailedRevisions.clear();
        if (m_Env) {
            m_Env->ClearActiveProbes();
        }
        m_DynamicViewCache->SceneInstanceID = 0;
        m_DynamicViewCache->SceneLifetimeEpoch = 0;
        m_DynamicViewCache->LastScheduledProbes = 0;
        m_DynamicViewCache->LastScheduledFaces = 0;
        m_DynamicViewCache->LastResult = {};
    }

    bool CaptureCoordinator::IsCaptureFeedbackTexture(const RHITexture& texture) const {
        if (m_PlanarSession.Active &&
            m_PlanarSession.TargetColor &&
            m_PlanarSession.TargetColor->GetNative() == texture.GetNative()) {
            return true;
        }
        if (!m_CaptureSession.Active) return false;
        if (m_CaptureSession.CandidateCubemap && m_CaptureSession.CandidateCubemap->GetNative() == texture.GetNative()) return true;
        for (const auto& handle : m_DynamicCaptureTextures) {
            if (handle == texture.GetHandle()) return true;
        }
        return false;
    }

    void CaptureCoordinator::FillCaptureFeedbackHandles(const nri::Texture*& outPlanarTargetColor,
                                                        const nri::Texture*& outCaptureCandidateCubemap,
                                                        std::span<const RHIResourceHandle>& outDynamicHandles) const {
        outPlanarTargetColor = (m_PlanarSession.Active && m_PlanarSession.TargetColor)
            ? m_PlanarSession.TargetColor->GetNative() : nullptr;
        outCaptureCandidateCubemap = (m_CaptureSession.Active && m_CaptureSession.CandidateCubemap)
            ? m_CaptureSession.CandidateCubemap->GetNative() : nullptr;
        outDynamicHandles = m_CaptureSession.Active
            ? std::span<const RHIResourceHandle>(m_DynamicCaptureTextures.data(), m_DynamicCaptureTextures.size())
            : std::span<const RHIResourceHandle>{};
    }

    bool CaptureCoordinator::HasDynamicSceneMatch(const RenderWorld::SceneIdentity& probeSource) const {
        return probeSource.Instance != 0 &&
               probeSource.Instance == m_DynamicViewCache->SceneInstanceID &&
               probeSource.LifetimeEpoch == m_DynamicViewCache->SceneLifetimeEpoch;
    }

    ReflectionPublication CaptureCoordinator::LookupDynamicProbeForPublication(
        const std::string& probeKey,
        const RenderReflectionProbe& cand,
        uint64_t currentEpoch,
        bool canReadDynamicProbes,
        const std::optional<RenderWorld::SceneIdentity>& probeSource,
        std::shared_ptr<RHITexture>& outResolvedTexture,
        ReflectionProbePublication& outEntryPub) {
        if (!canReadDynamicProbes) {
            outEntryPub.Diagnostic = "dynamic_probe_unavailable: no published capture for this view's scene";
            return {};
        }
        std::shared_ptr<DynamicReflectionProbeGeneration> dynamicProbe;
        if (const auto probeIt = m_DynamicViewCache->Captures.find(probeKey);
            probeIt != m_DynamicViewCache->Captures.end() &&
            probeIt->second &&
            probeIt->second->IsValidForDevice(currentEpoch)) {
            dynamicProbe = probeIt->second;
        }

        if (const auto statusIt = m_DynamicViewCache->Statuses.find(probeKey);
            statusIt != m_DynamicViewCache->Statuses.end()) {
            outEntryPub.CapturePending = statusIt->second.Pending;
            outEntryPub.CaptureStale = statusIt->second.Stale;
            outEntryPub.CaptureFailed = statusIt->second.Failed;
            outEntryPub.CaptureCompletedFaces = statusIt->second.CompletedFaces;
            outEntryPub.CaptureTotalFaces = statusIt->second.TotalFaces;
            outEntryPub.Diagnostic = statusIt->second.LastDiagnostic;
            if (dynamicProbe && !probeSource) {
                statusIt->second.LastUsedSequence = dynamicProbe->LastUsedSequence;
            }
        } else {
            outEntryPub.CaptureTotalFaces = ReflectionCaptureContract::FaceCount;
            outEntryPub.CapturePending = (cand.CaptureMode == ReflectionProbeCaptureMode::Automatic);
        }

        std::shared_ptr<RHITexture> activeTex;
        if (dynamicProbe) {
            activeTex = (dynamicProbe->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral)
                ? dynamicProbe->Octahedral
                : dynamicProbe->Cubemap;
        }
        if (activeTex && activeTex->IsValid() && !IsCaptureFeedbackTexture(*activeTex)) {
            outResolvedTexture = activeTex;
            outEntryPub.Ready = true;
            outEntryPub.PrefilterGeneration = activeTex->GetHandle();
            outEntryPub.ActiveGenerationID = dynamicProbe->GenerationID;
            if (!dynamicProbe->FallbackReason.empty() && !outEntryPub.CapturePending &&
                !outEntryPub.CaptureStale && !outEntryPub.CaptureFailed) {
                outEntryPub.Diagnostic = dynamicProbe->FallbackReason;
            } else if (!outEntryPub.CapturePending && !outEntryPub.CaptureStale && !outEntryPub.CaptureFailed) {
                outEntryPub.Diagnostic.clear();
            }
        } else if (outEntryPub.Diagnostic.empty()) {
            outEntryPub.Diagnostic = m_DynamicViewCache->LastResult.Diagnostic.empty()
                ? "dynamic probe cubemap not captured"
                : m_DynamicViewCache->LastResult.Diagnostic;
        }
        return {};
    }

    void CaptureCoordinator::MarkDynamicProbeUsed(const std::string& probeKey) {
        if (const auto probeIt = m_DynamicViewCache->Captures.find(probeKey);
            probeIt != m_DynamicViewCache->Captures.end() && probeIt->second) {
            probeIt->second->LastUsedSequence = ++m_CaptureLRUClock;
            if (auto statusIt = m_DynamicViewCache->Statuses.find(probeKey);
                statusIt != m_DynamicViewCache->Statuses.end()) {
                statusIt->second.LastUsedSequence = probeIt->second->LastUsedSequence;
            }
        }
    }

    std::shared_ptr<RHITexture> CaptureCoordinator::GetDynamicProbeCubemapForSlot(
        const std::string& probeKey, uint64_t currentEpoch) const {
        return GetDynamicProbeTextureForSlot(probeKey, currentEpoch);
    }

    std::shared_ptr<RHITexture> CaptureCoordinator::GetDynamicProbeTextureForSlot(
        const std::string& probeKey,
        uint64_t currentEpoch,
        ReflectionProbeStorageMode* outMode,
        uint32_t* outOctMip0Size,
        uint64_t* outResidentBytes,
        uint64_t* outEquivalentCubeBytes,
        std::string* outFallbackReason) const {
        if (outMode) *outMode = ReflectionProbeStorageMode::Cubemap;
        if (outOctMip0Size) *outOctMip0Size = 0u;
        if (outResidentBytes) *outResidentBytes = 0ull;
        if (outEquivalentCubeBytes) *outEquivalentCubeBytes = 0ull;
        if (outFallbackReason) outFallbackReason->clear();

        if (const auto probeIt = m_DynamicViewCache->Captures.find(probeKey);
            probeIt != m_DynamicViewCache->Captures.end() &&
            probeIt->second &&
            probeIt->second->IsValidForDevice(currentEpoch)) {
            const auto& gen = probeIt->second;
            if (outMode) *outMode = gen->EffectiveStorageMode;
            if (outOctMip0Size) *outOctMip0Size = gen->OctahedralMip0Size;
            if (outResidentBytes) *outResidentBytes = gen->ResidentBytes;
            if (outEquivalentCubeBytes) {
                *outEquivalentCubeBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
                    gen->Resolution, gen->MipCount, nri::Format::RGBA16_SFLOAT);
            }
            if (outFallbackReason) *outFallbackReason = gen->FallbackReason;
            return (gen->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral)
                ? gen->Octahedral
                : gen->Cubemap;
        }
        return nullptr;
    }

} // namespace Kite::Passes
