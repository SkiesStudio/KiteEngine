#include <Kite/ResolvedSurface.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <algorithm>
#include <cmath>
#include <type_traits>

namespace Kite {
    bool IsSurfaceTextureBinding(const RHI::RHITexture& texture) {
        const auto& desc = texture.GetDesc();
        return texture.IsValid() && texture.GetSRV() && !desc.Is3D() && !desc.IsArray2D() && desc.ArrayLayers == 1 &&
            desc.SampleCount == 1 && !desc.IsCubeMap &&
            desc.Format != RHI::RHITextureFormat::R32_UINT &&
            desc.Format != RHI::RHITextureFormat::RG32_UINT &&
            desc.Format != RHI::RHITextureFormat::R64_UINT;
    }

    bool IsSurfaceTextureArrayBinding(const RHI::RHITexture& texture) {
        const auto& desc = texture.GetDesc();
        return texture.IsValid() && texture.GetSRV() && !desc.Is3D() && desc.IsArray2D() &&
            desc.SampleCount == 1 && !desc.IsCubeMap &&
            desc.Format != RHI::RHITextureFormat::R32_UINT &&
            desc.Format != RHI::RHITextureFormat::RG32_UINT &&
            desc.Format != RHI::RHITextureFormat::R64_UINT;
    }

