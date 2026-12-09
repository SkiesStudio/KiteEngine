#include "CaptureCoordinatorInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::Passes::CaptureCoordinatorInternal;

    void CaptureCoordinator::RequestPlanarReflectionCapture(const std::string& reflectorKey) {
        m_PlanarViewCache->ManualRequests[reflectorKey] = true;
        m_PlanarViewCache->FailedRevisions.erase(reflectorKey);
        if (auto it = m_PlanarViewCache->Statuses.find(reflectorKey); it != m_PlanarViewCache->Statuses.end()) {
            it->second.ManualRefreshRequired = false;
            it->second.Failed = false;
            it->second.LastDiagnostic = "PLANAR_CAPTURE_REQUESTED";
        }
    }

    void CaptureCoordinator::InvalidatePlanarReflection(const std::string& reflectorKey, const std::string& reason) {
        const std::string diag = reason.empty() ? std::string("manual_invalidation") : reason;
        m_PlanarViewCache->Invalidations[reflectorKey] = diag;
        m_PlanarViewCache->FailedRevisions.erase(reflectorKey);
        if (auto it = m_PlanarViewCache->Statuses.find(reflectorKey); it != m_PlanarViewCache->Statuses.end()) {
            it->second.Stale = true;
            if (it->second.HasCapture) {
                it->second.State = PlanarCaptureLifecycleState::Stale;
            }
            it->second.LastDiagnostic = diag;
        }
    }

    std::optional<PlanarReflectionCaptureStatus> CaptureCoordinator::GetPlanarReflectionStatus(
        const std::string& reflectorKey) const {
        const auto it = m_PlanarViewCache->Statuses.find(reflectorKey);
        if (it == m_PlanarViewCache->Statuses.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    PlanarReflectionCacheStats CaptureCoordinator::GetPlanarReflectionCacheStats() const {
        PlanarReflectionCacheStats stats = m_PlanarViewCache->Stats;
        stats.ActiveEntries = static_cast<uint32_t>(m_PlanarViewCache->Published.size());
        stats.StaleEntries = 0;
        stats.FailedEntries = 0;
        for (const auto& [key, status] : m_PlanarViewCache->Statuses) {
            (void)key;
            if (status.Failed) {
                ++stats.FailedEntries;
            } else if (status.Stale) {
                ++stats.StaleEntries;
            }
        }
        return stats;
    }

    void CaptureCoordinator::ClearPlanarReflectionCaptures() {
        WaitForDeviceToken(m_PlanarLastCompletion);
        m_PlanarLastCompletion = {};
        for (auto& slot : m_PlanarScratchSlots) {
            WaitForDeviceToken(slot.LastCompletion);
            slot.Color.Shutdown();
            slot.Depth.Shutdown();
            slot.LastCompletion = {};
        }
        m_ActivePlanarScratchSlot = 0;
        m_PlanarViewCache->Published.clear();
        m_PlanarViewCache->Statuses.clear();
        m_PlanarViewCache->ManualRequests.clear();
        m_PlanarViewCache->Invalidations.clear();
        m_PlanarViewCache->FailedRevisions.clear();
        m_PlanarViewCache->SceneInstanceID = 0;
        m_PlanarViewCache->SceneLifetimeEpoch = 0;
        m_PlanarViewCache->Stats = {};
        m_PlanarViewCache->Resolve = {};
    }

    const PlanarReflectionCaptureResult& CaptureCoordinator::GetLastPlanarCaptureResult() const {
        return m_PlanarViewCache->LastResult;
    }

    const CaptureCoordinator::ActivePlanarResolveState& CaptureCoordinator::GetPlanarResolveState() const {
        return m_PlanarViewCache->Resolve;
    }

    PlanarReflectionCaptureResult CaptureCoordinator::CapturePlanarReflection(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHITexture* targetColor,
        RHITexture* targetDepth,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        return CapturePlanarReflectionInternal(
            world,
            mainCamera,
            reflector,
            targetColor,
            targetDepth,
            settings,
            policyOverride,
            true);
    }

    PlanarReflectionCaptureResult CaptureCoordinator::CapturePlanarReflectionInternal(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHITexture* targetColor,
        RHITexture* targetDepth,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride,
        bool waitForCompletion) {
        PlanarReflectionCaptureResult result{};
        result.ReflectorEntityID = reflector.EntityID;
        result.ReflectorUUID = reflector.StableUUID;
        auto finish = [&](const PlanarReflectionCaptureResult& out) {
            m_PlanarViewCache->LastResult = out;
            return out;
        };
        auto failCapture = [&](const std::string& diagnostic) {
            result.Success = false;
            result.Diagnostic = diagnostic;
            return finish(result);
        };

        const bool rendererInitialized = m_HostRefs.Initialized && *m_HostRefs.Initialized;
        if (!rendererInitialized || !m_Device || !m_Device->CanSubmit()) {
            return failCapture("PLANAR_CAPTURE_NOT_READY: renderer device cannot submit");
        }
        if (m_PlanarSession.Active) {
            return failCapture("PLANAR_RECURSION_BLOCKED: planar capture cannot re-enter itself");
        }
        if (!world.ErrorMessage.empty()) {
            return failCapture("PLANAR_WORLD_INVALID: " + world.ErrorMessage);
        }
        if (!targetColor || !targetColor->IsValid() || !targetColor->GetRTV() ||
            !targetDepth || !targetDepth->IsValid() || !targetDepth->GetDSV()) {
            return failCapture("PLANAR_TARGET_INVALID: valid planar color RTV and depth DSV required");
        }
        const uint64_t currentEpoch = m_Device->GetEpoch();
        if (targetColor->GetHandle().Epoch != currentEpoch || targetDepth->GetHandle().Epoch != currentEpoch) {
            return failCapture("PLANAR_TARGET_EPOCH_MISMATCH: planar target generation belongs to a stale device epoch");
        }
        if (targetColor->GetWidth() == 0u || targetColor->GetHeight() == 0u ||
            targetColor->GetWidth() != targetDepth->GetWidth() ||
            targetColor->GetHeight() != targetDepth->GetHeight() ||
            targetColor->GetDesc().SampleCount != 1u || targetDepth->GetDesc().SampleCount != 1u) {
            return failCapture("PLANAR_TARGET_MISMATCH: planar color and depth must be single-sample with matching extents");
        }

        const PlanarReflectionContract::PlanarReflectionSurface surface =
            PlanarReflectionContract::BuildSurfaceFromReflector(reflector);
        PlanarReflectionContract::PlanarReflectionPolicy policy;
        if (policyOverride) {
            policy = *policyOverride;
        } else {
            policy.ResolutionScale = reflector.ResolutionScale;
            policy.IncludeSkybox = reflector.CaptureSkybox;
            policy.IncludeShadows = reflector.CaptureShadows;
            policy.ExcludeEntityID = reflector.EntityID;
        }

        const PlanarReflectionContract::MirroredCameraResult mirrored =
            PlanarReflectionContract::BuildMirroredCamera(mainCamera, surface, policy);
        if (!mirrored.Valid) {
            return failCapture(mirrored.Diagnostic.empty() ? "PLANAR_CAMERA_INVALID" : mirrored.Diagnostic);
        }

        const uint32_t targetW = targetColor->GetWidth();
        const uint32_t targetH = targetColor->GetHeight();
        RHIViewTargetDesc scratchDesc{};
        scratchDesc.Width = targetW;
        scratchDesc.Height = targetH;
        scratchDesc.ColorFormat = targetColor->GetFormat();
        scratchDesc.DepthFormat = targetDepth->GetFormat();
        scratchDesc.EnableDepth = true;
        scratchDesc.Samples = 1u;
        scratchDesc.OwnPrimary = false;
        scratchDesc.EnablePlanarReflection = false;
        if (!m_PlanarScratchViewTargets) {
            m_PlanarScratchViewTargets = std::make_shared<RHIViewTargets>();
        }
        if (!m_PlanarScratchViewTargets->IsValid() ||
            m_PlanarScratchViewTargets->GetDesc() != scratchDesc ||
            !m_PlanarScratchViewTargets->Get(RHIViewTarget::Color) ||
            m_PlanarScratchViewTargets->Get(RHIViewTarget::Color)->GetNative() != targetColor->GetNative() ||
            !m_PlanarScratchViewTargets->Get(RHIViewTarget::Depth) ||
            m_PlanarScratchViewTargets->Get(RHIViewTarget::Depth)->GetNative() != targetDepth->GetNative()) {
            if (!m_PlanarScratchViewTargets->Configure(scratchDesc, targetColor, targetDepth)) {
                return failCapture("PLANAR_SCRATCH_TARGETS_FAILED: unable to configure planar capture view targets");
            }
        }

        const auto backendPolicy = RenderBackendPolicy::FromDevice(m_Device->GetCapabilities());
        const SceneRenderSettings captureSettings = backendPolicy.ResolveSettings(
            PlanarReflectionContract::SanitizeCaptureSettings(settings, policy));
        const RenderWorld filteredWorld = PlanarReflectionContract::FilterCaptureWorld(world, reflector, policy);

        CaptureViewStateGuard viewStateGuard(*this);
        if (m_HostRefs.CurrentColorFormat) *m_HostRefs.CurrentColorFormat = ToNRIFormat(targetColor->GetFormat());
        if (m_HostRefs.CurrentDepthFormat) *m_HostRefs.CurrentDepthFormat = ToNRIFormat(targetDepth->GetFormat());
        if (m_HostRefs.CurrentMSAASamples) *m_HostRefs.CurrentMSAASamples = 1u;

        m_PlanarSession = {};
        m_PlanarSession.Active = true;
        m_PlanarSession.ReverseWinding = mirrored.ReverseWinding;
        m_PlanarSession.IncludeTransparent = policy.IncludeTransparent;
        m_PlanarSession.IncludeParticles = policy.IncludeParticles;
        m_PlanarSession.IncludeEditorOverlays = policy.IncludeEditorOverlays;
        m_PlanarSession.ExcludeEntityID = reflector.EntityID;
        m_PlanarSession.TargetColor = targetColor;
        m_PlanarSession.TargetDepth = targetDepth;
        m_PlanarSession.WorldPlane = mirrored.WorldPlane;

        std::erase_if(m_PlanarViewCache->Published, [&](const auto& item) {
            if (item.second.PublishedColorHandle != targetColor->GetHandle()) return false;
            if (auto st = m_PlanarViewCache->Statuses.find(item.first); st != m_PlanarViewCache->Statuses.end()) {
                st->second = {};
                st->second.LastDiagnostic = "PLANAR_EVICTED: explicit capture replaced published pixels";
            }
            return true;
        });
        if (m_PlanarViewCache->Resolve.PublishedColorHandle == targetColor->GetHandle()) {
            m_PlanarViewCache->Resolve = {};
        }

        if (!m_Renderer) {
            m_PlanarSession = {};
            return failCapture("PLANAR_CAPTURE_NOT_READY: renderer host unbound");
        }

        m_Renderer->RenderWorldView(
            filteredWorld,
            mirrored.Camera,
            targetColor->GetNative(),
            targetColor->GetRTV(),
            targetDepth->GetNative(),
            targetDepth->GetDSV(),
            targetW,
            targetH,
            captureSettings,
            nullptr,
            m_PlanarScratchViewTargets);

        m_PlanarSession = {};
        if (!m_PlanarRenderSucceeded || !m_PlanarLastCompletion ||
            (waitForCompletion && !WaitForDeviceToken(m_PlanarLastCompletion))) {
            return failCapture("PLANAR_CAPTURE_RENDER_FAILED: planar scene render or completion failed");
        }

        result.Success = true;
        result.ObliqueClippingApplied = mirrored.ObliqueClippingApplied;
        result.ReverseWindingApplied = mirrored.ReverseWinding;
        result.TargetWidth = targetW;
        result.TargetHeight = targetH;
        result.WorldPlane = mirrored.WorldPlane;
        result.ViewPlane = mirrored.ViewPlane;
        return finish(result);
    }

    PlanarReflectionCaptureResult CaptureCoordinator::CapturePlanarReflectionToTargets(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const RenderPlanarReflector& reflector,
        RHIViewTargets& viewTargets,
        const SceneRenderSettings& settings,
        const PlanarReflectionContract::PlanarReflectionPolicy* policyOverride) {
        if (!viewTargets.Validate() || !viewTargets.GetDesc().EnablePlanarReflection) {
            PlanarReflectionCaptureResult fail{};
            fail.ReflectorEntityID = reflector.EntityID;
            fail.ReflectorUUID = reflector.StableUUID;
            fail.Diagnostic = "PLANAR_TARGETS_DISABLED: RHIViewTargets does not enable valid planar targets";
            m_PlanarViewCache->LastResult = fail;
            return fail;
        }
        return CapturePlanarReflection(
            world,
            mainCamera,
            reflector,
            viewTargets.GetPlanarColor(),
            viewTargets.GetPlanarDepth(),
            settings,
            policyOverride);
    }

    bool CaptureCoordinator::SynchronizePlanarCaptureCacheState(const RenderWorld& world) {
        const uint64_t currentEpoch = m_Device ? m_Device->GetEpoch() : 0;
        if (m_Device) {
            m_Device->PollCompletedSubmissions();
        }
        if (m_PlanarLastCompletion) {
            if (!m_Device || currentEpoch == 0 || m_PlanarLastCompletion.Epoch != currentEpoch ||
                m_Device->IsCompleted(m_PlanarLastCompletion)) {
                m_PlanarLastCompletion = {};
            }
        }

        const bool sceneReplaced =
            (world.SceneInstanceID != 0 && m_PlanarViewCache->SceneInstanceID != 0 &&
             (world.SceneInstanceID != m_PlanarViewCache->SceneInstanceID ||
              (world.SceneLifetimeEpoch != 0 && m_PlanarViewCache->SceneLifetimeEpoch != 0 &&
               world.SceneLifetimeEpoch != m_PlanarViewCache->SceneLifetimeEpoch)));

        std::vector<std::pair<std::string, std::string>> evictions;
        for (const auto& [key, entry] : m_PlanarViewCache->Published) {
            if (currentEpoch != 0 && entry.DeviceEpoch != currentEpoch) {
                evictions.emplace_back(key, "PLANAR_EVICTED: device epoch reset");
                continue;
            }
            const bool entrySceneMismatch =
                (world.SceneInstanceID != 0 && entry.SceneInstanceID != 0 &&
                 (entry.SceneInstanceID != world.SceneInstanceID ||
                  (world.SceneLifetimeEpoch != 0 && entry.SceneLifetimeEpoch != 0 &&
                   entry.SceneLifetimeEpoch != world.SceneLifetimeEpoch)));
            if (sceneReplaced || entrySceneMismatch) {
                evictions.emplace_back(key, "PLANAR_EVICTED: retired scene replaced");
            }
        }
        if ((sceneReplaced || !evictions.empty()) && m_PlanarLastCompletion && m_Device &&
            currentEpoch != 0 && m_PlanarLastCompletion.Epoch == currentEpoch) {
            if (!m_Device->WaitForCompletion(m_PlanarLastCompletion)) return false;
            m_PlanarLastCompletion = {};
        }
        for (const auto& [key, reason] : evictions) {
            m_PlanarViewCache->Published.erase(key);
            if (auto st = m_PlanarViewCache->Statuses.find(key); st != m_PlanarViewCache->Statuses.end()) {
                st->second.HasCapture = false;
                st->second.Stale = false;
                st->second.PreservedPreviousGeneration = false;
                st->second.ActiveGenerationID = 0;
                st->second.ActiveInputStamp = 0;
                st->second.State = PlanarCaptureLifecycleState::Idle;
                st->second.LastDiagnostic = reason;
            }
        }

        if (sceneReplaced) {
            m_PlanarViewCache->Statuses.clear();
            m_PlanarViewCache->ManualRequests.clear();
            m_PlanarViewCache->Invalidations.clear();
            m_PlanarViewCache->FailedRevisions.clear();
        }
        if (world.SceneInstanceID != 0) {
            m_PlanarViewCache->SceneInstanceID = world.SceneInstanceID;
            m_PlanarViewCache->SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        }
        return true;
    }

    bool CaptureCoordinator::PublishPlanarScratchCopy(RHITexture& srcColor, RHITexture& dstColor, std::string* outDiagnostic) {
        auto fail = [&](const char* reason) { if (outDiagnostic) *outDiagnostic = reason; return false; };
        if (!m_Device || !m_Device->CanSubmit() || !srcColor.IsValid() || !dstColor.IsValid())
            return fail("PLANAR_PUBLISH_COPY_INVALID: invalid scratch/target");
        if (ScopedRHIFault::Invoke("PlanarPublishCopy", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS)
            return fail("PLANAR_PUBLISH_COPY_FAULT: publication blocked");

        m_Device->PollCompletedSubmissions();
        RHITexture candidate;
        auto desc = RHITextureDesc::RenderTarget2D(dstColor.GetWidth(), dstColor.GetHeight(),
            dstColor.GetFormat(), "PlanarPublicationCandidate");
        if (!candidate.Init(desc)) return fail("PLANAR_PUBLISH_ALLOC_FAILED");
        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return fail("PLANAR_PUBLISH_COPY_FAILED");
        RHIBuffer* copyConstants = nullptr;
        if (srcColor.GetWidth() == candidate.GetWidth() && srcColor.GetHeight() == candidate.GetHeight()) {
            cmd.CopyTexture(*candidate.GetNative(), nullptr, *srcColor.GetNative(), nullptr);
            cmd.TransitionTexture(candidate.GetNative(), RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        } else {
            if (!m_PlanarCopyRing.EnsureIdleSlot(true) || !m_PlanarCopyRing.GetActivePool()) {
                return fail("PLANAR_RESAMPLE_SETUP_FAILED");
            }
            copyConstants = m_PlanarCopyConstantRing.AcquireIdle(sizeof(RHIPlanarReflectionConstants));
            if (!copyConstants) {
                return fail("PLANAR_RESAMPLE_SETUP_FAILED");
            }
            std::string resampleDiag;
            if (!m_PlanarReflectionPass ||
                !m_PlanarReflectionPass->RecordScratchResample(cmd, srcColor, candidate, *m_PlanarCopyRing.GetActivePool(), *copyConstants, resampleDiag)) {
                return fail(resampleDiag.empty() ? "PLANAR_RESAMPLE_SETUP_FAILED" : resampleDiag.c_str());
            }
            cmd.KeepAlive(copyConstants->AcquireLease());
        }
        if (!cmd.End() || !cmd.Submit())
            return fail("PLANAR_PUBLISH_COPY_SUBMIT_FAILED");
        const RHICompletionToken publishToken = m_Device->GetLastSubmittedToken();
        m_PlanarLastCompletion = publishToken;
        m_PlanarCopyRing.StampAllActiveInUse(publishToken);
        m_PlanarCopyConstantRing.StampAllActiveInUse(publishToken);
        if (m_ActivePlanarScratchSlot < m_PlanarScratchSlots.size()) {
            m_PlanarScratchSlots[m_ActivePlanarScratchSlot].LastCompletion = publishToken;
        }
        if (ScopedRHIFault::Invoke("PlanarPublishAfterSubmit", [] { return nri::Result::SUCCESS; }) != nri::Result::SUCCESS)
            return fail("PLANAR_PUBLISH_AFTER_SUBMIT_FAILED");
        const auto retiredHandle = dstColor.GetHandle();
        dstColor = std::move(candidate);
        std::erase_if(m_PlanarViewCache->Published, [&](const auto& value) {
            if (value.second.PublishedColorHandle != retiredHandle) return false;
            if (auto st = m_PlanarViewCache->Statuses.find(value.first); st != m_PlanarViewCache->Statuses.end()) {
                st->second.HasCapture = false;
                st->second.ActiveGenerationID = 0;
                st->second.State = PlanarCaptureLifecycleState::Idle;
                st->second.LastDiagnostic = "PLANAR_EVICTED: published view slot replaced";
            }
            return true;
        });
        return true;
    }

    bool CaptureCoordinator::AcquirePlanarScratchSlot(
        uint32_t targetW,
        uint32_t targetH,
        RHI::RHITextureFormat colorFormat,
        RHI::RHITextureFormat depthFormat,
        std::string* outDiagnostic) {
        auto fail = [&](const std::string& reason) {
            if (outDiagnostic) *outDiagnostic = reason;
            return false;
        };
        if (!m_Device) return fail("PLANAR_SCRATCH_ALLOC_FAILED: device missing");
        const uint64_t currentEpoch = m_Device->GetEpoch();
        m_Device->PollCompletedSubmissions();

        size_t chosen = m_PlanarScratchSlots.size();
        size_t oldestBusy = 0;
        uint64_t oldestValue = UINT64_MAX;
        for (size_t i = 0; i < m_PlanarScratchSlots.size(); ++i) {
            const auto& slot = m_PlanarScratchSlots[i];
            const bool idle = !slot.LastCompletion ||
                              slot.LastCompletion.Epoch != currentEpoch ||
                              m_Device->IsCompleted(slot.LastCompletion);
            if (idle) {
                chosen = i;
                break;
            }
            if (slot.LastCompletion.Value < oldestValue) {
                oldestValue = slot.LastCompletion.Value;
                oldestBusy = i;
            }
        }
        if (chosen >= m_PlanarScratchSlots.size()) {
            chosen = oldestBusy;
            if (!WaitForDeviceToken(m_PlanarScratchSlots[chosen].LastCompletion)) {
                return fail("PLANAR_COMPLETION_FAILED: prior planar scratch slot synchronization failed");
            }
        }

        auto& slot = m_PlanarScratchSlots[chosen];
        if (!slot.Color.IsValid() ||
            slot.Color.GetHandle().Epoch != currentEpoch ||
            slot.Color.GetWidth() != targetW ||
            slot.Color.GetHeight() != targetH ||
            slot.Color.GetFormat() != colorFormat) {
            RHITextureDesc scratchColorDesc = RHITextureDesc::RenderTarget2D(
                targetW, targetH, colorFormat, "PlanarPublishScratchColor");
            if (!slot.Color.Init(scratchColorDesc)) {
                return fail("PLANAR_SCRATCH_ALLOC_FAILED: unable to allocate planar scratch color target");
            }
        }
        if (!slot.Depth.IsValid() ||
            slot.Depth.GetHandle().Epoch != currentEpoch ||
            slot.Depth.GetWidth() != targetW ||
            slot.Depth.GetHeight() != targetH ||
            slot.Depth.GetFormat() != depthFormat) {
            RHITextureDesc scratchDepthDesc = RHITextureDesc::DepthStencil2D(
                targetW, targetH, depthFormat, "PlanarPublishScratchDepth");
            if (!slot.Depth.Init(scratchDepthDesc)) {
                return fail("PLANAR_SCRATCH_DEPTH_ALLOC_FAILED: unable to allocate planar scratch depth target");
            }
        }
        slot.LastCompletion = {};
        m_ActivePlanarScratchSlot = chosen;
        return true;
    }

    void CaptureCoordinator::SchedulePlanarReflectionCaptures(
        const RenderWorld& world,
        const PerspectiveCamera& mainCamera,
        const SceneRenderSettings& requestedSettings,
        RHIViewTargets* viewTargets) {
        m_PlanarViewCache->Resolve = {};
        const bool rendererInitialized = m_HostRefs.Initialized && *m_HostRefs.Initialized;
        if (!rendererInitialized || !m_Device || !m_Device->CanSubmit()) {
            return;
        }
        if (!SynchronizePlanarCaptureCacheState(world)) {
            return;
        }

        std::unordered_set<std::string> liveKeys;
        const RenderPlanarReflector* primaryReflector = nullptr;
        float bestDistanceSq = std::numeric_limits<float>::max();
        bool primaryValid = false;
        for (const auto& reflector : world.PlanarReflectors) {
            if (!reflector.Enabled) {
                continue;
            }
            liveKeys.insert(ResolvePlanarReflectorKey(reflector));
            const glm::vec3 d = reflector.Position - mainCamera.GetPosition();
            const float distSq = glm::dot(d, d);
            const auto surface = PlanarReflectionContract::BuildSurfaceFromReflector(reflector);
            const bool valid = PlanarReflectionContract::BuildMirroredCamera(mainCamera, surface).Valid;
            if (!primaryReflector || (valid && !primaryValid) || (valid == primaryValid && distSq < bestDistanceSq)) {
                primaryReflector = &reflector;
                primaryValid = valid;
                bestDistanceSq = distSq;
            }
        }
        std::erase_if(m_PlanarViewCache->Published, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->Statuses, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->ManualRequests, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->Invalidations, [&](const auto& item) { return !liveKeys.contains(item.first); });
        std::erase_if(m_PlanarViewCache->FailedRevisions, [&](const auto& item) { return !liveKeys.contains(item.first); });

        // M48 Wave 1: Synthesize an automatic planar reflector from the closest reflective water body
        // when no explicit PlanarReflector entity exists in the scene and planar capture is enabled.
        RenderPlanarReflector syntheticWaterReflector{};
        bool syntheticForWater = false;
        if (!primaryReflector && requestedSettings.EnablePlanarReflections &&
            viewTargets && viewTargets->IsValid() && viewTargets->GetDesc().EnablePlanarReflection &&
            !world.WaterBodies.empty()) {
            const RenderWaterBody* bestWater = nullptr;
            float bestDistSq = std::numeric_limits<float>::max();
            for (const auto& wb : world.WaterBodies) {
                if ((wb.Flags & RenderWaterFlags::Visible) == 0u ||
                    (wb.Flags & RenderWaterFlags::EnableReflections) == 0u) {
                    continue;
                }
                const glm::vec3 d = wb.Position - mainCamera.GetPosition();
                const float dSq = glm::dot(d, d);
                if (!bestWater || dSq < bestDistSq) {
                    bestWater = &wb;
                    bestDistSq = dSq;
                }
            }
            if (bestWater) {
                syntheticWaterReflector.EntityID = static_cast<uint32_t>(bestWater->EntityHandle);
                syntheticWaterReflector.StableUUID = bestWater->WaterId ? bestWater->WaterId : bestWater->EntityHandle;
                syntheticWaterReflector.Enabled = true;
                syntheticWaterReflector.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
                syntheticWaterReflector.Position = (bestWater->Kind == RenderWaterBodyKind::Lake)
                    ? bestWater->Position
                    : glm::vec3(mainCamera.GetPosition().x, bestWater->Position.y, mainCamera.GetPosition().z);
                syntheticWaterReflector.HalfExtents = glm::vec2(256.0f, 256.0f);
                syntheticWaterReflector.EdgeFadeDistance = 8.0f;
                syntheticWaterReflector.Intensity = 1.0f;
                syntheticWaterReflector.MaxRoughness = 0.65f;
                syntheticWaterReflector.ResolutionScale = requestedSettings.PlanarReflectionResolutionScale;
                syntheticWaterReflector.ClipToExtents = false;
                syntheticWaterReflector.CaptureSkybox = true;
                syntheticWaterReflector.CaptureShadows = false;
                syntheticWaterReflector.CaptureMode = PlanarReflectionCaptureMode::Automatic;
                primaryReflector = &syntheticWaterReflector;
                syntheticForWater = true;
            }
        }

        if (!primaryReflector || !requestedSettings.EnablePlanarReflections ||
            !viewTargets || !viewTargets->IsValid() || !viewTargets->GetDesc().EnablePlanarReflection) {
            return;
        }
        RHITexture* dstColor = viewTargets->GetPlanarColor();
        RHITexture* dstDepth = viewTargets->GetPlanarDepth();
        if (!dstColor || !dstColor->IsValid() || !dstDepth || !dstDepth->IsValid()) {
            return;
        }

        const uint64_t currentEpoch = m_Device->GetEpoch();
        const float componentScale = std::isfinite(primaryReflector->ResolutionScale)
            ? std::clamp(primaryReflector->ResolutionScale, 0.25f, 1.0f) : 0.5f;
        const float captureScale = std::min(viewTargets->GetDesc().PlanarResolutionScale, componentScale);
        const uint32_t targetW = RHIViewTargets::ComputePlanarTargetDimension(viewTargets->GetDesc().Width, captureScale);
        const uint32_t targetH = RHIViewTargets::ComputePlanarTargetDimension(viewTargets->GetDesc().Height, captureScale);
        const std::string key = ResolvePlanarReflectorKey(*primaryReflector);
        const PlanarReflectionContract::PlanarReflectionDomainStamps currentStamps =
            ComputePlanarCaptureDomainStamps(world, mainCamera, *primaryReflector, targetW, targetH, requestedSettings);

        const auto existingIt = m_PlanarViewCache->Published.find(key);
        const bool hasPrevious =
            (existingIt != m_PlanarViewCache->Published.end() &&
             existingIt->second.DeviceEpoch == currentEpoch &&
             existingIt->second.PublishedColorHandle == dstColor->GetHandle());

        const bool forcedInvalidation = m_PlanarViewCache->Invalidations.contains(key);
        const bool manualRequested = m_PlanarViewCache->ManualRequests.contains(key);
        PlanarReflectionContract::PlanarReflectionInvalidation invalidation;
        if (hasPrevious) {
            invalidation = PlanarReflectionContract::EvaluateInvalidation(
                existingIt->second.DomainStamps, currentStamps, manualRequested);
        } else {
            invalidation = PlanarReflectionContract::PlanarReflectionInvalidation{
                true, true, true, true, true, true, true, true, true, true, manualRequested};
        }
        const bool needsCapture = !hasPrevious || invalidation.AnyChange() || forcedInvalidation;

        auto& status = m_PlanarViewCache->Statuses[key];
        status.ReflectorKey = key;
        status.EntityID = primaryReflector->EntityID;
        status.StableUUID = primaryReflector->StableUUID;
        status.CaptureMode = primaryReflector->CaptureMode;
        status.HasCapture = hasPrevious;
        status.ActiveGenerationID = hasPrevious ? existingIt->second.GenerationID : 0;
        status.ActiveInputStamp = hasPrevious ? existingIt->second.DomainStamps.CombinedStamp : 0;
        status.TargetInputStamp = currentStamps.CombinedStamp;
        status.TargetWidth = targetW;
        status.TargetHeight = targetH;
        status.PendingInvalidation = needsCapture ? invalidation : PlanarReflectionContract::PlanarReflectionInvalidation{};
        if (hasPrevious) {
            status.ObliqueClippingApplied = existingIt->second.ObliqueClippingApplied;
            status.ReverseWindingApplied = existingIt->second.ReverseWindingApplied;
        }

        auto activateExistingResolve = [&] {
            if (hasPrevious) {
                m_PlanarViewCache->Resolve.ValidForResolve = true;
                m_PlanarViewCache->Resolve.WaterOnlyCapture = syntheticForWater;
                m_PlanarViewCache->Resolve.ReflectorKey = key;
                m_PlanarViewCache->Resolve.Reflector = *primaryReflector;
                m_PlanarViewCache->Resolve.ReflectedViewProj = existingIt->second.ReflectedViewProj;
                m_PlanarViewCache->Resolve.PublishedColorHandle = existingIt->second.PublishedColorHandle;
            }
        };

        if (primaryReflector->CaptureMode == PlanarReflectionCaptureMode::Manual && !manualRequested) {
            status.ManualRefreshRequired = needsCapture;
            status.Stale = hasPrevious && needsCapture;
            if (needsCapture) {
                if (!status.Failed) {
                    status.State = hasPrevious ? PlanarCaptureLifecycleState::Stale : PlanarCaptureLifecycleState::Idle;
                    status.LastDiagnostic = hasPrevious
                        ? (forcedInvalidation ? m_PlanarViewCache->Invalidations[key] : std::string("PLANAR_STALE: manual reflector awaiting capture"))
                        : std::string("PLANAR_MANUAL_IDLE: awaiting manual capture request");
                }
            } else {
                status.State = PlanarCaptureLifecycleState::Ready;
                status.Failed = false;
                status.PreservedPreviousGeneration = false;
                status.LastDiagnostic.clear();
                ++m_PlanarViewCache->Stats.CacheHits;
            }
            activateExistingResolve();
            return;
        }

        if (!needsCapture) {
            status.State = PlanarCaptureLifecycleState::Ready;
            status.Stale = false;
            status.Failed = false;
            status.ManualRefreshRequired = false;
            status.PreservedPreviousGeneration = false;
            status.LastDiagnostic.clear();
            ++m_PlanarViewCache->Stats.CacheHits;
            activateExistingResolve();
            return;
        }

        if (const auto failedIt = m_PlanarViewCache->FailedRevisions.find(key);
            failedIt != m_PlanarViewCache->FailedRevisions.end() &&
            failedIt->second == currentStamps.CombinedStamp &&
            !manualRequested) {
            status.State = PlanarCaptureLifecycleState::Failed;
            status.Failed = true;
            status.Stale = hasPrevious;
            status.PreservedPreviousGeneration = hasPrevious;
            activateExistingResolve();
            return;
        }

        auto failScheduled = [&](const std::string& diagnostic, bool retryable = true) {
            m_PlanarViewCache->ManualRequests.erase(key);
            if (retryable) m_PlanarViewCache->FailedRevisions.erase(key);
            else m_PlanarViewCache->FailedRevisions[key] = currentStamps.CombinedStamp;
            ++m_PlanarViewCache->Stats.FailedCaptures;
            status.State = PlanarCaptureLifecycleState::Failed;
            status.Failed = true;
            status.HasCapture = hasPrevious;
            status.Stale = hasPrevious;
            status.ManualRefreshRequired = (primaryReflector->CaptureMode == PlanarReflectionCaptureMode::Manual);
            status.PreservedPreviousGeneration = hasPrevious;
            status.LastDiagnostic = diagnostic;
            activateExistingResolve();
        };

        const PlanarReflectionContract::PlanarReflectionSurface surface =
            PlanarReflectionContract::BuildSurfaceFromReflector(*primaryReflector);
        PlanarReflectionContract::PlanarReflectionPolicy policy;
        policy.ResolutionScale = primaryReflector->ResolutionScale;
        policy.IncludeSkybox = primaryReflector->CaptureSkybox;
        policy.IncludeShadows = primaryReflector->CaptureShadows;
        policy.ExcludeEntityID = primaryReflector->EntityID;

        const PlanarReflectionContract::MirroredCameraResult mirrored =
            PlanarReflectionContract::BuildMirroredCamera(mainCamera, surface, policy);
        if (!surface.Valid || !mirrored.Valid) {
            failScheduled(mirrored.Diagnostic.empty() ? "PLANAR_CAMERA_INVALID" : mirrored.Diagnostic, false);
            return;
        }

        std::string scratchDiag;
        if (!AcquirePlanarScratchSlot(targetW, targetH, dstColor->GetFormat(), dstDepth->GetFormat(), &scratchDiag)) {
            failScheduled(scratchDiag);
            return;
        }
        auto& scratchSlot = m_PlanarScratchSlots[m_ActivePlanarScratchSlot];

        const PlanarReflectionCaptureResult capRes = CapturePlanarReflectionInternal(
            world,
            mainCamera,
            *primaryReflector,
            &scratchSlot.Color,
            &scratchSlot.Depth,
            requestedSettings,
            &policy,
            false);
        scratchSlot.LastCompletion = m_PlanarLastCompletion;
        if (!capRes.Success) {
            failScheduled(capRes.Diagnostic.empty() ? "PLANAR_CAPTURE_FAILED" : capRes.Diagnostic);
            return;
        }

        std::string copyDiag;
        if (!PublishPlanarScratchCopy(scratchSlot.Color, *dstColor, &copyDiag)) {
            failScheduled(copyDiag);
            return;
        }

        m_PlanarViewCache->ManualRequests.erase(key);
        m_PlanarViewCache->Invalidations.erase(key);
        m_PlanarViewCache->FailedRevisions.erase(key);

        PublishedPlanarEntry entry{};
        entry.ReflectorKey = key;
        entry.EntityID = primaryReflector->EntityID;
        entry.StableUUID = primaryReflector->StableUUID;
        entry.GenerationID = m_NextPlanarGenerationID++;
        entry.SceneInstanceID = world.SceneInstanceID;
        entry.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        entry.DeviceEpoch = currentEpoch;
        entry.PublishedColorHandle = dstColor->GetHandle();
        entry.TargetWidth = targetW;
        entry.TargetHeight = targetH;
        entry.DomainStamps = currentStamps;
        entry.Reflector = *primaryReflector;
        entry.MirroredCamera = mirrored.Camera;
        entry.ReflectedViewProj = mirrored.Camera.GetProjectionMatrixZO() * mirrored.Camera.GetViewMatrix();
        entry.ObliqueClippingApplied = capRes.ObliqueClippingApplied;
        entry.ReverseWindingApplied = capRes.ReverseWindingApplied;
        m_PlanarViewCache->Published[key] = entry;

        if (hasPrevious && invalidation.AnyChange()) {
            ++m_PlanarViewCache->Stats.InvalidatedCaptures;
        }
        ++m_PlanarViewCache->Stats.SuccessfulCaptures;
        m_PlanarViewCache->Stats.CurrentGenerationID = entry.GenerationID;

        status.State = PlanarCaptureLifecycleState::Ready;
        status.HasCapture = true;
        status.Stale = false;
        status.Failed = false;
        status.ManualRefreshRequired = false;
        status.PreservedPreviousGeneration = false;
        status.ObliqueClippingApplied = entry.ObliqueClippingApplied;
        status.ReverseWindingApplied = entry.ReverseWindingApplied;
        status.ActiveGenerationID = entry.GenerationID;
        status.ActiveInputStamp = currentStamps.CombinedStamp;
        status.PendingInvalidation = {};
        status.LastDiagnostic.clear();

        m_PlanarViewCache->Resolve.ValidForResolve = true;
        m_PlanarViewCache->Resolve.WaterOnlyCapture = syntheticForWater;
        m_PlanarViewCache->Resolve.ReflectorKey = key;
        m_PlanarViewCache->Resolve.Reflector = entry.Reflector;
        m_PlanarViewCache->Resolve.ReflectedViewProj = entry.ReflectedViewProj;
        m_PlanarViewCache->Resolve.PublishedColorHandle = entry.PublishedColorHandle;
    }

} // namespace Kite::Passes
