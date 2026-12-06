#include "RenderContractsInternal.hpp"

namespace Kite {
    // =========================================================================
    // 10. Volumetric Froxel Fog Resources, Depth Slice & Tier Contracts (M15-U6-A)
    // =========================================================================
    namespace FroxelFogContract {

        namespace {
            static_assert(static_cast<uint8_t>(FroxelFogQuality::High) == RHI::RHIViewTargets::DefaultFroxelQualityTier);
            static_assert(static_cast<uint8_t>(FroxelFogQuality::Ultra) == RHI::RHIViewTargets::MaxFroxelQualityTier);

            uint8_t ResolveQualityTier(FroxelFogQuality quality) {
                const auto tier = static_cast<uint8_t>(quality);
                return tier <= RHI::RHIViewTargets::MaxFroxelQualityTier
                    ? tier : RHI::RHIViewTargets::DefaultFroxelQualityTier;
            }

        }

        uint32_t GetQualityTierCount() {
            return RHI::RHIViewTargets::MaxFroxelQualityTier + 1u;
        }

        const RHI::RHIFroxelTierSpec& GetTierSpec(FroxelFogQuality quality) {
            return *RHI::RHIViewTargets::GetFroxelTierSpec(ResolveQualityTier(quality));
        }

        RHI::RHIFroxelGridExtent ComputeGridExtent(uint32_t viewWidth, uint32_t viewHeight, FroxelFogQuality quality) {
            const auto index = static_cast<uint32_t>(quality);
            if (index > RHI::RHIViewTargets::MaxFroxelQualityTier) return {};
            return RHI::RHIViewTargets::ComputeFroxelGridExtent(viewWidth, viewHeight, static_cast<uint8_t>(index));
        }

        bool ResolveDepthRange(float nearDistance, float maxDistance, float& outNear, float& outFar) {
            if (!std::isfinite(nearDistance) || !std::isfinite(maxDistance)) return false;
            if (nearDistance < MinNearDistance || maxDistance <= nearDistance || maxDistance > MaxAllowedDistance) {
                return false;
            }
            // Each half-slice step must exceed one float ULP so both boundaries
            // and centers remain distinct, even at the highest depth resolution.
            static const double minDepthRatio = std::pow(
                1.0 + std::numeric_limits<float>::epsilon(), 2u * GetTierSpec(FroxelFogQuality::Ultra).Limit.Depth);
            if (static_cast<double>(maxDistance) <= static_cast<double>(nearDistance) * minDepthRatio) return false;
            outNear = nearDistance;
            outFar = maxDistance;
            return true;
        }

        FroxelMemoryBudget EstimateMemoryBudget(uint32_t viewWidth, uint32_t viewHeight, FroxelFogQuality quality, bool queryDevice) {
            FroxelMemoryBudget budget;
            budget.Extent = ComputeGridExtent(viewWidth, viewHeight, quality);
            if (!budget.Extent.Width || !budget.Extent.Height || !budget.Extent.Depth) {
                budget.AllocatedVolumeCount = 0u;
                return budget;
            }
            budget.FroxelCount = static_cast<uint64_t>(budget.Extent.Width) *
                                 static_cast<uint64_t>(budget.Extent.Height) *
                                 static_cast<uint64_t>(budget.Extent.Depth);
            budget.VolumeBytesPerTexture = budget.FroxelCount * BytesPerFroxelRGBA16F;
            budget.AllocatedVolumeCount = VolumeCount;
            budget.TotalLogicalBytes = budget.VolumeBytesPerTexture * static_cast<uint64_t>(VolumeCount);

            if (queryDevice && RHI::RHIDevice::Get().CanCreateResources()) {
                nri::MemoryDesc memDesc{};
                const auto texDesc = RHI::RHITextureDesc::StorageTexture3D(
                    budget.Extent.Width, budget.Extent.Height, budget.Extent.Depth,
                    RHI::RHITextureFormat::RGBA16_FLOAT, "FroxelBudgetProbe");
                if (RHI::RHITexture::QueryMemoryRequirements(texDesc, memDesc) && memDesc.size > 0u) {
                    budget.DeviceQueryAvailable = true;
                    budget.DeviceBytesPerTexture = memDesc.size;
                    budget.DeviceAllocationAlignment = memDesc.alignment;
                    budget.TotalDeviceReportedBytes = memDesc.size * static_cast<uint64_t>(VolumeCount);
                }
            }
            return budget;
        }

        bool ValidateResourcePolicy(const RHI::RHIViewTargetDesc& desc, const FroxelFogResourcePolicy& policy, std::string* outReason) {
            auto fail = [&](std::string msg) {
                if (outReason) *outReason = std::move(msg);
                return false;
            };
            if (!desc.Width || !desc.Height) return fail("View extent must be non-zero for froxel resources");
            if (!desc.RenderAuxiliary) return fail("Froxel resources require auxiliary view targets");
            if (!desc.EnableDepth || desc.Samples != 1u) return fail("Froxel resources require single-sample depth");
            if (desc.FroxelQuality > RHI::RHIViewTargets::MaxFroxelQualityTier) {
                return fail("Froxel quality tier is out of supported range [0..3]");
            }
            float nearZ = 0.0f, farZ = 0.0f;
            if (!ResolveDepthRange(policy.NearDistance, policy.MaxDistance, nearZ, farZ)) {
                return fail("Froxel depth range [near, max] is invalid or non-finite");
            }
            const auto budget = EstimateMemoryBudget(desc.Width, desc.Height, static_cast<FroxelFogQuality>(desc.FroxelQuality), false);
            if (!budget.FroxelCount || !budget.TotalLogicalBytes) {
                return fail("Computed froxel grid extent is empty");
            }
            if (policy.MaxBudgetBytes > 0u && budget.TotalLogicalBytes > policy.MaxBudgetBytes) {
                return fail("Froxel logical VRAM budget exceeds configured limit");
            }
            if (outReason) outReason->clear();
            return true;
        }

