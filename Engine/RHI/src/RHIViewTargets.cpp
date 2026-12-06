#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace Kite::RHI {
    namespace {
        std::atomic<uint64_t> s_NextViewGeneration{1};
        constexpr std::array<RHIViewTarget, 4> kFroxelSlots = {
            RHIViewTarget::FroxelScattering,
            RHIViewTarget::FroxelIntegrated,
            RHIViewTarget::FroxelHistory0,
            RHIViewTarget::FroxelHistory1
        };
        constexpr std::array<RHIFroxelTierSpec, RHIViewTargets::MaxFroxelQualityTier + 1> kFroxelTiers = {{
            {{ 80u,  45u, 32u}, 16u, "Low"},
            {{128u,  72u, 48u}, 10u, "Medium"},
            {{160u,  90u, 64u},  8u, "High"},
            {{240u, 135u, 96u},  8u, "Ultra"}
        }};
    }

    uint32_t RHIViewTargets::ComputePlanarTargetDimension(uint32_t extent, float scale) {
        if (extent == 0u) return 0u;
        const float clamped = std::isfinite(scale)
            ? std::clamp(scale, MinPlanarResolutionScale, MaxPlanarResolutionScale)
            : 0.5f;
        const auto scaled = static_cast<uint32_t>(std::lround(static_cast<double>(extent) * static_cast<double>(clamped)));
        return std::clamp(scaled, 1u, extent);
    }

    void RHIViewTargets::ComputeInternalRenderExtent(uint32_t outputWidth, uint32_t outputHeight,
                                                     float renderScale,
                                                     uint32_t& outWidth, uint32_t& outHeight,
                                                     bool* outClamped) {
        if (outClamped) *outClamped = false;
        if (outputWidth == 0u || outputHeight == 0u) {
            outWidth = 0u;
            outHeight = 0u;
            return;
        }
        float clamped = 1.0f;
        if (!std::isfinite(renderScale)) {
            clamped = 1.0f;
            if (outClamped) *outClamped = true;
        } else if (renderScale < MinRenderScale || renderScale > MaxRenderScale) {
            clamped = std::clamp(renderScale, MinRenderScale, MaxRenderScale);
            if (outClamped) *outClamped = true;
        } else {
            clamped = renderScale;
        }
        if (clamped >= 0.9999f) {
            outWidth = outputWidth;
            outHeight = outputHeight;
            return;
        }
        const uint32_t minW = std::min(MinInternalRenderDimension, outputWidth);
        const uint32_t minH = std::min(MinInternalRenderDimension, outputHeight);
        const auto scaledW = static_cast<uint32_t>(std::lround(static_cast<double>(outputWidth) * static_cast<double>(clamped)));
        const auto scaledH = static_cast<uint32_t>(std::lround(static_cast<double>(outputHeight) * static_cast<double>(clamped)));
        outWidth = std::clamp(scaledW, minW, outputWidth);
        outHeight = std::clamp(scaledH, minH, outputHeight);
    }

    uint32_t RHIViewTargets::ComputeUsefulHiZLevelCount(uint32_t width, uint32_t height) {
        if (width == 0 || height == 0) return 0;
        uint32_t levels = 1;
        uint32_t w = width;
        uint32_t h = height;
        while ((w > 1 || h > 1) && levels < MaxHiZLevels) {
            w = std::max(1u, w >> 1);
            h = std::max(1u, h >> 1);
            ++levels;
        }
        return levels;
    }

    uint32_t RHIViewTargets::ComputeAllocatedHiZLevelCount(uint32_t width, uint32_t height) {
        const uint32_t useful = ComputeUsefulHiZLevelCount(width, height);
        return useful == 0 ? 0 : std::min(MaxHiZLevels, std::max(MinSSRHiZLevels, useful));
    }

    const RHIFroxelTierSpec* RHIViewTargets::GetFroxelTierSpec(uint8_t qualityTier) {
        return qualityTier < kFroxelTiers.size() ? &kFroxelTiers[qualityTier] : nullptr;
    }

    bool RHIViewTargets::ComputeBloomExtent(uint32_t fullWidth, uint32_t fullHeight, uint32_t level,
                                          uint32_t& outWidth, uint32_t& outHeight) {
        if (!fullWidth || !fullHeight || level >= 6u) {
            outWidth = 0u;
            outHeight = 0u;
            return false;
        }
        outWidth = std::max(1u, fullWidth >> (level + 1u));
        outHeight = std::max(1u, fullHeight >> (level + 1u));
        return true;
    }

    RHIDDGIAtlasExtent RHIViewTargets::ComputeDDGIAtlasExtent(uint32_t gridX, uint32_t gridY, uint32_t gridZ,
                                                              uint32_t cascadeCount) {
        if (!gridX || !gridY || !gridZ ||
            gridX > MaxDDGIProbes || gridY > MaxDDGIProbes || gridZ > MaxDDGIProbes) return {};
        const uint32_t safeCascades = std::clamp(cascadeCount, 1u, MaxDDGICascades);
        const uint64_t perCascade64 = static_cast<uint64_t>(gridX) * gridY * gridZ;
        if (perCascade64 > MaxDDGIProbes) return {};
        const uint64_t total64 = perCascade64 * safeCascades;
        if (total64 > MaxDDGIProbes) return {};
        const uint32_t probesPerCascade = static_cast<uint32_t>(perCascade64);
        const uint32_t totalProbes = static_cast<uint32_t>(total64);
        const uint32_t cols = std::max(1u, static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(totalProbes)))));
        const uint32_t rows = (totalProbes + cols - 1u) / cols;
        const uint32_t irradW = cols * DDGIIrradianceTileSize;
        const uint32_t irradH = rows * DDGIIrradianceTileSize;
        const uint32_t distW = cols * DDGIDistanceTileSize;
        const uint32_t distH = rows * DDGIDistanceTileSize + rows;
        if (irradW > MaxDDGIAtlasDimension || irradH > MaxDDGIAtlasDimension ||
            distW > MaxDDGIAtlasDimension || distH > MaxDDGIAtlasDimension) {
            return {};
        }
        return { totalProbes, cols, rows, irradW, irradH, distW, distH, true, probesPerCascade, safeCascades };
    }

    RHIFroxelGridExtent RHIViewTargets::ComputeFroxelGridExtent(uint32_t width, uint32_t height, uint8_t qualityTier) {
        const auto* tier = GetFroxelTierSpec(qualityTier);
        if (!width || !height || !tier) return {};
        const auto& limit = tier->Limit;
        const double maxTileScale = 1.0 / static_cast<double>(tier->MinTilePixels);
        const double fitScale = std::min({
            maxTileScale,
            static_cast<double>(limit.Width) / static_cast<double>(width),
            static_cast<double>(limit.Height) / static_cast<double>(height)
        });
        const uint32_t froxelW = std::clamp(
            static_cast<uint32_t>(std::lround(static_cast<double>(width) * fitScale)),
            1u, limit.Width);
        const uint32_t froxelH = std::clamp(
            static_cast<uint32_t>(std::lround(static_cast<double>(height) * fitScale)),
            1u, limit.Height);
        return { froxelW, froxelH, limit.Depth };
    }

    bool RHIViewTargets::IsValid() const {
        if (!m_Initialized) return false;
        for (const auto& texture : m_Textures) if (texture && !texture->IsValid()) return false;
        for (const auto& texture : m_ExtraHiZTextures) if (texture && !texture->IsValid()) return false;
        return true;
    }
    bool RHIViewTargets::Validate() const {
        if (!IsValid()) return false;
        const uint32_t outW = m_Desc.Width;
        const uint32_t outH = m_Desc.Height;
        const uint32_t inW = m_Desc.EffectiveInternalWidth();
        const uint32_t inH = m_Desc.EffectiveInternalHeight();
        const bool isScaled = m_Desc.IsScaled();
        if (!outW || !outH || !inW || !inH || inW > outW || inH > outH) return false;
        const auto check2D = [&](RHIViewTarget slot, uint32_t width, uint32_t height, RHITextureFormat format, uint8_t samples = 1) {
            auto* texture = Get(slot);
            return texture && texture->IsValid() && texture->GetWidth() == width && texture->GetHeight() == height &&
                   !texture->GetDesc().Is3D() && texture->GetFormat() == format && texture->GetDesc().SampleCount == samples;
        };
        if (m_Desc.OwnPrimary && !check2D(RHIViewTarget::Color, outW, outH, m_Desc.ColorFormat)) return false;
        if (m_Desc.EnableDepth && m_Desc.OwnPrimary && !check2D(RHIViewTarget::Depth, outW, outH, m_Desc.DepthFormat)) return false;
        if (!m_Desc.RenderAuxiliary) return Get(RHIViewTarget::InternalDepth) == nullptr;
        if (m_Desc.EnableDepth && isScaled) {
            if (!check2D(RHIViewTarget::InternalDepth, inW, inH, m_Desc.DepthFormat) || !Get(RHIViewTarget::InternalDepth)->GetSRV()) return false;
        } else if (Get(RHIViewTarget::InternalDepth) != nullptr) {
            return false;
        }
        const auto sceneFormat = m_Desc.HDR ? RHITextureFormat::RGBA16_FLOAT : m_Desc.ColorFormat;
        const bool committedIntermediates = !(m_Desc.UseTransientIntermediates && m_Desc.Samples == 1u);
        if (committedIntermediates && !check2D(RHIViewTarget::OpaqueColor, inW, inH, sceneFormat)) return false;
        if (!committedIntermediates && Get(RHIViewTarget::OpaqueColor) != nullptr) return false;
        if (m_Desc.EnableDepth &&
            ((committedIntermediates && !check2D(RHIViewTarget::OpaqueDepth, inW, inH, m_Desc.DepthFormat)) ||
             (!committedIntermediates && Get(RHIViewTarget::OpaqueDepth) != nullptr) ||
             !check2D(RHIViewTarget::ParticleDepth, inW, inH, m_Desc.DepthFormat))) return false;
        if (m_Desc.Samples > 1 && (!check2D(RHIViewTarget::MSAAColor, inW, inH, sceneFormat, m_Desc.Samples) ||
            (m_Desc.EnableDepth && !check2D(RHIViewTarget::MSAADepth, inW, inH, m_Desc.DepthFormat, m_Desc.Samples)))) return false;
        if (m_Desc.HDR && !check2D(RHIViewTarget::HDR, inW, inH, RHITextureFormat::RGBA16_FLOAT)) return false;
        if (committedIntermediates && m_Desc.FXAA && !check2D(RHIViewTarget::FXAA, outW, outH, m_Desc.ColorFormat)) return false;
        if (!committedIntermediates && Get(RHIViewTarget::FXAA) != nullptr) return false;
        if (m_Desc.EnableNormal && !check2D(RHIViewTarget::ScreenNormal, inW, inH, m_Desc.NormalFormat)) return false;
        if (m_Desc.EnableReflectionTerms) {
            if (!check2D(RHIViewTarget::ReflectionEnvironment, inW, inH, RHITextureFormat::RGBA16_FLOAT) ||
                !check2D(RHIViewTarget::ReflectionResponse, inW, inH, RHITextureFormat::RGBA16_FLOAT)) {
                return false;
            }
            if (RHIDevice::Get().GetCapabilities().SupportsStorageTextures &&
                (!Get(RHIViewTarget::ReflectionEnvironment)->GetUAV() || !Get(RHIViewTarget::ReflectionResponse)->GetUAV())) {
                return false;
            }
        }
        if (m_Desc.EnableSubsurface &&
            (m_Desc.Samples != 1 || !m_Desc.EnableNormal ||
             !check2D(RHIViewTarget::SubsurfaceDiffuse, inW, inH, RHITextureFormat::RGBA16_FLOAT) ||
             !check2D(RHIViewTarget::SubsurfaceControl, inW, inH, RHITextureFormat::RGBA16_FLOAT) ||
             !check2D(RHIViewTarget::SubsurfaceCrisp, inW, inH, RHITextureFormat::RGBA16_FLOAT) ||
             (committedIntermediates && !check2D(RHIViewTarget::SubsurfaceTemp, inW, inH, RHITextureFormat::RGBA16_FLOAT)) ||
             (!committedIntermediates && Get(RHIViewTarget::SubsurfaceTemp) != nullptr))) return false;
        for (uint32_t level = 0; m_Desc.EnableReflectionTerms && level < 4; ++level) {
            auto* ssrColor = GetSSRColor(level);
            if (!committedIntermediates) {
                if (ssrColor != nullptr) return false;
                continue;
            }
            const uint32_t expectedW = std::max(1u, inW >> (level + 1u));
            const uint32_t expectedH = std::max(1u, inH >> (level + 1u));
            if (!check2D(static_cast<RHIViewTarget>(static_cast<uint8_t>(RHIViewTarget::SSRColor0) + level),
                         expectedW, expectedH, RHITextureFormat::RGBA16_FLOAT) ||
                !ssrColor || !ssrColor->GetUAV()) return false;
        }
        if (m_Desc.EnableScreenStorage) {
            if (!committedIntermediates) {
                if (Get(RHIViewTarget::ScreenStorage) != nullptr) return false;
            } else if (!check2D(RHIViewTarget::ScreenStorage, inW, inH,
                                m_Desc.HDR ? RHITextureFormat::RGBA16_FLOAT : m_Desc.ColorFormat) ||
                       !Get(RHIViewTarget::ScreenStorage)->GetUAV()) {
                return false;
            }
        }
        if (m_Desc.EnableGTAO && (!check2D(RHIViewTarget::GTAO, std::max(1u, inW >> 1), std::max(1u, inH >> 1), RHITextureFormat::RGBA16_FLOAT) || !Get(RHIViewTarget::GTAO)->GetUAV() ||
            !check2D(RHIViewTarget::GTAOResolved, inW, inH, RHITextureFormat::RGBA16_FLOAT) || !Get(RHIViewTarget::GTAOResolved)->GetUAV())) return false;
        for (uint32_t level = 0; m_Desc.EnableBloom && level < 6; ++level) {
            auto* bloomTex = GetBloom(level);
            if (!committedIntermediates) {
                if (bloomTex != nullptr) return false;
                continue;
            }
            uint32_t width = 0u, height = 0u;
            if (!ComputeBloomExtent(inW, inH, level, width, height)) return false;
            if (!check2D(static_cast<RHIViewTarget>(static_cast<uint8_t>(RHIViewTarget::Bloom0) + level), width, height,
                         RHITextureFormat::RGBA16_FLOAT) ||
                !bloomTex || !bloomTex->GetSRV() || !bloomTex->GetUAV() || !bloomTex->GetRTV()) return false;
        }
        if (m_Desc.EnableAutoExposure && !check2D(RHIViewTarget::Exposure, 1, 1, RHITextureFormat::RGBA16_FLOAT)) return false;
        if (m_Desc.EnableDDGI) {
            const uint32_t gx = (m_Desc.DDGIGridX == 0 && m_Desc.DDGIGridY == 0 && m_Desc.DDGIGridZ == 0) ? 1u : m_Desc.DDGIGridX;
            const uint32_t gy = (m_Desc.DDGIGridX == 0 && m_Desc.DDGIGridY == 0 && m_Desc.DDGIGridZ == 0) ? 1u : m_Desc.DDGIGridY;
            const uint32_t gz = (m_Desc.DDGIGridX == 0 && m_Desc.DDGIGridY == 0 && m_Desc.DDGIGridZ == 0) ? 1u : m_Desc.DDGIGridZ;
            const uint32_t cascades = std::clamp(m_Desc.DDGICascadeCount, 1u, MaxDDGICascades);
            const auto ddgiExtent = ComputeDDGIAtlasExtent(gx, gy, gz, cascades);
            if (!ddgiExtent.Valid ||
                !check2D(RHIViewTarget::DDGI, ddgiExtent.IrradianceWidth, ddgiExtent.IrradianceHeight, RHITextureFormat::RGBA16_FLOAT) ||
                !Get(RHIViewTarget::DDGI)->GetUAV() ||
                !check2D(RHIViewTarget::DDGIDistance, ddgiExtent.DistanceWidth, ddgiExtent.DistanceHeight, RHITextureFormat::RGBA16_FLOAT) ||
                !Get(RHIViewTarget::DDGIDistance)->GetUAV()) {
                return false;
            }
        }
        if (m_Desc.EnableHiZ) {
            const uint32_t expectedUseful = ComputeUsefulHiZLevelCount(inW, inH);
            const uint32_t expectedAllocated = ComputeAllocatedHiZLevelCount(inW, inH);
            if (m_HiZUsefulLevels != expectedUseful || m_HiZAllocatedLevels != expectedAllocated || expectedAllocated == 0)
                return false;
            for (uint32_t level = 0; level < MaxHiZLevels; ++level) {
                auto* texture = GetHiZ(level);
                if (level < expectedAllocated) {
                    const uint32_t expectedW = std::max(1u, inW >> level);
                    const uint32_t expectedH = std::max(1u, inH >> level);
                    if (!texture || !texture->IsValid() || texture->GetWidth() != expectedW ||
                        texture->GetHeight() != expectedH || texture->GetFormat() != RHITextureFormat::R32_FLOAT ||
                        texture->GetDesc().SampleCount != 1 || !texture->GetUAV()) return false;
                } else if (texture != nullptr) {
                    return false;
                }
            }
        } else if (m_HiZUsefulLevels != 0 || m_HiZAllocatedLevels != 0) {
            return false;
        }
        if (m_Desc.HistoryCount > 0 && !check2D(RHIViewTarget::History0, outW, outH, sceneFormat)) return false;
        if (m_Desc.HistoryCount > 1 && !check2D(RHIViewTarget::History1, outW, outH, sceneFormat)) return false;
        if (m_Desc.HistoryCount > 1 && m_Desc.EnableDepth && m_Desc.Samples == 1 &&
            (!check2D(RHIViewTarget::TAAHistoryDepth, inW, inH, m_Desc.DepthFormat) ||
             !Get(RHIViewTarget::TAAHistoryDepth)->GetSRV())) return false;
        if (m_Desc.EnableVelocity &&
            (!check2D(RHIViewTarget::MotionPreviousDepth, inW, inH, RHITextureFormat::R32_FLOAT) ||
             !Get(RHIViewTarget::MotionPreviousDepth)->GetSRV() || !Get(RHIViewTarget::MotionPreviousDepth)->GetRTV())) return false;
        if (m_Desc.EnableVelocity && (!check2D(RHIViewTarget::Velocity, inW, inH, RHITextureFormat::RG16_FLOAT) || !Get(RHIViewTarget::Velocity)->GetSRV() || !Get(RHIViewTarget::Velocity)->GetRTV())) return false;
        if (m_Desc.EnableReactive && (!check2D(RHIViewTarget::Reactive, inW, inH, RHITextureFormat::R8_UNORM) || !Get(RHIViewTarget::Reactive)->GetSRV() || !Get(RHIViewTarget::Reactive)->GetRTV())) return false;
        if (m_Desc.EnablePlanarReflection) {
            if (!std::isfinite(m_Desc.PlanarResolutionScale) ||
                m_Desc.PlanarResolutionScale < MinPlanarResolutionScale ||
                m_Desc.PlanarResolutionScale > MaxPlanarResolutionScale) {
                return false;
            }
            const uint32_t planarW = ComputePlanarTargetDimension(inW, m_Desc.PlanarResolutionScale);
            const uint32_t planarH = ComputePlanarTargetDimension(inH, m_Desc.PlanarResolutionScale);
            if (planarW == 0u || planarH == 0u ||
                !check2D(RHIViewTarget::PlanarColor, planarW, planarH, RHITextureFormat::RGBA16_FLOAT) ||
                (m_Desc.EnableDepth && !check2D(RHIViewTarget::PlanarDepth, planarW, planarH, m_Desc.DepthFormat))) {
                return false;
            }
        } else {
            if (Get(RHIViewTarget::PlanarColor) != nullptr || Get(RHIViewTarget::PlanarDepth) != nullptr) {
                return false;
            }
        }
        const auto check3D = [&](RHIViewTarget slot, const RHIFroxelGridExtent& extent, RHITextureFormat format) {
            auto* texture = Get(slot);
            return texture && texture->IsValid() &&
                   texture->GetWidth() == extent.Width &&
                   texture->GetHeight() == extent.Height &&
                   texture->GetDepth() == extent.Depth &&
                   texture->GetDesc().Is3D() &&
                   texture->GetMipCount() == 1u &&
                   texture->GetDesc().ArrayLayers == 1u &&
                   texture->GetDesc().SampleCount == 1u &&
                   texture->GetFormat() == format &&
                   texture->GetSRV() != nullptr &&
                   texture->GetUAV() != nullptr;
        };
        if (m_Desc.FroxelQuality > MaxFroxelQualityTier) return false;
        if (m_Desc.EnableVolumetricFog) {
            if (!m_Desc.EnableDepth || m_Desc.Samples != 1u) return false;
            const auto froxelExtent = ComputeFroxelGridExtent(inW, inH, m_Desc.FroxelQuality);
            if (!froxelExtent.Width || !froxelExtent.Height || !froxelExtent.Depth) return false;
            const auto validFroxel = [&](RHIViewTarget slot) {
                return check3D(slot, froxelExtent, RHITextureFormat::RGBA16_FLOAT);
            };
            if (!validFroxel(RHIViewTarget::FroxelScattering) || !validFroxel(RHIViewTarget::FroxelIntegrated))
                return false;
            if ((GetFroxelHistory(0) || GetFroxelHistory(1)) &&
                (!validFroxel(RHIViewTarget::FroxelHistory0) || !validFroxel(RHIViewTarget::FroxelHistory1)))
                return false;
        } else {
            for (const auto slot : kFroxelSlots) {
                if (Get(slot) != nullptr) return false;
            }
        }
        return true;
    }
    bool RHIViewTargets::Configure(const RHIViewTargetDesc& desc, const RHITexture* externalColor,
                                   const RHITexture* externalDepth, FroxelHistoryPolicy fogHistory) {
        const uint32_t outW = desc.Width;
        const uint32_t outH = desc.Height;
        const uint32_t inW = desc.EffectiveInternalWidth();
        const uint32_t inH = desc.EffectiveInternalHeight();
        const bool isScaled = desc.IsScaled();
        if (!outW || !outH || !inW || !inH || inW > outW || inH > outH || desc.HistoryCount > 2 ||
            (desc.Samples != 1 && desc.Samples != 2 && desc.Samples != 4 && desc.Samples != 8)) return false;
        if (desc.FroxelQuality > MaxFroxelQualityTier) return false;
        if (desc.EnableVolumetricFog && (!desc.RenderAuxiliary || !desc.EnableDepth || desc.Samples != 1)) return false;
        if (desc.EnablePlanarReflection &&
            (!std::isfinite(desc.PlanarResolutionScale) ||
             desc.PlanarResolutionScale < MinPlanarResolutionScale ||
             desc.PlanarResolutionScale > MaxPlanarResolutionScale)) {
            return false;
        }
        if (desc.EnableSubsurface && (!desc.RenderAuxiliary || desc.Samples != 1 || !desc.EnableNormal)) return false;
        RHIViewTargets candidate; candidate.m_Desc = desc;
        auto createSized = [&](RHIViewTarget slot, uint32_t w, uint32_t h, RHITextureFormat format, uint8_t samples, bool depth) {
            auto texture = std::make_unique<RHITexture>();
            auto native = depth ? RHITextureDesc::DepthStencil2D(w, h, format) :
                RHITextureDesc::RenderTarget2D(w, h, format);
            native.SampleCount = samples;
            if (!depth &&
                (slot == RHIViewTarget::HDR ||
                 slot == RHIViewTarget::ReflectionEnvironment ||
                 slot == RHIViewTarget::ReflectionResponse) &&
                samples == 1u) {
                native.Usage = static_cast<RHITextureUsage>(
                    static_cast<uint32_t>(native.Usage) | static_cast<uint32_t>(RHITextureUsage::Storage));
            }
            if (!depth && slot == RHIViewTarget::ScreenNormal) {
                native.Usage = static_cast<RHITextureUsage>(
                    static_cast<uint32_t>(native.Usage) | static_cast<uint32_t>(RHITextureUsage::CopyDest));
            }
            native.DebugName = "ViewTarget_" + std::to_string(static_cast<unsigned>(slot));
            if (!texture->Init(native)) return false;
            candidate.m_Textures[static_cast<size_t>(slot)] = std::move(texture); return true;
        };
        auto createOutput = [&](RHIViewTarget slot, RHITextureFormat format, uint8_t samples, bool depth) {
            return createSized(slot, outW, outH, format, samples, depth);
        };
        auto create = [&](RHIViewTarget slot, RHITextureFormat format, uint8_t samples, bool depth) {
            return createSized(slot, inW, inH, format, samples, depth);
        };
        auto import = [&](RHIViewTarget slot, const RHITexture& texture, RHITextureFormat format) {
            if (!texture.IsValid() || texture.GetWidth() != outW || texture.GetHeight() != outH ||
                texture.GetFormat() != format || texture.GetDesc().Is3D() || texture.GetDesc().SampleCount != 1 ||
                texture.GetHandle().Epoch != RHIDevice::Get().GetEpoch()) return false;
            candidate.m_Textures[static_cast<size_t>(slot)] = std::make_unique<RHITexture>(texture.RetainGeneration()); return true;
        };
        if (externalColor) { if (!import(RHIViewTarget::Color, *externalColor, desc.ColorFormat)) return false; }
        else if (desc.OwnPrimary && !createOutput(RHIViewTarget::Color, desc.ColorFormat, 1, false)) return false;
        if (externalDepth) { if (!desc.EnableDepth || !import(RHIViewTarget::Depth, *externalDepth, desc.DepthFormat)) return false; }
        else if (desc.OwnPrimary && desc.EnableDepth && !createOutput(RHIViewTarget::Depth, desc.DepthFormat, 1, true)) return false;
        if (!desc.RenderAuxiliary) {
            if (desc.Samples != 1 || desc.HistoryCount || desc.HDR || desc.FXAA ||
                desc.EnablePlanarReflection) return false;
            candidate.m_Initialized = true;
            candidate.m_Generation = s_NextViewGeneration.fetch_add(1);
            if (!candidate.Validate()) return false;
            *this = std::move(candidate); return true;
        }
        if (desc.EnableDepth && isScaled && !create(RHIViewTarget::InternalDepth, desc.DepthFormat, 1, true)) return false;
        const auto sceneColor = desc.HDR ? RHITextureFormat::RGBA16_FLOAT : desc.ColorFormat;
        const bool committedIntermediates = !(desc.UseTransientIntermediates && desc.Samples == 1u);
        if (desc.Samples > 1 && (!create(RHIViewTarget::MSAAColor, sceneColor, desc.Samples, false) ||
            (desc.EnableDepth && !create(RHIViewTarget::MSAADepth, desc.DepthFormat, desc.Samples, true)))) return false;
        if (desc.HDR && !create(RHIViewTarget::HDR, RHITextureFormat::RGBA16_FLOAT, 1, false)) return false;
        if (committedIntermediates && desc.FXAA && !createOutput(RHIViewTarget::FXAA, desc.ColorFormat, 1, false)) return false;
        if (committedIntermediates && !create(RHIViewTarget::OpaqueColor, sceneColor, 1, false)) return false;
        if (desc.EnableDepth &&
            ((committedIntermediates && !create(RHIViewTarget::OpaqueDepth, desc.DepthFormat, 1, true)) ||
             !create(RHIViewTarget::ParticleDepth, desc.DepthFormat, 1, true))) return false;
        if (desc.EnableNormal && !create(RHIViewTarget::ScreenNormal, desc.NormalFormat, 1, false)) return false;
        if (desc.EnableReflectionTerms &&
            (!create(RHIViewTarget::ReflectionEnvironment, RHITextureFormat::RGBA16_FLOAT, 1, false) ||
             !create(RHIViewTarget::ReflectionResponse, RHITextureFormat::RGBA16_FLOAT, 1, false))) return false;
        if (desc.EnableSubsurface &&
            (!create(RHIViewTarget::SubsurfaceDiffuse, RHITextureFormat::RGBA16_FLOAT, 1, false) ||
             !create(RHIViewTarget::SubsurfaceControl, RHITextureFormat::RGBA16_FLOAT, 1, false) ||
             !create(RHIViewTarget::SubsurfaceCrisp, RHITextureFormat::RGBA16_FLOAT, 1, false) ||
             (committedIntermediates && !create(RHIViewTarget::SubsurfaceTemp, RHITextureFormat::RGBA16_FLOAT, 1, false)))) return false;
        if (desc.EnablePlanarReflection) {
            const uint32_t planarW = ComputePlanarTargetDimension(inW, desc.PlanarResolutionScale);
            const uint32_t planarH = ComputePlanarTargetDimension(inH, desc.PlanarResolutionScale);
            if (!createSized(RHIViewTarget::PlanarColor, planarW, planarH, RHITextureFormat::RGBA16_FLOAT, 1, false) ||
                (desc.EnableDepth && !createSized(RHIViewTarget::PlanarDepth, planarW, planarH, desc.DepthFormat, 1, true))) {
                return false;
            }
        }
        if (committedIntermediates && desc.EnableReflectionTerms) {
            for (uint32_t level = 0; level < 4; ++level) {
                const uint32_t colorWidth = std::max(1u, inW >> (level + 1u));
                const uint32_t colorHeight = std::max(1u, inH >> (level + 1u));
                auto texture = std::make_unique<RHITexture>();
                auto native = RHITextureDesc::StorageTexture2D(
                    colorWidth, colorHeight, RHITextureFormat::RGBA16_FLOAT, "ViewTarget_SSRColor" + std::to_string(level));
                if (!texture->Init(native)) return false;
                candidate.m_Textures[static_cast<size_t>(RHIViewTarget::SSRColor0) + level] = std::move(texture);
            }
        }
        if (committedIntermediates && desc.EnableScreenStorage) {
            auto texture = std::make_unique<RHITexture>();
            auto native = RHITextureDesc::StorageTexture2D(inW, inH, desc.HDR ? RHITextureFormat::RGBA16_FLOAT : desc.ColorFormat, "ViewTarget_ScreenStorage");
            if (!texture->Init(native)) return false;
            candidate.m_Textures[static_cast<size_t>(RHIViewTarget::ScreenStorage)] = std::move(texture);
        }
        if (desc.EnableGTAO) {
            auto texture = std::make_unique<RHITexture>();
            auto native = RHITextureDesc::StorageTexture2D(
                std::max(1u, inW >> 1), std::max(1u, inH >> 1), RHITextureFormat::RGBA16_FLOAT,
                "ViewTarget_GTAO_HalfRes");
            if (!texture->Init(native)) return false;
            candidate.m_Textures[static_cast<size_t>(RHIViewTarget::GTAO)] = std::move(texture);

            auto resolvedTexture = std::make_unique<RHITexture>();
            auto resolvedNative = RHITextureDesc::StorageTexture2D(
                inW, inH, RHITextureFormat::RGBA16_FLOAT,
                "ViewTarget_GTAO_Resolved");
            if (!resolvedTexture->Init(resolvedNative)) return false;
            candidate.m_Textures[static_cast<size_t>(RHIViewTarget::GTAOResolved)] = std::move(resolvedTexture);
        }
        if (committedIntermediates && desc.EnableBloom) {
            for (uint32_t level = 0; level < 6; ++level) {
                uint32_t bloomWidth = 0u, bloomHeight = 0u;
                if (!ComputeBloomExtent(inW, inH, level, bloomWidth, bloomHeight)) return false;
                auto texture = std::make_unique<RHITexture>();
                auto native = RHITextureDesc::StorageTexture2D(
                    bloomWidth, bloomHeight, RHITextureFormat::RGBA16_FLOAT, "ViewTarget_Bloom" + std::to_string(level));
                native.Usage = native.Usage | RHITextureUsage::ColorAttachment;
                if (!texture->Init(native)) return false;
                candidate.m_Textures[static_cast<size_t>(RHIViewTarget::Bloom0) + level] = std::move(texture);
            }
        }
        if (desc.EnableAutoExposure) {
            auto texture = std::make_unique<RHITexture>();
            auto native = RHITextureDesc::StorageTexture2D(1, 1, RHITextureFormat::RGBA16_FLOAT, "ViewTarget_Exposure");
            if (!texture->Init(native)) return false;
            candidate.m_Textures[static_cast<size_t>(RHIViewTarget::Exposure)] = std::move(texture);
        }
        if (desc.EnableDDGI) {
            const uint32_t gx = (desc.DDGIGridX == 0 && desc.DDGIGridY == 0 && desc.DDGIGridZ == 0) ? 1u : desc.DDGIGridX;
            const uint32_t gy = (desc.DDGIGridX == 0 && desc.DDGIGridY == 0 && desc.DDGIGridZ == 0) ? 1u : desc.DDGIGridY;
            const uint32_t gz = (desc.DDGIGridX == 0 && desc.DDGIGridY == 0 && desc.DDGIGridZ == 0) ? 1u : desc.DDGIGridZ;
            const uint32_t cascades = std::clamp(desc.DDGICascadeCount, 1u, MaxDDGICascades);
            const auto ddgiExtent = ComputeDDGIAtlasExtent(gx, gy, gz, cascades);
            if (!ddgiExtent.Valid) return false;
            auto irradTex = std::make_unique<RHITexture>();
            auto irradDesc = RHITextureDesc::StorageTexture2D(
                ddgiExtent.IrradianceWidth, ddgiExtent.IrradianceHeight,
                RHITextureFormat::RGBA16_FLOAT, "ViewTarget_DDGI_Irradiance");
            if (!irradTex->Init(irradDesc)) return false;
            candidate.m_Textures[static_cast<size_t>(RHIViewTarget::DDGI)] = std::move(irradTex);

            auto distTex = std::make_unique<RHITexture>();
            auto distDesc = RHITextureDesc::StorageTexture2D(
                ddgiExtent.DistanceWidth, ddgiExtent.DistanceHeight,
                RHITextureFormat::RGBA16_FLOAT, "ViewTarget_DDGI_Distance");
            if (!distTex->Init(distDesc)) return false;
            candidate.m_Textures[static_cast<size_t>(RHIViewTarget::DDGIDistance)] = std::move(distTex);
        }
        if (desc.EnableHiZ) {
            candidate.m_HiZUsefulLevels = ComputeUsefulHiZLevelCount(inW, inH);
            candidate.m_HiZAllocatedLevels = ComputeAllocatedHiZLevelCount(inW, inH);
            uint32_t mipWidth = inW;
            uint32_t mipHeight = inH;
            for (uint32_t level = 0; level < candidate.m_HiZAllocatedLevels; ++level) {
                auto texture = std::make_unique<RHITexture>();
                auto native = RHITextureDesc::StorageTexture2D(
                    std::max(1u, mipWidth), std::max(1u, mipHeight), RHITextureFormat::R32_FLOAT,
                    "ViewTarget_HiZ" + std::to_string(level));
                if (!texture->Init(native)) return false;
                if (level < 8) {
                    candidate.m_Textures[static_cast<size_t>(RHIViewTarget::HiZ0) + level] = std::move(texture);
                } else {
                    candidate.m_ExtraHiZTextures[level - 8] = std::move(texture);
                }
                mipWidth = std::max(1u, mipWidth >> 1);
                mipHeight = std::max(1u, mipHeight >> 1);
            }
        }
        for (uint8_t i = 0; i < desc.HistoryCount; ++i)
            if (!createOutput(i ? RHIViewTarget::History1 : RHIViewTarget::History0, sceneColor, 1, false)) return false;
        if (desc.HistoryCount > 1 && desc.EnableDepth && desc.Samples == 1 &&
            !create(RHIViewTarget::TAAHistoryDepth, desc.DepthFormat, 1, true)) return false;
        if (desc.EnableVelocity &&
            (!create(RHIViewTarget::Velocity, RHITextureFormat::RG16_FLOAT, 1, false) ||
             !create(RHIViewTarget::MotionPreviousDepth, RHITextureFormat::R32_FLOAT, 1, false))) return false;
        if (desc.EnableReactive && !create(RHIViewTarget::Reactive, RHITextureFormat::R8_UNORM, 1, false)) return false;
        if (desc.EnableVolumetricFog) {
            const auto froxelExtent = ComputeFroxelGridExtent(inW, inH, desc.FroxelQuality);
            if (!froxelExtent.Width || !froxelExtent.Height || !froxelExtent.Depth) return false;
            const auto createFroxel = [&](RHIViewTarget slot) {
                auto texture = std::make_unique<RHITexture>();
                auto native = RHITextureDesc::StorageTexture3D(
                    froxelExtent.Width, froxelExtent.Height, froxelExtent.Depth, RHITextureFormat::RGBA16_FLOAT,
                    "ViewTarget_" + std::to_string(static_cast<unsigned>(slot)));
                if (!texture->Init(native)) return false;
                candidate.m_Textures[static_cast<size_t>(slot)] = std::move(texture);
                return true;
            };
            if (!createFroxel(RHIViewTarget::FroxelScattering) || !createFroxel(RHIViewTarget::FroxelIntegrated))
                return false;
            if (!createFroxel(RHIViewTarget::FroxelHistory0) || !createFroxel(RHIViewTarget::FroxelHistory1)) {
                if (fogHistory == FroxelHistoryPolicy::Required || !RHIDevice::Get().CanCreateResources())
                    return false;
                candidate.m_Textures[static_cast<size_t>(RHIViewTarget::FroxelHistory0)].reset();
                candidate.m_Textures[static_cast<size_t>(RHIViewTarget::FroxelHistory1)].reset();
            }
        }
        candidate.m_Initialized = true;
        candidate.m_Generation = s_NextViewGeneration.fetch_add(1);
        if (!candidate.Validate()) return false;
        *this = std::move(candidate); return true;
    }
}
