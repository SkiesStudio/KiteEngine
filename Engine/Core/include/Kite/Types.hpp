#pragma once
#include <cstdint>
#include <string_view>

namespace Kite {
    using u8  = uint8_t;
    using u16 = uint16_t;
    using u32 = uint32_t;
    using u64 = uint64_t;

    using i8  = int8_t;
    using i16 = int16_t;
    using i32 = int32_t;
    using i64 = int64_t;

    using f32 = float;
    using f64 = double;

    // Standard Surface Type matching Unity & Unreal Material Models
    enum class SurfaceType : uint32_t {
        Opaque      = 0, // Solid geometry (Writes depth, no blending)
        Cutout      = 1, // Alpha testing / MASK (Foliage, fences, grates - writes depth if alpha >= cutoff)
        Transparent = 2, // Standard Alpha Blending (Glass, tinted acrylic - back-to-front sorted, no depth write)
        Additive    = 3  // Additive Blending (Neon glow, laser beams, fire particles, taillight bloom)
    };

    // Standard Rasterizer Face Culling Mode
    enum class CullMode : uint32_t {
        Back  = 0, // Default back-face culling
        Front = 1, // Front-face culling
        None  = 2  // Two-sided geometry (Foliage leaves, fabric, flags, thin glass)
    };

    inline const char* SurfaceTypeToString(SurfaceType type) {
        switch (type) {
            case SurfaceType::Opaque:      return "Opaque";
            case SurfaceType::Cutout:      return "Cutout";
            case SurfaceType::Transparent: return "Transparent";
            case SurfaceType::Additive:    return "Additive";
            default:                       return "Opaque";
        }
    }

    inline SurfaceType StringToSurfaceType(std::string_view str) {
        if (str == "Cutout" || str == "cutout") return SurfaceType::Cutout;
        if (str == "Transparent" || str == "transparent") return SurfaceType::Transparent;
        if (str == "Additive" || str == "additive") return SurfaceType::Additive;
        return SurfaceType::Opaque;
    }

    inline const char* CullModeToString(CullMode mode) {
        switch (mode) {
            case CullMode::Back:  return "Back";
            case CullMode::Front: return "Front";
            case CullMode::None:  return "None";
            default:              return "Back";
        }
    }

    inline CullMode StringToCullMode(std::string_view str) {
        if (str == "Front" || str == "front") return CullMode::Front;
        if (str == "None" || str == "none" || str == "TwoSided" || str == "twosided" || str == "Two-Sided") return CullMode::None;
        return CullMode::Back;
    }

    // Standard Texture Channel Packing Mode (Unity & Unreal & glTF PBR standard)
    enum class TextureMode : uint32_t {
        SeparateMaps = 0, // Individual textures for Metallic, Roughness, and Ambient Occlusion
        PackedORM    = 1  // Single channel-packed texture (R: Occlusion, G: Roughness, B: Metallic)
    };

    inline const char* TextureModeToString(TextureMode mode) {
        switch (mode) {
            case TextureMode::SeparateMaps: return "SeparateMaps";
            case TextureMode::PackedORM:    return "PackedORM";
            default:                        return "SeparateMaps";
        }
    }

    inline TextureMode StringToTextureMode(std::string_view str) {
        if (str == "PackedORM" || str == "ORM" || str == "Packed" || str == "packed_orm") return TextureMode::PackedORM;
        return TextureMode::SeparateMaps;
    }

    // M51 Surface Relief & Displacement Policy
    enum class MaterialReliefMode : uint32_t {
        None               = 0, // Flat surface normal perturbation only (legacy default)
        ParallaxOcclusion  = 1, // Screen-space Parallax Occlusion Mapping + directional self-shadow
        NaniteTessellation = 2, // Hardware/SW micropolygon tessellation & vertex displacement
        Auto               = 3  // Tessellation when geometric displacement active/supported, else POM
    };

    inline const char* MaterialReliefModeToString(MaterialReliefMode mode) {
        switch (mode) {
            case MaterialReliefMode::ParallaxOcclusion:  return "ParallaxOcclusion";
            case MaterialReliefMode::NaniteTessellation: return "NaniteTessellation";
            case MaterialReliefMode::Auto:               return "Auto";
            case MaterialReliefMode::None:
            default:                                     return "None";
        }
    }

    inline MaterialReliefMode StringToMaterialReliefMode(std::string_view str) {
        if (str == "ParallaxOcclusion" || str == "parallaxocclusion" || str == "POM" || str == "pom" || str == "Parallax") {
            return MaterialReliefMode::ParallaxOcclusion;
        }
        if (str == "NaniteTessellation" || str == "nanitetessellation" || str == "Tessellation" || str == "tessellation" || str == "Displacement") {
            return MaterialReliefMode::NaniteTessellation;
        }
        if (str == "Auto" || str == "auto") {
            return MaterialReliefMode::Auto;
        }
        return MaterialReliefMode::None;
    }

    // M51 Part II UE5-Aligned Material Shading Model
    enum class MaterialShadingModel : uint32_t {
        DefaultLit       = 0,
        TwoSidedFoliage  = 1,
        Subsurface       = 2,
        ClearCoat        = 3,
        Cloth            = 4,
        Unlit            = 5
    };

    inline const char* MaterialShadingModelToString(MaterialShadingModel model) {
        switch (model) {
            case MaterialShadingModel::TwoSidedFoliage: return "TwoSidedFoliage";
            case MaterialShadingModel::Subsurface:      return "Subsurface";
            case MaterialShadingModel::ClearCoat:       return "ClearCoat";
            case MaterialShadingModel::Cloth:           return "Cloth";
            case MaterialShadingModel::Unlit:           return "Unlit";
            case MaterialShadingModel::DefaultLit:
            default:                                    return "DefaultLit";
        }
    }