        namespace {
            float SanitizeNonNegative(float value) {
                return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
            }

            glm::vec3 SanitizeNonNegativeVec3(const glm::vec3& value) {
                return { SanitizeNonNegative(value.x), SanitizeNonNegative(value.y), SanitizeNonNegative(value.z) };
            }

            float EffectiveDensity(float density, float intensity) {
                constexpr double maxHalf = 65504.0;
                return static_cast<float>(std::min(maxHalf,
                    static_cast<double>(SanitizeNonNegative(density)) * SanitizeNonNegative(intensity)));
            }

            bool ResolveMediaDepthRange(const SceneRenderSettings& settings, const RenderVolumetricFog* authored,
                                        float& nearZ, float& farZ, bool& usedFallback) {
                usedFallback = false;
                if (authored && authored->Enabled) {
                    if (ResolveDepthRange(settings.FogNearDistance, authored->MaxDistance, nearZ, farZ))
                        return true;
                    usedFallback = true;
                }
                return ResolveDepthRange(settings.FogNearDistance, settings.FogMaxDistance, nearZ, farZ);
            }

            void AppendDiagnostic(std::string& dst, std::string_view msg) {
                if (msg.empty()) return;
                if (!dst.empty()) dst += "; ";
                dst.append(msg);
            }

        }

        void ResolveViewTargetOptions(const SceneRenderSettings& settings, bool isSubCapture, bool hasDepth,
                                      bool& outEnable, uint8_t& outQuality, const RenderVolumetricFog* authored) {
            float nearZ = 0.0f, farZ = 0.0f;
            bool usedFallback = false;
            outEnable = settings.EnableVolumetricFog && !isSubCapture && hasDepth && settings.MSAASamples == 1u &&
                ResolveMediaDepthRange(settings, authored, nearZ, farZ, usedFallback);
            outQuality = outEnable ? ResolveQualityTier(settings.FogQuality) : RHI::RHIViewTargets::DefaultFroxelQualityTier;
        }

        bool RequiresLinearColor(const SceneRenderSettings& settings, const RenderVolumetricFog* authored) {
            return authored && authored->Enabled
                ? EffectiveDensity(authored->Density, authored->Intensity) > 0.0f
                : EffectiveDensity(settings.FogDensity, 1.0f) > 0.0f;
        }

        FroxelMediaState ResolveMediaState(const RenderWorld& world,
                                           const SceneRenderSettings& settings,
                                           const LightingFrame& lightingFrame) {
            FroxelMediaState state;
            const bool useWorld = world.VolumetricFog && world.VolumetricFog->Enabled;
            state.FromWorldComponent = useWorld;

            const float rawDensity = useWorld ? world.VolumetricFog->Density : settings.FogDensity;
            const float rawFalloff = useWorld ? world.VolumetricFog->HeightFalloff : settings.FogHeightFalloff;
            const float rawAsymmetry = useWorld ? world.VolumetricFog->ScatteringAsymmetry : settings.FogScattering;
            const glm::vec3 rawColor = useWorld ? world.VolumetricFog->Color : settings.FogColor;
            const float rawIntensity = useWorld ? world.VolumetricFog->Intensity : 1.0f;
            state.Density = SanitizeNonNegative(rawDensity);
            state.HeightFalloff = SanitizeNonNegative(rawFalloff);
            state.ScatteringAsymmetry = std::isfinite(rawAsymmetry)
                ? std::clamp(rawAsymmetry, -MaxAsymmetry, MaxAsymmetry) : 0.0f;
            state.Albedo = glm::min(SanitizeNonNegativeVec3(rawColor), glm::vec3(1.0f));
            state.Intensity = SanitizeNonNegative(rawIntensity);
            state.EffectiveBaseDensity = EffectiveDensity(state.Density, state.Intensity);

            bool usedFallback = false;
            if (!ResolveMediaDepthRange(settings, useWorld ? &*world.VolumetricFog : nullptr,
                                        state.NearDistance, state.MaxDistance, usedFallback)) {
                state.Diagnostic = "froxel_fog_disabled:invalid_depth_range";
                return state;
            }
            if (usedFallback) {
                state.AuthoredMaxDistanceInvalidFallback = true;
                AppendDiagnostic(state.Diagnostic, "froxel_fog_depth_fallback: invalid authored VolumetricFog MaxDistance");
            }
            state.Valid = true;

            const bool authoredSun = (lightingFrame.DirectionalCount > 0u) && world.DirectionalLight.has_value();
            if (authoredSun && std::isfinite(lightingFrame.Sun.Illuminance) && lightingFrame.Sun.Illuminance > 0.0f) {
                const float lenSq = glm::dot(lightingFrame.Sun.Direction, lightingFrame.Sun.Direction);
                if (std::isfinite(lenSq) && lenSq > 1e-12f) {
                    state.HasDirectionalSun = true;
                    state.SunDirectionToLight = lightingFrame.Sun.Direction * (1.0f / std::sqrt(lenSq));
                    state.SunRadiance = SanitizeNonNegativeVec3(lightingFrame.Sun.Color) *
                        (lightingFrame.Sun.Illuminance * DirectLuxToRadiance);
                }
            }

            const auto hasPositiveColor = [](const glm::vec3& c) {
                const glm::vec3 s = SanitizeNonNegativeVec3(c);
                return s.r > 0.0f || s.g > 0.0f || s.b > 0.0f;
            };
            for (uint32_t i = 0u; i < std::min<uint32_t>(lightingFrame.PointCount, MaxLightingPointLights); ++i) {
                const auto& p = lightingFrame.PointLights[i];
                const bool geomOk = p.Directional ? (glm::dot(p.Position, p.Position) > 1e-12f) : (std::isfinite(p.Radius) && p.Radius > 0.0f);
                if (geomOk && std::isfinite(p.Intensity) && p.Intensity > 0.0f && hasPositiveColor(p.Color)) {
                    state.HasLocalLight = true;
                    break;
                }
            }
            if (!state.HasLocalLight) {
                for (uint32_t i = 0u; i < std::min<uint32_t>(lightingFrame.SpotCount, MaxLightingSpotLights); ++i) {
                    const auto& s = lightingFrame.SpotLights[i];
                    if (std::isfinite(s.Range) && s.Range > 0.0f && std::isfinite(s.Intensity) && s.Intensity > 0.0f && hasPositiveColor(s.Color)) {
                        state.HasLocalLight = true;
                        break;
                    }
                }
            }
            if (!state.HasLocalLight) {
                for (uint32_t i = 0u; i < std::min<uint32_t>(lightingFrame.RectCount, MaxLightingRectLights); ++i) {
                    const auto& r = lightingFrame.RectLights[i];
                    if (std::isfinite(r.Range) && r.Range > 1e-3f && std::isfinite(r.SignedIntensity) && std::abs(r.SignedIntensity) > 0.0f && hasPositiveColor(r.Color)) {
                        state.HasLocalLight = true;
                        break;
                    }
                }
            }

            if (std::isfinite(lightingFrame.Sun.AmbientIntensity) && lightingFrame.Sun.AmbientIntensity > 0.0f) {
                const glm::vec3 amb = SanitizeNonNegativeVec3(lightingFrame.Sun.AmbientColor) * lightingFrame.Sun.AmbientIntensity;
                if (amb.r > 0.0f || amb.g > 0.0f || amb.b > 0.0f) {
                    state.HasAmbientLight = true;
                    state.AmbientRadiance = amb;
                }
            }

            if (!state.HasDirectionalSun) {
                AppendDiagnostic(state.Diagnostic,
                    state.HasLocalLight || state.HasAmbientLight
                        ? "froxel_fog_no_directional_sun: scattering uses authored local or environment radiance"
                        : "froxel_fog_no_directional_sun: unlit scattering uses zero radiance");
            }
            if (!state.HasAnyLighting()) {
                AppendDiagnostic(state.Diagnostic,
                    "froxel_fog_unlit_extinction_only: zero in-scattering with Beer-Lambert extinction preserved");
            }
            return state;
        }

    } // namespace FroxelFogContract

