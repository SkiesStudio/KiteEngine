#include "RenderContractsInternal.hpp"

namespace Kite {
    namespace ReflectionCaptureContract {
        namespace {
            bool IsFiniteVec3(const glm::vec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }

            void SetReason(std::string* outReason, const char* msg) {
                if (outReason) {
                    *outReason = msg;
                }
            }
        } // namespace

        CubeFaceBasis GetCubeFaceBasis(uint32_t faceIndex) {
            CubeFaceBasis basis;
            basis.FaceIndex = faceIndex;
            basis.FlipHorizontalForCubemapCopy = true;
            switch (faceIndex) {
                case 0u: // +X
                    basis.Forward = { 1.0f, 0.0f, 0.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { 0.0f, 0.0f, -1.0f };
                    break;
                case 1u: // -X
                    basis.Forward = { -1.0f, 0.0f, 0.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { 0.0f, 0.0f, 1.0f };
                    break;
                case 2u: // +Y
                    basis.Forward = { 0.0f, 1.0f, 0.0f };
                    basis.Up = { 0.0f, 0.0f, -1.0f };
                    basis.Right = { 1.0f, 0.0f, 0.0f };
                    break;
                case 3u: // -Y
                    basis.Forward = { 0.0f, -1.0f, 0.0f };
                    basis.Up = { 0.0f, 0.0f, 1.0f };
                    basis.Right = { 1.0f, 0.0f, 0.0f };
                    break;
                case 4u: // +Z
                    basis.Forward = { 0.0f, 0.0f, 1.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { 1.0f, 0.0f, 0.0f };
                    break;
                case 5u: // -Z
                    basis.Forward = { 0.0f, 0.0f, -1.0f };
                    basis.Up = { 0.0f, 1.0f, 0.0f };
                    basis.Right = { -1.0f, 0.0f, 0.0f };
                    break;
                default:
                    basis.Forward = glm::vec3(0.0f);
                    basis.Up = glm::vec3(0.0f);
                    basis.Right = glm::vec3(0.0f);
                    basis.FlipHorizontalForCubemapCopy = false;
                    break;
            }
            return basis;
        }

        bool ValidateCubeFaceBasis(const CubeFaceBasis& basis, std::string* outReason) {
            if (basis.FaceIndex >= FaceCount) {
                SetReason(outReason, "cube face index out of range [0, 5]");
                return false;
            }
            if (!IsFiniteVec3(basis.Forward) || !IsFiniteVec3(basis.Up) || !IsFiniteVec3(basis.Right)) {
                SetReason(outReason, "cube face basis contains non-finite vector components");
                return false;
            }
            const float fLen = glm::length(basis.Forward);
            const float uLen = glm::length(basis.Up);
            const float rLen = glm::length(basis.Right);
            if (std::abs(fLen - 1.0f) > 1e-4f || std::abs(uLen - 1.0f) > 1e-4f || std::abs(rLen - 1.0f) > 1e-4f) {
                SetReason(outReason, "cube face basis vectors must have unit length");
                return false;
            }
            if (std::abs(glm::dot(basis.Forward, basis.Up)) > 1e-4f ||
                std::abs(glm::dot(basis.Forward, basis.Right)) > 1e-4f ||
                std::abs(glm::dot(basis.Up, basis.Right)) > 1e-4f) {
                SetReason(outReason, "cube face basis vectors must be mutually orthogonal");
                return false;
            }
            // D3D12/Vulkan TextureCube faces use a left-handed tangent frame: Right == Up x Forward.
            // Rasterization uses right-handed lookAtRH (+X_cam = Forward x Up = -Right), so
            // FlipHorizontalForCubemapCopy must be enabled to align captured faces into TextureCube.
            const glm::vec3 expectedCubemapRight = glm::cross(basis.Up, basis.Forward);
            if (glm::dot(expectedCubemapRight, basis.Right) <= 0.999f) {
                SetReason(outReason, "cube face right vector does not match left-handed cubemap tangent (Up x Forward)");
                return false;
            }
            if (!basis.FlipHorizontalForCubemapCopy) {
                SetReason(outReason, "right-handed cubemap capture requires FlipHorizontalForCubemapCopy");
                return false;
            }
            const CubeFaceBasis canonical = GetCubeFaceBasis(basis.FaceIndex);
            if (glm::dot(basis.Forward, canonical.Forward) < 0.9999f ||
                glm::dot(basis.Up, canonical.Up) < 0.9999f ||
                glm::dot(basis.Right, canonical.Right) < 0.9999f) {
                SetReason(outReason, "cube face basis does not match canonical TextureCube face orientation");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        bool ValidateCapturePolicy(const ReflectionCapturePolicy& policy, std::string* outReason) {
            if (policy.SampleCount != 1u) {
                SetReason(outReason, "reflection capture target must be single-sample (SampleCount == 1)");
                return false;
            }
            if (policy.ColorFormat != nri::Format::RGBA16_SFLOAT) {
                SetReason(outReason, "reflection capture color target must be linear HDR RGBA16_FLOAT");
                return false;
            }
            if (policy.DepthFormat != nri::Format::D32_SFLOAT) {
                SetReason(outReason, "reflection capture depth target must be D32_FLOAT");
                return false;
            }
            const bool isPowerOfTwo = (policy.Resolution != 0u) && ((policy.Resolution & (policy.Resolution - 1u)) == 0u);
            if (policy.Resolution < MinResolution || policy.Resolution > MaxResolution || !isPowerOfTwo) {
                SetReason(outReason, "reflection capture resolution must be a power of two in [16, 1024]");
                return false;
            }
            if (!std::isfinite(policy.NearPlane) || !std::isfinite(policy.FarPlane) ||
                policy.NearPlane < MinNearPlane || policy.FarPlane <= policy.NearPlane) {
                SetReason(outReason, "reflection capture clip planes must satisfy 0.01 <= NearPlane < FarPlane");
                return false;
            }
            if (policy.AllowSSR || policy.AllowProbeSampling) {
                SetReason(outReason, "reflection capture must isolate SSR and recursive reflection probe sampling");
                return false;
            }
            if (!policy.IsolateMainViewTAA) {
                SetReason(outReason, "reflection capture must isolate main-view TAA history");
                return false;
            }
            if (policy.IncludeEditorOverlays) {
                SetReason(outReason, "reflection capture must exclude Editor overlays, wireframes, and debug lines");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        PerspectiveCamera BuildCubeFaceCamera(
            const glm::vec3& probePosition,
            uint32_t faceIndex,
            float nearPlane,
            float farPlane) {
            const CubeFaceBasis basis = GetCubeFaceBasis(faceIndex < FaceCount ? faceIndex : 0u);
            const float safeNear = std::isfinite(nearPlane) ? std::max(nearPlane, MinNearPlane) : 0.1f;
            const float safeFar = (std::isfinite(farPlane) && farPlane > safeNear) ? farPlane : (safeNear + 100.0f);
            PerspectiveCamera cam(FaceFovDegrees, FaceAspectRatio, safeNear, safeFar);
            const glm::mat4 view = glm::lookAtRH(probePosition, probePosition + basis.Forward, basis.Up);
            cam.SetViewMatrix(view, probePosition);
            return cam;
        }

        SceneRenderSettings SanitizeCaptureSettings(
            const SceneRenderSettings& mainSettings,
            const ReflectionCapturePolicy& policy) {
            SceneRenderSettings out = mainSettings;
            out.MSAASamples = 1u;
            out.EnableToneMapping = false;
            out.ToneMappingMode = 3; // Linear bypass (shaders also observe capture linear HDR mode)
            out.UsePhysicalCameraExposure = false;
            out.ColorLUTIntensity = 0.0f;
            out.EnableDepthOfField = false;
            out.EnableMotionBlur = false;
            out.EnableFXAA = false;
            out.EnableBloom = false;
            out.EnableAutoExposure = false;
            out.EnableTAA = false;
            out.EnableSSR = policy.AllowSSR;
            out.EnablePlanarReflections = false;
            out.EnableSubsurfaceScattering = false;
            out.EnableGTAO = false;
            out.EnableContactShadows = false;
            out.EnableVolumetricFog = false;
            out.EnableDDGI = false;
            out.HiZVisualizationLevel = -1;
            out.Wireframe = policy.IncludeEditorOverlays ? mainSettings.Wireframe : false;
            out.ShowPhysicsDebug = policy.IncludeEditorOverlays ? mainSettings.ShowPhysicsDebug : false;
            out.EnableSkybox = policy.IncludeSkybox && mainSettings.EnableSkybox;
            out.EnableParticles = policy.IncludeParticles && mainSettings.EnableParticles;
            out.EnableShadows = policy.IncludeSelectedShadows && mainSettings.EnableShadows;
            return out;
        }

        RenderWorld FilterCaptureWorld(
            const RenderWorld& sourceWorld,
            const ReflectionCapturePolicy& policy) {
            RenderWorld out;
            out.Camera = sourceWorld.Camera;
            out.DirectionalLight = sourceWorld.DirectionalLight;
            out.AdditionalDirectionalLights = sourceWorld.AdditionalDirectionalLights;
            out.PointLights = sourceWorld.PointLights;
            out.SpotLights = sourceWorld.SpotLights;
            out.RectLights = sourceWorld.RectLights;
            out.Skybox = sourceWorld.Skybox;
            out.Skybox.Enabled = policy.IncludeSkybox && sourceWorld.Skybox.Enabled;
            out.EntityToStableUUID = sourceWorld.EntityToStableUUID;
            out.SceneRevision = sourceWorld.SceneRevision;
            out.ViewSceneRevision = sourceWorld.ViewSceneRevision;
            out.SceneInstanceID = sourceWorld.SceneInstanceID;
            out.SceneLifetimeEpoch = sourceWorld.SceneLifetimeEpoch;
            out.TotalEntities = sourceWorld.TotalEntities;

            if (!policy.AllowProbeSampling) {
                out.ReflectionProbes.clear();
            } else {
                out.ReflectionProbes = sourceWorld.ReflectionProbes;
            }
            auto copyFilteredVFX = [&](bool includeAllParticles) {
                for (const auto& batch : sourceWorld.VFX.Batches) {
                    if (!includeAllParticles && !batch.IncludeInReflectionCaptures) continue;
                    RenderVFXEmitterBatch dst = batch;
                    dst.ParticleOffset = static_cast<uint32_t>(out.VFX.Particles.size());
                    if (batch.ParticleOffset < sourceWorld.VFX.Particles.size()) {
                        const uint32_t avail = static_cast<uint32_t>(sourceWorld.VFX.Particles.size() - batch.ParticleOffset);
                        const uint32_t copyCount = std::min(batch.ParticleCount, avail);
                        out.VFX.Particles.insert(
                            out.VFX.Particles.end(),
                            sourceWorld.VFX.Particles.begin() + batch.ParticleOffset,
                            sourceWorld.VFX.Particles.begin() + batch.ParticleOffset + copyCount);
                        dst.ParticleCount = copyCount;
                    } else {
                        dst.ParticleCount = 0;
                    }
                    if (batch.HeaderIndex < sourceWorld.VFX.EmitterHeaders.size()) {
                        dst.HeaderIndex = static_cast<uint32_t>(out.VFX.EmitterHeaders.size());
                        out.VFX.EmitterHeaders.push_back(sourceWorld.VFX.EmitterHeaders[batch.HeaderIndex]);
                    }
                    out.VFX.Batches.push_back(std::move(dst));
                }
            };
            copyFilteredVFX(policy.IncludeParticles);
            if (policy.IncludeEditorOverlays) {
                out.DebugLines = sourceWorld.DebugLines;
            }

            if (!(policy.IncludeSelectedShadows && policy.IncludeDirectionalShadows)) {
                if (out.DirectionalLight.has_value()) {
                    out.DirectionalLight->CastsShadows = false;
                }
                for (auto& dl : out.AdditionalDirectionalLights) {
                    dl.CastsShadows = false;
                }
            }
            if (!(policy.IncludeSelectedShadows && policy.IncludeLocalShadows)) {
                for (auto& pl : out.PointLights) {
                    pl.Shadows.CastShadows = false;
                }
                for (auto& sl : out.SpotLights) {
                    sl.Shadows.CastShadows = false;
                }
            }

            std::unordered_set<uint64_t> excludedIds;
            if (policy.ExcludeEntityID != 0u) {
                excludedIds.insert(policy.ExcludeEntityID);
            }
            for (uint64_t id : policy.AdditionalExcludedEntityIDs) {
                if (id != 0u) {
                    excludedIds.insert(id);
                }
            }

            FilterCaptureSkins(
                sourceWorld.Skins, excludedIds, UUID(0),
                policy.IncludeOpaqueAndCutout, policy.IncludeTransparent, out.Skins);

            out.Meshes.reserve(sourceWorld.Meshes.size());
            out.MeshTable = sourceWorld.MeshTable;
            out.MaterialTable = sourceWorld.MaterialTable;
            out.SubmeshMaterialIndices = sourceWorld.SubmeshMaterialIndices;
            for (const auto& mesh : sourceWorld.Meshes) {
                if (mesh.EntityID != 0u && excludedIds.count(static_cast<uint64_t>(mesh.EntityID)) > 0u) {
                    continue;
                }
                const ResolvedSurface surface = MaterialResolver::Resolve(sourceWorld.GetMaterialRecord(mesh));
                const bool isTransparent =
                    (surface.Surface == SurfaceType::Transparent || surface.Surface == SurfaceType::Additive);
                if (isTransparent && !policy.IncludeTransparent) {
                    continue;
                }
                if (!isTransparent && !policy.IncludeOpaqueAndCutout) {
                    continue;
                }
                out.Meshes.push_back(mesh);
            }
            FilterCaptureDecals(sourceWorld.Decals, policy.IncludeEditorOverlays, out.Decals);

            return out;
        }

        uint32_t ComputePrefilterMipCount(uint32_t resolution) {
            if (resolution == 0u) {
                return 0u;
            }
            uint32_t chainDepth = 0u;
            for (uint32_t dim = resolution; dim > 0u; dim >>= 1u) {
                ++chainDepth;
            }
            return std::min(MaxPrefilterMipCount, std::max(1u, chainDepth));
        }

        float ComputePrefilterRoughness(uint32_t mip, uint32_t mipCount) {
            if (mipCount <= 1u || mip == 0u) {
                return 0.0f;
            }
            const uint32_t clampedMip = std::min(mip, mipCount - 1u);
            return std::clamp(
                static_cast<float>(clampedMip) / static_cast<float>(mipCount - 1u),
                0.0f, 1.0f);
        }

        bool ValidatePrefilterPolicy(const ReflectionPrefilterPolicy& policy, std::string* outReason) {
            if (policy.ColorFormat != nri::Format::RGBA16_SFLOAT) {
                SetReason(outReason, "reflection prefilter cubemap must use linear HDR RGBA16_FLOAT");
                return false;
            }
            const bool isPowerOfTwo = (policy.Resolution != 0u) && ((policy.Resolution & (policy.Resolution - 1u)) == 0u);
            if (policy.Resolution < MinResolution || policy.Resolution > MaxResolution || !isPowerOfTwo) {
                SetReason(outReason, "reflection prefilter resolution must be a power of two in [16, 1024]");
                return false;
            }
            uint32_t fullChainDepth = 0u;
            for (uint32_t dim = policy.Resolution; dim > 0u; dim >>= 1u) {
                ++fullChainDepth;
            }
            const uint32_t maxAllowedMips = std::min(MaxPrefilterMipCount, fullChainDepth);
            if (policy.MipCount == 0u || policy.MipCount > maxAllowedMips) {
                SetReason(outReason, "reflection prefilter mip count exceeds allowed [1, 5] cube chain");
                return false;
            }
            if (policy.SampleCount < MinPrefilterSampleCount || policy.SampleCount > MaxPrefilterSampleCount) {
                SetReason(outReason, "reflection prefilter sample count out of bounds [16, 1024]");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        uint64_t EstimateCubemapTextureBytes(
            uint32_t resolution,
            uint32_t mipCount,
            nri::Format colorFormat) {
            if (resolution == 0u || mipCount == 0u) {
                return 0ull;
            }
            const uint64_t bytesPerTexel = (colorFormat == nri::Format::RGBA32_SFLOAT) ? 16ull : 8ull;
            uint64_t totalTexelsPerFace = 0ull;
            uint32_t dim = resolution;
            for (uint32_t mip = 0u; mip < mipCount; ++mip) {
                totalTexelsPerFace += static_cast<uint64_t>(dim) * dim;
                dim = std::max(1u, dim >> 1u);
            }
            return totalTexelsPerFace * FaceCount * bytesPerTexel;
        }

        uint64_t EstimateDynamicProbeCacheBytes(
            uint32_t resolution,
            uint32_t mipCount,
            nri::Format colorFormat) {
            // Each dynamic probe generation owns both its raw source cubemap and its GGX prefiltered cubemap.
            return 2ull * EstimateCubemapTextureBytes(resolution, mipCount, colorFormat);
        }

        uint32_t ComputeOctahedralMip0Size(uint32_t cubeResolution) {
            const bool isPOT = (cubeResolution != 0u) && ((cubeResolution & (cubeResolution - 1u)) == 0u);
            if (!isPOT || cubeResolution > (MaxResolution * 2u)) {
                return 0u;
            }
            const uint32_t octSize = cubeResolution * 2u;
            return octSize >= MinOctahedralMipSize ? octSize : 0u;
        }

        uint32_t ComputeOctahedralMipCount(uint32_t octMip0FullSize, uint32_t requestedMaxMips) {
            const bool isPOT = (octMip0FullSize != 0u) && ((octMip0FullSize & (octMip0FullSize - 1u)) == 0u);
            if (!isPOT || octMip0FullSize < MinOctahedralMipSize || requestedMaxMips == 0u) {
                return 0u;
            }
            uint32_t usableMips = 0u;
            for (uint32_t dim = octMip0FullSize; dim >= MinOctahedralMipSize; dim >>= 1u) {
                ++usableMips;
            }
            return std::min({ usableMips, requestedMaxMips, MaxPrefilterMipCount });
        }

        uint64_t EstimateOctahedralTextureBytes(
            uint32_t octMip0FullSize,
            uint32_t mipCount,
            nri::Format colorFormat) {
            if (octMip0FullSize < MinOctahedralMipSize || mipCount == 0u) {
                return 0ull;
            }
            const uint64_t bytesPerTexel = (colorFormat == nri::Format::RGBA32_SFLOAT) ? 16ull : 8ull;
            uint64_t totalTexels = 0ull;
            uint32_t dim = octMip0FullSize;
            for (uint32_t mip = 0u; mip < mipCount; ++mip) {
                totalTexels += static_cast<uint64_t>(dim) * dim;
                dim = std::max(MinOctahedralMipSize, dim >> 1u);
            }
            return totalTexels * bytesPerTexel;
        }

        uint64_t EstimateOctahedralProbeCacheBytes(
            uint32_t cubeResolution,
            uint32_t cubeMipCount,
            nri::Format colorFormat) {
            const uint32_t octMip0 = ComputeOctahedralMip0Size(cubeResolution);
            const uint32_t octMips = ComputeOctahedralMipCount(octMip0, cubeMipCount);
            return EstimateOctahedralTextureBytes(octMip0, octMips, colorFormat);
        }

        ReflectionProbeStorageMode ResolveProbeEffectiveStorageMode(
            const RenderBackendPolicy& backendPolicy,
            const SceneRenderSettings& settings,
            const RenderReflectionProbe& probe,
            std::string* outFallbackReason) {
            if (outFallbackReason) outFallbackReason->clear();
            const bool backendSupportsOct = backendPolicy.Supports(BackendFeature::OctahedralProbes);
            const bool requestedOct =
                (settings.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral) ||
                (settings.ProbeStorageMode == ReflectionProbeStorageMode::Auto &&
                 probe.StorageMode == ReflectionProbeStorageMode::Octahedral);

            if (!backendSupportsOct) {
                if (outFallbackReason && (requestedOct || probe.StorageMode == ReflectionProbeStorageMode::Octahedral)) {
                    *outFallbackReason = "octahedral_unavailable_on_backend";
                }
                return ReflectionProbeStorageMode::Cubemap;
            }

            // Global Cubemap policy forces Cubemap storage across all probes for baseline/A-B parity.
            if (settings.ProbeStorageMode == ReflectionProbeStorageMode::Cubemap) {
                if (outFallbackReason && probe.StorageMode == ReflectionProbeStorageMode::Octahedral) {
                    *outFallbackReason = "global_settings_cubemap_override";
                }
                return ReflectionProbeStorageMode::Cubemap;
            }

            // Per-probe Cubemap override keeps individual probes in Cubemap mode even when global policy is Octahedral.
            if (probe.StorageMode == ReflectionProbeStorageMode::Cubemap) {
                return ReflectionProbeStorageMode::Cubemap;
            }

            if (requestedOct) {
                return ReflectionProbeStorageMode::Octahedral;
            }

            // Auto settings + Auto per-probe follows view route decision (Cubemap before M24-B2.2 promotion).
            ViewRoutePolicyInput routeInput{};
            routeInput.ViewKind = RenderViewKind::Main;
            const auto route = ResolveEffectiveViewRoute(backendPolicy, settings, routeInput);
            if (route.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral) {
                return ReflectionProbeStorageMode::Octahedral;
            }
            return ReflectionProbeStorageMode::Cubemap;
        }

        bool ComputeLRUCacheEvictionPlan(
            const std::vector<CaptureCacheSlotInfo>& entries,
            uint64_t budgetBytes,
            uint64_t incomingBytes,
            std::vector<std::string>* outEvictKeys,
            std::string* outReason) {
            if (outEvictKeys) outEvictKeys->clear();
            if (incomingBytes > budgetBytes) {
                SetReason(outReason, "single dynamic probe capture exceeds cache budget");
                return false;
            }

            uint64_t totalExistingBytes = 0ull;
            std::vector<const CaptureCacheSlotInfo*> evictable;
            evictable.reserve(entries.size());
            for (const auto& entry : entries) {
                totalExistingBytes += entry.ByteSize;
                if (!entry.PinProtected) {
                    evictable.push_back(&entry);
                }
            }

            if (totalExistingBytes + incomingBytes <= budgetBytes) {
                SetReason(outReason, "");
                return true;
            }

            std::sort(evictable.begin(), evictable.end(),
                [](const CaptureCacheSlotInfo* a, const CaptureCacheSlotInfo* b) {
                    if (a->LastUsedSequence != b->LastUsedSequence) {
                        return a->LastUsedSequence < b->LastUsedSequence;
                    }
                    return a->ProbeKey < b->ProbeKey;
                });

            uint64_t currentBytes = totalExistingBytes;
            for (const CaptureCacheSlotInfo* candidate : evictable) {
                if (currentBytes + incomingBytes <= budgetBytes) {
                    break;
                }
                currentBytes = (candidate->ByteSize <= currentBytes) ? (currentBytes - candidate->ByteSize) : 0ull;
                if (outEvictKeys) {
                    outEvictKeys->push_back(candidate->ProbeKey);
                }
            }

            if (currentBytes + incomingBytes > budgetBytes) {
                if (outEvictKeys) outEvictKeys->clear();
                SetReason(outReason, "insufficient evictable cache capacity under active pins");
                return false;
            }
            SetReason(outReason, "");
            return true;
        }

        std::vector<ScheduledCaptureAllocation> ComputeFrameCaptureSchedule(
            const std::vector<ScheduledCaptureWork>& queue,
            uint32_t maxProbesPerFrame,
            uint32_t maxFacesPerFrame) {
            std::vector<ScheduledCaptureAllocation> plan;
            if (queue.empty() || maxProbesPerFrame == 0u || maxFacesPerFrame == 0u) {
                return plan;
            }

            std::vector<ScheduledCaptureWork> ordered = queue;
            std::stable_sort(ordered.begin(), ordered.end(),
                [](const ScheduledCaptureWork& a, const ScheduledCaptureWork& b) {
                    return a.PriorityScore > b.PriorityScore;
                });

            uint32_t remainingFacesBudget = maxFacesPerFrame;
            for (const auto& item : ordered) {
                if (plan.size() >= maxProbesPerFrame || remainingFacesBudget == 0u) {
                    break;
                }
                if (item.RemainingFaces == 0u) {
                    continue;
                }
                const uint32_t facesToRun = std::min(item.RemainingFaces, remainingFacesBudget);
                plan.push_back(ScheduledCaptureAllocation{item.ProbeKey, facesToRun});
                remainingFacesBudget -= facesToRun;
            }
            return plan;
        }
    } // namespace ReflectionCaptureContract

    namespace SSRRaymarchContract {

        glm::vec3 ComputeSpecularF0(const glm::vec3& baseColor, float metallic) {
            const float m = std::clamp(metallic, 0.0f, 1.0f);
            const glm::vec3 safeBase = glm::max(baseColor, glm::vec3(0.0f));
            return glm::mix(glm::vec3(0.04f), safeBase, m);
        }
    } // namespace SSRRaymarchContract

    namespace AreaLightLTCContract {

        namespace {
#define LTC_UINT3 glm::uvec3
#include "../../Resources/Shaders/LTCTables.inc"
#undef LTC_UINT3
        }

        glm::vec4 EvaluateLTC1GridPoint(uint32_t roughIdx, uint32_t viewIdx) {
            const auto p = kLTCPacked[std::min(viewIdx, kTableDim - 1u) * kTableDim + std::min(roughIdx, kTableDim - 1u)];
            return glm::vec4(glm::unpackHalf2x16(p.x), glm::unpackHalf2x16(p.y));
        }

        glm::vec4 EvaluateLTC2GridPoint(uint32_t roughIdx, uint32_t viewIdx) {
            const auto p = kLTCPacked[std::min(viewIdx, kTableDim - 1u) * kTableDim + std::min(roughIdx, kTableDim - 1u)];
            return glm::vec4(glm::unpackHalf2x16(p.z), 0.0f, 0.0f);
        }

        LTCTables BuildValidatedLTCTables() {
            LTCTables out;
            for (uint32_t iy = 0; iy < kTableDim; ++iy) {
                for (uint32_t ix = 0; ix < kTableDim; ++ix) {
                    const size_t idx = static_cast<size_t>(iy) * kTableDim + ix;
                    out.LTC1[idx] = EvaluateLTC1GridPoint(ix, iy);
                    out.LTC2[idx] = EvaluateLTC2GridPoint(ix, iy);
                }
            }
            return out;
        }

        bool ValidateLTCTables(const LTCTables& tables, std::string* outReason) {
            for (uint32_t iy = 0; iy < kTableDim; ++iy) {
                for (uint32_t ix = 0; ix < kTableDim; ++ix) {
                    const size_t idx = static_cast<size_t>(iy) * kTableDim + ix;
                    const glm::vec4& l1 = tables.LTC1[idx];
                    const glm::vec4& l2 = tables.LTC2[idx];
                    for (int c = 0; c < 4; ++c) {
                        if (!std::isfinite(l1[c]) || !std::isfinite(l2[c])) {
                            if (outReason) *outReason = "non-finite LTC table entry";
                            return false;
                        }
                    }
                    const float det = l1.x * l1.w - l1.y * l1.z;
                    if (!std::isfinite(det) || det <= 0.0f) {
                        if (outReason) *outReason = "singular or inverted LTC1 transform matrix";
                        return false;
                    }
                    if (l2.x <= 0.0f || l2.x > 1.02f || l2.y < 0.0f || l2.y > 1.0001f) {
                        if (outReason) *outReason = "LTC2 directional albedo out of physical [0, 1] bounds";
                        return false;
                    }
                }
            }
            // A GGX fit at roughness=1 is not a diffuse identity transform.
            // Accuracy is checked against independent GGX quadrature in contract tests.
            if (outReason) outReason->clear();
            return true;
        }

    } // namespace AreaLightLTCContract

    // =========================================================================
    // 9. Planar Reflection Surface, Mirrored Camera & Clipping Contracts (M15-U5-46)
    // =========================================================================
} // namespace Kite