    RHI::RHIMaterialConstants ResolvedSurface::ToMaterialConstants() const {
        RHI::RHIMaterialConstants data;
        if (!AuthoredMaterial) return data;
        data.UVTransform = glm::vec4(UVScale, UVOffset);
        data.DetailUVTransform = glm::vec4(DetailUVScale, DetailUVOffset);
        data.DetailParameters = glm::vec4(
            std::max(0.0f, DetailNormalStrength),
            MaterialParameterBounds::ClampFinite(
                HeightScale, MaterialParameterBounds::MinHeightScale,
                MaterialParameterBounds::MaxHeightScale, MaterialParameterBounds::DefaultHeightScale),
            MaterialParameterBounds::ClampFinite(
                ParallaxReferencePlane, MaterialParameterBounds::MinParallaxReferencePlane,
                MaterialParameterBounds::MaxParallaxReferencePlane, MaterialParameterBounds::DefaultParallaxReferencePlane),
            MaterialParameterBounds::ClampFinite(
                POMSelfShadowStrength, MaterialParameterBounds::MinPOMSelfShadowStrength,
                MaterialParameterBounds::MaxPOMSelfShadowStrength, MaterialParameterBounds::DefaultPOMSelfShadowStrength));
        data.Surface = glm::vec4(std::clamp(NormalStrength, 0.0f, 4.0f), std::clamp(AO, 0.0f, 1.0f),
            EnableSpecularHighlights ? 1.0f : 0.0f, EnableEnvironmentReflections ? 1.0f : 0.0f);
        data.CoatAnisotropy = glm::vec4(std::clamp(ClearcoatStrength, 0.0f, 1.0f),
            std::clamp(ClearcoatRoughness, 0.001f, 1.0f), std::clamp(AnisotropyStrength, -1.0f, 1.0f),
            std::clamp(AnisotropyRotation, 0.0f, 1.0f));
        const bool hasHeightTex = (TextureFlags & (1u << static_cast<uint32_t>(RHI::RHITextureSlot::Height))) != 0u;
        const bool ormSlotEnabled = (ShadingModel == RHI::RHIShadingModel::PackedORMTexturedPBR) &&
            ((TextureFlags & (1u << static_cast<uint32_t>(RHI::RHITextureSlot::Roughness))) != 0u);
        const float clampedSpec = MaterialParameterBounds::ClampFinite(
            Specular, MaterialParameterBounds::MinSpecular,
            MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
        const float clampedMicroShadow = MaterialParameterBounds::ClampFinite(
            MicroShadowStrength, MaterialParameterBounds::MinMicroShadowStrength,
            MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
        const float clampedSpecAA = MaterialParameterBounds::ClampFinite(
            SpecularAAStrength, MaterialParameterBounds::MinSpecularAAStrength,
            MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
        const float clampedPdoScale = MaterialParameterBounds::ClampFinite(
            PixelDepthOffsetScale, MaterialParameterBounds::MinPixelDepthOffsetScale,
            MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
        const uint32_t reliefMeta = RHI::PackMaterialReliefMeta(
            static_cast<uint32_t>(ReliefMode),
            static_cast<uint32_t>(std::clamp(ParallaxMinSteps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps)),
            static_cast<uint32_t>(std::clamp(ParallaxMaxSteps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps)),
            hasHeightTex,
            PackORMHeightInAlpha || ormSlotEnabled,
            POMSelfShadowStrength > 1e-4f,
            FlipNormalY,
            EnablePOMPixelDepthOffset,
            clampedMicroShadow > 1e-4f,
            clampedSpecAA > 1e-4f,
            ShadingModelUE == MaterialShadingModel::TwoSidedFoliage,
            false,
            true);
        const float clampedDispMag = MaterialParameterBounds::ClampFinite(
            DisplacementMagnitude, MaterialParameterBounds::MinDisplacementMagnitude,
            MaterialParameterBounds::MaxDisplacementMagnitude, MaterialParameterBounds::DefaultDisplacementMagnitude);
        data.Flags = glm::uvec4(TextureFlags, 1u, reliefMeta, RHI::FloatToRawUint(clampedDispMag));
        data.Refraction = glm::vec4(std::clamp(RefractionStrength, 0.0f, 1.0f),
            std::clamp(RefractionIOR, 1.0f, 3.0f), std::max(0.0f, RefractionThickness), RefractionEnabled ? 1.0f : 0.0f);
        data.RefractionTint = glm::clamp(RefractionTint, glm::vec3(0.0f), glm::vec3(1.0f));
        data.PackedFidelityParams = RHI::PackMaterialFidelityParams(clampedSpec, clampedMicroShadow, clampedSpecAA, clampedPdoScale);
        data.RefractionFrame.w = MaterialParameterBounds::ClampFinite(
            DisplacementCenter, MaterialParameterBounds::MinDisplacementCenter,
            MaterialParameterBounds::MaxDisplacementCenter, MaterialParameterBounds::DefaultDisplacementCenter);
        data.Sheen = SheenEnabled ? glm::vec4(glm::clamp(SheenColor, glm::vec3(0.0f), glm::vec3(1.0f)), std::clamp(SheenRoughness, 0.01f, 1.0f))
                                  : glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
        data.Subsurface = SubsurfaceEnabled ? glm::vec4(glm::clamp(SubsurfaceColor, glm::vec3(0.0f), glm::vec3(1.0f)), std::clamp(SubsurfaceRadius, 0.0f, 16.0f))
                                            : glm::vec4(0.0f);
        data.Absorption = glm::vec4(
            AbsorptionEnabled ? glm::max(AbsorptionColor, glm::vec3(0.0f)) : glm::vec3(0.0f),
            (AbsorptionEnabled || RefractionEnabled) ? std::clamp(Dispersion, 0.0f, 1.0f) : 0.0f);
        return data;
    }

    RHI::GPUMaterialReliefRecord ResolvedSurface::ToBindlessReliefRecord(uint32_t heightTexIndex, bool hasExplicitHeightMap) const {
        RHI::GPUMaterialReliefRecord relief{};
        if (!AuthoredMaterial) {
            relief.ReliefParams = glm::vec4(0.0f, 0.5f, 0.0f, 0.0f);
            relief.HeightMapAndMeta = glm::uvec4(heightTexIndex, RHI::FloatToRawUint(0.5f), 0u, 0u);
            return relief;
        }
        const float hScale = MaterialParameterBounds::ClampFinite(
            HeightScale, MaterialParameterBounds::MinHeightScale,
            MaterialParameterBounds::MaxHeightScale, MaterialParameterBounds::DefaultHeightScale);
        const float refPlane = MaterialParameterBounds::ClampFinite(
            ParallaxReferencePlane, MaterialParameterBounds::MinParallaxReferencePlane,
            MaterialParameterBounds::MaxParallaxReferencePlane, MaterialParameterBounds::DefaultParallaxReferencePlane);
        const float shadowStrength = MaterialParameterBounds::ClampFinite(
            POMSelfShadowStrength, MaterialParameterBounds::MinPOMSelfShadowStrength,
            MaterialParameterBounds::MaxPOMSelfShadowStrength, MaterialParameterBounds::DefaultPOMSelfShadowStrength);
        const float dispMag = MaterialParameterBounds::ClampFinite(
            DisplacementMagnitude, MaterialParameterBounds::MinDisplacementMagnitude,
            MaterialParameterBounds::MaxDisplacementMagnitude, MaterialParameterBounds::DefaultDisplacementMagnitude);
        const float dispCenter = MaterialParameterBounds::ClampFinite(
            DisplacementCenter, MaterialParameterBounds::MinDisplacementCenter,
            MaterialParameterBounds::MaxDisplacementCenter, MaterialParameterBounds::DefaultDisplacementCenter);
        const bool ormSlotEnabled = (ShadingModel == RHI::RHIShadingModel::PackedORMTexturedPBR) &&
            ((TextureFlags & (1u << static_cast<uint32_t>(RHI::RHITextureSlot::Roughness))) != 0u);
        const float clampedSpec = MaterialParameterBounds::ClampFinite(
            Specular, MaterialParameterBounds::MinSpecular,
            MaterialParameterBounds::MaxSpecular, MaterialParameterBounds::DefaultSpecular);
        const float clampedMicroShadow = MaterialParameterBounds::ClampFinite(
            MicroShadowStrength, MaterialParameterBounds::MinMicroShadowStrength,
            MaterialParameterBounds::MaxMicroShadowStrength, MaterialParameterBounds::DefaultMicroShadowStrength);
        const float clampedSpecAA = MaterialParameterBounds::ClampFinite(
            SpecularAAStrength, MaterialParameterBounds::MinSpecularAAStrength,
            MaterialParameterBounds::MaxSpecularAAStrength, MaterialParameterBounds::DefaultSpecularAAStrength);
        const float clampedPdoScale = MaterialParameterBounds::ClampFinite(
            PixelDepthOffsetScale, MaterialParameterBounds::MinPixelDepthOffsetScale,
            MaterialParameterBounds::MaxPixelDepthOffsetScale, MaterialParameterBounds::DefaultPixelDepthOffsetScale);
        relief.ReliefParams = glm::vec4(hScale, refPlane, shadowStrength, dispMag);
        relief.HeightMapAndMeta = glm::uvec4(
            heightTexIndex,
            RHI::FloatToRawUint(dispCenter),
            RHI::PackMaterialReliefMeta(
                static_cast<uint32_t>(ReliefMode),
                static_cast<uint32_t>(std::clamp(ParallaxMinSteps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps)),
                static_cast<uint32_t>(std::clamp(ParallaxMaxSteps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps)),
                hasExplicitHeightMap,
                PackORMHeightInAlpha || ormSlotEnabled,
                shadowStrength > 1e-4f,
                FlipNormalY,
                EnablePOMPixelDepthOffset,
                clampedMicroShadow > 1e-4f,
                clampedSpecAA > 1e-4f,
                ShadingModelUE == MaterialShadingModel::TwoSidedFoliage,
                false,
                true),
            RHI::PackMaterialFidelityParams(clampedSpec, clampedMicroShadow, clampedSpecAA, clampedPdoScale));
        return relief;
    }

    void ResolvedSurface::ApplyToPushConstants(RHI::RHIObjectPushConstants& constants) const {
        constants.ColorPrimary = BaseColor;
        constants.ColorSecondary = AuthoredMaterial ? glm::vec4(EmissionColor, EmissionIntensity) : PatternSecondary;
        constants.Params = glm::vec4(UVScale.x, static_cast<float>(ShadingModel), Roughness, Metallic);
        constants.MaterialExtra = glm::vec4(UVOffset, AlphaCutoff, static_cast<float>(Surface));
    }

    uint64_t MaterialResolver::ComputeGeneration(const RHI::RHIMaterial& material) {
        const auto& desc = material.GetDesc();
        uint64_t hash = 1469598103934665603ull;
        const auto mix = [&hash](const auto& value) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
            for (size_t i = 0; i < sizeof(value); ++i) { hash ^= bytes[i]; hash *= 1099511628211ull; }
        };
        mix(desc.BaseColor); mix(desc.Roughness); mix(desc.Metallic); mix(desc.AO); mix(desc.NormalStrength);
        mix(desc.EmissiveColor); mix(desc.EmissiveIntensity); mix(desc.UVScale); mix(desc.UVOffset);
        mix(desc.ClearcoatStrength); mix(desc.ClearcoatRoughness); mix(desc.AnisotropyStrength); mix(desc.AnisotropyRotation);
        mix(desc.RefractionEnabled); mix(desc.RefractionStrength); mix(desc.RefractionIOR); mix(desc.RefractionThickness);
        mix(desc.SheenEnabled); mix(desc.SheenColor); mix(desc.SheenRoughness);
        mix(desc.SubsurfaceEnabled); mix(desc.SubsurfaceColor); mix(desc.SubsurfaceRadius);
        mix(desc.AbsorptionEnabled); mix(desc.AbsorptionColor); mix(desc.Dispersion); mix(desc.TextureEnableMask);
        mix(desc.SurfaceType); mix(desc.CullMode); mix(desc.DepthWrite); mix(desc.RenderQueue);
        mix(desc.ShadingModel); mix(desc.AlphaCutoff); mix(desc.TextureMode); mix(desc.UseORMMap);
        mix(desc.DetailUVScale); mix(desc.DetailUVOffset); mix(desc.DetailNormalStrength);
        mix(desc.RefractionTint); mix(desc.EnableSpecularHighlights); mix(desc.EnableEnvironmentReflections);
        mix(desc.ReliefMode); mix(desc.HeightScale); mix(desc.ParallaxMinSteps); mix(desc.ParallaxMaxSteps);
        mix(desc.ParallaxReferencePlane); mix(desc.POMSelfShadowStrength); mix(desc.DisplacementMagnitude);
        mix(desc.DisplacementCenter); mix(desc.PackORMHeightInAlpha); mix(desc.UseHeightMap);
        mix(desc.FlipNormalY); mix(desc.Specular); mix(desc.MicroShadowStrength);
        mix(desc.SpecularAAStrength); mix(desc.EnablePOMPixelDepthOffset);
        mix(desc.PixelDepthOffsetScale); mix(desc.MaterialShadingModel);
        const auto mixPath = [&](const std::string& path) {
            const auto size = path.size();
            mix(size);
            for (const auto character : path) mix(character);
        };
        mixPath(desc.ORMPath);
        for (uint32_t i = 0; i < static_cast<uint32_t>(RHI::RHITextureSlot::Count); ++i) {
            const auto slot = static_cast<RHI::RHITextureSlot>(i);
            mixPath(material.GetTexturePath(slot));
            // GetTexture creates a fallback for unassigned slots. Generation
            // hashing must remain CPU-only and reflect authored bindings only.
            const auto texture = material.HasTexture(slot) ? material.GetTexture(slot) : nullptr;
            const auto handle = texture ? texture->GetHandle() : RHI::RHIResourceHandle{};
            mix(handle.Epoch); mix(handle.Slot); mix(handle.Generation);
        }
        return hash ? hash : 1;
    }

    ResolvedSurface MaterialResolver::Resolve(const RHI::RHIMaterial& material, uint64_t generation) {
        const auto& desc = material.GetDesc();
        ResolvedSurface result;
        result.Generation = generation ? generation : ComputeGeneration(material);
        auto finite = [](const auto& value) {
            if constexpr (std::is_floating_point_v<std::decay_t<decltype(value)>>) return std::isfinite(value);
            else { for (glm::length_t i = 0; i < value.length(); ++i) if (!std::isfinite(value[i])) return false; }
            return true;
        };
        if (!finite(desc.BaseColor) || !finite(desc.Roughness) || !finite(desc.Metallic) || !finite(desc.AO) ||
            !finite(desc.NormalStrength) || !finite(desc.EmissiveColor) || !finite(desc.EmissiveIntensity) ||
            !finite(desc.UVScale) || !finite(desc.UVOffset) || !finite(desc.DetailUVScale) || !finite(desc.DetailUVOffset) ||
            !finite(desc.DetailNormalStrength) || !finite(desc.ClearcoatStrength) || !finite(desc.ClearcoatRoughness) ||
            !finite(desc.AnisotropyStrength) || !finite(desc.AnisotropyRotation) || !finite(desc.AlphaCutoff) ||
            !finite(desc.SheenColor) || !finite(desc.SheenRoughness) || !finite(desc.SubsurfaceColor) ||
            !finite(desc.SubsurfaceRadius) || !finite(desc.AbsorptionColor) || !finite(desc.Dispersion) ||
            !finite(desc.RefractionStrength) || !finite(desc.RefractionIOR) || !finite(desc.RefractionThickness) || !finite(desc.RefractionTint) ||
            !finite(desc.HeightScale) || !finite(desc.ParallaxReferencePlane) || !finite(desc.POMSelfShadowStrength) ||
            !finite(desc.DisplacementMagnitude) || !finite(desc.DisplacementCenter) ||
            !finite(desc.Specular) || !finite(desc.MicroShadowStrength) ||
            !finite(desc.SpecularAAStrength) || !finite(desc.PixelDepthOffsetScale)) {
            result.Valid = false;
            result.Diagnostic = "SURFACE_NONFINITE_INPUT: canonical material values must be finite";
            return result;
        }
        if (static_cast<uint32_t>(desc.SurfaceType) > static_cast<uint32_t>(SurfaceType::Additive) ||
            static_cast<uint32_t>(desc.CullMode) > static_cast<uint32_t>(CullMode::None) ||
            static_cast<uint32_t>(desc.TextureMode) > static_cast<uint32_t>(TextureMode::PackedORM) ||
            static_cast<uint32_t>(desc.ReliefMode) > static_cast<uint32_t>(MaterialReliefMode::Auto) ||
            static_cast<uint32_t>(desc.ShadingModel) > static_cast<uint32_t>(RHI::RHIShadingModel::PackedORMTexturedPBR)) {
            result.Valid = false;
            result.Diagnostic = "SURFACE_INVALID_POLICY: invalid surface, cull or shading policy";
            return result;
        }
        result.BaseColor = desc.BaseColor;
        result.Metallic = std::clamp(desc.Metallic, 0.0f, 1.0f);
        result.Roughness = std::clamp(desc.Roughness, 0.04f, 1.0f);
        result.AO = std::clamp(desc.AO, 0.0f, 1.0f);
        result.NormalStrength = std::max(0.0f, desc.NormalStrength);
        result.EmissionColor = glm::max(desc.EmissiveColor, glm::vec3(0.0f));
        result.EmissionIntensity = std::max(0.0f, desc.EmissiveIntensity);
        result.UVScale = desc.UVScale; result.UVOffset = desc.UVOffset;
        result.DetailUVScale = desc.DetailUVScale; result.DetailUVOffset = desc.DetailUVOffset;
        result.DetailNormalStrength = std::max(0.0f, desc.DetailNormalStrength);
        result.ClearcoatStrength = std::clamp(desc.ClearcoatStrength, 0.0f, 1.0f);
        result.ClearcoatRoughness = std::clamp(desc.ClearcoatRoughness, 0.001f, 1.0f);
        result.AnisotropyStrength = std::clamp(desc.AnisotropyStrength, -1.0f, 1.0f);
        result.AnisotropyRotation = std::clamp(desc.AnisotropyRotation, 0.0f, 1.0f);
        result.SheenEnabled = desc.SheenEnabled; result.SheenColor = glm::clamp(desc.SheenColor, glm::vec3(0.0f), glm::vec3(1.0f)); result.SheenRoughness = std::clamp(desc.SheenRoughness, 0.01f, 1.0f);
        result.SubsurfaceEnabled = desc.SubsurfaceEnabled; result.SubsurfaceColor = glm::clamp(desc.SubsurfaceColor, glm::vec3(0.0f), glm::vec3(1.0f)); result.SubsurfaceRadius = std::clamp(desc.SubsurfaceRadius, 0.0f, 16.0f);
        result.AbsorptionEnabled = desc.AbsorptionEnabled; result.AbsorptionColor = glm::max(desc.AbsorptionColor, glm::vec3(0.0f)); result.Dispersion = std::clamp(desc.Dispersion, 0.0f, 1.0f);
        result.ReliefMode = desc.ReliefMode;
        result.HeightScale = std::clamp(desc.HeightScale, MaterialParameterBounds::MinHeightScale, MaterialParameterBounds::MaxHeightScale);
        result.ParallaxMinSteps = std::clamp(desc.ParallaxMinSteps, MaterialParameterBounds::MinParallaxSteps, MaterialParameterBounds::MaxParallaxSteps);
        result.ParallaxMaxSteps = std::clamp(desc.ParallaxMaxSteps, result.ParallaxMinSteps, MaterialParameterBounds::MaxParallaxSteps);
        result.ParallaxReferencePlane = std::clamp(desc.ParallaxReferencePlane, MaterialParameterBounds::MinParallaxReferencePlane, MaterialParameterBounds::MaxParallaxReferencePlane);
        result.POMSelfShadowStrength = std::clamp(desc.POMSelfShadowStrength, MaterialParameterBounds::MinPOMSelfShadowStrength, MaterialParameterBounds::MaxPOMSelfShadowStrength);
        result.DisplacementMagnitude = std::clamp(desc.DisplacementMagnitude, MaterialParameterBounds::MinDisplacementMagnitude, MaterialParameterBounds::MaxDisplacementMagnitude);
        result.DisplacementCenter = std::clamp(desc.DisplacementCenter, MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter);
        result.PackORMHeightInAlpha = desc.PackORMHeightInAlpha;
        result.FlipNormalY = desc.FlipNormalY;
        result.Specular = std::clamp(desc.Specular, MaterialParameterBounds::MinSpecular, MaterialParameterBounds::MaxSpecular);
        result.MicroShadowStrength = std::clamp(desc.MicroShadowStrength, MaterialParameterBounds::MinMicroShadowStrength, MaterialParameterBounds::MaxMicroShadowStrength);
        result.SpecularAAStrength = std::clamp(desc.SpecularAAStrength, MaterialParameterBounds::MinSpecularAAStrength, MaterialParameterBounds::MaxSpecularAAStrength);
        result.EnablePOMPixelDepthOffset = desc.EnablePOMPixelDepthOffset;
        result.PixelDepthOffsetScale = std::clamp(desc.PixelDepthOffsetScale, MaterialParameterBounds::MinPixelDepthOffsetScale, MaterialParameterBounds::MaxPixelDepthOffsetScale);
        result.ShadingModelUE = desc.MaterialShadingModel;
        result.RefractionEnabled = desc.RefractionEnabled; result.RefractionStrength = std::clamp(desc.RefractionStrength, 0.0f, 1.0f); result.RefractionIOR = std::clamp(desc.RefractionIOR, 1.0f, 3.0f);
        result.RefractionThickness = std::clamp(desc.RefractionThickness, 0.0f, 100.0f); result.RefractionTint = glm::clamp(desc.RefractionTint, glm::vec3(0.0f), glm::vec3(1.0f));
        result.Surface = desc.SurfaceType; result.Cull = desc.CullMode; result.DepthWrite = desc.DepthWrite;
        result.RenderQueue = desc.RenderQueue;
        result.ShadingModel = desc.TextureMode == TextureMode::PackedORM
            ? RHI::RHIShadingModel::PackedORMTexturedPBR : desc.ShadingModel;
        result.AlphaCutoff = std::clamp(desc.AlphaCutoff, 0.0f, 1.0f);
        result.EnableSpecularHighlights = desc.EnableSpecularHighlights; result.EnableEnvironmentReflections = desc.EnableEnvironmentReflections;
        result.TextureFlags = material.BuildConstants().Flags.x;
        for (size_t i = 0; i < result.Textures.size(); ++i) {
            const auto slot = static_cast<RHI::RHITextureSlot>(i);
            result.Textures[i].Path = (i == 2 && desc.TextureMode == TextureMode::PackedORM)
                ? desc.ORMPath : material.GetTexturePath(slot);
            if (material.HasTexture(slot)) {
                result.Textures[i].Native = material.GetTexture(slot);
                if (!IsSurfaceTextureBinding(*result.Textures[i].Native)) {
                    result.Valid = false;
                    result.Diagnostic = "SURFACE_TEXTURE_INVALID: assigned map requires a live single-sample float Texture2D SRV";
                    return result;
                }
            }
        }
        result.Valid = true;
        return result;
    }

    ResolvedSurface MaterialResolver::Resolve(const RenderMaterialData& snapshot) {
        if (snapshot.RHIMaterialAsset) {
            auto result = Resolve(*snapshot.RHIMaterialAsset);
            if (snapshot.ContentRevision) {
                result.Generation ^= snapshot.ContentRevision;
                result.Generation *= 1099511628211ull;
                if (!result.Generation) result.Generation = 1;
            }
            return result;
        }
        ResolvedSurface result;
        result.AuthoredMaterial = false;
        result.BaseColor = snapshot.AlbedoColor;
        result.PatternSecondary = snapshot.SecondaryColor;
        result.UVScale = snapshot.TileScale;
        result.ShadingModel = static_cast<RHI::RHIShadingModel>(snapshot.PatternMode);
        const bool explicitMatte = (snapshot.Roughness > 0.51f);
        result.Roughness = explicitMatte
            ? std::clamp(snapshot.Roughness, 0.04f, 1.0f)
            : (snapshot.PatternMode == 0 || snapshot.PatternMode == 1 ? 0.15f : 0.5f);
        result.Metallic = explicitMatte
            ? std::clamp(snapshot.Metallic, 0.0f, 1.0f)
            : (snapshot.PatternMode == 0 || snapshot.PatternMode == 1 ? 0.05f : 0.0f);
        result.Cull = CullMode::None;
        uint64_t hash = 1469598103934665603ull;
        auto mix = [&](const auto& value) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
            for (size_t i = 0; i < sizeof(value); ++i) { hash ^= bytes[i]; hash *= 1099511628211ull; }
        };
        mix(result.BaseColor); mix(result.PatternSecondary); mix(result.UVScale); mix(result.ShadingModel);
        mix(result.Roughness); mix(result.Metallic); mix(snapshot.ContentRevision);
        result.Generation = hash ? hash : 1;
        result.Valid = snapshot.PatternMode >= 0 && snapshot.PatternMode <= static_cast<int>(RHI::RHIShadingModel::PackedORMTexturedPBR);
        for (glm::length_t i = 0; i < 4; ++i)
            result.Valid &= std::isfinite(result.BaseColor[i]) && std::isfinite(result.PatternSecondary[i]);
        result.Valid &= std::isfinite(result.UVScale.x) && std::isfinite(result.UVScale.y);
        if (!result.Valid) result.Diagnostic = "SURFACE_LEGACY_INVALID: invalid procedural snapshot inputs";
        return result;
    }

    ResolvedSurface MaterialResolver::ResolvePreview(const RHI::RHIMaterial& material, uint64_t generation) {
        return Resolve(material, generation);
    }

    ResolvedSurface MaterialResolver::ResolveRuntime(const RenderMaterialData& snapshot) {
        return Resolve(snapshot);
    }
}