    namespace DDGIContract {
        namespace {
            bool IsFiniteVec3(const glm::vec3& v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }
        }

        RHI::RHIDDGIAtlasExtent ComputeAtlasExtent(const glm::ivec3& dims, uint32_t cascadeCount) {
            if (dims.x <= 0 || dims.y <= 0 || dims.z <= 0) return {};
            return RHI::RHIViewTargets::ComputeDDGIAtlasExtent(
                static_cast<uint32_t>(dims.x),
                static_cast<uint32_t>(dims.y),
                static_cast<uint32_t>(dims.z),
                cascadeCount);
        }

        int32_t PositiveMod(int32_t value, int32_t modulus) {
            if (modulus <= 0) return 0;
            const int32_t rem = value % modulus;
            return rem < 0 ? (rem + modulus) : rem;
        }

        glm::ivec3 PositiveMod3(const glm::ivec3& value, const glm::ivec3& dims) {
            return {
                PositiveMod(value.x, dims.x),
                PositiveMod(value.y, dims.y),
                PositiveMod(value.z, dims.z)
            };
        }

        uint32_t ResolveEffectiveCascadeCount(const RenderDDGIProbeGrid& grid, std::string* outClampReason) {
            if (outClampReason) outClampReason->clear();
            const uint32_t requested = static_cast<uint32_t>(std::clamp(grid.CascadeCount, 1, static_cast<int>(MaxCascades)));
            if (grid.GridDimensions.x <= 0 || grid.GridDimensions.y <= 0 || grid.GridDimensions.z <= 0) {
                return 1u;
            }
            const uint32_t maxProbes = std::clamp(static_cast<uint32_t>(grid.MaxProbesPerFrame), 1u, HardMaxProbesPerFrame);
            for (uint32_t c = requested; c >= 1u; --c) {
                const auto extent = ComputeAtlasExtent(grid.GridDimensions, c);
                if (!extent.Valid) continue;
                const auto budget = EstimateMemoryBudget(grid.GridDimensions, maxProbes, false, c);
                if (budget.TotalLogicalBytes <= MaxAtlasBudgetBytes) {
                    if (c < requested && outClampReason) {
                        *outClampReason = "DDGI cascades clamped from " + std::to_string(requested) +
                            " to " + std::to_string(c) + " within 64 MiB atlas budget";
                    }
                    return c;
                }
            }
            if (requested > 1u && outClampReason) {
                *outClampReason = "DDGI cascades clamped from " + std::to_string(requested) +
                    " to 1 within 64 MiB atlas budget";
            }
            return 1u;
        }

        glm::vec3 ComputeCascadeSpacing(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx) {
            const float scale = std::isfinite(grid.CascadeSpacingScale)
                ? std::clamp(grid.CascadeSpacingScale, 1.5f, 8.0f)
                : 3.0f;
            const uint32_t clampedIdx = std::min(cascadeIdx, MaxCascades - 1u);
            const float factor = std::pow(scale, static_cast<float>(clampedIdx));
            return glm::max(grid.GridSpacing, glm::vec3(0.05f)) * factor;
        }

