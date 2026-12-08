#include "EnvironmentCoordinator.hpp"
#include "CaptureCoordinator.hpp"
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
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
        m_StaticOctahedralProbes.clear();
        ClearActiveProbes();
        m_ReflectionProbeRing.Shutdown();
        m_IrradianceMap.reset();
        m_PrefilterMap.reset();
        m_BRDFLUT.reset();
        m_DynamicSkyIrradiance.reset();
        m_DynamicSkyPrefilter.reset();
        m_UseDynamicSkyIBL = false;
        m_UseIBL = false;
        m_IBLAllowed = true;
    }

    void EnvironmentCoordinator::ClearActiveProbes() {
        m_ActiveReflectionProbePrefilter.reset();
        m_ActiveReflectionProbePrefilters.fill({});
        m_ActiveReflectionProbeOctahedrals.fill({});
        m_ActiveReflectionProbeStorageModes.fill(ReflectionProbeStorageMode::Cubemap);
        m_ActiveReflectionProbeOctMip0Sizes.fill(0u);
        m_ActiveReflectionProbeFallbackReasons.fill({});
        m_ActiveReflectionProbes.fill({});
        m_ActiveReflectionProbeStale.fill(false);
        m_ActiveOctahedralStats = {};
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

    void EnvironmentCoordinator::SetDynamicSkyIBL(const std::shared_ptr<RHITexture>& irradiance,
                                                  const std::shared_ptr<RHITexture>& prefilter) {
        const bool nextValid = irradiance && irradiance->IsValid() && prefilter && prefilter->IsValid();
        if (!nextValid) {
            ClearDynamicSkyIBL();
            return;
        }
        const bool changed = !m_UseDynamicSkyIBL ||
                             m_DynamicSkyIrradiance.get() != irradiance.get() ||
                             m_DynamicSkyPrefilter.get() != prefilter.get();
        m_IBLAllowed = true;
        m_DynamicSkyIrradiance = irradiance;
        m_DynamicSkyPrefilter = prefilter;
        m_UseDynamicSkyIBL = true;
        if (changed) {
            m_BoundIBL = {};
        }
    }

    void EnvironmentCoordinator::ClearDynamicSkyIBL() {
        if (m_UseDynamicSkyIBL || m_DynamicSkyIrradiance || m_DynamicSkyPrefilter) {
            m_DynamicSkyIrradiance.reset();
            m_DynamicSkyPrefilter.reset();
            m_UseDynamicSkyIBL = false;
            m_BoundIBL = {};
        }
    }

    bool EnvironmentCoordinator::IsCaptureFeedbackTexture(const RHITexture& texture) const {
        if (!m_CaptureCoordinator) return false;
        return m_CaptureCoordinator->IsCaptureFeedbackTexture(texture);
    }

    std::shared_ptr<RHITexture> EnvironmentCoordinator::ActiveIrradiance() const {
        if (m_UseDynamicSkyIBL && m_DynamicSkyIrradiance && m_DynamicSkyIrradiance->IsValid()) {
            return m_DynamicSkyIrradiance;
        }
        auto ready = m_Environment.Ready();
        auto texture = ready ? ready->Irradiance : (m_PreparedManualIBL ? m_IrradianceMap : nullptr);
        if (texture && IsCaptureFeedbackTexture(*texture)) texture.reset();
        return texture && texture->IsValid() ? texture : RHIMaterial::GetDefaultIrradianceCubemap();
    }

    std::shared_ptr<RHITexture> EnvironmentCoordinator::ActivePrefilter() const {
        if (m_UseDynamicSkyIBL && m_DynamicSkyPrefilter && m_DynamicSkyPrefilter->IsValid()) {
            return m_DynamicSkyPrefilter;
        }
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
            const auto* meshRec = world.FindMeshRecord(mesh);
            const auto view = (meshRec && meshRec->NativeView) ? meshRec->NativeView
                : (meshRec && meshRec->NativeMesh) ? meshRec->NativeMesh->CaptureView() : nullptr;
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
            const bool hasValidOct =
                (m_ActiveReflectionProbeStorageModes[i] == ReflectionProbeStorageMode::Octahedral) &&
                m_ActiveReflectionProbeOctahedrals[i] &&
                m_ActiveReflectionProbeOctahedrals[i]->IsValid();
            const auto& tex = hasValidOct
                ? m_ActiveReflectionProbeOctahedrals[i]
                : m_ActiveReflectionProbePrefilters[i];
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
            const float storageMode = static_cast<float>(hasValidOct
                ? ReflectionProbeStorageMode::Octahedral
                : ReflectionProbeStorageMode::Cubemap);
            const float octMip0FullSize = hasValidOct
                ? static_cast<float>(m_ActiveReflectionProbeOctMip0Sizes[i] > 0u
                    ? m_ActiveReflectionProbeOctMip0Sizes[i]
                    : tex->GetWidth())
                : 0.0f;
            gpu.PrefilterInfo = glm::vec4(static_cast<float>(mips - 1u), 1.0f, storageMode, octMip0FullSize);
        }
        return out;
    }

    ReflectionPublication EnvironmentCoordinator::PrepareReflectionProbe(
        const ReflectionFrame& reflectionFrame,
        const RenderWorld&,
        const std::optional<RenderWorld::SceneIdentity>& captureSource,
        const SceneRenderSettings& settings) {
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

        const auto backendPolicy = RHIDevice::Get().IsInitialized()
            ? RenderBackendPolicy::FromDevice(RHIDevice::Get().GetCapabilities())
            : RenderBackendPolicy::FromBackend(RendererBackendType::None);

        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto& cand = candidates[i];
            const auto& entryPub = publication.ProbePublications[i];
            if (!entryPub.Ready) continue;

            std::shared_ptr<RHITexture> resolvedCube;
            std::shared_ptr<RHITexture> resolvedOct;
            ReflectionProbeStorageMode resolvedMode = ReflectionProbeStorageMode::Cubemap;
            uint32_t resolvedOctSize = 0u;
            std::string fallbackReason;
            uint64_t equivalentCubeBytes = 0ull;
            uint64_t residentOctBytes = 0ull;

            if (cand.DynamicCapture && cand.CubemapPath.empty() && m_CaptureCoordinator) {
                std::shared_ptr<RHITexture> resolvedTex = m_CaptureCoordinator->GetDynamicProbeTextureForSlot(
                    CaptureCoordinator::ResolveDynamicProbeKey(cand),
                    currentEpoch,
                    &resolvedMode,
                    &resolvedOctSize,
                    &residentOctBytes,
                    &equivalentCubeBytes,
                    &fallbackReason);
                if (resolvedMode == ReflectionProbeStorageMode::Octahedral) {
                    resolvedOct = std::move(resolvedTex);
                } else {
                    resolvedCube = std::move(resolvedTex);
                }
            } else if (!cand.CubemapPath.empty()) {
                const std::string path = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(cand.CubemapPath)).lexically_normal());
                if (const auto envIt = m_ReflectionProbeEnvironments.find(path);
                    envIt != m_ReflectionProbeEnvironments.end() && envIt->second && envIt->second->Ready()) {
                    const auto cubePrefilter = envIt->second->Ready()->Prefilter;
                    resolvedCube = cubePrefilter;

                    std::string policyReason;
                    const ReflectionProbeStorageMode targetMode =
                        ReflectionCaptureContract::ResolveProbeEffectiveStorageMode(backendPolicy, settings, cand, &policyReason);
                    if (targetMode == ReflectionProbeStorageMode::Octahedral &&
                        cubePrefilter && cubePrefilter->IsValid()) {
                        const uint32_t cubeRes = cubePrefilter->GetWidth();
                        const uint32_t cubeMips = std::max(1u, cubePrefilter->GetMipCount());
                        const uint32_t octSize = ReflectionCaptureContract::ComputeOctahedralMip0Size(cubeRes);
                        const uint32_t octMips = ReflectionCaptureContract::ComputeOctahedralMipCount(octSize, cubeMips);

                        auto& octEntry = m_StaticOctahedralProbes[path];
                        if (octEntry.SourcePrefilterHandle != cubePrefilter->GetHandle() ||
                            octEntry.OctMip0Size != octSize ||
                            octEntry.OctMipCount != octMips) {
                            octEntry = {};
                            octEntry.SourcePrefilterHandle = cubePrefilter->GetHandle();
                            octEntry.OctMip0Size = octSize;
                            octEntry.OctMipCount = octMips;

                            if (!m_CaptureCoordinator) {
                                octEntry.Failed = true;
                                octEntry.Diagnostic = "OCTAHEDRAL_UNAVAILABLE: capture coordinator unavailable";
                            } else if (octSize < ReflectionCaptureContract::MinOctahedralMipSize || octMips == 0u) {
                                octEntry.Failed = true;
                                octEntry.Diagnostic = "OCTAHEDRAL_UNAVAILABLE: static cubemap resolution invalid for POT octahedral conversion";
                            } else {
                                auto octTex = std::make_shared<RHITexture>();
                                RHITextureDesc octDesc = RHITextureDesc::StorageTexture2D(
                                    octSize, octSize, RHITextureFormat::RGBA16_FLOAT,
                                    "StaticReflectionProbeOctahedral_" + path);
                                octDesc.MipLevels = octMips;
                                if (!octTex->Init(octDesc) || !octTex->IsValid()) {
                                    octEntry.Failed = true;
                                    octEntry.Diagnostic = "OCTAHEDRAL_ALLOCATION_FAILED: static probe octahedral texture allocation failed (" + path + ")";
                                } else {
                                    std::string octDiag;
                                    if (!m_CaptureCoordinator->PrefilterCubemapToOctahedral(
                                            *cubePrefilter, *octTex, cubeRes, cubeMips, octSize, octMips, true, &octDiag)) {
                                        octEntry.Failed = true;
                                        octEntry.Diagnostic = "OCTAHEDRAL_PREFILTER_FAILED: " + octDiag;
                                    } else {
                                        octEntry.Octahedral = std::move(octTex);
                                    }
                                }
                            }
                        }

                        if (!octEntry.Failed && octEntry.Octahedral && octEntry.Octahedral->IsValid() &&
                            !IsCaptureFeedbackTexture(*octEntry.Octahedral)) {
                            resolvedMode = ReflectionProbeStorageMode::Octahedral;
                            resolvedOct = octEntry.Octahedral;
                            resolvedOctSize = octEntry.OctMip0Size;
                            resolvedCube.reset();
                            residentOctBytes = ReflectionCaptureContract::EstimateOctahedralTextureBytes(
                                octEntry.OctMip0Size, octEntry.OctMipCount, nri::Format::RGBA16_SFLOAT);
                            equivalentCubeBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
                                cubeRes, octEntry.OctMipCount, nri::Format::RGBA16_SFLOAT);
                        } else {
                            fallbackReason = !octEntry.Diagnostic.empty() ? octEntry.Diagnostic : "octahedral_static_fallback";
                        }
                    } else if (!policyReason.empty()) {
                        fallbackReason = policyReason;
                    }
                }
            }

            const std::shared_ptr<RHITexture>& activeTexture =
                (resolvedMode == ReflectionProbeStorageMode::Octahedral) ? resolvedOct : resolvedCube;
            if (activeTexture && m_ActiveReflectionProbeCount < MaxActiveReflectionProbes) {
                const uint32_t slot = m_ActiveReflectionProbeCount++;
                m_ActiveReflectionProbePrefilters[slot] = resolvedCube;
                m_ActiveReflectionProbeOctahedrals[slot] = resolvedOct;
                m_ActiveReflectionProbeStorageModes[slot] = resolvedMode;
                m_ActiveReflectionProbeOctMip0Sizes[slot] = resolvedOctSize;
                m_ActiveReflectionProbeFallbackReasons[slot] = fallbackReason;
                m_ActiveReflectionProbes[slot] = cand;
                m_ActiveReflectionProbeStale[slot] = entryPub.CaptureStale;
                if (resolvedMode == ReflectionProbeStorageMode::Octahedral) {
                    ++m_ActiveOctahedralStats.OctahedralProbeCount;
                    m_ActiveOctahedralStats.TotalOctahedralBytes += residentOctBytes;
                    if (equivalentCubeBytes > residentOctBytes) {
                        m_ActiveOctahedralStats.SavedVsCubemapBytes += (equivalentCubeBytes - residentOctBytes);
                    }
                } else if (!fallbackReason.empty()) {
                    ++m_ActiveOctahedralStats.CubemapFallbackCount;
                }
                if (!primarySet) {
                    primarySet = true;
                    m_ActiveReflectionProbePrefilter = activeTexture;
                    m_ActiveReflectionProbe = cand;
                    m_HasActiveReflectionProbe = true;
                    publication.PrefilterGeneration = activeTexture->GetHandle();
                    publication.ActiveGenerationID = entryPub.ActiveGenerationID;
                    publication.CapturePending = entryPub.CapturePending;
                    publication.CaptureStale = entryPub.CaptureStale;
                    publication.CaptureFailed = entryPub.CaptureFailed;
                    publication.CaptureCompletedFaces = entryPub.CaptureCompletedFaces;
                    publication.CaptureTotalFaces = entryPub.CaptureTotalFaces;
                    publication.Diagnostic = !fallbackReason.empty() ? fallbackReason : entryPub.Diagnostic;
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
            const bool matchCube = m_ActiveReflectionProbePrefilters[slot] &&
                m_ActiveReflectionProbePrefilters[slot]->GetHandle() == evictedHandle;
            const bool matchOct = m_ActiveReflectionProbeOctahedrals[slot] &&
                m_ActiveReflectionProbeOctahedrals[slot]->GetHandle() == evictedHandle;
            if (matchCube || matchOct) {
                continue;
            }
            if (writeSlot != slot) {
                m_ActiveReflectionProbePrefilters[writeSlot] = std::move(m_ActiveReflectionProbePrefilters[slot]);
                m_ActiveReflectionProbeOctahedrals[writeSlot] = std::move(m_ActiveReflectionProbeOctahedrals[slot]);
                m_ActiveReflectionProbeStorageModes[writeSlot] = m_ActiveReflectionProbeStorageModes[slot];
                m_ActiveReflectionProbeOctMip0Sizes[writeSlot] = m_ActiveReflectionProbeOctMip0Sizes[slot];
                m_ActiveReflectionProbeFallbackReasons[writeSlot] = std::move(m_ActiveReflectionProbeFallbackReasons[slot]);
                m_ActiveReflectionProbes[writeSlot] = m_ActiveReflectionProbes[slot];
                m_ActiveReflectionProbeStale[writeSlot] = m_ActiveReflectionProbeStale[slot];
            }
            ++writeSlot;
        }
        for (uint32_t slot = writeSlot; slot < MaxActiveReflectionProbes; ++slot) {
            m_ActiveReflectionProbePrefilters[slot].reset();
            m_ActiveReflectionProbeOctahedrals[slot].reset();
            m_ActiveReflectionProbeStorageModes[slot] = ReflectionProbeStorageMode::Cubemap;
            m_ActiveReflectionProbeOctMip0Sizes[slot] = 0u;
            m_ActiveReflectionProbeFallbackReasons[slot].clear();
            m_ActiveReflectionProbes[slot] = {};
            m_ActiveReflectionProbeStale[slot] = false;
        }
        m_ActiveReflectionProbeCount = writeSlot;
        if (m_ActiveReflectionProbeCount > 0) {
            m_ActiveReflectionProbePrefilter =
                (m_ActiveReflectionProbeStorageModes[0] == ReflectionProbeStorageMode::Octahedral &&
                 m_ActiveReflectionProbeOctahedrals[0])
                ? m_ActiveReflectionProbeOctahedrals[0]
                : m_ActiveReflectionProbePrefilters[0];
            m_ActiveReflectionProbe = m_ActiveReflectionProbes[0];
            m_HasActiveReflectionProbe = true;
        }
    }

    OctahedralPrefilterStats EnvironmentCoordinator::GetActiveStaticOctahedralStats() const {
        OctahedralPrefilterStats out{};
        for (uint32_t slot = 0u; slot < m_ActiveReflectionProbeCount && slot < MaxActiveReflectionProbes; ++slot) {
            const auto& desc = m_ActiveReflectionProbes[slot];
            if (desc.CubemapPath.empty()) continue;
            if (m_ActiveReflectionProbeStorageModes[slot] == ReflectionProbeStorageMode::Octahedral &&
                m_ActiveReflectionProbeOctahedrals[slot] &&
                m_ActiveReflectionProbeOctahedrals[slot]->IsValid()) {
                const auto& oct = m_ActiveReflectionProbeOctahedrals[slot];
                const uint32_t octMips = std::max(1u, oct->GetMipCount());
                const uint32_t octMip0 = m_ActiveReflectionProbeOctMip0Sizes[slot] > 0u
                    ? m_ActiveReflectionProbeOctMip0Sizes[slot]
                    : oct->GetWidth();
                const uint32_t cubeRes = std::max(1u, octMip0 / 2u);
                const uint64_t octBytes = ReflectionCaptureContract::EstimateOctahedralTextureBytes(
                    octMip0, octMips, nri::Format::RGBA16_SFLOAT);
                const uint64_t cubeBytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(
                    cubeRes, octMips, nri::Format::RGBA16_SFLOAT);
                ++out.OctahedralProbeCount;
                out.TotalOctahedralBytes += octBytes;
                if (cubeBytes > octBytes) {
                    out.SavedVsCubemapBytes += (cubeBytes - octBytes);
                }
            } else if (!m_ActiveReflectionProbeFallbackReasons[slot].empty()) {
                ++out.CubemapFallbackCount;
            }
        }
        return out;
    }

    std::string EnvironmentCoordinator::DescribeActiveProbeStorageSummary(ReflectionProbeStorageMode policyDefault) const {
        if (m_ActiveReflectionProbeCount == 0u) {
            return ReflectionProbeStorageModeToString(policyDefault);
        }
        uint32_t octCount = 0u;
        uint32_t cubeCount = 0u;
        for (uint32_t slot = 0u; slot < m_ActiveReflectionProbeCount && slot < MaxActiveReflectionProbes; ++slot) {
            if (m_ActiveReflectionProbeStorageModes[slot] == ReflectionProbeStorageMode::Octahedral) {
                ++octCount;
            } else {
                ++cubeCount;
            }
        }
        if (octCount > 0u && cubeCount == 0u) {
            return "Octahedral";
        }
        if (octCount > 0u && cubeCount > 0u) {
            return "Mixed(Octahedral+Cubemap)";
        }
        if (m_ActiveOctahedralStats.CubemapFallbackCount > 0u) {
            return "CubemapFallback";
        }
        return "Cubemap";
    }

    EnvironmentCoordinator::CaptureStateSnapshot EnvironmentCoordinator::SnapshotCaptureState() const {
        CaptureStateSnapshot snap;
        snap.EnvironmentSelection = m_Environment.SnapshotSelection();
        snap.PreparedManualIBL = m_PreparedManualIBL;
        snap.ActiveProbePrefilter = m_ActiveReflectionProbePrefilter;
        snap.ActiveProbeDesc = m_ActiveReflectionProbe;
        snap.HasActiveProbe = m_HasActiveReflectionProbe;
        snap.ActiveProbePrefilters = m_ActiveReflectionProbePrefilters;
        snap.ActiveProbeOctahedrals = m_ActiveReflectionProbeOctahedrals;
        snap.ActiveProbeStorageModes = m_ActiveReflectionProbeStorageModes;
        snap.ActiveProbeOctMip0Sizes = m_ActiveReflectionProbeOctMip0Sizes;
        snap.ActiveProbeFallbackReasons = m_ActiveReflectionProbeFallbackReasons;
        snap.ActiveProbeDescs = m_ActiveReflectionProbes;
        snap.ActiveProbeStaleFlags = m_ActiveReflectionProbeStale;
        snap.OctahedralStats = m_ActiveOctahedralStats;
        snap.ActiveProbeCount = m_ActiveReflectionProbeCount;
        return snap;
    }

    void EnvironmentCoordinator::RestoreCaptureState(CaptureStateSnapshot&& snapshot) {
        m_Environment.RestoreSelection(std::move(snapshot.EnvironmentSelection));
        m_PreparedManualIBL = snapshot.PreparedManualIBL;
        m_BoundIBL = {};
        m_ActiveReflectionProbePrefilter = std::move(snapshot.ActiveProbePrefilter);
        m_ActiveReflectionProbe = snapshot.ActiveProbeDesc;
        m_HasActiveReflectionProbe = snapshot.HasActiveProbe;
        m_ActiveReflectionProbePrefilters = std::move(snapshot.ActiveProbePrefilters);
        m_ActiveReflectionProbeOctahedrals = std::move(snapshot.ActiveProbeOctahedrals);
        m_ActiveReflectionProbeStorageModes = snapshot.ActiveProbeStorageModes;
        m_ActiveReflectionProbeOctMip0Sizes = snapshot.ActiveProbeOctMip0Sizes;
        m_ActiveReflectionProbeFallbackReasons = std::move(snapshot.ActiveProbeFallbackReasons);
        m_ActiveReflectionProbes = snapshot.ActiveProbeDescs;
        m_ActiveReflectionProbeStale = snapshot.ActiveProbeStaleFlags;
        m_ActiveOctahedralStats = snapshot.OctahedralStats;
        m_ActiveReflectionProbeCount = snapshot.ActiveProbeCount;
    }
}
