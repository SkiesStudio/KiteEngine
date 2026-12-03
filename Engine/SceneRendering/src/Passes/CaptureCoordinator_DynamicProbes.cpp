#include "CaptureCoordinatorInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::Passes::CaptureCoordinatorInternal;

    void CaptureCoordinator::EvictDynamicProbeEntry(const std::string& probeKey, const std::string& reason) {
        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        if (const auto capIt = m_DynamicViewCache->Captures.find(probeKey); capIt != m_DynamicViewCache->Captures.end()) {
            const auto& evicted = capIt->second;
            if (evicted) {
                if (m_HostRefs.LastCompletion && *m_HostRefs.LastCompletion && m_Device &&
                    m_HostRefs.LastCompletion->Epoch == currentEpoch) {
                    m_Device->WaitForCompletion(*m_HostRefs.LastCompletion);
                    *m_HostRefs.LastCompletion = {};
                }
                if (evicted->Completion && m_Device && evicted->Completion.Epoch == currentEpoch) {
                    m_Device->WaitForCompletion(evicted->Completion);
                }
                if (evicted->Cubemap && m_Env) {
                    m_Env->OnDynamicProbeEvicted(evicted->Cubemap->GetHandle());
                }
                if (evicted->Octahedral && m_Env) {
                    m_Env->OnDynamicProbeEvicted(evicted->Octahedral->GetHandle());
                }
            }
            m_DynamicViewCache->Captures.erase(capIt);
            ++m_DynamicViewCache->EvictionCount;
        }
        m_DynamicViewCache->Pending.erase(probeKey);
        if (auto statusIt = m_DynamicViewCache->Statuses.find(probeKey); statusIt != m_DynamicViewCache->Statuses.end()) {
            statusIt->second.HasGeneration = false;
            statusIt->second.Pending = false;
            statusIt->second.Stale = false;
            statusIt->second.CachedBytes = 0;
            statusIt->second.ResidentBytes = 0;
            statusIt->second.EffectiveStorageMode = ReflectionProbeStorageMode::Cubemap;
            statusIt->second.FallbackReason.clear();
            statusIt->second.ActiveGenerationID = 0;
            statusIt->second.ActiveInputStamp = 0;
            statusIt->second.CompletedFaces = 0;
            if (!statusIt->second.Failed) {
                statusIt->second.State = DynamicCaptureLifecycleState::Idle;
                statusIt->second.LastDiagnostic = reason;
            }
        }
    }

    bool CaptureCoordinator::SynchronizeDynamicCaptureCacheState(const RenderWorld& world) {
        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        if (m_Device) m_Device->PollCompletedSubmissions();
        if (m_CaptureLastCompletion &&
            (!m_Device || m_CaptureLastCompletion.Epoch != currentEpoch ||
             m_Device->IsCompleted(m_CaptureLastCompletion))) {
            m_CaptureLastCompletion = {};
        }

        const bool sceneReplaced =
            (world.SceneInstanceID != 0 && m_DynamicViewCache->SceneInstanceID != 0 &&
             (world.SceneInstanceID != m_DynamicViewCache->SceneInstanceID ||
              (world.SceneLifetimeEpoch != 0 && m_DynamicViewCache->SceneLifetimeEpoch != 0 &&
               world.SceneLifetimeEpoch != m_DynamicViewCache->SceneLifetimeEpoch)));

        std::vector<std::pair<std::string, std::string>> evictions;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            if (!gen || !gen->IsValidForDevice(currentEpoch)) {
                evictions.emplace_back(key, "DYNAMIC_PROBE_EVICTED: device epoch reset");
                continue;
            }
            const bool entrySceneMismatch =
                (world.SceneInstanceID != 0 && gen->SceneInstanceID != 0 &&
                 (gen->SceneInstanceID != world.SceneInstanceID ||
                  (world.SceneLifetimeEpoch != 0 && gen->SceneLifetimeEpoch != 0 &&
                   gen->SceneLifetimeEpoch != world.SceneLifetimeEpoch)));
            if (sceneReplaced || entrySceneMismatch) {
                evictions.emplace_back(key, "DYNAMIC_PROBE_EVICTED: retired scene replaced");
            }
        }
        for (const auto& [key, reason] : evictions) {
            EvictDynamicProbeEntry(key, reason);
        }

        std::vector<std::string> staleJobs;
        for (const auto& [key, job] : m_DynamicViewCache->Pending) {
            if (!job) {
                staleJobs.push_back(key);
                continue;
            }
            const bool badDevice = (currentEpoch != 0 && job->DomainStamps.DeviceEpoch != currentEpoch);
            const bool badScene =
                sceneReplaced ||
                (world.SceneInstanceID != 0 && job->DomainStamps.SceneInstanceID != 0 &&
                 (job->DomainStamps.SceneInstanceID != world.SceneInstanceID ||
                  (world.SceneLifetimeEpoch != 0 && job->DomainStamps.SceneLifetimeEpoch != 0 &&
                   job->DomainStamps.SceneLifetimeEpoch != world.SceneLifetimeEpoch)));
            if (badDevice || badScene) {
                staleJobs.push_back(key);
            }
        }
        for (const auto& key : staleJobs) {
            m_DynamicViewCache->Pending.erase(key);
        }

        if (sceneReplaced) {
            m_DynamicViewCache->ManualRequests.clear();
            m_DynamicViewCache->Invalidations.clear();
            m_DynamicViewCache->FailedRevisions.clear();
            std::erase_if(m_DynamicViewCache->Statuses, [](const auto& item) {
                return !item.second.HasGeneration;
            });
        }

        if (world.SceneInstanceID != 0) {
            m_DynamicViewCache->SceneInstanceID = world.SceneInstanceID;
            m_DynamicViewCache->SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        }
        return true;
    }

    bool CaptureCoordinator::EnforceDynamicCaptureCacheBudget(
        const std::string& incomingKey,
        uint64_t incomingBytes,
        uint64_t budgetBytes,
        std::string* outReason) {
        std::vector<ReflectionCaptureContract::CaptureCacheSlotInfo> slots;
        slots.reserve(m_DynamicViewCache->Captures.size() + m_DynamicViewCache->Pending.size());
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) {
            if (!gen) continue;
            const bool isViewPinned = std::find(m_ScheduledReflectionProbeKeys.begin(),
                                                m_ScheduledReflectionProbeKeys.end(),
                                                key) != m_ScheduledReflectionProbeKeys.end();
            slots.push_back(ReflectionCaptureContract::CaptureCacheSlotInfo{
                key,
                gen->CachedBytes,
                gen->LastUsedSequence,
                key == incomingKey || isViewPinned || m_DynamicViewCache->Pending.contains(key)
            });
        }
        for (const auto& [key, job] : m_DynamicViewCache->Pending) {
            if (key == incomingKey || !job) continue;
            slots.push_back(ReflectionCaptureContract::CaptureCacheSlotInfo{
                "pending:" + key,
                job->EstimatedCacheBytes,
                std::numeric_limits<uint64_t>::max(),
                true
            });
        }

        std::vector<std::string> evictKeys;
        if (!ReflectionCaptureContract::ComputeLRUCacheEvictionPlan(slots, budgetBytes, incomingBytes, &evictKeys, outReason)) {
            return false;
        }
        for (const auto& key : evictKeys) {
            EvictDynamicProbeEntry(key, "DYNAMIC_PROBE_EVICTED: LRU cache budget");
        }
        return true;
    }

    bool CaptureCoordinator::ValidateDynamicCaptureSetup(
        const RenderReflectionProbe& probe,
        const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
        uint32_t* outPrefilterMips,
        std::string* outDiagnostic) const {
        const bool rendererInitialized = m_HostRefs.Initialized && *m_HostRefs.Initialized;
        if (!rendererInitialized || !m_Initialized || !m_Device || !m_Device->CanSubmit() || !m_Device->CanCreateResources()) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_DEVICE: native render owner is unavailable";
            return false;
        }
        if (!std::isfinite(probe.Position.x) || !std::isfinite(probe.Position.y) || !std::isfinite(probe.Position.z)) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_SETTINGS: non-finite probe position";
            return false;
        }
        std::string policyReason;
        if (!ReflectionCaptureContract::ValidateCapturePolicy(policy, &policyReason)) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_SETTINGS: " + policyReason;
            return false;
        }
        const uint32_t prefilterMips = ReflectionCaptureContract::ComputePrefilterMipCount(policy.Resolution);
        ReflectionCaptureContract::ReflectionPrefilterPolicy prefilterPolicy;
        prefilterPolicy.Resolution = policy.Resolution;
        prefilterPolicy.MipCount = prefilterMips;
        prefilterPolicy.SampleCount = ReflectionCaptureContract::DefaultPrefilterSampleCount;
        prefilterPolicy.ColorFormat = policy.ColorFormat;
        std::string prefilterPolicyReason;
        if (!ReflectionCaptureContract::ValidatePrefilterPolicy(prefilterPolicy, &prefilterPolicyReason)) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_SETTINGS: " + prefilterPolicyReason;
            return false;
        }
        for (uint32_t face = 0; face < ReflectionCaptureContract::FaceCount; ++face) {
            const auto basis = ReflectionCaptureContract::GetCubeFaceBasis(face);
            std::string basisReason;
            if (!ReflectionCaptureContract::ValidateCubeFaceBasis(basis, &basisReason)) {
                if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_BASIS: " + basisReason;
                return false;
            }
        }
        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        if (!backendPolicy.Supports(BackendFeature::Compute) ||
            !backendPolicy.Supports(BackendFeature::StorageTextures) ||
            !m_ReflectionCapturePass || !m_ReflectionCapturePass->IsInitialized() ||
            !m_CaptureDownsamplePipeline ||
            !m_CapturePrefilterPipeline ||
            !m_CapturePrefilterSampler.IsValid()) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_UNAVAILABLE: compute capture/prefilter pipeline unavailable on active backend";
            return false;
        }
        if (outPrefilterMips) *outPrefilterMips = prefilterMips;
        return true;
    }

    DynamicReflectionCaptureResult CaptureCoordinator::RecordDynamicCaptureFailure(
        const std::string& probeKey,
        const RenderReflectionProbe& probe,
        uint64_t targetInputStamp,
        const std::string& diagnostic,
        uint32_t capturedFaces,
        bool suppressAutoRetry) {
        WaitForDeviceToken(m_CaptureLastCompletion);
        m_CaptureSession = {};
        const std::string keyCopy = probeKey;
        const std::string diagnosticCopy = diagnostic;
        const RenderReflectionProbe probeCopy = probe;
        m_DynamicViewCache->Pending.erase(keyCopy);
        m_DynamicViewCache->ManualRequests.erase(keyCopy);

        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        const auto prevIt = m_DynamicViewCache->Captures.find(keyCopy);
        const std::shared_ptr<DynamicReflectionProbeGeneration> existing =
            (prevIt != m_DynamicViewCache->Captures.end() &&
             prevIt->second &&
             prevIt->second->IsValidForDevice(currentEpoch))
            ? prevIt->second
            : nullptr;
        const bool hasPrevious = bool(existing);
        const uint64_t prevGenerationID = hasPrevious ? existing->GenerationID : 0;

        m_DynamicViewCache->LastResult = {};
        m_DynamicViewCache->LastResult.Success = false;
        m_DynamicViewCache->LastResult.CapturedFaces = capturedFaces;
        m_DynamicViewCache->LastResult.PublishedGenerationID = prevGenerationID;
        m_DynamicViewCache->LastResult.PreservedPreviousGeneration = hasPrevious;
        m_DynamicViewCache->LastResult.ProbeKey = keyCopy;
        m_DynamicViewCache->LastResult.Diagnostic = diagnosticCopy;

        auto& status = m_DynamicViewCache->Statuses[keyCopy];
        status.ProbeKey = keyCopy;
        status.EntityID = probeCopy.EntityID;
        status.StableUUID = probeCopy.StableUUID;
        status.CaptureMode = probeCopy.CaptureMode;
        status.HasGeneration = hasPrevious;
        status.Stale = hasPrevious;
        status.Pending = false;
        status.Failed = true;
        status.State = DynamicCaptureLifecycleState::Failed;
        status.ActiveGenerationID = prevGenerationID;
        status.ActiveInputStamp = hasPrevious ? existing->InputStamp : 0;
        status.TargetInputStamp = targetInputStamp;
        status.CachedBytes = hasPrevious ? existing->CachedBytes : 0;
        status.ResidentBytes = hasPrevious ? existing->ResidentBytes : 0;
        status.EffectiveStorageMode = hasPrevious ? existing->EffectiveStorageMode : ReflectionProbeStorageMode::Cubemap;
        status.FallbackReason = hasPrevious ? existing->FallbackReason : std::string{};
        status.LastUsedSequence = hasPrevious ? existing->LastUsedSequence : 0;
        status.CompletedFaces = capturedFaces;
        status.TotalFaces = ReflectionCaptureContract::FaceCount;
        ++status.FailureCount;
        status.LastDiagnostic = diagnosticCopy;

        if (suppressAutoRetry && diagnosticCopy.starts_with("DYNAMIC_PROBE_SETTINGS:")) {
            m_DynamicViewCache->FailedRevisions[keyCopy] = targetInputStamp;
        } else {
            m_DynamicViewCache->FailedRevisions.erase(keyCopy);
        }
        return m_DynamicViewCache->LastResult;
    }

    DynamicReflectionCaptureResult CaptureCoordinator::PublishDynamicProbeGeneration(
        const std::string& probeKey,
        const RenderReflectionProbe& probe,
        const ReflectionCaptureDomainStamps& domainStamps,
        uint64_t inputStampValue,
        uint32_t resolution,
        uint32_t prefilterMips,
        uint64_t cachedBytes,
        uint64_t residentBytes,
        ReflectionProbeStorageMode effectiveMode,
        uint32_t octMip0Size,
        const std::string& fallbackReason,
        const std::shared_ptr<RHITexture>& rawCubemap,
        const std::shared_ptr<RHITexture>& prefilteredCubemap,
        const std::shared_ptr<RHITexture>& prefilteredOctahedral) {
        const std::string keyCopy = probeKey;
        const RenderReflectionProbe probeCopy = probe;
        const ReflectionCaptureDomainStamps stampsCopy = domainStamps;
        const auto rawCopy = rawCubemap;
        const auto prefilteredCopy = prefilteredCubemap;
        const auto octCopy = prefilteredOctahedral;
        const std::string fallbackCopy = fallbackReason;

        m_DynamicViewCache->Pending.erase(keyCopy);
        m_DynamicViewCache->FailedRevisions.erase(keyCopy);
        m_DynamicViewCache->Invalidations.erase(keyCopy);
        m_DynamicViewCache->ManualRequests.erase(keyCopy);

        auto published = std::make_shared<DynamicReflectionProbeGeneration>();
        published->ProbeKey = keyCopy;
        published->EntityID = probeCopy.EntityID;
        published->StableUUID = probeCopy.StableUUID;
        published->GenerationID = m_NextDynamicCaptureGenerationID++;
        published->SceneRevision = stampsCopy.SceneRevision;
        published->SceneInstanceID = stampsCopy.SceneInstanceID;
        published->SceneLifetimeEpoch = stampsCopy.SceneLifetimeEpoch;
        published->InputStamp = inputStampValue;
        published->DomainStamps = stampsCopy;
        published->DeviceEpoch = stampsCopy.DeviceEpoch;
        published->CachedBytes = cachedBytes;
        published->ResidentBytes = residentBytes;
        published->EffectiveStorageMode = effectiveMode;
        published->OctahedralMip0Size = octMip0Size;
        published->FallbackReason = fallbackCopy;
        published->LastUsedSequence = ++m_CaptureLRUClock;
        published->Resolution = resolution;
        published->MipCount = prefilterMips;
        published->CaptureMode = probeCopy.CaptureMode;
        published->Position = probeCopy.Position;
        published->Cubemap = prefilteredCopy;
        published->Octahedral = octCopy;
        published->RawCubemap = rawCopy;
        published->Completion = m_CaptureLastCompletion;
        m_DynamicViewCache->Captures[keyCopy] = published;
        std::erase_if(m_DynamicCaptureTextures, [&](const auto& handle) { return !m_Device->GetResources().Acquire(handle).IsLive(); });
        if (prefilteredCopy && prefilteredCopy->IsValid()) {
            m_DynamicCaptureTextures.push_back(prefilteredCopy->GetHandle());
        }
        if (octCopy && octCopy->IsValid()) {
            m_DynamicCaptureTextures.push_back(octCopy->GetHandle());
        }
        if (rawCopy && rawCopy->IsValid()) {
            m_DynamicCaptureTextures.push_back(rawCopy->GetHandle());
        }

        auto& status = m_DynamicViewCache->Statuses[keyCopy];
        status.ProbeKey = keyCopy;
        status.EntityID = probeCopy.EntityID;
        status.StableUUID = probeCopy.StableUUID;
        status.CaptureMode = probeCopy.CaptureMode;
        status.State = DynamicCaptureLifecycleState::Ready;
        status.HasGeneration = true;
        status.Stale = false;
        status.Pending = false;
        status.Failed = false;
        status.ManualRefreshRequired = false;
        status.ActiveGenerationID = published->GenerationID;
        status.ActiveInputStamp = published->InputStamp;
        status.TargetInputStamp = stampsCopy.CombinedStamp;
        status.CachedBytes = cachedBytes;
        status.ResidentBytes = residentBytes;
        status.EffectiveStorageMode = effectiveMode;
        status.FallbackReason = fallbackCopy;
        status.LastUsedSequence = published->LastUsedSequence;
        status.CompletedFaces = ReflectionCaptureContract::FaceCount;
        status.TotalFaces = ReflectionCaptureContract::FaceCount;
        status.PendingInvalidation = {};
        status.LastDiagnostic = fallbackCopy;

        m_DynamicViewCache->LastResult = {};
        m_DynamicViewCache->LastResult.Success = true;
        m_DynamicViewCache->LastResult.CapturedFaces = ReflectionCaptureContract::FaceCount;
        m_DynamicViewCache->LastResult.PublishedGenerationID = published->GenerationID;
        m_DynamicViewCache->LastResult.PreservedPreviousGeneration = false;
        m_DynamicViewCache->LastResult.ProbeKey = keyCopy;
        m_DynamicViewCache->LastResult.Diagnostic = fallbackCopy;
        return m_DynamicViewCache->LastResult;
    }

    bool CaptureCoordinator::FinalizeAndPublishDynamicProbe(
        const std::string& probeKey,
        const RenderReflectionProbe& probe,
        const ReflectionCaptureDomainStamps& domainStamps,
        uint64_t inputStampValue,
        const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
        const SceneRenderSettings& settings,
        uint32_t prefilterMips,
        uint64_t effectiveBudget,
        const std::shared_ptr<RHITexture>& rawCubemap,
        DynamicReflectionCaptureResult* outResult,
        std::string* outFailureDiagnostic) {
        if (!rawCubemap || !rawCubemap->IsValid()) {
            if (outFailureDiagnostic) *outFailureDiagnostic = "DYNAMIC_PROBE_ALLOCATION: source raw cubemap invalid";
            return false;
        }

        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        std::string fallbackReason;
        const ReflectionProbeStorageMode targetMode =
            ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, settings, probe, &fallbackReason);

        if (targetMode == ReflectionProbeStorageMode::Octahedral) {
            const uint32_t octSize = ReflectionCaptureContract::ComputeOctahedralMip0Size(policy.Resolution);
            const uint32_t octMips = ReflectionCaptureContract::ComputeOctahedralMipCount(octSize, prefilterMips);

            bool octSucceeded = false;
            std::string octFailureReason;
            std::shared_ptr<RHITexture> candidateOct;
            if (octSize < ReflectionCaptureContract::MinOctahedralMipSize || octMips == 0u) {
                octFailureReason = "OCTAHEDRAL_UNAVAILABLE: invalid POT octahedral dimensions for resolution " +
                    std::to_string(policy.Resolution);
            } else {
                candidateOct = std::make_shared<RHITexture>();
                RHITextureDesc octDesc = RHITextureDesc::StorageTexture2D(
                    octSize, octSize, RHITextureFormat::RGBA16_FLOAT,
                    "DynamicReflectionProbeOctahedral_" + probeKey);
                octDesc.MipLevels = octMips;
                if (!candidateOct->Init(octDesc) || !candidateOct->IsValid()) {
                    octFailureReason = "OCTAHEDRAL_ALLOCATION_FAILED: candidate octahedral texture allocation failed (" + probeKey + ")";
                } else {
                    std::string octDiag;
                    if (!PrefilterCubemapToOctahedral(
                            *rawCubemap, *candidateOct, policy.Resolution, prefilterMips,
                            octSize, octMips, false, &octDiag)) {
                        octFailureReason = "OCTAHEDRAL_PREFILTER_FAILED: " + octDiag;
                    } else {
                        octSucceeded = true;
                    }
                }
            }

            if (octSucceeded) {
                const uint64_t octBytes = ReflectionCaptureContract::EstimateOctahedralTextureBytes(
                    octSize, octMips, policy.ColorFormat);
                std::string budgetReason;
                if (!EnforceDynamicCaptureCacheBudget(probeKey, octBytes, effectiveBudget, &budgetReason)) {
                    if (outFailureDiagnostic) *outFailureDiagnostic = "DYNAMIC_PROBE_BUDGET: " + budgetReason;
                    return false;
                }
                const auto res = PublishDynamicProbeGeneration(
                    probeKey, probe, domainStamps, inputStampValue,
                    policy.Resolution, octMips, octBytes, octBytes,
                    ReflectionProbeStorageMode::Octahedral, octSize, std::string{},
                    nullptr, nullptr, candidateOct);
                if (outResult) *outResult = res;
                return true;
            }

            fallbackReason = octFailureReason;
        }

        const uint64_t cubeResBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
            policy.Resolution, prefilterMips, policy.ColorFormat);
        const uint64_t cubeCacheBytes = ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(
            policy.Resolution, prefilterMips, policy.ColorFormat);
        std::string budgetReason;
        if (!EnforceDynamicCaptureCacheBudget(probeKey, cubeCacheBytes, effectiveBudget, &budgetReason)) {
            if (outFailureDiagnostic) *outFailureDiagnostic = "DYNAMIC_PROBE_BUDGET: " + budgetReason;
            return false;
        }

        auto candidateCubemap = std::make_shared<RHITexture>();
        if (!candidateCubemap->Init(RHITextureDesc::CubemapStorage(
                policy.Resolution,
                prefilterMips,
                RHITextureFormat::RGBA16_FLOAT,
                "DynamicReflectionProbeCubemap_" + probeKey)) ||
            !candidateCubemap->IsValid()) {
            if (outFailureDiagnostic) {
                *outFailureDiagnostic = fallbackReason.empty()
                    ? std::string("DYNAMIC_PROBE_ALLOCATION: candidate prefiltered cubemap allocation failed")
                    : ("DYNAMIC_PROBE_ALLOCATION: candidate prefiltered cubemap allocation failed (" + fallbackReason + ")");
            }
            return false;
        }

        std::string cubeDiag;
        if (!PrefilterCapturedCubemap(*rawCubemap, *candidateCubemap, policy.Resolution, prefilterMips, &cubeDiag)) {
            if (outFailureDiagnostic) {
                *outFailureDiagnostic = fallbackReason.empty()
                    ? ("DYNAMIC_PROBE_PREFILTER_FAILED: " + cubeDiag)
                    : ("DYNAMIC_PROBE_PREFILTER_FAILED: " + cubeDiag + " (after " + fallbackReason + ")");
            }
            return false;
        }

        const auto res = PublishDynamicProbeGeneration(
            probeKey, probe, domainStamps, inputStampValue,
            policy.Resolution, prefilterMips, cubeCacheBytes, cubeResBytes,
            ReflectionProbeStorageMode::Cubemap, 0u, fallbackReason,
            rawCubemap, candidateCubemap, nullptr);
        if (outResult) *outResult = res;
        return true;
    }

    bool CaptureCoordinator::CaptureSingleProbeFace(
        const RenderWorld& filteredWorld,
        const RenderReflectionProbe& probe,
        const ReflectionCaptureContract::ReflectionCapturePolicy& policy,
        const SceneRenderSettings& captureSettings,
        const std::shared_ptr<RHI::RHITexture>& candidateRawCubemap,
        uint32_t faceIndex,
        std::string* outDiagnostic) {
        if (!m_Renderer || !m_CaptureTargets || !m_CaptureTargets->FaceColor ||
            !m_CaptureTargets->FaceDepth || !m_CaptureTargets->OrientedColor) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_ALLOCATION: capture scratch targets unavailable";
            return false;
        }
        if (m_HostRefs.CurrentColorFormat) *m_HostRefs.CurrentColorFormat = nri::Format::RGBA16_SFLOAT;
        if (m_HostRefs.CurrentDepthFormat) *m_HostRefs.CurrentDepthFormat = nri::Format::D32_SFLOAT;
        if (m_HostRefs.CurrentMSAASamples) *m_HostRefs.CurrentMSAASamples = 1;

        m_CaptureSession.Active = true;
        m_CaptureSession.FaceIndex = faceIndex;
        m_CaptureSession.Resolution = policy.Resolution;
        m_CaptureSession.FlipHorizontal = ReflectionCaptureContract::GetCubeFaceBasis(faceIndex).FlipHorizontalForCubemapCopy;
        m_CaptureSession.IncludeTransparent = policy.IncludeTransparent;
        m_CaptureSession.IncludeParticles = policy.IncludeParticles;
        m_CaptureSession.IncludeEditorOverlays = policy.IncludeEditorOverlays;
        m_CaptureSession.CandidateCubemap = candidateRawCubemap;
        m_CaptureSession.SourceFace = m_CaptureTargets->FaceColor.get();
        m_CaptureSession.OrientedFace = m_CaptureTargets->OrientedColor.get();

        const PerspectiveCamera faceCamera = ReflectionCaptureContract::BuildCubeFaceCamera(
            probe.Position, faceIndex, policy.NearPlane, policy.FarPlane);

        m_Renderer->RenderWorldView(
            filteredWorld,
            faceCamera,
            m_CaptureTargets->FaceColor->GetNative(),
            m_CaptureTargets->FaceColor->GetRTV(),
            m_CaptureTargets->FaceDepth->GetNative(),
            m_CaptureTargets->FaceDepth->GetDSV(),
            policy.Resolution,
            policy.Resolution,
            captureSettings,
            nullptr,
            m_CaptureTargets->ViewTargets);

        m_CaptureSession = {};
        if (!m_CaptureRenderSucceeded || !m_CaptureLastCompletion) {
            if (outDiagnostic) *outDiagnostic = "DYNAMIC_PROBE_FACE_FAILED: face " + std::to_string(faceIndex) + " capture failed";
            return false;
        }
        return true;
    }

    DynamicReflectionCaptureResult CaptureCoordinator::CaptureDynamicReflectionProbe(
        const RenderWorld& world,
        const RenderReflectionProbe& probe,
        const SceneRenderSettings& settings,
        const ReflectionCaptureContract::ReflectionCapturePolicy* policyOverride) {
        if (m_CaptureInProgress) {
            DynamicReflectionCaptureResult rejected;
            rejected.Diagnostic = "DYNAMIC_PROBE_RECURSION: nested reflection capture is forbidden";
            return rejected;
        }
        m_CaptureInProgress = true;
        struct CaptureGuard { bool& Active; ~CaptureGuard() { Active = false; } } captureGuard{m_CaptureInProgress};

        const std::string probeKey = ResolveDynamicProbeKey(probe);
        if (!SynchronizeDynamicCaptureCacheState(world)) {
            return RecordDynamicCaptureFailure(probeKey, probe, 0,
                "DYNAMIC_PROBE_COMPLETION: prior work did not complete", 0, false);
        }
        m_DynamicViewCache->BudgetBytes = settings.ReflectionCaptureCacheBudgetBytes;
        m_DynamicViewCache->Pending.erase(probeKey);
        const ReflectionCaptureDomainStamps domainStamps = ComputeDynamicCaptureDomainStamps(world, probe, settings);
        const uint64_t inputStamp = domainStamps.CombinedStamp;

        auto failCapture = [&](const std::string& diagnostic, uint32_t capturedFaces = 0) {
            return RecordDynamicCaptureFailure(probeKey, probe, inputStamp, diagnostic, capturedFaces, policyOverride == nullptr);
        };

        if (!world.ErrorMessage.empty()) {
            return failCapture("DYNAMIC_PROBE_WORLD_INVALID: " + world.ErrorMessage);
        }

        const ReflectionCaptureContract::ReflectionCapturePolicy policy =
            policyOverride ? *policyOverride : BuildDefaultCapturePolicy(probe);
        uint32_t prefilterMips = 1u;
        std::string setupDiag;
        if (!ValidateDynamicCaptureSetup(probe, policy, &prefilterMips, &setupDiag)) {
            return failCapture(setupDiag);
        }

        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        const ReflectionProbeStorageMode targetStorage =
            ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, settings, probe);
        const uint64_t estimatedCacheBytes = (targetStorage == ReflectionProbeStorageMode::Octahedral)
            ? ReflectionCaptureContract::EstimateOctahedralProbeCacheBytes(
                policy.Resolution, prefilterMips, policy.ColorFormat)
            : ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(
                policy.Resolution, prefilterMips, policy.ColorFormat);
        const uint64_t effectiveBudget = EffectiveDynamicCaptureBudgetBytes(settings);
        std::string budgetReason;
        if (!EnforceDynamicCaptureCacheBudget(probeKey, estimatedCacheBytes, effectiveBudget, &budgetReason)) {
            return failCapture("DYNAMIC_PROBE_BUDGET: " + budgetReason);
        }

        if (!m_CaptureTargets || !m_CaptureTargets->Configure(policy.Resolution)) {
            return failCapture("DYNAMIC_PROBE_ALLOCATION: scratch face target allocation failed");
        }

        auto candidateRawCubemap = std::make_shared<RHITexture>();
        if (!candidateRawCubemap->Init(RHITextureDesc::CubemapStorage(
                policy.Resolution,
                prefilterMips,
                RHITextureFormat::RGBA16_FLOAT,
                "DynamicReflectionProbeRawCubemap_" + probeKey)) ||
            !candidateRawCubemap->IsValid()) {
            return failCapture("DYNAMIC_PROBE_ALLOCATION: candidate raw cubemap allocation failed");
        }

        const SceneRenderSettings captureSettings = backendPolicy.ResolveSettings(
            ReflectionCaptureContract::SanitizeCaptureSettings(settings, policy));
        const RenderWorld filteredWorld = ReflectionCaptureContract::FilterCaptureWorld(world, policy);

        CaptureViewStateGuard viewStateGuard(*this);

        for (uint32_t face = 0; face < ReflectionCaptureContract::FaceCount; ++face) {
            std::string faceDiag;
            if (!CaptureSingleProbeFace(filteredWorld, probe, policy, captureSettings, candidateRawCubemap, face, &faceDiag)) {
                return failCapture(faceDiag, face);
            }
        }

        DynamicReflectionCaptureResult pubResult;
        std::string finalizeDiag;
        if (!FinalizeAndPublishDynamicProbe(
                probeKey, probe, domainStamps, policyOverride ? 0 : inputStamp,
                policy, settings, prefilterMips, effectiveBudget,
                candidateRawCubemap, &pubResult, &finalizeDiag)) {
            return failCapture(finalizeDiag, ReflectionCaptureContract::FaceCount);
        }
        return pubResult;
    }

    void CaptureCoordinator::ScheduleDynamicReflectionCaptures(
        const RenderWorld& world,
        const glm::vec3& cameraPosition,
        const SceneRenderSettings& requestedSettings) {
        if (m_CaptureInProgress) {
            return;
        }
        m_CaptureInProgress = true;
        struct CaptureGuard { bool& Active; ~CaptureGuard() { Active = false; } } captureGuard{m_CaptureInProgress};
        m_DynamicViewCache->LastScheduledProbes = 0;
        m_DynamicViewCache->LastScheduledFaces = 0;
        m_DynamicViewCache->BudgetBytes = requestedSettings.ReflectionCaptureCacheBudgetBytes;

        if (!SynchronizeDynamicCaptureCacheState(world)) return;

        std::unordered_set<std::string> liveKeys;
        for (const auto& probe : world.ReflectionProbes) {
            if (probe.DynamicCapture && probe.CubemapPath.empty()) liveKeys.insert(ResolveDynamicProbeKey(probe));
        }
        std::unordered_set<std::string> retiredKeys;
        for (const auto& [key, gen] : m_DynamicViewCache->Captures) if (!liveKeys.contains(key)) retiredKeys.insert(key);
        for (const auto& [key, job] : m_DynamicViewCache->Pending) if (!liveKeys.contains(key)) retiredKeys.insert(key);
        for (const auto& key : retiredKeys) EvictDynamicProbeEntry(key, "DYNAMIC_PROBE_EVICTED: probe removed");
        std::erase_if(m_DynamicViewCache->Statuses, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_DynamicViewCache->ManualRequests, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_DynamicViewCache->Invalidations, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_DynamicViewCache->FailedRevisions, [&](const auto& item) { return !liveKeys.contains(item.first); });

        const auto samplePoints = EnvironmentCoordinator::CollectReflectionSampleBounds(world);
        const auto previewReflection = m_ReflectionService
            ? m_ReflectionService->PrepareView(world, cameraPosition, {}, requestedSettings.EnableSSR, world.SceneRevision, samplePoints)
            : ReflectionFrame{};
        std::vector<std::string> viewPriorityKeys;
        viewPriorityKeys.reserve(previewReflection.ActiveProbes.size());
        for (const auto& active : previewReflection.ActiveProbes) {
            if (active.DynamicCapture) {
                viewPriorityKeys.push_back(ResolveDynamicProbeKey(active.Probe));
            }
        }
        m_ScheduledReflectionProbeKeys.clear();
        auto pinCandidates = previewReflection.ActiveProbes;
        pinCandidates.insert(pinCandidates.end(), previewReflection.AdditionalCandidates.begin(), previewReflection.AdditionalCandidates.end());
        for (const auto& active : pinCandidates) {
            if (active.DynamicCapture && GetDynamicReflectionProbe(ResolveDynamicProbeKey(active.Probe))) {
                m_ScheduledReflectionProbeKeys.push_back(ResolveDynamicProbeKey(active.Probe));
                if (m_ScheduledReflectionProbeKeys.size() == MaxActiveReflectionProbes) break;
            }
        }
        struct SelectionGuard {
            std::vector<std::string>& Keys;
            ~SelectionGuard() { Keys.clear(); }
        } selectionGuard{m_ScheduledReflectionProbeKeys};

        struct CandidateProbe {
            const RenderReflectionProbe* Probe = nullptr;
            std::string ProbeKey;
            ReflectionCaptureDomainStamps CurrentStamps{};
            uint64_t PriorityScore = 0;
            bool ManualRequested = false;
        };
        std::vector<CandidateProbe> candidates;
        candidates.reserve(world.ReflectionProbes.size());
        std::vector<ReflectionCaptureContract::ScheduledCaptureWork> workQueue;

        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        const uint64_t effectiveBudget = EffectiveDynamicCaptureBudgetBytes(requestedSettings);

        for (size_t idx = 0; idx < world.ReflectionProbes.size(); ++idx) {
            const auto& probe = world.ReflectionProbes[idx];
            if (!probe.DynamicCapture || !probe.CubemapPath.empty()) {
                continue;
            }
            const std::string probeKey = ResolveDynamicProbeKey(probe);
            const ReflectionCaptureDomainStamps currentStamps = ComputeDynamicCaptureDomainStamps(world, probe, requestedSettings);

            const auto existingIt = m_DynamicViewCache->Captures.find(probeKey);
            const std::shared_ptr<DynamicReflectionProbeGeneration> existing =
                (existingIt != m_DynamicViewCache->Captures.end() &&
                 existingIt->second &&
                 existingIt->second->IsValidForDevice(currentEpoch))
                ? existingIt->second
                : nullptr;

            const bool forcedInvalidation = m_DynamicViewCache->Invalidations.contains(probeKey);
            const bool manualRequested = m_DynamicViewCache->ManualRequests.contains(probeKey);
            ReflectionInvalidation invalidation;
            if (existing && m_ReflectionService) {
                invalidation = m_ReflectionService->EvaluateInvalidation(existing->DomainStamps, currentStamps, manualRequested);
                if (existing->InputStamp == 0) {
                    invalidation.SettingsChanged = true;
                }
            } else {
                invalidation = ReflectionInvalidation{true, true, true, true, true, true, true, true, manualRequested};
            }

            const bool needsCapture = !existing || invalidation.Any() || forcedInvalidation;
            auto pendingIt = m_DynamicViewCache->Pending.find(probeKey);
            if (pendingIt != m_DynamicViewCache->Pending.end()) {
                const auto& job = pendingIt->second;
                const uint64_t currentStructuralRev = world.ViewSceneRevision.value_or(world.SceneRevision);
                const uint64_t currentStaticGeom = ComputeStaticMeshGeometryStamp(world);
                // Hold one frozen skin pose generation across scheduled cubemap faces while in flight.
                const bool incompatible = !job ||
                    (job->Policy.Resolution != probe.CaptureResolution) ||
                    (job->DomainStamps.DeviceEpoch != currentStamps.DeviceEpoch) ||
                    (job->DomainStamps.SceneInstanceID != currentStamps.SceneInstanceID) ||
                    (job->DomainStamps.SceneLifetimeEpoch != currentStamps.SceneLifetimeEpoch) ||
                    (job->DomainStamps.TransformStamp != currentStamps.TransformStamp) ||
                    (job->DomainStamps.SettingsStamp != currentStamps.SettingsStamp) ||
                    (job->DomainStamps.LightingStamp != currentStamps.LightingStamp) ||
                    (job->DomainStamps.MaterialStamp != currentStamps.MaterialStamp) ||
                    (job->DomainStamps.AssetStamp != currentStamps.AssetStamp) ||
                    (job->StructuralSceneRevision != currentStructuralRev) ||
                    (job->StaticGeometryStamp != currentStaticGeom);
                if (incompatible) {
                    m_DynamicViewCache->Pending.erase(pendingIt);
                    pendingIt = m_DynamicViewCache->Pending.end();
                }
            }
            const bool hasPendingJob = (pendingIt != m_DynamicViewCache->Pending.end() && pendingIt->second != nullptr);

            auto& status = m_DynamicViewCache->Statuses[probeKey];
            status.ProbeKey = probeKey;
            status.EntityID = probe.EntityID;
            status.StableUUID = probe.StableUUID;
            status.CaptureMode = probe.CaptureMode;
            status.HasGeneration = bool(existing);
            status.ActiveGenerationID = existing ? existing->GenerationID : 0;
            status.ActiveInputStamp = existing ? existing->InputStamp : 0;
            status.TargetInputStamp = currentStamps.CombinedStamp;
            status.CachedBytes = existing ? existing->CachedBytes : 0;
            status.ResidentBytes = existing ? existing->ResidentBytes : 0;
            status.EffectiveStorageMode = existing ? existing->EffectiveStorageMode : ReflectionProbeStorageMode::Cubemap;
            status.FallbackReason = existing ? existing->FallbackReason : std::string{};
            status.LastUsedSequence = existing ? existing->LastUsedSequence : 0;
            status.TotalFaces = ReflectionCaptureContract::FaceCount;
            status.PendingInvalidation = needsCapture ? invalidation : ReflectionInvalidation{};

            if (probe.CaptureMode == ReflectionProbeCaptureMode::Manual && !manualRequested && !hasPendingJob) {
                status.Pending = false;
                if (needsCapture) {
                    status.ManualRefreshRequired = true;
                    status.Stale = bool(existing);
                    status.CompletedFaces = existing ? ReflectionCaptureContract::FaceCount : 0u;
                    if (!status.Failed) {
                        status.State = existing ? DynamicCaptureLifecycleState::Stale : DynamicCaptureLifecycleState::Idle;
                        status.LastDiagnostic = existing
                            ? (forcedInvalidation ? m_DynamicViewCache->Invalidations[probeKey] : std::string("DYNAMIC_PROBE_STALE: manual probe awaiting capture"))
                            : std::string("DYNAMIC_PROBE_MANUAL_IDLE: awaiting manual capture request");
                    }
                } else {
                    status.ManualRefreshRequired = false;
                    status.Stale = false;
                    status.Failed = false;
                    status.State = DynamicCaptureLifecycleState::Ready;
                    status.CompletedFaces = ReflectionCaptureContract::FaceCount;
                    if (!status.FallbackReason.empty()) {
                        status.LastDiagnostic = status.FallbackReason;
                    } else {
                        status.LastDiagnostic.clear();
                    }
                }
                continue;
            }

            if (!needsCapture && !hasPendingJob) {
                status.State = DynamicCaptureLifecycleState::Ready;
                status.Stale = false;
                status.Pending = false;
                status.Failed = false;
                status.ManualRefreshRequired = false;
                status.CompletedFaces = ReflectionCaptureContract::FaceCount;
                if (!status.FallbackReason.empty()) {
                    status.LastDiagnostic = status.FallbackReason;
                } else {
                    status.LastDiagnostic.clear();
                }
                continue;
            }

            const auto failedIt = m_DynamicViewCache->FailedRevisions.find(probeKey);
            if (failedIt != m_DynamicViewCache->FailedRevisions.end() &&
                failedIt->second == currentStamps.CombinedStamp &&
                !manualRequested) {
                status.State = DynamicCaptureLifecycleState::Failed;
                status.Failed = true;
                status.Pending = false;
                status.Stale = bool(existing);
                status.CompletedFaces = existing ? ReflectionCaptureContract::FaceCount : 0u;
                continue;
            }

            uint64_t priorityScore = static_cast<uint64_t>(world.ReflectionProbes.size() - idx);
            if (std::find(viewPriorityKeys.begin(), viewPriorityKeys.end(), probeKey) != viewPriorityKeys.end()) {
                priorityScore += 1000000ull;
            }
            if (hasPendingJob) priorityScore += 10000ull;
            if (manualRequested) priorityScore += 1000ull;

            status.State = DynamicCaptureLifecycleState::Pending;
            status.Pending = true;
            status.Failed = false;
            status.ManualRefreshRequired = false;
            status.Stale = bool(existing) || invalidation.Any();
            status.CompletedFaces = hasPendingJob ? pendingIt->second->CompletedFaces : 0u;
            status.LastDiagnostic = hasPendingJob
                ? ("DYNAMIC_PROBE_PENDING: captured " + std::to_string(pendingIt->second->CompletedFaces) + "/6 faces")
                : "DYNAMIC_PROBE_PENDING: queued for bounded capture";

            candidates.push_back(CandidateProbe{&probe, probeKey, currentStamps, priorityScore, manualRequested});
            workQueue.push_back(ReflectionCaptureContract::ScheduledCaptureWork{
                probeKey,
                hasPendingJob ? (ReflectionCaptureContract::FaceCount - pendingIt->second->CompletedFaces)
                              : ReflectionCaptureContract::FaceCount,
                priorityScore
            });
        }

        if (workQueue.empty()) {
            return;
        }

        const auto plan = ReflectionCaptureContract::ComputeFrameCaptureSchedule(
            workQueue,
            requestedSettings.ReflectionCaptureMaxProbesPerFrame,
            requestedSettings.ReflectionCaptureMaxFacesPerFrame);
        if (plan.empty()) {
            return;
        }

        auto findCandidate = [&](const std::string& key) -> const CandidateProbe* {
            for (const auto& c : candidates) {
                if (c.ProbeKey == key) return &c;
            }
            return nullptr;
        };

        CaptureViewStateGuard viewStateGuard(*this);

        for (const auto& step : plan) {
            const CandidateProbe* candidate = findCandidate(step.ProbeKey);
            if (!candidate) continue;
            const RenderReflectionProbe& probe = *candidate->Probe;
            const std::string& probeKey = candidate->ProbeKey;

            const auto prevIt = m_DynamicViewCache->Captures.find(probeKey);
            const bool hasPrevious = (prevIt != m_DynamicViewCache->Captures.end() &&
                                      prevIt->second &&
                                      prevIt->second->IsValidForDevice(currentEpoch));

            auto failScheduled = [&](const std::string& diagnostic, uint32_t capturedFaces) {
                RecordDynamicCaptureFailure(
                    probeKey, probe, candidate->CurrentStamps.CombinedStamp, diagnostic, capturedFaces, true);
            };

            if (!m_DynamicViewCache->Pending.contains(probeKey)) {
                const ReflectionCaptureContract::ReflectionCapturePolicy policy = BuildDefaultCapturePolicy(probe);
                uint32_t prefilterMips = 1u;
                std::string setupDiag;
                if (!ValidateDynamicCaptureSetup(probe, policy, &prefilterMips, &setupDiag)) {
                    failScheduled(setupDiag, 0);
                    continue;
                }

                const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
                const ReflectionProbeStorageMode targetStorage =
                    ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, requestedSettings, probe);
                const uint64_t estimatedBytes = (targetStorage == ReflectionProbeStorageMode::Octahedral)
                    ? ReflectionCaptureContract::EstimateOctahedralProbeCacheBytes(
                        policy.Resolution, prefilterMips, policy.ColorFormat)
                    : ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(
                        policy.Resolution, prefilterMips, policy.ColorFormat);
                std::string budgetReason;
                if (!EnforceDynamicCaptureCacheBudget(probeKey, estimatedBytes, effectiveBudget, &budgetReason)) {
                    failScheduled("DYNAMIC_PROBE_BUDGET: " + budgetReason, 0);
                    continue;
                }

                if (!m_CaptureTargets || !m_CaptureTargets->Configure(policy.Resolution)) {
                    failScheduled("DYNAMIC_PROBE_ALLOCATION: scratch face target allocation failed", 0);
                    continue;
                }

                auto candidateRawCubemap = std::make_shared<RHITexture>();
                if (!candidateRawCubemap->Init(RHITextureDesc::CubemapStorage(
                        policy.Resolution,
                        prefilterMips,
                        RHITextureFormat::RGBA16_FLOAT,
                        "DynamicReflectionProbeRawCubemap_" + probeKey)) ||
                    !candidateRawCubemap->IsValid()) {
                    failScheduled("DYNAMIC_PROBE_ALLOCATION: candidate raw cubemap allocation failed", 0);
                    continue;
                }

                auto newJob = std::make_unique<PendingCaptureJob>();
                newJob->ProbeKey = probeKey;
                newJob->Probe = probe;
                newJob->DomainStamps = candidate->CurrentStamps;
                newJob->StructuralSceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
                newJob->StaticGeometryStamp = ComputeStaticMeshGeometryStamp(world);
                newJob->Policy = policy;
                newJob->CaptureSettings = backendPolicy.ResolveSettings(
                    ReflectionCaptureContract::SanitizeCaptureSettings(requestedSettings, policy));
                newJob->FilteredWorld = ReflectionCaptureContract::FilterCaptureWorld(world, policy);
                newJob->PrefilterMips = prefilterMips;
                newJob->EstimatedCacheBytes = estimatedBytes;
                newJob->CompletedFaces = 0;
                newJob->RequestedStorageMode = requestedSettings.ProbeStorageMode;
                newJob->CandidateRawCubemap = std::move(candidateRawCubemap);
                newJob->ManualTrigger = candidate->ManualRequested;
                m_DynamicViewCache->Pending.emplace(probeKey, std::move(newJob));
            } else {
                const uint32_t priorFaces = m_DynamicViewCache->Pending[probeKey]->CompletedFaces;
                if (!m_CaptureTargets || !m_CaptureTargets->Configure(m_DynamicViewCache->Pending[probeKey]->Policy.Resolution)) {
                    failScheduled("DYNAMIC_PROBE_ALLOCATION: scratch face target allocation failed", priorFaces);
                    continue;
                }
            }

            PendingCaptureJob& job = *m_DynamicViewCache->Pending.at(probeKey);
            bool aborted = false;
            for (uint32_t i = 0; i < step.FacesToRun && job.CompletedFaces < ReflectionCaptureContract::FaceCount; ++i) {
                std::string faceDiag;
                if (!CaptureSingleProbeFace(
                        job.FilteredWorld, job.Probe, job.Policy, job.CaptureSettings,
                        job.CandidateRawCubemap, job.CompletedFaces, &faceDiag)) {
                    failScheduled(faceDiag, job.CompletedFaces);
                    aborted = true;
                    break;
                }
                ++job.CompletedFaces;
                ++m_DynamicViewCache->LastScheduledFaces;
            }
            if (aborted) continue;

            ++m_DynamicViewCache->LastScheduledProbes;
            if (job.CompletedFaces < ReflectionCaptureContract::FaceCount) {
                auto& status = m_DynamicViewCache->Statuses[probeKey];
                status.State = DynamicCaptureLifecycleState::Pending;
                status.Pending = true;
                status.Failed = false;
                status.HasGeneration = hasPrevious;
                status.Stale = hasPrevious;
                status.CompletedFaces = job.CompletedFaces;
                status.LastDiagnostic = "DYNAMIC_PROBE_PENDING: captured " + std::to_string(job.CompletedFaces) + "/6 faces";
                continue;
            }

            SceneRenderSettings finalizeSettings = requestedSettings;
            finalizeSettings.ProbeStorageMode = job.RequestedStorageMode;
            std::string finalizeDiag;
            if (!FinalizeAndPublishDynamicProbe(
                    probeKey, job.Probe, job.DomainStamps, job.DomainStamps.CombinedStamp,
                    job.Policy, finalizeSettings, job.PrefilterMips, effectiveBudget,
                    job.CandidateRawCubemap, nullptr, &finalizeDiag)) {
                failScheduled(finalizeDiag, job.CompletedFaces);
                continue;
            }
        }
    }

} // namespace Kite::Passes