        glm::ivec3 ComputeCascadeOriginCell(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx, const glm::vec3& cameraPos) {
            if (!grid.FollowCamera) {
                return glm::ivec3(0);
            }
            const glm::vec3 spacing = ComputeCascadeSpacing(grid, cascadeIdx);
            const glm::vec3 halfSpanCells = glm::vec3(glm::max(grid.GridDimensions - 1, glm::ivec3(0))) * 0.5f;
            const glm::vec3 idealCellOrigin = (cameraPos - grid.GridOrigin) / spacing - halfSpanCells;
            return glm::ivec3(glm::round(idealCellOrigin));
        }

        glm::vec3 ComputeCascadeWorldOrigin(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx, const glm::vec3& cameraPos) {
            const glm::vec3 spacing = ComputeCascadeSpacing(grid, cascadeIdx);
            const glm::ivec3 originCell = ComputeCascadeOriginCell(grid, cascadeIdx, cameraPos);
            return grid.GridOrigin + glm::vec3(originCell) * spacing;
        }

        glm::ivec3 ComputeToroidalStorageCoord(const glm::ivec3& localCoord, const glm::ivec3& scrollOffset, const glm::ivec3& dims) {
            return PositiveMod3(localCoord + scrollOffset, dims);
        }

        uint32_t PackUpdateBatchSlot(uint32_t globalProbeIdx, uint32_t cascadeIdx, bool resetSlot) {
            return (globalProbeIdx & 0xFFFFu) |
                   ((cascadeIdx & 0x3u) << 16u) |
                   (resetSlot ? (1u << 18u) : 0u);
        }

        DDGIScrollStep EvaluateCascadeScrollStep(
            const RenderDDGIProbeGrid& grid,
            uint32_t cascadeCount,
            const glm::vec3& cameraPos,
            const DDGIHistoryFrame& previous) {
            DDGIScrollStep step{};
            const uint32_t activeCascades = std::clamp(cascadeCount, 1u, MaxCascades);
            const glm::ivec3 dims = glm::max(grid.GridDimensions, glm::ivec3(1));
            for (uint32_t c = 0u; c < activeCascades; ++c) {
                const glm::ivec3 newOriginCell = ComputeCascadeOriginCell(grid, c, cameraPos);
                step.OriginCell[c] = newOriginCell;
                const bool hasPrev = previous.Valid && previous.CascadeCount == activeCascades &&
                    c < previous.Cascades.size() && previous.Cascades[c].Initialized;
                if (!hasPrev) {
                    step.ScrollOffset[c] = PositiveMod3(newOriginCell, dims);
                    step.DeltaCell[c] = glm::ivec3(0);
                    step.FullReset[c] = true;
                    step.AnyInvalidation = true;
                    continue;
                }
                const glm::ivec3 delta = newOriginCell - previous.Cascades[c].OriginCell;
                step.DeltaCell[c] = delta;
                step.ScrollOffset[c] = PositiveMod3(previous.Cascades[c].ScrollOffset + delta, dims);
                if (std::abs(delta.x) >= dims.x || std::abs(delta.y) >= dims.y || std::abs(delta.z) >= dims.z) {
                    step.FullReset[c] = true;
                    step.AnyInvalidation = true;
                } else if (delta.x != 0 || delta.y != 0 || delta.z != 0) {
                    step.AnyInvalidation = true;
                }
            }
            return step;
        }

        bool ValidateGrid(const RenderDDGIProbeGrid& grid, std::string* outReason) {
            auto fail = [&](const char* msg) {
                if (outReason) *outReason = msg;
                return false;
            };
            if (!std::isfinite(grid.EnergyMultiplier) || grid.EnergyMultiplier < 0.0f)
                return fail("DDGI energy multiplier must be finite and non-negative");
            if (!IsFiniteVec3(grid.GridOrigin) || !IsFiniteVec3(grid.GridSpacing) ||
                grid.GridSpacing.x <= 0.0f || grid.GridSpacing.y <= 0.0f || grid.GridSpacing.z <= 0.0f)
                return fail("DDGI grid origin/spacing must be finite with strictly positive spacing");
            if (grid.GridDimensions.x <= 0 || grid.GridDimensions.y <= 0 || grid.GridDimensions.z <= 0)
                return fail("DDGI grid dimensions must be strictly positive");
            if (grid.CascadeCount < 1 || grid.CascadeCount > static_cast<int>(MaxCascades))
                return fail("DDGI cascade count must be in [1, 3]");
            if (!std::isfinite(grid.CascadeSpacingScale) || grid.CascadeSpacingScale < 1.0f || grid.CascadeSpacingScale > 8.0f)
                return fail("DDGI cascade spacing scale must be in [1.0, 8.0]");
            if (!std::isfinite(grid.CascadeBlendFraction) || grid.CascadeBlendFraction <= 0.0f || grid.CascadeBlendFraction > 0.49f)
                return fail("DDGI cascade blend fraction must be in (0, 0.49]");
            if (!std::isfinite(grid.RelocationMinFrontfaceDist) || grid.RelocationMinFrontfaceDist < 0.0f)
                return fail("DDGI relocation min frontface distance must be finite and non-negative");
            if (!std::isfinite(grid.RelocationMaxOffsetFraction) || grid.RelocationMaxOffsetFraction < 0.0f || grid.RelocationMaxOffsetFraction > 0.49f)
                return fail("DDGI relocation max offset fraction must be in [0, 0.49]");
            const auto singleExtent = ComputeAtlasExtent(grid.GridDimensions, 1u);
            if (!singleExtent.Valid)
                return fail("DDGI grid exceeds bounded probe/atlas budget (max 16384 probes, max 8192 atlas extent)");
            if (!std::isfinite(grid.Hysteresis) || grid.Hysteresis < 0.0f || grid.Hysteresis > 0.99f)
                return fail("DDGI hysteresis must be in [0, 0.99]");
            if (!std::isfinite(grid.ViewBias) || grid.ViewBias < 0.0f ||
                !std::isfinite(grid.NormalBias) || grid.NormalBias < 0.0f)
                return fail("DDGI view and normal bias must be finite and non-negative");
            if (!std::isfinite(grid.UpdateFraction) || grid.UpdateFraction <= 0.0f || grid.UpdateFraction > 1.0f)
                return fail("DDGI update fraction must be in (0, 1]");
            if (grid.MaxProbesPerFrame <= 0)
                return fail("DDGI max probes per frame must be positive");
            if (outReason) outReason->clear();
            return true;
        }