    inline MaterialShadingModel StringToMaterialShadingModel(std::string_view str) {
        if (str == "TwoSidedFoliage" || str == "twosidedfoliage" || str == "Foliage") return MaterialShadingModel::TwoSidedFoliage;
        if (str == "Subsurface" || str == "subsurface") return MaterialShadingModel::Subsurface;
        if (str == "ClearCoat" || str == "Clearcoat" || str == "clearcoat") return MaterialShadingModel::ClearCoat;
        if (str == "Cloth" || str == "cloth" || str == "Sheen") return MaterialShadingModel::Cloth;
        if (str == "Unlit" || str == "unlit") return MaterialShadingModel::Unlit;
        return MaterialShadingModel::DefaultLit;
    }

    // Dynamic reflection probe capture scheduling policy
    enum class ReflectionProbeCaptureMode : uint8_t {
        Automatic = 0, // Re-captures automatically on tracked domain invalidations
        Manual    = 1  // Retains existing capture until explicit capture or manual request
    };

    inline const char* ReflectionProbeCaptureModeToString(ReflectionProbeCaptureMode mode) {
        switch (mode) {
            case ReflectionProbeCaptureMode::Manual: return "Manual";
            case ReflectionProbeCaptureMode::Automatic:
            default:                                 return "Automatic";
        }
    }

    inline ReflectionProbeCaptureMode StringToReflectionProbeCaptureMode(std::string_view str) {
        if (str == "Manual" || str == "manual") return ReflectionProbeCaptureMode::Manual;
        return ReflectionProbeCaptureMode::Automatic;
    }

    // Planar reflection capture scheduling policy (M15-U5-46)
    enum class PlanarReflectionCaptureMode : uint8_t {
        Automatic = 0, // Updates when plane, camera, scene, material or lighting stamps change
        Manual    = 1  // Retains existing capture until explicit capture or manual request
    };

    inline const char* PlanarReflectionCaptureModeToString(PlanarReflectionCaptureMode mode) {
        switch (mode) {
            case PlanarReflectionCaptureMode::Manual: return "Manual";
            case PlanarReflectionCaptureMode::Automatic:
            default:                                  return "Automatic";
        }
    }

    inline PlanarReflectionCaptureMode StringToPlanarReflectionCaptureMode(std::string_view str) {
        if (str == "Manual" || str == "manual") return PlanarReflectionCaptureMode::Manual;
        return PlanarReflectionCaptureMode::Automatic;
    }

    enum class ReflectionProbeStorageMode : uint8_t {
        Auto = 0,
        Cubemap = 1,
        Octahedral = 2
    };

    inline const char* ReflectionProbeStorageModeToString(ReflectionProbeStorageMode mode) {
        switch (mode) {
            case ReflectionProbeStorageMode::Auto:       return "Auto";
            case ReflectionProbeStorageMode::Cubemap:    return "Cubemap";
            case ReflectionProbeStorageMode::Octahedral: return "Octahedral";
            default:                                     return "Cubemap";
        }
    }

    inline ReflectionProbeStorageMode StringToReflectionProbeStorageMode(std::string_view str) {
        if (str == "Auto" || str == "auto") return ReflectionProbeStorageMode::Auto;
        if (str == "Octahedral" || str == "octahedral") return ReflectionProbeStorageMode::Octahedral;
        return ReflectionProbeStorageMode::Cubemap;
    }

    enum class DecalChannelMask : uint32_t {
        None      = 0u,
        BaseColor = 1u << 0,
        Normal    = 1u << 1,
        Roughness = 1u << 2,
        Metallic  = 1u << 3,
        All       = BaseColor | Normal | Roughness | Metallic
    };

    inline constexpr DecalChannelMask operator|(DecalChannelMask lhs, DecalChannelMask rhs) {
        return static_cast<DecalChannelMask>(static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs));
    }

    inline constexpr DecalChannelMask operator&(DecalChannelMask lhs, DecalChannelMask rhs) {
        return static_cast<DecalChannelMask>(static_cast<uint32_t>(lhs) & static_cast<uint32_t>(rhs));
    }

    inline constexpr DecalChannelMask operator~(DecalChannelMask mask) {
        return static_cast<DecalChannelMask>(~static_cast<uint32_t>(mask));
    }

    inline constexpr bool HasDecalChannel(DecalChannelMask mask, DecalChannelMask channel) {
        return (static_cast<uint32_t>(mask) & static_cast<uint32_t>(channel)) != 0u;
    }

    enum class DecalNormalBlendMode : uint8_t {
        ReorientedNormalMapping = 0,
        LinearBlend = 1
    };

    inline const char* DecalNormalBlendModeToString(DecalNormalBlendMode mode) {
        switch (mode) {
            case DecalNormalBlendMode::LinearBlend: return "LinearBlend";
            case DecalNormalBlendMode::ReorientedNormalMapping:
            default:                                return "ReorientedNormalMapping";
        }
    }

    inline DecalNormalBlendMode StringToDecalNormalBlendMode(std::string_view str) {
        if (str == "LinearBlend" || str == "linear_blend" || str == "Linear") {
            return DecalNormalBlendMode::LinearBlend;
        }
        return DecalNormalBlendMode::ReorientedNormalMapping;
    }
}
