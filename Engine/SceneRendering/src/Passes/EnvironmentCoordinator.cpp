#include "EnvironmentCoordinator.hpp"
#include "CaptureCoordinator.hpp"
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite::Passes {
    using namespace Kite::RHI;

    bool EnvironmentCoordinator::Init() {
        Shutdown();
        RHI::RHIBufferRingDesc ringDesc{};
        ringDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIReflectionProbeBufferData), RHIMemoryLocation::HostUpload, "ReflectionProbeConstantsBuffer");
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        const RHIReflectionProbeBufferData emptyProbes{};
        return m_ReflectionProbeRing.Init(ringDesc, &emptyProbes);
    }

    bool EnvironmentCoordinator::BeginFrame() {
        return m_ReflectionProbeRing.AcquireIdle() != nullptr;
    }

    void EnvironmentCoordinator::Shutdown() {
        m_Environment.Clear();
        m_BoundIBL = {};
        m_PreparedManualIBL = false;
        m_ReflectionProbeEnvironments.clear();
        ClearActiveProbes();
        m_ReflectionProbeRing.Shutdown();
        m_IrradianceMap.reset();
        m_PrefilterMap.reset();
        m_BRDFLUT.reset();
        m_UseIBL = false;
        m_IBLAllowed = true;
    }

    void EnvironmentCoordinator::ClearActiveProbes() {
        m_ActiveReflectionProbePrefilter.reset();
        m_ActiveReflectionProbePrefilters.fill({});
        m_ActiveReflectionProbes.fill({});
        m_ActiveReflectionProbeStale.fill(false);
        m_ActiveReflectionProbeCount = 0;
        m_HasActiveReflectionProbe = false;
        m_ActiveReflectionProbe = {};
    }

    void EnvironmentCoordinator::SetIBLMaps(const std::shared_ptr<RHITexture>& irradiance,
                                            const std::shared_ptr<RHITexture>& prefilter,
                                            const std::shared_ptr<RHITexture>& brdfLUT) {
        m_IBLAllowed = true;
        m_IrradianceMap = irradiance;
        m_PrefilterMap = prefilter;
        m_BRDFLUT = brdfLUT;
        m_UseIBL = (irradiance && prefilter && brdfLUT);
        m_BoundIBL = {};
    }

    bool EnvironmentCoordinator::IsCaptureFeedbackTexture(const RHITexture& texture) const {
        if (!m_CaptureCoordinator) return false;
        return m_CaptureCoordinator->IsCaptureFeedbackTexture(texture);
    }

    std::shared_ptr<RHITexture> EnvironmentCoordinator::ActiveIrradiance() const {
        auto ready = m_Environment.Ready();
        auto texture = ready ? ready->Irradiance : (m_PreparedManualIBL ? m_IrradianceMap : nullptr);
        if (texture && IsCaptureFeedbackTexture(*texture)) texture.reset();
        return texture && texture->IsValid() ? texture : RHIMaterial::GetDefaultIrradianceCubemap();
    }

    std::shared_ptr<RHITexture> EnvironmentCoordinator::ActivePrefilter() const {
        auto ready = m_Environment.Ready();
        auto texture = ready ? ready->Prefilter : (m_PreparedManualIBL ? m_PrefilterMap : nullptr);
        if (texture && IsCaptureFeedbackTexture(*texture)) texture.reset();
        return texture && texture->IsValid() ? texture : RHIMaterial::GetDefaultPrefilterCubemap();
    }

    std::shared_ptr<RHITexture> EnvironmentCoordinator::ActiveBRDF() const {
        auto ready = m_Environment.Ready();
        auto texture = ready ? ready->BRDF : (m_PreparedManualIBL ? m_BRDFLUT : nullptr);
        if (texture && IsCaptureFeedbackTexture(*texture)) texture.reset();
        return texture && texture->IsValid() ? texture : RHIMaterial::GetDefaultBRDFLUT();
    }

    std::vector<ReflectionSampleBounds> EnvironmentCoordinator::CollectReflectionSampleBounds(const RenderWorld& world) {
        std::vector<ReflectionSampleBounds> bounds;
        if (world.ReflectionProbes.empty()) return bounds;
        bounds.reserve(world.Meshes.size());
        for (const auto& mesh : world.Meshes) {
            glm::vec3 wMin(mesh.WorldTransform[3]), wMax(wMin);
            const auto view = mesh.NativeView ? mesh.NativeView : mesh.NativeMesh ? mesh.NativeMesh->CaptureView() : nullptr;
            if (view && view->IsValid()) {
                const auto bMin = view->GetBoundingMin(), bMax = view->GetBoundingMax();
                wMin = glm::vec3(std::numeric_limits<float>::max());
                wMax = glm::vec3(std::numeric_limits<float>::lowest());
                for (int corner = 0; corner < 8; ++corner) {
                    const glm::vec3 local((corner & 1) ? bMax.x : bMin.x,
                        (corner & 2) ? bMax.y : bMin.y, (corner & 4) ? bMax.z : bMin.z);
                    const auto point = glm::vec3(mesh.WorldTransform * glm::vec4(local, 1.0f));
                    if (std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z)) {
                        wMin = glm::min(wMin, point);
                        wMax = glm::max(wMax, point);
                    }
                }
            }
            if (std::isfinite(wMin.x) && std::isfinite(wMin.y) && std::isfinite(wMin.z) &&
                std::isfinite(wMax.x) && std::isfinite(wMax.y) && std::isfinite(wMax.z) &&
                glm::all(glm::lessThanEqual(wMin, wMax))) {
                bounds.push_back({wMin, wMax});
            }
        }
        return bounds;
    }

    RHIReflectionProbeBufferData EnvironmentCoordinator::BuildReflectionProbeBufferData(
        const ReflectionFrame&,
        bool useIBL,
        bool useSSR,
        float envIntensity,
        const glm::vec3& skyAmbientColor,
        bool diffuseOnly,
        float skyRotationRad) const {
        RHIReflectionProbeBufferData out{};
        out.Header = glm::uvec4(
            m_ActiveReflectionProbeCount,
            useIBL ? 1u : 0u,
            diffuseOnly ? 1u : 0u,
            useSSR ? 1u : 0u);
        out.Params = glm::vec4(
            0.0f,
            std::isfinite(envIntensity) ? std::max(envIntensity, 0.0f) : 1.0f,
            std::isfinite(skyRotationRad) ? skyRotationRad : 0.0f,
            0.0f);
        out.SkyAmbient = glm::vec4(
            std::isfinite(skyAmbientColor.r) ? std::max(skyAmbientColor.r, 0.0f) : 0.0f,
            std::isfinite(skyAmbientColor.g) ? std::max(skyAmbientColor.g, 0.0f) : 0.0f,
            std::isfinite(skyAmbientColor.b) ? std::max(skyAmbientColor.b, 0.0f) : 0.0f,
            1.0f);

        for (uint32_t i = 0; i < m_ActiveReflectionProbeCount && i < MaxActiveReflectionProbes; ++i) {
            const auto& tex = m_ActiveReflectionProbePrefilters[i];
            if (!tex || !tex->IsValid()) continue;
            const ReflectionProbeBasis basis = ReflectionService::BuildProbeBasis(m_ActiveReflectionProbes[i]);
            auto& gpu = out.Probes[i];
            gpu.PositionAndShape = glm::vec4(basis.Position, basis.Shape == 1 ? 1.0f : 0.0f);
            gpu.HalfExtentsAndRadius = glm::vec4(basis.HalfExtents, basis.Radius);
            gpu.Params = glm::vec4(
                basis.Intensity,
                basis.ParallaxCorrected ? 1.0f : 0.0f,
                basis.BlendDistance,
                m_ActiveReflectionProbeStale[i] ? 1.0f : 0.0f);
            gpu.AxisX = glm::vec4(basis.AxisX, 0.0f);
            gpu.AxisY = glm::vec4(basis.AxisY, 0.0f);
            gpu.AxisZ = glm::vec4(basis.AxisZ, 0.0f);
            const uint32_t mips = std::max(1u, tex->GetMipCount());
            const float storageMode = static_cast<float>(ReflectionProbeStorageMode::Cubemap);
            gpu.PrefilterInfo = glm::vec4(static_cast<float>(mips - 1u), 1.0f, storageMode, 0.0f);
        }
        return out;
    }

    ReflectionPublication EnvironmentCoordinator::PrepareReflectionProbe(
        const ReflectionFrame& reflectionFrame,
        const RenderWorld&,
        const std::optional<RenderWorld::SceneIdentity>& captureSource) {
        ClearActiveProbes();
        if (m_CaptureCoordinator && m_CaptureCoordinator->GetCaptureSession().Active) {
            return {{}, "dynamic_probe_suppressed_during_capture"};
        }

        std::vector<ReflectionProbeCandidate> ranked = reflectionFrame.ActiveProbes;
        ranked.insert(ranked.end(), reflectionFrame.AdditionalCandidates.begin(), reflectionFrame.AdditionalCandidates.end());
        std::vector<RenderReflectionProbe> candidates;
        if (!reflectionFrame.ActiveProbes.empty()) {
            candidates.reserve(reflectionFrame.ActiveProbes.size());
            for (const auto& c : reflectionFrame.ActiveProbes) candidates.push_back(c.Probe);
            for (const auto& c : reflectionFrame.AdditionalCandidates) candidates.push_back(c.Probe);
        } else if (reflectionFrame.SelectedProbe) {
            candidates.push_back(*reflectionFrame.SelectedProbe);
        }
        if (candidates.empty()) return {};

        ReflectionPublication publication;
        publication.ProbePublications.resize(candidates.size());
        const uint64_t currentEpoch = RHIDevice::Get().IsInitialized() ? RHIDevice::Get().GetEpoch() : 0;
        const bool canReadDynamicProbes = !captureSource ||
            (m_CaptureCoordinator && m_CaptureCoordinator->HasDynamicSceneMatch(*captureSource));
        bool primarySet = false;
        uint32_t readyCount = 0;
        size_t attemptedCount = 0;

        for (size_t i = 0; i < candidates.size() && readyCount < MaxActiveReflectionProbes; ++i) {
            ++attemptedCount;
            const auto& cand = candidates[i];
            auto& entryPub = publication.ProbePublications[i];

            if (cand.DynamicCapture && cand.CubemapPath.empty()) {
                if (!canReadDynamicProbes || !m_CaptureCoordinator) {
                    entryPub.Diagnostic = "dynamic_probe_unavailable: no published capture for this view's scene";
                    continue;
                }
                const std::string probeKey = CaptureCoordinator::ResolveDynamicProbeKey(cand);
                std::shared_ptr<RHITexture> resolvedTexture;
                m_CaptureCoordinator->LookupDynamicProbeForPublication(
                    probeKey, cand, currentEpoch, canReadDynamicProbes, captureSource, resolvedTexture, entryPub);
            } else if (!cand.CubemapPath.empty()) {
                const std::string path = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(cand.CubemapPath)).lexically_normal());
                auto& environment = m_ReflectionProbeEnvironments[path];
                if (!environment) {
                    environment = std::make_unique<RHIEnvironment>();
                    EnvironmentBakeSettings settings;
                    settings.EnvironmentSize = 128;
                    settings.IrradianceSize = 16;
                    settings.PrefilterSize = 64;
                    settings.PrefilterMips = 5;
                    settings.BRDFSize = 64;
                    settings.Samples = 128;
                    if (!environment->SetBakeSettings(settings)) {
                        entryPub.Diagnostic = "probe bake settings unavailable";
                    }
                }
                if (environment) {
                    RenderSkyboxData source;
                    source.Authored = true;
                    source.Enabled = true;
                    source.EnvironmentLighting = true;
                    source.Type = 1;
                    source.HDRPath = cand.CubemapPath;
                    source.Intensity = 1.0f;
                    source.Exposure = 1.0f;
                    if (environment->Prepare(source) && environment->Ready() && environment->Ready()->IsValid() &&
                        environment->Ready()->Prefilter && environment->Ready()->Prefilter->IsValid() &&
                        !IsCaptureFeedbackTexture(*environment->Ready()->Prefilter)) {
                        entryPub.Ready = true;
                        entryPub.PrefilterGeneration = environment->Ready()->Prefilter->GetHandle();
                        entryPub.Diagnostic = environment->Diagnostic();
                    } else {
                        entryPub.Diagnostic = environment->Diagnostic().empty()
                            ? "authored probe prefilter unavailable"
                            : environment->Diagnostic();
                    }
                }
            }
            if (entryPub.Ready) ++readyCount;
        }

        if (!ranked.empty()) {
            std::vector<RenderReflectionProbe> chosen;
            std::vector<ReflectionProbePublication> receipts;
            uint32_t missing = 0;
            for (size_t i = 0; i < attemptedCount; ++i) {
                if (!publication.ProbePublications[i].Ready) { ++missing; continue; }
                chosen.push_back(candidates[i]);
                publication.SelectedCandidates.push_back(ranked[i]);
                receipts.push_back(publication.ProbePublications[i]);
            }
            for (size_t i = 0; i < attemptedCount && chosen.size() < MaxActiveReflectionProbes; ++i) {
                if (publication.ProbePublications[i].Ready) continue;
                chosen.push_back(candidates[i]);
                publication.SelectedCandidates.push_back(ranked[i]);
                receipts.push_back(publication.ProbePublications[i]);
                --missing;
            }
            publication.RejectedProbeCount = missing;
            candidates = std::move(chosen);
            publication.ProbePublications = std::move(receipts);
        }
        if (!captureSource && m_CaptureCoordinator) {
            for (size_t i = candidates.size(); i > 0; --i) {
                if (!publication.ProbePublications[i - 1].Ready) continue;
                m_CaptureCoordinator->MarkDynamicProbeUsed(CaptureCoordinator::ResolveDynamicProbeKey(candidates[i - 1]));
            }
        }

        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto& cand = candidates[i];
            const auto& entryPub = publication.ProbePublications[i];
            if (!entryPub.Ready) continue;

            std::shared_ptr<RHITexture> resolvedTexture;
            if (cand.DynamicCapture && cand.CubemapPath.empty() && m_CaptureCoordinator) {
                resolvedTexture = m_CaptureCoordinator->GetDynamicProbeCubemapForSlot(
                    CaptureCoordinator::ResolveDynamicProbeKey(cand), currentEpoch);
            } else if (!cand.CubemapPath.empty()) {
                const std::string path = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(cand.CubemapPath)).lexically_normal());
                if (const auto envIt = m_ReflectionProbeEnvironments.find(path);
                    envIt != m_ReflectionProbeEnvironments.end() && envIt->second && envIt->second->Ready()) {
                    resolvedTexture = envIt->second->Ready()->Prefilter;
                }
            }

            if (resolvedTexture && m_ActiveReflectionProbeCount < MaxActiveReflectionProbes) {
                const uint32_t slot = m_ActiveReflectionProbeCount++;
                m_ActiveReflectionProbePrefilters[slot] = resolvedTexture;
                m_ActiveReflectionProbes[slot] = cand;
                m_ActiveReflectionProbeStale[slot] = entryPub.CaptureStale;
                if (!primarySet) {
                    primarySet = true;
                    m_ActiveReflectionProbePrefilter = resolvedTexture;
                    m_ActiveReflectionProbe = cand;
                    m_HasActiveReflectionProbe = true;
                    publication.PrefilterGeneration = entryPub.PrefilterGeneration;
                    publication.ActiveGenerationID = entryPub.ActiveGenerationID;
                    publication.CapturePending = entryPub.CapturePending;
                    publication.CaptureStale = entryPub.CaptureStale;
                    publication.CaptureFailed = entryPub.CaptureFailed;
                    publication.CaptureCompletedFaces = entryPub.CaptureCompletedFaces;
                    publication.CaptureTotalFaces = entryPub.CaptureTotalFaces;
                    publication.Diagnostic = entryPub.Diagnostic;
                }
            }
        }

        if (!primarySet && !publication.ProbePublications.empty()) {
            const auto& fallbackPub = publication.ProbePublications[0];
            publication.CapturePending = fallbackPub.CapturePending;
            publication.CaptureStale = fallbackPub.CaptureStale;
            publication.CaptureFailed = fallbackPub.CaptureFailed;
            publication.CaptureCompletedFaces = fallbackPub.CaptureCompletedFaces;
            publication.CaptureTotalFaces = fallbackPub.CaptureTotalFaces;
            publication.ActiveGenerationID = fallbackPub.ActiveGenerationID;
            publication.Diagnostic = fallbackPub.Diagnostic;
        }
        return publication;
    }

    void EnvironmentCoordinator::OnDynamicProbeEvicted(const RHIResourceHandle& evictedHandle) {
        if (m_ActiveReflectionProbePrefilter && m_ActiveReflectionProbePrefilter->GetHandle() == evictedHandle) {
            m_ActiveReflectionProbePrefilter.reset();
            m_HasActiveReflectionProbe = false;
        }
        uint32_t writeSlot = 0;
        for (uint32_t slot = 0; slot < m_ActiveReflectionProbeCount && slot < MaxActiveReflectionProbes; ++slot) {
            if (m_ActiveReflectionProbePrefilters[slot] &&
                m_ActiveReflectionProbePrefilters[slot]->GetHandle() == evictedHandle) {
                continue;
            }
            if (writeSlot != slot) {
                m_ActiveReflectionProbePrefilters[writeSlot] = std::move(m_ActiveReflectionProbePrefilters[slot]);
                m_ActiveReflectionProbes[writeSlot] = m_ActiveReflectionProbes[slot];
                m_ActiveReflectionProbeStale[writeSlot] = m_ActiveReflectionProbeStale[slot];
            }
            ++writeSlot;
        }
        for (uint32_t slot = writeSlot; slot < MaxActiveReflectionProbes; ++slot) {
            m_ActiveReflectionProbePrefilters[slot].reset();
            m_ActiveReflectionProbes[slot] = {};
            m_ActiveReflectionProbeStale[slot] = false;
        }
        m_ActiveReflectionProbeCount = writeSlot;
        if (m_ActiveReflectionProbeCount > 0) {
            m_ActiveReflectionProbePrefilter = m_ActiveReflectionProbePrefilters[0];
            m_ActiveReflectionProbe = m_ActiveReflectionProbes[0];
            m_HasActiveReflectionProbe = true;
        }
    }

    EnvironmentCoordinator::CaptureStateSnapshot EnvironmentCoordinator::SnapshotCaptureState() const {
        CaptureStateSnapshot snap;
        snap.Environment = m_Environment;
        snap.PreparedManualIBL = m_PreparedManualIBL;
        snap.ActiveProbePrefilter = m_ActiveReflectionProbePrefilter;
        snap.ActiveProbeDesc = m_ActiveReflectionProbe;
        snap.HasActiveProbe = m_HasActiveReflectionProbe;
        snap.ActiveProbePrefilters = m_ActiveReflectionProbePrefilters;
        snap.ActiveProbeDescs = m_ActiveReflectionProbes;
        snap.ActiveProbeStaleFlags = m_ActiveReflectionProbeStale;
        snap.ActiveProbeCount = m_ActiveReflectionProbeCount;
        return snap;
    }

    void EnvironmentCoordinator::RestoreCaptureState(CaptureStateSnapshot&& snapshot) {
        m_Environment = std::move(snapshot.Environment);
        m_PreparedManualIBL = snapshot.PreparedManualIBL;
        m_BoundIBL = {};
        m_ActiveReflectionProbePrefilter = std::move(snapshot.ActiveProbePrefilter);
        m_ActiveReflectionProbe = snapshot.ActiveProbeDesc;
        m_HasActiveReflectionProbe = snapshot.HasActiveProbe;
        m_ActiveReflectionProbePrefilters = std::move(snapshot.ActiveProbePrefilters);
        m_ActiveReflectionProbes = snapshot.ActiveProbeDescs;
        m_ActiveReflectionProbeStale = snapshot.ActiveProbeStaleFlags;
        m_ActiveReflectionProbeCount = snapshot.ActiveProbeCount;
    }
}