        glm::ivec3 ProbeIndexToCoord(uint32_t probeIndex, const glm::ivec3& dims) {
            if (dims.x <= 0 || dims.y <= 0 || dims.z <= 0) return {0, 0, 0};
            const uint32_t dx = static_cast<uint32_t>(dims.x);
            const uint32_t dz = static_cast<uint32_t>(dims.z);
            const uint32_t plane = dx * dz;
            const uint32_t iy = probeIndex / plane;
            const uint32_t rem = probeIndex % plane;
            const uint32_t iz = rem / dx;
            const uint32_t ix = rem % dx;
            return { static_cast<int>(ix), static_cast<int>(iy), static_cast<int>(iz) };
        }

        uint32_t ProbeCoordToIndex(const glm::ivec3& coord, const glm::ivec3& dims) {
            const glm::ivec3 c = glm::clamp(coord, glm::ivec3(0), glm::max(dims - 1, glm::ivec3(0)));
            return static_cast<uint32_t>((c.y * dims.z + c.z) * dims.x + c.x);
        }

        glm::vec3 ProbeCoordToWorldPos(const glm::ivec3& coord, const RenderDDGIProbeGrid& grid) {
            return grid.GridOrigin + glm::vec3(coord) * grid.GridSpacing;
        }

        glm::vec3 ProbeIndexToWorldPos(uint32_t probeIndex, const RenderDDGIProbeGrid& grid) {
            return ProbeCoordToWorldPos(ProbeIndexToCoord(probeIndex, grid.GridDimensions), grid);
        }

        glm::ivec2 ProbeIndexToAtlasTile(uint32_t probeIndex, uint32_t atlasCols) {
            const uint32_t cols = std::max(1u, atlasCols);
            return { static_cast<int>(probeIndex % cols), static_cast<int>(probeIndex / cols) };
        }

        void ComputeCaptureScratchLayout(uint32_t maxProbesPerFrame, uint32_t& outCols, uint32_t& outRows,
                                         uint32_t& outWidth, uint32_t& outHeight) {
            const uint32_t probes = std::clamp(maxProbesPerFrame, 1u, HardMaxProbesPerFrame);
            const uint32_t totalFaces = probes * FacesPerProbe;
            // Arrange probes cleanly in 4 probe-rows of 6 faces when >= 4 probes, else 1 row per probe
            outCols = probes >= 4u ? 24u : FacesPerProbe * probes;
            outRows = (totalFaces + outCols - 1u) / outCols;
            outWidth = outCols * CaptureFaceResolution;
            outHeight = outRows * CaptureFaceResolution;
        }

        glm::ivec2 CaptureSlotToTile(uint32_t probeSlot, uint32_t faceIndex, uint32_t captureCols) {
            const uint32_t cols = std::max(1u, captureCols);
            const uint32_t linearFace = probeSlot * FacesPerProbe + (faceIndex % FacesPerProbe);
            return { static_cast<int>(linearFace % cols), static_cast<int>(linearFace / cols) };
        }

        uint32_t ComputeStaggeredUpdateCount(uint32_t probeCount, float updateFraction,
                                             uint32_t maxProbesPerFrame, bool resetSeed) {
            if (probeCount == 0u) return 0u;
            const uint32_t hardCap = std::clamp(maxProbesPerFrame, 1u, HardMaxProbesPerFrame);
            const float fraction = std::isfinite(updateFraction) ? std::clamp(updateFraction, 0.01f, 1.0f) : DefaultUpdateFraction;
            if (resetSeed && probeCount <= hardCap) return probeCount;
            const uint32_t desired = std::max(1u, static_cast<uint32_t>(std::ceil(static_cast<double>(probeCount) * fraction)));
            return std::min({ probeCount, hardCap, desired });
        }

        float ComputeProbeMaxDistance(const glm::vec3& gridSpacing) {
            const glm::vec3 safeSpacing = glm::max(gridSpacing, glm::vec3(0.05f));
            return std::clamp(glm::length(safeSpacing) * 1.75f, 4.0f, 120.0f);
        }

