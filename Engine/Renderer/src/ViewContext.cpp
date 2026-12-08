#include <Kite/ViewContext.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderGraph.hpp>

namespace Kite {

    uint64_t HashViewFeaturePolicy(const SceneRenderSettings& settings) {
        uint64_t hash = 1469598103934665603ull;
        const auto mix = [&hash](const auto& value) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
            for (size_t i = 0; i < sizeof(value); ++i) {
                hash ^= bytes[i];
                hash *= 1099511628211ull;
            }
        };
        mix(settings.EnableShadows);
        mix(settings.LocalShadowResolution);
        mix(settings.LocalShadowDistance);
        mix(settings.ShadowCascadeCount);
        mix(settings.MaxShadowedSpotLights);
        mix(settings.MaxShadowedPointLights);
        mix(settings.EnableSkybox);
        mix(settings.EnableStudioLightLobes);
        mix(settings.EnableParticles);
        mix(settings.EnableToneMapping);
        mix(settings.EnableFXAA);
        mix(settings.EnableGTAO);
        mix(settings.GTAOSliceCount);
        mix(settings.GTAOStepCount);
        mix(settings.GTAORadiusPixels);
        mix(settings.GTAOStrength);
        mix(settings.GTAOWorldRadius);
        mix(settings.GTAOFalloffStart);
        mix(settings.GTAOPower);
        mix(settings.GTAOMultiBounce);
        mix(settings.EnableContactShadows);
        mix(settings.ContactShadowSteps);
        mix(settings.EnableSSR);
        mix(settings.SSRMaxSteps);
        mix(settings.EnablePlanarReflections);
        mix(settings.PlanarReflectionResolutionScale);
        mix(settings.PlanarReflectionStrength);
        mix(settings.PlanarReflectionMaxRoughness);
        mix(settings.HiZVisualizationLevel);
        mix(settings.EnableVolumetricFog);
        mix(settings.FogQuality);
        mix(settings.FogNearDistance);
        mix(settings.FogMaxDistance);
        mix(settings.FogTemporalWeight);
        mix(settings.FogDensity);
        mix(settings.FogHeightFalloff);
        mix(settings.FogScattering);
        mix(settings.FogColor.x);
        mix(settings.FogColor.y);
        mix(settings.FogColor.z);
        mix(settings.EnableDDGI);
        mix(settings.DDGIMaxCascades);
        mix(settings.DDGIMaxProbesPerFrame);
        mix(settings.EnableSubsurfaceScattering);
        mix(settings.EnableBloom);
        mix(settings.EnableAutoExposure);
        mix(settings.EnableTAA);
        mix(settings.MSAASamples);
        mix(settings.Wireframe);
        mix(settings.ShowPhysicsDebug);
        mix(settings.ToneMappingMode);
        mix(settings.Gamma);
        mix(settings.Exposure);
        mix(settings.TAAJitterSpread);
        mix(settings.TAAFeedbackMin);
        mix(settings.TAAFeedbackMax);
        mix(settings.WhitePoint);
        mix(settings.AgXPunchy);
        mix(settings.UseExactSRGBOETF);
        mix(settings.ColorContrast);
        mix(settings.ColorSaturation);
        mix(settings.VignetteIntensity);
        mix(settings.WhiteBalanceTemperature);
        mix(settings.WhiteBalanceTint);
        mix(settings.ColorLift.x);
        mix(settings.ColorLift.y);
        mix(settings.ColorLift.z);
        mix(settings.ColorGamma.x);
        mix(settings.ColorGamma.y);
        mix(settings.ColorGamma.z);
        mix(settings.ColorGain.x);
        mix(settings.ColorGain.y);
        mix(settings.ColorGain.z);
        mix(settings.ColorLUTIntensity);
        for (unsigned char c : settings.ColorLUTPath) {
            mix(c);
        }
        mix(settings.UsePhysicalCameraExposure);
        mix(settings.CameraAperture);
        mix(settings.CameraShutterSpeed);
        mix(settings.CameraISO);
        mix(settings.ExposureCompensationEV);
        mix(settings.AutoExposureMinEV100);
        mix(settings.AutoExposureMaxEV100);
        mix(settings.EnableDepthOfField);
        mix(settings.DOFFocusDistance);
        mix(settings.DOFFocalLengthMm);
        mix(settings.DOFAperture);
        mix(settings.DOFSensorHeightMm);
        mix(settings.DOFMaxBlurRadiusPx);
        mix(settings.DOFSampleCount);
        mix(settings.EnableMotionBlur);
        mix(settings.MotionBlurIntensity);
        mix(settings.MotionBlurMaxVelocityPx);
        mix(settings.MotionBlurSampleCount);
        mix(settings.BloomThreshold);
        mix(settings.BloomIntensity);
        mix(settings.BloomKnee);
        mix(settings.BloomRadius);
        mix(settings.BloomTint.x);
        mix(settings.BloomTint.y);
        mix(settings.BloomTint.z);
        mix(settings.AutoExposureMin);
        mix(settings.AutoExposureMax);
        mix(settings.AutoExposureKeyValue);
        mix(settings.AutoExposureSpeed);
        mix(settings.EnableAsyncCompute);
        const int32_t quantizedScale = static_cast<int32_t>(std::lround(
            std::clamp(std::isfinite(settings.RenderScale) ? settings.RenderScale : 1.0f,
                       RHI::RHIViewTargets::MinRenderScale, RHI::RHIViewTargets::MaxRenderScale) * 1000.0f));
        mix(quantizedScale);
        return hash;
    }

    ViewContext::~ViewContext() { Shutdown(); }

    bool ViewContext::Init(uint32_t uniformBytes, uint32_t uploadBytes, uint32_t framesInFlight) {
        if (m_Initialized) return true;
        if (!m_Frame.Init(uniformBytes, uploadBytes, std::max(1u, framesInFlight))) return false;
        m_Initialized = true;
        m_FrameActive = false;
        m_FrameIndex = 0;
        m_DeviceEpoch = 0;
        m_LastSubmittedFrameCompletion = {};
        m_TargetGeneration = 0;
        m_TargetIdentity.reset();
        m_HasInput = false;
        m_ResetReasons = ViewResetReason::Initial;
        m_Temporal.Reset();
        m_FroxelHistories.clear();
        m_DDGIHistories.clear();
        m_ExposureHistories.clear();
        m_TemporalObjectCaches.clear();
        m_LODHistories.clear();
        m_WorkingLODStates.clear();
        m_LastLODSelections.clear();
        m_LastLODStats = {};
        m_PendingLODResetReasons = LODResetReason::Initial;
        m_ActiveLODFrameResetReasons = LODResetReason::None;
        m_ActiveLODFrameIndex = 0;
        m_CurrentLODTemporalPhase = 0.0f;
        m_LODFrameBegun = false;
        m_PostProcess.Reset();
        m_Diagnostics.BeginFrame(0);
        return true;
    }

    void ViewContext::Shutdown() {
        if (m_FrameActive) m_Frame.Abandon();
        m_PassUniforms.clear();
        m_Frame = RHI::RHIFrameContext{};
        m_FrameActive = false;
        m_Initialized = false;
        m_FrameIndex = 0;
        m_DeviceEpoch = 0;
        m_LastSubmittedFrameCompletion = {};
        m_TargetGeneration = 0;
        m_TargetIdentity.reset();
        m_HasInput = false;
        m_ResetReasons = ViewResetReason::None;
        m_Input = ViewContextInput{};
        m_Temporal.Reset();
        m_FroxelHistories.clear();
        m_DDGIHistories.clear();
        m_ExposureHistories.clear();
        m_TemporalObjectCaches.clear();
        m_LODHistories.clear();
        m_WorkingLODStates.clear();
        m_LastLODSelections.clear();
        m_LastLODStats = {};
        m_PendingLODResetReasons = LODResetReason::None;
        m_ActiveLODFrameResetReasons = LODResetReason::None;
        m_ActiveLODFrameIndex = 0;
        m_CurrentLODTemporalPhase = 0.0f;
        m_LODFrameBegun = false;
        m_PostProcess.Reset();
        m_Diagnostics.BeginFrame(0);
    }

    ViewResetReason ViewContext::Observe(const ViewContextInput& input, uint64_t deviceEpoch) {
        const uint64_t targetGeneration=input.Targets ? input.Targets->GetGeneration() : 0;
        ViewContextInput normalized = input;
        if (normalized.OutputWidth == 0u) normalized.OutputWidth = normalized.Width;
        if (normalized.OutputHeight == 0u) normalized.OutputHeight = normalized.Height;
        ViewResetReason reasons = m_HasInput ? ViewResetReason::None : ViewResetReason::Initial;
        if (m_HasInput) {
            if (normalized.Width != m_Input.Width || normalized.Height != m_Input.Height ||
                normalized.OutputWidth != m_Input.OutputWidth || normalized.OutputHeight != m_Input.OutputHeight ||
                std::abs(normalized.RenderScale - m_Input.RenderScale) > 1e-4f) {
                reasons |= ViewResetReason::Resize;
            }
            if (normalized.Kind != m_Input.Kind || normalized.ViewInstanceKey != m_Input.ViewInstanceKey) reasons |= ViewResetReason::ViewSwitch;
            if (normalized.SceneRevision != m_Input.SceneRevision || normalized.SceneInstanceID != m_Input.SceneInstanceID)
                reasons |= ViewResetReason::SceneRevision;
            if (normalized.MaterialGeneration != m_Input.MaterialGeneration) reasons |= ViewResetReason::MaterialGeneration;
            if (normalized.FeatureGeneration != m_Input.FeatureGeneration) reasons |= ViewResetReason::FeaturePolicy;
            const auto priorTargets = m_TargetIdentity.lock();
            if (priorTargets.get() != normalized.Targets.get() || targetGeneration != m_TargetGeneration) reasons |= ViewResetReason::TargetGeneration;
        }
        if (normalized.CameraCut) reasons |= ViewResetReason::CameraCut;
        if (m_HasInput && deviceEpoch != m_DeviceEpoch) reasons |= ViewResetReason::DeviceEpoch;

        LODResetReason lodResets = LODResetReason::None;
        if (Any(reasons & ViewResetReason::Initial)) lodResets |= LODResetReason::Initial;
        if (Any(reasons & ViewResetReason::Resize)) lodResets |= LODResetReason::ViewportResize;
        if (Any(reasons & ViewResetReason::ViewSwitch)) lodResets |= LODResetReason::ViewSwitch;
        if (Any(reasons & ViewResetReason::CameraCut)) lodResets |= LODResetReason::CameraCut;
        if (Any(reasons & ViewResetReason::TargetGeneration)) lodResets |= LODResetReason::TargetGeneration;
        if (Any(reasons & ViewResetReason::DeviceEpoch)) lodResets |= LODResetReason::DeviceEpoch;
        if (m_HasInput && normalized.SceneInstanceID != m_Input.SceneInstanceID) lodResets |= LODResetReason::ViewSwitch;
        m_PendingLODResetReasons = lodResets;
        m_LODFrameBegun = false;

        m_Input = normalized;
        m_TargetIdentity = normalized.Targets;
        m_TargetGeneration = targetGeneration;
        m_DeviceEpoch = deviceEpoch;
        m_HasInput = true;
        m_ResetReasons = reasons;
        if (Any(reasons & ViewResetReason::DeviceEpoch)) {
            m_FroxelHistories.clear();
            m_DDGIHistories.clear();
            m_ExposureHistories.clear();
            m_TemporalObjectCaches.clear();
            m_LODHistories.clear();
        }
        std::erase_if(m_FroxelHistories, [](const auto& entry) { return entry.first.expired(); });
        std::erase_if(m_DDGIHistories, [](const auto& entry) { return entry.first.expired(); });
        std::erase_if(m_ExposureHistories, [](const auto& entry) { return entry.first.expired(); });
        std::erase_if(m_TemporalObjectCaches, [](const auto& entry) { return entry.first.expired(); });
        std::erase_if(m_LODHistories, [](const auto& entry) { return entry.first.expired(); });
        if (input.CameraCut || !GetFroxelHistory().Valid) m_FroxelHistories.erase(m_TargetIdentity);
        if (input.CameraCut || !GetDDGIHistory().Valid) m_DDGIHistories.erase(m_TargetIdentity);
        if (input.CameraCut || !GetExposureHistory().Valid) m_ExposureHistories.erase(m_TargetIdentity);
        if (Any(reasons & (ViewResetReason::Initial | ViewResetReason::Resize | ViewResetReason::ViewSwitch |
                           ViewResetReason::CameraCut | ViewResetReason::SceneRevision | ViewResetReason::MaterialGeneration |
                           ViewResetReason::FeaturePolicy | ViewResetReason::TargetGeneration | ViewResetReason::DeviceEpoch))) {
            m_FrameIndex = 0;
            m_Temporal.Reset(static_cast<uint32_t>(reasons));
            m_TemporalObjectCaches.erase(m_TargetIdentity);
            m_PostProcess.Reset();
        }
        return reasons;
    }

    bool ViewContext::ObserveTargets(std::shared_ptr<RHI::RHIViewTargets> targets) {
        const uint64_t generation=targets ? targets->GetGeneration() : 0;
        const auto priorTargets = m_TargetIdentity.lock();
        const bool changed=priorTargets.get() != targets.get() || generation != m_TargetGeneration;
        m_Input.Targets=std::move(targets);
        m_TargetIdentity = m_Input.Targets;
        m_TargetGeneration=generation;
        if (changed) RequestReset(ViewResetReason::TargetGeneration);
        m_Diagnostics.SetTargetGeneration(generation);
        m_Diagnostics.SetFrameIndex(m_FrameIndex);
        return changed;
    }

    FroxelHistoryFrame ViewContext::GetFroxelHistory() const {
        const auto it = m_FroxelHistories.find(m_TargetIdentity);
        if (it == m_FroxelHistories.end()) return {};
        const auto& entry = it->second;
        if (entry.TargetGeneration != m_TargetGeneration || entry.SceneRevision != m_Input.SceneRevision ||
            entry.SceneInstanceID != m_Input.SceneInstanceID || entry.FeatureGeneration != m_Input.FeatureGeneration ||
            entry.Width != m_Input.Width || entry.Height != m_Input.Height || entry.Kind != m_Input.Kind)
            return {};
        return entry.Frame;
    }

    void ViewContext::CommitFroxelHistory(const FroxelHistoryFrame& frame) {
        if (!frame.Valid || m_TargetIdentity.expired()) {
            m_FroxelHistories.erase(m_TargetIdentity);
            return;
        }
        m_FroxelHistories.insert_or_assign(m_TargetIdentity, FroxelHistoryEntry{
            frame, m_TargetGeneration, m_Input.SceneRevision, m_Input.SceneInstanceID,
            m_Input.FeatureGeneration, m_Input.MaterialGeneration, m_Input.Width, m_Input.Height, m_Input.Kind});
    }

    DDGIHistoryFrame ViewContext::GetDDGIHistory() const {
        if (m_Input.CameraCut) return {};
        const auto it = m_DDGIHistories.find(m_TargetIdentity);
        if (it == m_DDGIHistories.end()) return {};
        const auto& entry = it->second;
        if (entry.TargetGeneration != m_TargetGeneration || entry.SceneRevision != m_Input.SceneRevision ||
            entry.SceneInstanceID != m_Input.SceneInstanceID || entry.FeatureGeneration != m_Input.FeatureGeneration ||
            entry.MaterialGeneration != m_Input.MaterialGeneration || entry.Kind != m_Input.Kind)
            return {};
        return entry.Frame;
    }

    void ViewContext::CommitDDGIHistory(const DDGIHistoryFrame& frame) {
        if (!frame.Valid || m_TargetIdentity.expired()) {
            m_DDGIHistories.erase(m_TargetIdentity);
            return;
        }
        m_DDGIHistories.insert_or_assign(m_TargetIdentity, DDGIHistoryEntry{
            frame, m_TargetGeneration, m_Input.SceneRevision, m_Input.SceneInstanceID,
            m_Input.FeatureGeneration, m_Input.MaterialGeneration, m_Input.Kind});
    }

    void ViewContext::InvalidateDDGIHistory() {
        m_DDGIHistories.erase(m_TargetIdentity);
    }

    ExposureHistoryFrame ViewContext::GetExposureHistory() const {
        if (m_Input.CameraCut) return {};
        const auto it = m_ExposureHistories.find(m_TargetIdentity);
        if (it == m_ExposureHistories.end()) return {};
        const auto& entry = it->second;
        if (entry.TargetGeneration != m_TargetGeneration ||
            entry.SceneInstanceID != m_Input.SceneInstanceID ||
            entry.Kind != m_Input.Kind) {
            return {};
        }
        return entry.Frame;
    }

    void ViewContext::CommitExposureHistory(const ExposureHistoryFrame& frame) {
        if (!frame.Valid || m_TargetIdentity.expired()) {
            m_ExposureHistories.erase(m_TargetIdentity);
            return;
        }
        m_ExposureHistories.insert_or_assign(m_TargetIdentity, ExposureHistoryEntry{
            frame, m_TargetGeneration, m_Input.SceneInstanceID, m_Input.Kind});
    }

    void ViewContext::InvalidateExposureHistory() {
        m_ExposureHistories.erase(m_TargetIdentity);
    }

    VFXDepthHistoryFrame ViewContext::GetVFXDepthHistory() const {
        if (m_Input.CameraCut) return {};
        const auto it = m_VFXDepthHistories.find(m_TargetIdentity);
        if (it == m_VFXDepthHistories.end()) return {};
        const auto& entry = it->second;
        if (entry.TargetGeneration != m_TargetGeneration ||
            entry.SceneInstanceID != m_Input.SceneInstanceID ||
            entry.FeatureGeneration != m_Input.FeatureGeneration ||
            entry.DeviceEpoch != m_DeviceEpoch ||
            entry.Kind != m_Input.Kind ||
            entry.Frame.Width != m_Input.Width ||
            entry.Frame.Height != m_Input.Height) {
            return {};
        }
        return entry.Frame;
    }

    void ViewContext::CommitVFXDepthHistory(const VFXDepthHistoryFrame& frame) {
        if (!frame.Valid || m_TargetIdentity.expired()) {
            m_VFXDepthHistories.erase(m_TargetIdentity);
            return;
        }
        m_VFXDepthHistories.insert_or_assign(m_TargetIdentity, VFXDepthHistoryEntry{
            frame, m_TargetGeneration, m_Input.SceneInstanceID, m_Input.FeatureGeneration, m_DeviceEpoch, m_Input.Kind});
    }

    void ViewContext::InvalidateVFXDepthHistory() {
        m_VFXDepthHistories.erase(m_TargetIdentity);
    }

    const ViewContext::TemporalObjectCacheEntry* ViewContext::FindValidTemporalObjectCacheEntry() const {
        if (!m_Temporal.IsHistoryValid() || m_Input.CameraCut) return nullptr;
        const auto it = m_TemporalObjectCaches.find(m_TargetIdentity);
        if (it == m_TemporalObjectCaches.end()) return nullptr;
        const auto& entry = it->second;
        if (!entry.Valid || entry.TargetGeneration != m_TargetGeneration ||
            entry.SceneRevision != m_Input.SceneRevision ||
            entry.SceneInstanceID != m_Input.SceneInstanceID || entry.Kind != m_Input.Kind) {
            return nullptr;
        }
        return &entry;
    }

    std::optional<glm::mat4> ViewContext::FindPreviousObjectTransform(uint32_t entityID, UUID stableUUID) const {
        const auto* entry = FindValidTemporalObjectCacheEntry();
        if (!entry) return std::nullopt;
        const TemporalObjectKey key = MakeTemporalObjectKey(entityID, stableUUID);
        const auto objIt = entry->PrevWorldTransforms.find(key);
        if (objIt == entry->PrevWorldTransforms.end()) return std::nullopt;
        return LWCContract::RebaseModelForOriginShift(objIt->second, entry->ViewOriginD, m_Input.ViewOriginD);
    }

    std::optional<glm::dvec3> ViewContext::GetPreviousTemporalObjectViewOriginD() const {
        const auto* entry = FindValidTemporalObjectCacheEntry();
        if (!entry) return std::nullopt;
        return entry->ViewOriginD;
    }

    const TemporalSkinHistory* ViewContext::FindPreviousSkinState(uint32_t entityID,
                                                                  UUID stableUUID,
                                                                  uint32_t instanceGeneration,
                                                                  uint64_t continuityEpoch,
                                                                  size_t jointCount,
                                                                  bool allowPrefixSlice) const {
        if (jointCount == 0) return nullptr;
        const auto* entry = FindValidTemporalObjectCacheEntry();
        if (!entry) return nullptr;
        const TemporalObjectKey key = MakeTemporalObjectKey(entityID, stableUUID);
        const auto skinIt = entry->PrevSkinStates.find(key);
        if (skinIt == entry->PrevSkinStates.end()) return nullptr;
        const auto& state = skinIt->second;
        const bool jointCountMatches = allowPrefixSlice
            ? (state.Palette.size() >= jointCount)
            : (state.Palette.size() == jointCount);
        if (state.InstanceGeneration != instanceGeneration ||
            state.ContinuityEpoch != continuityEpoch ||
            !jointCountMatches) {
            return nullptr;
        }
        return &state;
    }

    void ViewContext::CommitTemporalObjectTransforms(const std::vector<std::pair<TemporalObjectKey, glm::mat4>>& transforms,
                                                     bool valid,
                                                     std::vector<std::pair<TemporalObjectKey, TemporalSkinHistory>> skinStates) {
        std::erase_if(m_TemporalObjectCaches, [](const auto& kv) { return kv.first.expired(); });
        if (!valid || m_TargetIdentity.expired()) {
            m_TemporalObjectCaches.erase(m_TargetIdentity);
            return;
        }
        TemporalObjectCacheEntry entry;
        entry.TargetGeneration = m_TargetGeneration;
        entry.SceneRevision = m_Input.SceneRevision;
        entry.SceneInstanceID = m_Input.SceneInstanceID;
        entry.Kind = m_Input.Kind;
        entry.ViewOriginD = m_Input.ViewOriginD;
        entry.Valid = true;
        entry.PrevWorldTransforms.reserve(transforms.size());
        for (const auto& [key, worldTransform] : transforms) {
            entry.PrevWorldTransforms[key] = worldTransform;
        }
        entry.PrevSkinStates.reserve(skinStates.size());
        for (auto& [key, skinState] : skinStates) {
            entry.PrevSkinStates.insert_or_assign(key, std::move(skinState));
        }
        m_TemporalObjectCaches.insert_or_assign(m_TargetIdentity, std::move(entry));
    }

    void ViewContext::InvalidateTemporalObjectTransforms() {
        m_TemporalObjectCaches.erase(m_TargetIdentity);
    }

    size_t ViewContext::GetCachedTemporalObjectCount() const {
        const auto it = m_TemporalObjectCaches.find(m_TargetIdentity);
        return (it != m_TemporalObjectCaches.end() && it->second.Valid) ? it->second.PrevWorldTransforms.size() : 0u;
    }

    void ViewContext::BeginLODSelectionFrame(const LODSelectionPolicy& policy, bool useTemporalPhase) {
        if (m_LODFrameBegun) {
            return;
        }
        m_LODFrameBegun = true;
        m_ActiveLODPolicy = policy;
        m_WorkingLODStates.clear();
        m_LastLODSelections.clear();
        m_LastLODStats = {};

        LODResetReason frameResets = m_PendingLODResetReasons;
        const uint64_t policyHash = policy.ComputePolicyHash();
        const auto it = m_LODHistories.find(m_TargetIdentity);
        if (it == m_LODHistories.end() || !it->second.Valid) {
            frameResets |= LODResetReason::Initial;
            m_ActiveLODFrameIndex = 0u;
        } else {
            const auto& entry = it->second;
            if (entry.TargetGeneration != m_TargetGeneration ||
                entry.SceneInstanceID != m_Input.SceneInstanceID ||
                entry.Kind != m_Input.Kind ||
                entry.ViewInstanceKey != m_Input.ViewInstanceKey) {
                frameResets |= LODResetReason::ViewSwitch;
                m_ActiveLODFrameIndex = 0u;
            } else {
                m_WorkingLODStates = entry.Objects;
                m_ActiveLODFrameIndex = entry.LODFrameIndex;
                if (entry.Width != m_Input.Width || entry.Height != m_Input.Height) {
                    frameResets |= LODResetReason::ViewportResize;
                }
                if (entry.PolicyHash != policyHash) {
                    frameResets |= LODResetReason::PolicyChanged;
                }
            }
        }
        if (m_Input.CameraCut) {
            frameResets |= LODResetReason::CameraCut;
        }
        m_ActiveLODFrameResetReasons = frameResets;
        m_CurrentLODTemporalPhase = useTemporalPhase ? static_cast<float>(m_ActiveLODFrameIndex & 15u) : 0.0f;
    }

    LODSelectionResult ViewContext::EvaluateObjectLOD(
        uint32_t entityID,
        UUID stableUUID,
        const glm::vec3& localMin,
        const glm::vec3& localMax,
        const glm::mat4& worldTransform,
        std::span<const LODLevelMetrics> levels,
        uint64_t geometryGeneration,
        const PerspectiveCamera& camera,
        const glm::mat4& projMatrixZO,
        uint32_t viewportWidth,
        uint32_t viewportHeight,
        float deltaTime) {
        const TemporalObjectKey key = MakeTemporalObjectKey(entityID, stableUUID);
        if (const auto existing = m_LastLODSelections.find(key); existing != m_LastLODSelections.end()) {
            return existing->second;
        }

        const uint32_t seed = static_cast<uint32_t>(TemporalObjectKeyHash{}(key) & 0xFFu);
        const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(localMin, localMax, worldTransform);
        LODObjectHistoryState& state = m_WorkingLODStates[key];
        LODSelectionResult result{};
        if (m_Input.Settings.FreezeNaniteLODCut && state.Valid &&
            state.GeometryGeneration == geometryGeneration && !levels.empty()) {
            const uint32_t frozenLOD = std::min<uint32_t>(
                state.ActiveLOD, static_cast<uint32_t>(levels.size() - 1u));
            state.ActiveLOD = frozenLOD;
            state.TransitionFromLOD = frozenLOD;
            state.TransitionProgress = 1.0f;
            result.PrimaryLOD = frozenLOD;
            result.OutgoingLOD = frozenLOD;
            result.TransitionProgress = 1.0f;
            result.TransitionSeed = state.Seed != 0u ? state.Seed : seed;
            result.IsTransitioning = false;
        } else {
            result = StepObjectLODSelection(
                seed,
                sphere,
                levels,
                geometryGeneration,
                camera.GetViewMatrix(),
                projMatrixZO,
                camera.GetNearClip(),
                viewportWidth,
                viewportHeight,
                deltaTime,
                m_ActiveLODPolicy,
                m_ActiveLODFrameResetReasons,
                state);
        }

        m_LastLODSelections.insert_or_assign(key, result);
        ++m_LastLODStats.EvaluatedObjects;
        if (result.IsTransitioning) ++m_LastLODStats.TransitioningObjects;
        if (result.NearPlaneIntersected) ++m_LastLODStats.NearPlaneForcedObjects;
        if (Any(result.ResetReasons)) ++m_LastLODStats.ResetObjects;
        if (result.PrimaryLOD < kMaxDiscreteLODLevels) {
            ++m_LastLODStats.PerLODCounts[result.PrimaryLOD];
        }
        return result;
    }

    void ViewContext::CommitLODSelectionHistory() {
        std::erase_if(m_LODHistories, [](const auto& kv) { return kv.first.expired(); });
        if (m_TargetIdentity.expired()) {
            m_LODHistories.erase(m_TargetIdentity);
            m_PendingLODResetReasons = LODResetReason::None;
            m_LODFrameBegun = false;
            return;
        }
        LODHistoryEntry entry;
        entry.TargetGeneration = m_TargetGeneration;
        entry.SceneInstanceID = m_Input.SceneInstanceID;
        entry.ViewInstanceKey = m_Input.ViewInstanceKey;
        entry.PolicyHash = m_ActiveLODPolicy.ComputePolicyHash();
        entry.Width = m_Input.Width;
        entry.Height = m_Input.Height;
        entry.LODFrameIndex = m_ActiveLODFrameIndex + 1u;
        entry.Kind = m_Input.Kind;
        entry.Objects.reserve(m_LastLODSelections.size());
        for (const auto& [key, sel] : m_LastLODSelections) {
            (void)sel;
            if (const auto stateIt = m_WorkingLODStates.find(key); stateIt != m_WorkingLODStates.end()) {
                entry.Objects.emplace(key, stateIt->second);
            }
        }
        entry.Valid = true;
        m_LODHistories.insert_or_assign(m_TargetIdentity, std::move(entry));
        m_PendingLODResetReasons = LODResetReason::None;
        m_ActiveLODFrameResetReasons = LODResetReason::None;
        m_LODFrameBegun = false;
    }

    void ViewContext::InvalidateLODSelectionHistory() {
        m_LODHistories.erase(m_TargetIdentity);
        m_WorkingLODStates.clear();
        m_LastLODSelections.clear();
        m_LastLODStats = {};
        m_PendingLODResetReasons = LODResetReason::Initial;
        m_ActiveLODFrameResetReasons = LODResetReason::Initial;
        m_LODFrameBegun = false;
    }

    std::optional<LODSelectionResult> ViewContext::FindLastLODSelection(uint32_t entityID, UUID stableUUID) const {
        const TemporalObjectKey key = MakeTemporalObjectKey(entityID, stableUUID);
        const auto it = m_LastLODSelections.find(key);
        if (it == m_LastLODSelections.end()) return std::nullopt;
        return it->second;
    }

    LODPickSnapshot ViewContext::CaptureLODPickSnapshot() const {
        LODPickSnapshot snapshot;
        snapshot.Objects = m_LastLODSelections;
        snapshot.TemporalPhase = m_CurrentLODTemporalPhase;
        snapshot.TemporalDitherEnabled = m_ActiveLODPolicy.EnableTemporalDither;
        return snapshot;
    }

    bool ViewContext::ObserveMaterialGeneration(uint64_t generation) {
        const auto history = m_FroxelHistories.find(m_TargetIdentity);
        if (history != m_FroxelHistories.end() && history->second.MaterialGeneration != generation)
            m_FroxelHistories.erase(history);
        const auto ddgiHistory = m_DDGIHistories.find(m_TargetIdentity);
        if (ddgiHistory != m_DDGIHistories.end() && ddgiHistory->second.MaterialGeneration != generation)
            m_DDGIHistories.erase(ddgiHistory);
        m_Diagnostics.SetMaterialGeneration(generation);
        if (m_Input.MaterialGeneration == generation) return false;
        m_Input.MaterialGeneration = generation;
        m_ResetReasons |= ViewResetReason::MaterialGeneration;
        m_FrameIndex = 0;
        m_Temporal.InvalidateContents();
        m_TemporalObjectCaches.erase(m_TargetIdentity);
        m_Diagnostics.SetFrameIndex(m_FrameIndex);
        // Keep the frame's selected output/AA policy while restarting adaptation.
        const bool configured = m_PostProcess.IsConfigured();
        const bool hdr = m_PostProcess.GetPolicy().Output == PostProcessOutput::HDR;
        m_PostProcess.Reset();
        if (configured) m_PostProcess.BeginFrame(m_Input.Settings, hdr);
        return true;
    }

    void ViewContext::RequestReset(ViewResetReason reason) {
        m_ResetReasons |= reason;
        if (Any(reason & ViewResetReason::DeviceEpoch)) {
            m_LastSubmittedFrameCompletion = {};
            m_FroxelHistories.clear();
            m_DDGIHistories.clear();
            m_ExposureHistories.clear();
            m_TemporalObjectCaches.clear();
            m_LODHistories.clear();
        }
        if (Any(reason & (ViewResetReason::Initial | ViewResetReason::Resize | ViewResetReason::ViewSwitch |
                          ViewResetReason::CameraCut | ViewResetReason::TargetGeneration | ViewResetReason::DeviceEpoch))) {
            if (Any(reason & ViewResetReason::Initial)) m_PendingLODResetReasons |= LODResetReason::Initial;
            if (Any(reason & ViewResetReason::Resize)) m_PendingLODResetReasons |= LODResetReason::ViewportResize;
            if (Any(reason & ViewResetReason::ViewSwitch)) m_PendingLODResetReasons |= LODResetReason::ViewSwitch;
            if (Any(reason & ViewResetReason::CameraCut)) m_PendingLODResetReasons |= LODResetReason::CameraCut;
            if (Any(reason & ViewResetReason::TargetGeneration)) m_PendingLODResetReasons |= LODResetReason::TargetGeneration;
            if (Any(reason & ViewResetReason::DeviceEpoch)) m_PendingLODResetReasons |= LODResetReason::DeviceEpoch;
        }
        if (Any(reason & (ViewResetReason::Initial | ViewResetReason::Resize | ViewResetReason::ViewSwitch |
                          ViewResetReason::CameraCut | ViewResetReason::SceneRevision | ViewResetReason::MaterialGeneration |
                          ViewResetReason::FeaturePolicy | ViewResetReason::TargetGeneration | ViewResetReason::DeviceEpoch))) {
            m_FrameIndex = 0;
            if (Any(reason & ViewResetReason::DeviceEpoch)) {
                m_FroxelHistories.clear();
                m_DDGIHistories.clear();
                m_ExposureHistories.clear();
                m_TemporalObjectCaches.clear();
            } else {
                m_TemporalObjectCaches.erase(m_TargetIdentity);
                m_FroxelHistories.erase(m_TargetIdentity);
                if (Any(reason & (ViewResetReason::Initial | ViewResetReason::ViewSwitch |
                                  ViewResetReason::SceneRevision | ViewResetReason::MaterialGeneration |
                                  ViewResetReason::FeaturePolicy | ViewResetReason::TargetGeneration))) {
                    m_DDGIHistories.erase(m_TargetIdentity);
                }
                if (Any(reason & (ViewResetReason::Initial | ViewResetReason::ViewSwitch | ViewResetReason::CameraCut))) {
                    m_ExposureHistories.erase(m_TargetIdentity);
                }
            }
            m_Temporal.Reset(static_cast<uint32_t>(reason));
            m_PostProcess.Reset();
        }
    }

    ViewResetReason ViewContext::ConsumeResetReasons() {
        const auto result = m_ResetReasons;
        m_ResetReasons = ViewResetReason::None;
        return result;
    }

    bool ViewContext::BeginFrame(uint32_t timeoutMilliseconds) {
        if (!m_Initialized || m_FrameActive || !m_Frame.Begin(timeoutMilliseconds)) return false;
        m_FrameActive = true;
        m_CurrentBatchPasses.clear();
        m_PassSubmittedTokens.clear();
        for (size_t i = 0; i < 3; ++i) {
            for (size_t j = 0; j < 3; ++j) {
                m_WaitedFenceValues[i][j] = 0ull;
            }
        }
        const auto targets = m_Input.Targets;
        m_Diagnostics.BeginFrame(m_FrameIndex, targets ? targets->GetGeneration() : 0);
        return true;
    }

    RHI::RHICommandBuffer* ViewContext::EnsureQueueForGraphPass(RenderGraph& graph, std::string_view passName) {
        if (!m_FrameActive) return nullptr;
        const int32_t signedIdx = graph.FindPassIndex(passName);
        if (signedIdx < 0) return m_Frame.GetCommands();
        const uint32_t passIdx = static_cast<uint32_t>(signedIdx);
        return EnsureQueueForGraphPassRange(graph, passIdx, passIdx + 1u);
    }

    RHI::RHICommandBuffer* ViewContext::EnsureQueueForGraphPassRange(RenderGraph& graph, uint32_t startPassIndex, uint32_t endPassIndex) {
        if (!m_FrameActive) return nullptr;
        auto& device = RHI::RHIDevice::Get();
        const uint32_t passCount = graph.GetPassCount();
        const uint32_t clampedEnd = std::min(endPassIndex, passCount);
        auto mapQueue = [&](RenderGraph::PassQueue pq) -> RHI::RHIQueueType {
            if (pq == RenderGraph::PassQueue::AsyncCompute && m_AllowAsyncCompute && device.HasHardwareComputeQueue()) {
                return RHI::RHIQueueType::AsyncCompute;
            }
            return RHI::RHIQueueType::Graphics;
        };
        std::vector<uint32_t> livePasses;
        livePasses.reserve(clampedEnd > startPassIndex ? clampedEnd - startPassIndex : 0u);
        RHI::RHIQueueType targetQueue = m_Frame.GetActiveQueueType();
        for (uint32_t p = startPassIndex; p < clampedEnd; ++p) {
            if (graph.IsPassCulled(p)) continue;
            const RHI::RHIQueueType q = mapQueue(graph.GetEffectivePassQueue(p));
            if (livePasses.empty()) {
                targetQueue = q;
            } else if (q != targetQueue) {
                break;
            }
            livePasses.push_back(p);
        }
        if (livePasses.empty()) return m_Frame.GetCommands();

        if (m_PassSubmittedTokens.size() < passCount) {
            m_PassSubmittedTokens.resize(passCount, {});
        }

        const uint32_t firstPassIdx = livePasses.front();
        if (livePasses.size() == 1u &&
            targetQueue == m_Frame.GetActiveQueueType() &&
            std::find(m_CurrentBatchPasses.begin(), m_CurrentBatchPasses.end(), firstPassIdx) != m_CurrentBatchPasses.end()) {
            return m_Frame.GetCommands();
        }
        bool emittedComputePrepWork = false;
        RHI::RHICompletionToken switchedPrevToken{};
        if (targetQueue != m_Frame.GetActiveQueueType()) {
            graph.PrepareForQueueSwitch();
            if (m_Frame.GetActiveQueueType() == RHI::RHIQueueType::Graphics &&
                targetQueue == RHI::RHIQueueType::AsyncCompute) {
                auto* gfxCmd = m_Frame.GetCommands();
                if (!gfxCmd || !graph.PrepareTexturesForComputeQueue(firstPassIdx, *gfxCmd, &emittedComputePrepWork)) {
                    return nullptr;
                }
            }
            if (!m_Frame.SwitchQueue(targetQueue, {}, &switchedPrevToken)) {
                return nullptr;
            }
            for (uint32_t p : m_CurrentBatchPasses) {
                if (p < m_PassSubmittedTokens.size()) {
                    m_PassSubmittedTokens[p] = switchedPrevToken;
                }
            }
            m_CurrentBatchPasses.clear();
        }

        uint64_t requiredWaitValue[3]{0ull, 0ull, 0ull};
        const size_t tIdx = static_cast<size_t>(targetQueue);
        for (const auto& sync : graph.GetCrossQueueSyncs()) {
            if (sync.SignalPassIndex >= m_PassSubmittedTokens.size()) continue;
            if (std::find(livePasses.begin(), livePasses.end(), sync.WaitPassIndex) == livePasses.end()) continue;
            const auto sigToken = m_PassSubmittedTokens[sync.SignalPassIndex];
            if (!sigToken) continue;
            const size_t sIdx = static_cast<size_t>(sigToken.Queue);
            if (sIdx == tIdx) continue;
            requiredWaitValue[sIdx] = std::max(requiredWaitValue[sIdx], sigToken.Value);
        }
        if (emittedComputePrepWork && switchedPrevToken) {
            const size_t sIdx = static_cast<size_t>(switchedPrevToken.Queue);
            if (sIdx != tIdx) {
                requiredWaitValue[sIdx] = std::max(requiredWaitValue[sIdx], switchedPrevToken.Value);
            }
        }
        if (targetQueue == RHI::RHIQueueType::AsyncCompute &&
            m_LastSubmittedFrameCompletion &&
            m_LastSubmittedFrameCompletion.Epoch == device.GetEpoch() &&
            m_LastSubmittedFrameCompletion.Queue == RHI::RHIQueueType::Graphics) {
            const size_t gfxIdx = static_cast<size_t>(RHI::RHIQueueType::Graphics);
            if (gfxIdx != tIdx) {
                requiredWaitValue[gfxIdx] = std::max(requiredWaitValue[gfxIdx], m_LastSubmittedFrameCompletion.Value);
            }
        }
        std::vector<RHI::RHIQueueWaitDesc> newWaits;
        for (size_t sIdx = 0; sIdx < 3; ++sIdx) {
            if (sIdx == tIdx || requiredWaitValue[sIdx] <= m_WaitedFenceValues[tIdx][sIdx]) continue;
            if (auto* fence = device.GetQueueTimelineFence(static_cast<RHI::RHIQueueType>(sIdx))) {
                newWaits.push_back({fence, requiredWaitValue[sIdx], nri::StageBits::ALL});
                m_WaitedFenceValues[tIdx][sIdx] = requiredWaitValue[sIdx];
            }
        }
        if (!newWaits.empty()) {
            if (!m_CurrentBatchPasses.empty()) {
                graph.PrepareForQueueSwitch();
                RHI::RHICompletionToken flushedToken{};
                if (!m_Frame.FlushCurrentBatchAndWait(newWaits, &flushedToken)) {
                    return nullptr;
                }
                for (uint32_t p : m_CurrentBatchPasses) {
                    if (p < m_PassSubmittedTokens.size()) {
                        m_PassSubmittedTokens[p] = flushedToken;
                    }
                }
                m_CurrentBatchPasses.clear();
            } else {
                m_Frame.AddPendingWaits(targetQueue, newWaits);
            }
        }
        for (uint32_t p : livePasses) {
            if (std::find(m_CurrentBatchPasses.begin(), m_CurrentBatchPasses.end(), p) == m_CurrentBatchPasses.end()) {
                m_CurrentBatchPasses.push_back(p);
            }
        }
        return m_Frame.GetCommands();
    }

    RHI::RHIBuffer* ViewContext::PreparePassUniform(const std::string& passName, uint64_t bytes) {
        if (!m_FrameActive || !bytes) return nullptr;
        auto& ring = m_PassUniforms[passName];
        if (!ring.IsValid()) {
            RHI::RHIBufferRingDesc desc{};
            desc.BufferDesc = RHI::RHIBufferDesc::Constant(bytes, RHI::RHIMemoryLocation::HostUpload, passName + "Constants");
            desc.MinSlots = std::max(2u, m_Frame.GetSlotCount());
            desc.MaxSlots = 8u;
            if (!ring.Init(desc)) {
                m_PassUniforms.erase(passName);
                return nullptr;
            }
        }
        return ring.AcquireIdle(bytes);
    }

    bool ViewContext::EndFrameAndSubmit() {
        if (!m_FrameActive || !m_Frame.End() || !m_Frame.Submit()) {
            m_FrameActive = false;
            m_FroxelHistories.erase(m_TargetIdentity);
            m_DDGIHistories.erase(m_TargetIdentity);
            m_ExposureHistories.erase(m_TargetIdentity);
            m_TemporalObjectCaches.erase(m_TargetIdentity);
            m_LODFrameBegun = false;
            m_WorkingLODStates.clear();
            m_Input.Targets.reset();
            return false;
        }
        const auto completion = m_Frame.GetCompletion();
        m_LastSubmittedFrameCompletion = completion;
        for (auto& [name, ring] : m_PassUniforms) {
            (void)name;
            ring.StampAllActiveInUse(completion);
        }
        m_FrameActive = false;
        ++m_FrameIndex;
        // The command buffer and completion token retain every resource used by
        // the frame. Do not keep the caller's view-generation wrapper alive
        // between frames; the weak identity/generation snapshot still detects
        // replacement and in-place reconfiguration on the next Observe call.
        m_Input.Targets.reset();
        return static_cast<bool>(m_Frame.GetCompletion());
    }

    bool ViewContext::AbandonFrame() {
        if (!m_FrameActive) return true;
        const bool result = m_Frame.Abandon();
        m_LastSubmittedFrameCompletion = {};
        m_FroxelHistories.erase(m_TargetIdentity);
        m_DDGIHistories.erase(m_TargetIdentity);
        m_ExposureHistories.erase(m_TargetIdentity);
        m_TemporalObjectCaches.erase(m_TargetIdentity);
        m_LODFrameBegun = false;
        m_WorkingLODStates.clear();
        m_FrameActive = false;
        m_Input.Targets.reset();
        return result;
    }

}