        uint64_t ComputeStateHash(const RenderWorld& world, const SceneRenderSettings& settings) {
            uint64_t hash = 1469598103934665603ull;
            const auto mixBytes = [&](const void* data, size_t size) {
                const auto* ptr = static_cast<const uint8_t*>(data);
                for (size_t i = 0; i < size; ++i) {
                    hash ^= ptr[i];
                    hash *= 1099511628211ull;
                }
            };
            const auto mixVal = [&](const auto& v) { mixBytes(&v, sizeof(v)); };
            mixVal(settings.EnableShadows);
            mixVal(settings.EnableSkybox);
            if (world.DDGIProbeGrid) {
                const auto& g = *world.DDGIProbeGrid;
                mixVal(g.Enabled);
                mixVal(g.GridDimensions);
                mixVal(g.GridSpacing);
                mixVal(g.GridOrigin);
                mixVal(g.CascadeCount);
                mixVal(g.CascadeSpacingScale);
                mixVal(g.FollowCamera);
                mixVal(g.EnableProbeRelocation);
                mixVal(g.EnableProbeClassification);
                mixVal(g.BackendMode);
            }
            // Recapture moving geometry and changing radiance through the normal staggered
            // updates. Reset on changes to the light set, grid or material identity.
            mixVal(world.DirectionalLight.has_value());
            mixVal(world.PointLights.size());
            mixVal(world.SpotLights.size());
            mixVal(world.RectLights.size());
            mixVal(world.Skybox.Authored);
            mixVal(world.Skybox.Enabled);
            mixVal(world.Skybox.EnvironmentLighting);
            mixVal(world.Skybox.Type);
            mixBytes(world.Skybox.HDRPath.data(), world.Skybox.HDRPath.size());
            const size_t meshCount = world.Meshes.size();
            mixVal(meshCount);
            for (const auto& m : world.Meshes) {
                const auto& matRec = world.GetMaterialRecord(m);
                const auto* meshRec = world.FindMeshRecord(m);
                mixVal(m.EntityID);
                mixVal(m.StableUUID);
                mixVal(m.CastsShadows);
                mixVal(matRec.AlbedoColor);
                mixVal(matRec.SecondaryColor);
                mixVal(matRec.Emission);
                mixVal(matRec.ContentRevision);
                mixVal(matRec.Roughness);
                mixVal(matRec.Metallic);
                mixVal(matRec.PatternMode);
                mixVal(matRec.TileScale);
                mixVal(matRec.UseCustomShader);
                mixBytes(matRec.CustomShaderPath.data(), matRec.CustomShaderPath.size());
                mixVal(matRec.UseMaterialGraph);
                mixBytes(matRec.MaterialInstancePath.data(), matRec.MaterialInstancePath.size());
                mixBytes(matRec.GraphPermutationKey.data(), matRec.GraphPermutationKey.size());
                mixVal(matRec.MaterialInstanceError);
                mixVal(matRec.GraphOverrides.size());
                for (const auto& ov : matRec.GraphOverrides) {
                    mixBytes(ov.Name.data(), ov.Name.size());
                    mixVal(ov.Type);
                    mixVal(ov.Value);
                }
                mixVal(matRec.GraphTextureOverrides.size());
                for (const auto& tov : matRec.GraphTextureOverrides) {
                    mixBytes(tov.ParameterName.data(), tov.ParameterName.size());
                    mixBytes(tov.TexturePath.data(), tov.TexturePath.size());
                    mixVal(tov.ContentRevision);
                }
                mixBytes(matRec.AlbedoMapPath.data(), matRec.AlbedoMapPath.size());
                mixBytes(matRec.EmissiveMapPath.data(), matRec.EmissiveMapPath.size());
                mixBytes(matRec.MaterialPath.data(), matRec.MaterialPath.size());
                if (matRec.RHIMaterialAsset)
                    mixVal(MaterialResolver::ComputeGeneration(*matRec.RHIMaterialAsset));
                // Each extracted RenderWorld can wrap the same geometry in a fresh view.
                if (meshRec) {
                    if (meshRec->NativeView) {
                        const auto vertices = meshRec->NativeView->GetVertexHandle();
                        const auto indices = meshRec->NativeView->GetIndexHandle();
                        mixVal(vertices.Epoch); mixVal(vertices.Slot); mixVal(vertices.Generation);
                        mixVal(indices.Epoch); mixVal(indices.Slot); mixVal(indices.Generation);
                    }
                    mixVal(meshRec->MeshSourceUUID);
                }
            }
            return hash;
        }

        DDGIMemoryBudget EstimateMemoryBudget(const glm::ivec3& dims, uint32_t maxProbesPerFrame, bool queryDevice, uint32_t cascadeCount) {
            DDGIMemoryBudget budget;
            budget.Extent = ComputeAtlasExtent(dims, cascadeCount);
            if (!budget.Extent.Valid) return budget;
            constexpr uint64_t bytesPerRGBA16F = 8ull;
            budget.IrradianceBytes = static_cast<uint64_t>(budget.Extent.IrradianceWidth) *
                budget.Extent.IrradianceHeight * bytesPerRGBA16F;
            budget.DistanceBytes = static_cast<uint64_t>(budget.Extent.DistanceWidth) *
                budget.Extent.DistanceHeight * bytesPerRGBA16F;
            uint32_t capCols = 0, capRows = 0;
            ComputeCaptureScratchLayout(maxProbesPerFrame, capCols, capRows, budget.CaptureWidth, budget.CaptureHeight);
            // Color (RGBA16F = 8 B/px) + Depth (D32F = 4 B/px) shared across views
            budget.CaptureScratchBytes = static_cast<uint64_t>(budget.CaptureWidth) * budget.CaptureHeight * 12ull;
            budget.TotalLogicalBytes = budget.IrradianceBytes + budget.DistanceBytes + budget.CaptureScratchBytes;
            if (queryDevice && RHI::RHIDevice::Get().CanCreateResources()) {
                nri::MemoryDesc irradMem{}, distMem{};
                const auto irradDesc = RHI::RHITextureDesc::StorageTexture2D(
                    budget.Extent.IrradianceWidth, budget.Extent.IrradianceHeight,
                    RHI::RHITextureFormat::RGBA16_FLOAT, "DDGIIrradBudgetProbe");
                const auto distDesc = RHI::RHITextureDesc::StorageTexture2D(
                    budget.Extent.DistanceWidth, budget.Extent.DistanceHeight,
                    RHI::RHITextureFormat::RGBA16_FLOAT, "DDGIDistBudgetProbe");
                if (RHI::RHITexture::QueryMemoryRequirements(irradDesc, irradMem) && irradMem.size > 0u &&
                    RHI::RHITexture::QueryMemoryRequirements(distDesc, distMem) && distMem.size > 0u) {
                    budget.DeviceQueryAvailable = true;
                    budget.DeviceIrradianceBytes = irradMem.size;
                    budget.DeviceDistanceBytes = distMem.size;
                    budget.TotalDeviceReportedBytes = irradMem.size + distMem.size;
                }
            }
            return budget;
        }

        void ResolveViewTargetOptions(const SceneRenderSettings& settings, bool isSubCapture,
                                      const RenderDDGIProbeGrid* authored,
                                      bool& outEnable, std::array<uint32_t, 3>& outGridDims,
                                      uint32_t* outCascadeCount) {
            outGridDims = {0u, 0u, 0u};
            if (outCascadeCount) *outCascadeCount = 1u;
            outEnable = settings.EnableDDGI && settings.DDGIMaxCascades > 0u &&
                !isSubCapture && settings.MSAASamples == 1u &&
                authored && authored->Enabled && ValidateGrid(*authored);
            if (!outEnable) return;
            outGridDims = {
                static_cast<uint32_t>(authored->GridDimensions.x),
                static_cast<uint32_t>(authored->GridDimensions.y),
                static_cast<uint32_t>(authored->GridDimensions.z)
            };
            if (outCascadeCount) {
                const uint32_t maxTierCascades = std::clamp(settings.DDGIMaxCascades, 1u, MaxCascades);
                *outCascadeCount = std::min(ResolveEffectiveCascadeCount(*authored), maxTierCascades);
            }
        }
    } // namespace DDGIContract

    namespace BloomContract {
        MipExtent ComputeMipExtent(uint32_t fullWidth, uint32_t fullHeight, uint32_t level) {
            return {
                std::max(1u, fullWidth >> (level + 1u)),
                std::max(1u, fullHeight >> (level + 1u))
            };
        }

    } // namespace BloomContract

    namespace TAAContract {
        glm::mat4 ApplyProjectionJitter(glm::mat4 projection, const glm::vec2& jitter) {
            // Translate in NDC by offset times clip.w, for both perspective and orthographic cameras.
            for (auto column = 0; column < 4; ++column) {
                projection[column].x -= 2.0f * jitter.x * projection[column].w;
                projection[column].y -= 2.0f * jitter.y * projection[column].w;
            }
            return projection;
        }

        TemporalOverlayPolicy ResolveTemporalOverlayPolicy(const SceneRenderSettings& settings) {
            TemporalOverlayPolicy policy{};
            const bool taaActive = settings.EnableTAA && settings.MSAASamples == 1;
            policy.ApplySceneJitter = taaActive;
            policy.ExcludeTransparentFromVelocity = true;
            policy.StampReactiveMask = taaActive;
            policy.DeferPhysicsDebugAfterTAA = taaActive;
            policy.ComposeUIAfterPostProcess = true;
            policy.KeepEditorGizmosUnjittered = true;
            return policy;
        }

    } // namespace TAAContract

    namespace ViewTargetContract {

        SceneRenderSettings ResolveEffectiveSettings(
            const SceneRenderSettings& resolvedSettings,
            bool isSubCapture,
            bool hasDepth,
            const RenderVolumetricFog* fog) {
            SceneRenderSettings settings = resolvedSettings;
            if (isSubCapture) {
                settings.EnablePlanarReflections = false;
                settings.EnableSubsurfaceScattering = false;
            }
            const float requestedScale = isSubCapture
                ? 1.0f
                : (std::isfinite(settings.RenderScale)
                    ? std::clamp(settings.RenderScale, RHI::RHIViewTargets::MinRenderScale, RHI::RHIViewTargets::MaxRenderScale)
                    : 1.0f);
            settings.RenderScale = requestedScale;
            bool enableFroxelTargets = false;
            uint8_t froxelQuality = RHI::RHIViewTargets::DefaultFroxelQualityTier;
            FroxelFogContract::ResolveViewTargetOptions(
                settings, isSubCapture, hasDepth, enableFroxelTargets, froxelQuality, fog);
            const uint8_t activeSampleCount = std::max<uint8_t>(1u, settings.MSAASamples);
            const bool linearFog = enableFroxelTargets && FroxelFogContract::RequiresLinearColor(settings, fog);
            const bool linearReflections =
                (settings.EnableSSR || settings.EnablePlanarReflections) && activeSampleCount == 1u;
            const bool drsScaled = !isSubCapture && (requestedScale < 0.9999f);
            if ((linearReflections || linearFog || drsScaled) && !settings.EnableToneMapping) {
                // Compose scene radiance cleanly before upscaling / tone mapping / gamma conversion.
                settings.EnableToneMapping = true;
                settings.ToneMappingMode = (drsScaled && !linearReflections && !linearFog) ? 3 : 0;
                settings.Exposure = 1.0f;
                settings.Gamma = (drsScaled && !linearReflections && !linearFog) ? 1.0f : 2.2f;
            }
            return settings;
        }

        RHI::RHIViewTargetDesc BuildViewTargetDesc(
            const SceneRenderSettings& resolvedSettings,
            const ViewTargetPolicyInput& input) {
            const uint8_t activeSampleCount = std::max<uint8_t>(1u, resolvedSettings.MSAASamples);
            RHI::RHIViewTargetDesc desc;
            desc.Width = std::max(1u, input.Width);
            desc.Height = std::max(1u, input.Height);
            uint32_t internalW = desc.Width;
            uint32_t internalH = desc.Height;
            RHI::RHIViewTargets::ComputeInternalRenderExtent(
                desc.Width, desc.Height,
                input.IsSubCapture ? 1.0f : resolvedSettings.RenderScale,
                internalW, internalH);
            desc.InternalWidth = (internalW != desc.Width || internalH != desc.Height) ? internalW : 0u;
            desc.InternalHeight = (internalW != desc.Width || internalH != desc.Height) ? internalH : 0u;
            desc.ColorFormat = input.ColorFormat;
            desc.DepthFormat = input.DepthFormat;
            desc.NormalFormat = input.NormalFormat;
            desc.Samples = activeSampleCount;
            desc.EnableDepth = input.EnableDepth;
            desc.OwnPrimary = input.OwnPrimary;
            desc.RenderAuxiliary = input.RenderAuxiliary;
            desc.FXAA = resolvedSettings.EnableFXAA && !(resolvedSettings.EnableTAA && activeSampleCount == 1u);

            const bool wantsSSS = !input.IsSubCapture && input.WantsSubsurface &&
                resolvedSettings.EnableSubsurfaceScattering && activeSampleCount == 1u;
            desc.EnableSubsurface = wantsSSS;
            desc.EnableGTAO = resolvedSettings.EnableGTAO || resolvedSettings.EnableContactShadows;
            desc.EnableHiZ = resolvedSettings.EnableSSR || resolvedSettings.HiZVisualizationLevel >= 0;
            const bool enablePlanarTargets = resolvedSettings.EnablePlanarReflections && !input.IsSubCapture;
            desc.EnableReflectionTerms =
                (resolvedSettings.EnableSSR || enablePlanarTargets) && activeSampleCount == 1u;
            desc.EnablePlanarReflection = enablePlanarTargets;
            desc.PlanarResolutionScale = enablePlanarTargets
                ? std::clamp(resolvedSettings.PlanarReflectionResolutionScale,
                             RHI::RHIViewTargets::MinPlanarResolutionScale,
                             RHI::RHIViewTargets::MaxPlanarResolutionScale)
                : 0.5f;
            desc.EnableBloom = resolvedSettings.EnableBloom;
            desc.EnableAutoExposure = resolvedSettings.EnableAutoExposure;

            std::array<uint32_t, 3> ddgiDims{0u, 0u, 0u};
            uint32_t ddgiCascades = 1u;
            DDGIContract::ResolveViewTargetOptions(
                resolvedSettings, input.IsSubCapture, input.DDGIProbeGrid, desc.EnableDDGI, ddgiDims, &ddgiCascades);
            desc.DDGIGridX = ddgiDims[0];
            desc.DDGIGridY = ddgiDims[1];
            desc.DDGIGridZ = ddgiDims[2];
            desc.DDGICascadeCount = ddgiCascades;

            FroxelFogContract::ResolveViewTargetOptions(
                resolvedSettings, input.IsSubCapture, desc.EnableDepth,
                desc.EnableVolumetricFog, desc.FroxelQuality, input.VolumetricFog);

            desc.EnableNormal = desc.EnableGTAO || resolvedSettings.EnableSSR ||
                enablePlanarTargets || desc.EnableSubsurface;
            desc.EnableScreenStorage = desc.EnableGTAO || resolvedSettings.EnableSSR;
            desc.HDR = resolvedSettings.EnableToneMapping || desc.EnableReflectionTerms ||
                (desc.EnableVolumetricFog && FroxelFogContract::RequiresLinearColor(resolvedSettings, input.VolumetricFog));

            if (resolvedSettings.EnableTAA) {
                desc.HistoryCount = 2;
                desc.EnableVelocity = (activeSampleCount == 1u);
                desc.EnableReactive = (activeSampleCount == 1u);
            } else {
                desc.HistoryCount = 0;
                desc.EnableVelocity = resolvedSettings.EnableMotionBlur && (activeSampleCount == 1u);
                desc.EnableReactive = false;
            }
            const auto& caps = RHI::RHIDevice::Get().GetCapabilities();
            desc.UseTransientIntermediates = desc.RenderAuxiliary &&
                activeSampleCount == 1u &&
                !input.IsSubCapture &&
                caps.HasPlacedResourcePrimitives;

            return desc;
        }

        RHI::RHIViewTargetDesc DeriveExpectedViewTargetDesc(
            const RHI::RHIViewTargetDesc& requiredDesc,
            const RHI::RHIViewTargetDesc& currentTargetDesc) {
            RHI::RHIViewTargetDesc expected = requiredDesc;
            expected.OwnPrimary = currentTargetDesc.OwnPrimary;
            expected.UseTransientIntermediates = currentTargetDesc.UseTransientIntermediates;
            expected.HistoryCount = currentTargetDesc.HistoryCount;
            expected.EnableVelocity = currentTargetDesc.EnableVelocity;
            expected.EnableReactive = currentTargetDesc.EnableReactive;
            expected.EnableSubsurface = currentTargetDesc.EnableSubsurface;
            expected.EnableNormal = requiredDesc.EnableNormal || currentTargetDesc.EnableNormal;
            expected.EnableScreenStorage = requiredDesc.EnableScreenStorage || currentTargetDesc.EnableScreenStorage;
            return expected;
        }

    } // namespace ViewTargetContract

} // namespace Kite
