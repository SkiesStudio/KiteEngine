#pragma once
#include <Kite/Export.hpp>

#include <Kite/Types.hpp>
#include <Kite/FroxelShaderConstants.hpp>
#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class Material;
    class RenderBackendPolicy;

    // =========================================================================
    // 1. Canonical Vertex Layout Contracts
    // =========================================================================
    namespace VertexLayoutContract {
        constexpr uint32_t StaticVertexStride = sizeof(RHI::RHIVertex3D);         // 64 bytes
        constexpr uint32_t SkinnedVertexStride = sizeof(RHI::RHISkinnedVertex3D); // 96 bytes

        constexpr uint32_t PositionOffset = offsetof(RHI::RHIVertex3D, Position); // 0
        constexpr uint32_t NormalOffset   = offsetof(RHI::RHIVertex3D, Normal);   // 12
        constexpr uint32_t TangentOffset  = offsetof(RHI::RHIVertex3D, Tangent);  // 24
        constexpr uint32_t TexCoordOffset = offsetof(RHI::RHIVertex3D, TexCoord); // 40
        constexpr uint32_t ColorOffset    = offsetof(RHI::RHIVertex3D, Color);    // 48

        // Canonical vertex input description for graphics pipeline creation
        RHI::RHIVertexInputDesc GetCanonicalVertexInputDesc();
        // Canonical 96-byte vertex input description for hardware skinned graphics pipelines
        RHI::RHIVertexInputDesc GetCanonicalSkinnedVertexInputDesc();
    }

    // =========================================================================
    // 1B. Hardware Skinning SM 6.0 / Vulkan Binding Contracts (M19-A2.2)
    // =========================================================================
    namespace SkinningContract {
        constexpr uint32_t PaletteRegister = 0;                 // t0, space6 StructuredBuffer<float4>
        constexpr uint32_t PaletteSpace = 6;
        constexpr uint32_t PaletteFloat4sPerJoint = 3;          // 48-byte 3x4 affine stride
        constexpr uint32_t MaxSupportedJoints = 1024;
        constexpr uint32_t DrawConstantsSliceBytes = 256;
        constexpr uint32_t ForwardDrawConstantsRegister = 9;    // b9, space0
        constexpr uint32_t MaterialGraphDrawConstantsRegister = 10; // b10, space0
        constexpr uint32_t ShadowDrawConstantsRegister = 2;     // b2, space0
        constexpr uint32_t VelocityDrawConstantsRegister = 2;   // b2, space0
        constexpr uint32_t ObjectIDDrawConstantsRegister = 1;   // b1, space0
        constexpr uint32_t MaxD3D12RootSignatureDwords = 64;
    }

    // =========================================================================
    // 2. Constant Buffer and Root Constant Contracts
    // =========================================================================
    namespace ConstantBufferContract {
        // Frame constants: register b1, space 0 (512 bytes CBV aligned: 256B legacy + 256B LWC tail)
        constexpr uint32_t FrameConstantsRegister = 1;
        constexpr uint32_t FrameConstantsSpace = 0;
        constexpr size_t   FrameConstantsSize = 512;

        // Object root constants: space 0 (128 bytes push constants)
        constexpr uint32_t ObjectRootConstantsSpace = 0;
        constexpr size_t   ObjectRootConstantsSize = 128;

        // Light constants: register b2, space 0
        constexpr uint32_t LightConstantsRegister = 2;
        constexpr uint32_t LightConstantsSpace = 0;

        // Material constants: register b3, space 0 (256 bytes CBV aligned)
        constexpr uint32_t MaterialConstantsRegister = 3;
        constexpr uint32_t MaterialConstantsSpace = 0;
        constexpr size_t   MaterialConstantsSize = sizeof(RHI::RHIMaterialConstants); // 256

        // Tone mapping constants: register b0, space 0 (256 bytes CBV aligned)
        constexpr uint32_t ToneMappingConstantsRegister = 0;
        constexpr uint32_t ToneMappingConstantsSpace = 0;
        constexpr size_t   ToneMappingConstantsSize = 256;

    }

    // =========================================================================
    // 3. Texture Slot and Color Space Contracts
    // =========================================================================
    enum class TextureColorSpace : uint8_t {
        Linear = 0,
        sRGB   = 1
    };

    struct TextureSlotContractInfo {
        RHI::RHITextureSlot Slot;
        const char* Name;
        const char* SemanticRole;
        TextureColorSpace ColorSpace;
        nri::Format ExpectedFormat;
    };

    namespace TextureSlotContract {
        constexpr uint32_t SlotCount = static_cast<uint32_t>(RHI::RHITextureSlot::Count); // 11

        // Role & color space mapping for all standard texture slots
        KITE_API const TextureSlotContractInfo& GetSlotInfo(RHI::RHITextureSlot slot);
        KITE_API bool IsSRGBSlot(RHI::RHITextureSlot slot);
        KITE_API std::string_view GetSlotName(RHI::RHITextureSlot slot);
    }

    // =========================================================================
    // 5. Depth, Clip and Coordinate System Contracts
    // =========================================================================
    namespace DepthClipContract {
        // Right-handed coordinate system: +X right, +Y up, -Z into screen (camera looks down -Z)
        constexpr bool IsRightHanded = true;

        // Front face winding & culling conventions
        constexpr bool FrontCounterClockwise = true;

        // Clip NDC depth range (Modern RHI D3D12/Vulkan Reversed-Z: [1.0, 0.0])
        KITE_API void GetDepthRange(RendererBackendType backend, float& outNearZ, float& outFarZ);
        KITE_API nri::CompareOp GetDefaultDepthCompareOp();
    }

    // =========================================================================
    // 6. Surface Mode, Blending and Culling Contracts
    // =========================================================================
    namespace SurfaceBlendContract {
        RHI::RHIBlendAttachmentDesc GetBlendAttachmentDesc(SurfaceType surface);
        RHI::RHIDepthStencilDesc    GetDepthStencilDesc(SurfaceType surface, bool depthWriteOverride = true);
        RHI::RHIRasterizerDesc      GetRasterizerDesc(CullMode cull, bool wireframe = false);
    }

    // =========================================================================
    // 7. Capability and Fallback Reporting Contract
    // =========================================================================
    namespace CapabilityContract {
        // Validates whether the authored material properties can be fully executed on the target backend
        // Returns true if supported; if unsupported, returns false and outputs an explicit diagnostic
        // CRITICAL CONTRACT: Under unsupported backends, authored material properties are NEVER mutated or reset.
        bool ValidateMaterialCompatibility(RendererBackendType backend, const Material& material, std::string& outDiagnostic);
    }

    // =========================================================================
    // 8. Occlusion and Shading Separation Contracts (M15-U4)
    // =========================================================================
    namespace OcclusionContract {
        enum class DataflowMode : uint8_t {
            PostLightingComposite = 0, // Fallback composite path after forward lighting
            PreLightingSeparated  = 1  // M15-U4 pre-lighting dataflow: AO modulates only indirect/ambient
        };

        // Validates whether a separate physical indirect render target is required for the given dataflow mode.
        // Under PreLightingSeparated forward shading, a separate indirect target is NOT required.
        bool IsSeparateIndirectTargetRequired(DataflowMode mode);

        // Returns architectural rationale documentation regarding separate indirect targets.
        std::string_view GetIndirectTargetDecisionRationale();

        // =====================================================================
        // M15-U4-C: Half-Resolution, Bilateral Reconstruction & Depth Edge Protection
        // =====================================================================
        struct Resolution2D {
            uint32_t Width = 0;
            uint32_t Height = 0;
            bool operator==(const Resolution2D&) const = default;
        };

        // Computes half-resolution dimensions for GTAO targets from full-resolution extent.
        // Handles even, odd, and degenerate dimensions (e.g. 1920x1080 -> 960x540, 1919x1079 -> 959x539, 1x1 -> 1x1).
        Resolution2D ComputeHalfResolution(uint32_t fullWidth, uint32_t fullHeight);

    }

    // =========================================================================
    // 9. Hi-Z Depth Pyramid Contracts (M15-U5-A: U5-05.1 - U5-07.2)
    // =========================================================================
    namespace HiZContract {
        constexpr float NearDepth = 0.0f;
        constexpr float FarDepth = 1.0f;
        constexpr uint32_t MaxLevels = RHI::RHIViewTargets::MaxHiZLevels;
        constexpr uint32_t SSRBindingLevels = RHI::RHIViewTargets::MinSSRHiZLevels;

        struct PyramidExtent {
            uint32_t Width = 0;
            uint32_t Height = 0;
            bool operator==(const PyramidExtent&) const = default;
        };

        // Useful reduction depth from full resolution down to 1x1 (inclusive). Returns 0 for zero extents.
        uint32_t ComputeUsefulLevelCount(uint32_t fullWidth, uint32_t fullHeight);

        // Allocated RHI Hi-Z levels: max(SSRBindingLevels, ComputeUsefulLevelCount). Returns 0 for zero extents.
        uint32_t ComputeAllocatedLevelCount(uint32_t fullWidth, uint32_t fullHeight);

        // Computes extent of Hi-Z level using floor-halving clamped to [1, full]. Returns {0,0} on invalid input.
        PyramidExtent ComputeLevelExtent(uint32_t fullWidth, uint32_t fullHeight, uint32_t level);

    }

    // =========================================================================
    // Reflection Capture Contract (M15-U5-B)
    // =========================================================================
    namespace ReflectionCaptureContract {
        constexpr uint32_t FaceCount = 6u;
        constexpr uint32_t DefaultResolution = 128u;
        constexpr uint32_t MinResolution = 16u;
        constexpr uint32_t MaxResolution = 1024u;
        constexpr float FaceFovDegrees = 90.0f;
        constexpr float FaceAspectRatio = 1.0f;
        constexpr float MinNearPlane = 0.01f;
        constexpr uint32_t MaxPrefilterMipCount = 5u;
        constexpr uint32_t MinPrefilterSampleCount = 16u;
        constexpr uint32_t DefaultPrefilterSampleCount = 64u;
        constexpr uint32_t MaxPrefilterSampleCount = 1024u;

        struct ReflectionPrefilterPolicy {
            uint32_t Resolution = DefaultResolution;
            uint32_t MipCount = MaxPrefilterMipCount;
            uint32_t SampleCount = DefaultPrefilterSampleCount;
            nri::Format ColorFormat = nri::Format::RGBA16_SFLOAT;
        };

        struct CubeFaceBasis {
            uint32_t FaceIndex = 0;
            glm::vec3 Forward{ 1.0f, 0.0f, 0.0f };
            glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
            glm::vec3 Right{ 0.0f, 0.0f, -1.0f };
            bool FlipHorizontalForCubemapCopy = true;
        };

        struct ReflectionCapturePolicy {
            uint32_t Resolution = DefaultResolution;
            uint8_t SampleCount = 1u;
            nri::Format ColorFormat = nri::Format::RGBA16_SFLOAT;
            nri::Format DepthFormat = nri::Format::D32_SFLOAT;
            bool IncludeOpaqueAndCutout = true;
            bool IncludeSkybox = true;
            bool IncludeSelectedShadows = true;
            bool IncludeDirectionalShadows = true;
            bool IncludeLocalShadows = true;
            bool IncludeTransparent = false;
            bool IncludeParticles = false;
            bool IncludeEditorOverlays = false;
            bool AllowSSR = false;
            bool AllowProbeSampling = false;
            bool IsolateMainViewTAA = true;
            float NearPlane = 0.1f;
            float FarPlane = 100.0f;
            uint64_t ExcludeEntityID = 0;
            std::vector<uint64_t> AdditionalExcludedEntityIDs;
        };

        CubeFaceBasis GetCubeFaceBasis(uint32_t faceIndex);
        bool ValidateCubeFaceBasis(const CubeFaceBasis& basis, std::string* outReason = nullptr);
        bool ValidateCapturePolicy(const ReflectionCapturePolicy& policy, std::string* outReason = nullptr);

        PerspectiveCamera BuildCubeFaceCamera(
            const glm::vec3& probePosition,
            uint32_t faceIndex,
            float nearPlane,
            float farPlane);

        SceneRenderSettings SanitizeCaptureSettings(
            const SceneRenderSettings& mainSettings,
            const ReflectionCapturePolicy& policy);

        RenderWorld FilterCaptureWorld(
            const RenderWorld& sourceWorld,
            const ReflectionCapturePolicy& policy);

        // M15-U5-C: Cubemap roughness prefilter contracts (pure 3D cubemap space; no equirectangular conversion).
        uint32_t ComputePrefilterMipCount(uint32_t resolution);
        float ComputePrefilterRoughness(uint32_t mip, uint32_t mipCount);
        bool ValidatePrefilterPolicy(const ReflectionPrefilterPolicy& policy, std::string* outReason = nullptr);

        // M15-U5-D: Capture cache sizing, LRU eviction planning, and bounded frame scheduling.
        struct CaptureCacheSlotInfo {
            std::string ProbeKey;
            uint64_t ByteSize = 0;
            uint64_t LastUsedSequence = 0;
            bool PinProtected = false;
        };

        struct ScheduledCaptureWork {
            std::string ProbeKey;
            uint32_t RemainingFaces = FaceCount;
            uint64_t PriorityScore = 0;
        };

        struct ScheduledCaptureAllocation {
            std::string ProbeKey;
            uint32_t FacesToRun = 0;
        };

        uint64_t EstimateCubemapTextureBytes(
            uint32_t resolution,
            uint32_t mipCount,
            nri::Format colorFormat = nri::Format::RGBA16_SFLOAT);

        uint64_t EstimateDynamicProbeCacheBytes(
            uint32_t resolution,
            uint32_t mipCount,
            nri::Format colorFormat = nri::Format::RGBA16_SFLOAT);

        // M24-B2.1 (C24-04.1): Derived Power-of-Two Octahedral probe storage contracts
        // (Cube N -> Oct 2*N with 1-texel mirrored border gutters, coarsest mip >= 4x4).
        constexpr uint32_t MinOctahedralMipSize = 4u;

        KITE_API uint32_t ComputeOctahedralMip0Size(uint32_t cubeResolution);
        KITE_API uint32_t ComputeOctahedralMipCount(
            uint32_t octMip0FullSize,
            uint32_t requestedMaxMips = MaxPrefilterMipCount);
        KITE_API uint64_t EstimateOctahedralTextureBytes(
            uint32_t octMip0FullSize,
            uint32_t mipCount,
            nri::Format colorFormat = nri::Format::RGBA16_SFLOAT);
        KITE_API uint64_t EstimateOctahedralProbeCacheBytes(
            uint32_t cubeResolution,
            uint32_t cubeMipCount,
            nri::Format colorFormat = nri::Format::RGBA16_SFLOAT);
        KITE_API ReflectionProbeStorageMode ResolveProbeEffectiveStorageMode(
            const RenderBackendPolicy& backendPolicy,
            const SceneRenderSettings& settings,
            const RenderReflectionProbe& probe,
            std::string* outFallbackReason = nullptr);

        bool ComputeLRUCacheEvictionPlan(
            const std::vector<CaptureCacheSlotInfo>& entries,
            uint64_t budgetBytes,
            uint64_t incomingBytes,
            std::vector<std::string>* outEvictKeys,
            std::string* outReason = nullptr);

        std::vector<ScheduledCaptureAllocation> ComputeFrameCaptureSchedule(
            const std::vector<ScheduledCaptureWork>& queue,
            uint32_t maxProbesPerFrame,
            uint32_t maxFacesPerFrame);
    }

    // M15-U5-F (S5.6): Frozen ray/depth projection, hierarchical Hi-Z DDA traversal,
    // roughness-cone footprint sizing, and material F0/roughness resolve contracts.
    namespace SSRRaymarchContract {
        inline constexpr uint32_t ColorPyramidLevels = 4u;
        inline constexpr float MaxConeRadiusPixels = 32.0f;

        glm::vec3 ComputeSpecularF0(const glm::vec3& baseColor, float metallic);
    }

    // =========================================================================
    // 8. LTC Rectangular & Disk Area Light Contracts (M15-U5-40..45.3)
    // =========================================================================
    namespace AreaLightLTCContract {
        static constexpr uint32_t kTableDim = 64u;
        static constexpr uint32_t kTableSize = kTableDim * kTableDim;

        struct LTCTables {
            // Row-major [viewIdx * kTableDim + roughIdx]:
            // LTC1 stores inverse transform M^-1 = (m00, m02, m20, m22) with M^-1[1][1] = 1.
            // LTC2 stores directional albedo / norm = (ggxNorm, fresnelTerm, 0, 0); unused upstream channels are omitted.
            std::array<glm::vec4, kTableSize> LTC1{};
            std::array<glm::vec4, kTableSize> LTC2{};
        };

        glm::vec4 EvaluateLTC1GridPoint(uint32_t roughIdx, uint32_t viewIdx);
        glm::vec4 EvaluateLTC2GridPoint(uint32_t roughIdx, uint32_t viewIdx);
        LTCTables BuildValidatedLTCTables();
        bool ValidateLTCTables(const LTCTables& tables, std::string* outReason = nullptr);

    }

    // =========================================================================
    // 9. Planar Reflection Surface, Mirrored Camera & Clipping Contracts (M15-U5-46)
    // =========================================================================
    namespace PlanarReflectionContract {
        inline constexpr float MinResolutionScale = 0.25f;
        inline constexpr float MaxResolutionScale = 1.0f;
        inline constexpr float DefaultResolutionScale = 0.5f;
        inline constexpr float DefaultMaxRoughness = 0.45f;
        inline constexpr float DefaultEdgeFadeDistance = 0.15f;
        inline constexpr float DefaultMinCameraPlaneDistance = 0.005f;

        struct PlanarReflectionSurface {
            uint64_t EntityID = 0;
            UUID StableUUID = 0;
            glm::mat4 WorldTransform{ 1.0f };
            glm::vec3 Position{ 0.0f };
            glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
            glm::vec3 Tangent{ 1.0f, 0.0f, 0.0f };
            glm::vec3 Bitangent{ 0.0f, 0.0f, 1.0f };
            glm::vec2 HalfExtents{ 5.0f, 5.0f };
            float ClipPlaneOffset = 0.0f;
            float CaptureNearPlane = 0.1f;
            float CaptureFarPlane = 1000.0f;
            float EdgeFadeDistance = DefaultEdgeFadeDistance;
            float MaxRoughness = DefaultMaxRoughness;
            float Intensity = 1.0f;
            bool ClipToExtents = true;
            bool Valid = false;

            // Canonical world plane (nx, ny, nz, d) in meters:
            // dot(Normal, p) + d >= 0 is kept in front of the mirror.
            glm::vec4 WorldPlane() const {
                return glm::vec4(Normal, -glm::dot(Normal, Position) - ClipPlaneOffset);
            }
        };

        struct PlanarReflectionPolicy {
            float ResolutionScale = DefaultResolutionScale;
            float ClipPlaneOffset = 0.0f;
            float MinCameraPlaneDistance = DefaultMinCameraPlaneDistance;
            bool IncludeOpaqueAndCutout = true;
            bool IncludeSkybox = true;
            bool IncludeShadows = true;
            bool IncludeTransparent = false;
            bool IncludeParticles = false;
            bool IncludeEditorOverlays = false;
            bool AllowSSR = false;
            bool AllowPlanarReflections = false;
            bool AllowDynamicProbes = false;
            bool IsolateMainViewTAA = true;
            uint64_t ExcludeEntityID = 0;
            std::vector<uint64_t> AdditionalExcludedEntityIDs;
        };

        struct MirroredCameraResult {
            bool Valid = false;
            bool ObliqueClippingApplied = false;
            bool ReverseWinding = false;
            float CameraSignedDistance = 0.0f;
            PerspectiveCamera Camera;
            glm::mat4 ReflectionMatrix{ 1.0f };
            glm::vec4 WorldPlane{ 0.0f, 1.0f, 0.0f, 0.0f };
            glm::vec4 ViewPlane{ 0.0f, 0.0f, -1.0f, 0.0f };
            std::string Diagnostic;
        };

        using ::Kite::PlanarReflectionDomainStamps;
        using ::Kite::PlanarReflectionInvalidation;

        PlanarReflectionSurface BuildSurfaceFromReflector(const RenderPlanarReflector& reflector);
        float SignedDistanceToPlane(const PlanarReflectionSurface& surface, const glm::vec3& pointWS);
        glm::vec3 ReflectPoint(const PlanarReflectionSurface& surface, const glm::vec3& pointWS);
        glm::vec3 ReflectDirection(const PlanarReflectionSurface& surface, const glm::vec3& dirWS);
        glm::mat4 BuildReflectionMatrix(const PlanarReflectionSurface& surface);
        KITE_API glm::mat4 BuildObliqueClipProjectionZO(
            const glm::mat4& projZO,
            const glm::mat4& mirroredView,
            const glm::vec4& worldPlane,
            glm::vec4* outViewPlane = nullptr,
            bool* outApplied = nullptr,
            glm::mat4* outObliqueGL = nullptr);
        MirroredCameraResult BuildMirroredCamera(
            const PerspectiveCamera& mainCamera,
            const PlanarReflectionSurface& surface,
            const PlanarReflectionPolicy& policy = PlanarReflectionPolicy{});
        glm::uvec2 ComputeScaledTargetExtent(uint32_t baseWidth, uint32_t baseHeight, float resolutionScale);
        SceneRenderSettings SanitizeCaptureSettings(
            const SceneRenderSettings& mainSettings,
            const PlanarReflectionPolicy& policy);
        RenderWorld FilterCaptureWorld(
            const RenderWorld& sourceWorld,
            const RenderPlanarReflector& reflector,
            const PlanarReflectionPolicy& policy);
        PlanarReflectionInvalidation EvaluateInvalidation(
            const PlanarReflectionDomainStamps& published,
            const PlanarReflectionDomainStamps& current,
            bool manualRequested = false);
    }

    // =========================================================================
    // 10. Volumetric Froxel Fog Resources, Depth Slice & Tier Contracts (M15-U6-A)
    // =========================================================================
    namespace FroxelFogContract {
        inline constexpr uint32_t ReferenceGridWidth = 160u;
        inline constexpr uint32_t ReferenceGridHeight = 90u;
        inline constexpr uint32_t ReferenceGridDepth = 64u;
        inline constexpr uint32_t VolumeCount = 4u; // Scattering, Integrated, History0, History1
        inline constexpr uint64_t BytesPerFroxelRGBA16F = 8ull;
        inline constexpr float MinNearDistance = 0.05f;
        inline constexpr float DefaultNearDistance = 0.25f;
        inline constexpr float DefaultMaxDistance = 100.0f;
        inline constexpr float MaxAllowedDistance = 2000.0f;
        inline constexpr float DirectLuxToRadiance = 0.000035f; // Matches ForwardPBR / LightingService sun calibration
        inline constexpr float LocalIntensityScale = 0.05f;     // Matches ForwardPBR LOCAL_INTENSITY_SCALE
        inline constexpr float MaxAsymmetry = 0.95f;

        struct FroxelMediaState {
            bool Valid = false;
            bool FromWorldComponent = false;
            float Density = 0.0f;                 // Extinction sigma_t base at y <= 0 (1/m), unclamped at 0
            float HeightFalloff = 0.0f;           // Exponential height decay rate (1/m), unclamped at 0
            float ScatteringAsymmetry = 0.0f;     // Henyey-Greenstein g clamped to [-MaxAsymmetry, MaxAsymmetry]
            glm::vec3 Albedo{ 0.0f };             // Single-scattering albedo in [0, 1]
            float Intensity = 0.0f;               // Medium density/scattering intensity multiplier >= 0
            float EffectiveBaseDensity = 0.0f;    // Density * Intensity in the volume's representable range
            float NearDistance = DefaultNearDistance;
            float MaxDistance = DefaultMaxDistance;
            bool HasDirectionalSun = false;       // True iff world authored an active positive-illuminance sun
            glm::vec3 SunDirectionToLight{ 0.0f, 1.0f, 0.0f }; // Unit vector pointing toward sun light
            glm::vec3 SunRadiance{ 0.0f };        // Linear scene sun radiance (0 when !HasDirectionalSun)
            bool HasLocalLight = false;           // True iff authored scene contains any positive-contribution local light
            bool HasAmbientLight = false;         // True iff authored lighting/environment has positive ambient
            glm::vec3 AmbientRadiance{ 0.0f };    // Linear scene ambient radiance (0 when unlit)
            bool AuthoredMaxDistanceInvalidFallback = false;
            std::string Diagnostic;

            bool HasAnyLighting() const { return HasDirectionalSun || HasLocalLight || HasAmbientLight; }
        };

        struct FroxelMemoryBudget {
            RHI::RHIFroxelGridExtent Extent;
            uint64_t FroxelCount = 0;
            uint64_t VolumeBytesPerTexture = 0;
            uint32_t AllocatedVolumeCount = VolumeCount;
            uint64_t TotalLogicalBytes = 0;
            bool DeviceQueryAvailable = false;
            uint64_t DeviceBytesPerTexture = 0;
            uint64_t DeviceAllocationAlignment = 0;
            uint64_t TotalDeviceReportedBytes = 0;
        };

        struct FroxelFogResourcePolicy {
            float NearDistance = DefaultNearDistance;
            float MaxDistance = DefaultMaxDistance;
            uint64_t MaxBudgetBytes = 128ull * 1024ull * 1024ull;
        };

        uint32_t GetQualityTierCount();
        const RHI::RHIFroxelTierSpec& GetTierSpec(FroxelFogQuality quality);
        RHI::RHIFroxelGridExtent ComputeGridExtent(uint32_t viewWidth, uint32_t viewHeight, FroxelFogQuality quality);
        bool ResolveDepthRange(float nearDistance, float maxDistance, float& outNear, float& outFar);
        KITE_API FroxelMemoryBudget EstimateMemoryBudget(uint32_t viewWidth, uint32_t viewHeight, FroxelFogQuality quality, bool queryDevice = false);
        bool ValidateResourcePolicy(const RHI::RHIViewTargetDesc& desc, const FroxelFogResourcePolicy& policy, std::string* outReason = nullptr);
        // Use backend-resolved settings so every owner builds the same target generation.
        void ResolveViewTargetOptions(const SceneRenderSettings& settings, bool isSubCapture, bool hasDepth,
                                      bool& outEnable, uint8_t& outQuality, const RenderVolumetricFog* authored = nullptr);
        bool RequiresLinearColor(const SceneRenderSettings& settings, const RenderVolumetricFog* authored);

        // U6-B physical medium, lighting & analytic/quadrature reference evaluators.
        FroxelMediaState ResolveMediaState(const RenderWorld& world,
                                           const SceneRenderSettings& settings,
                                           const LightingFrame& lightingFrame);
    }

    struct DDGIHistoryFrame;

    // =========================================================================
    // 10. Experimental DDGI Acquisition, Atlas Layout & Budget Contract (M15 U7 / M37 Wave 1)
    // =========================================================================
    namespace DDGIContract {
        inline constexpr uint32_t IrradianceInterior = RHI::RHIViewTargets::DDGIIrradianceInterior;
        inline constexpr uint32_t IrradianceBorder = RHI::RHIViewTargets::DDGIIrradianceBorder;
        inline constexpr uint32_t IrradianceTileSize = RHI::RHIViewTargets::DDGIIrradianceTileSize;
        inline constexpr uint32_t DistanceInterior = RHI::RHIViewTargets::DDGIDistanceInterior;
        inline constexpr uint32_t DistanceBorder = RHI::RHIViewTargets::DDGIDistanceBorder;
        inline constexpr uint32_t DistanceTileSize = RHI::RHIViewTargets::DDGIDistanceTileSize;
        inline constexpr uint32_t MaxProbeCount = RHI::RHIViewTargets::MaxDDGIProbes;
        inline constexpr uint32_t MaxAtlasDimension = RHI::RHIViewTargets::MaxDDGIAtlasDimension;
        inline constexpr uint32_t CaptureFaceResolution = 16u;
        inline constexpr uint32_t FacesPerProbe = 6u;
        inline constexpr uint32_t DefaultMaxProbesPerFrame = 8u;
        inline constexpr uint32_t HardMaxProbesPerFrame = 32u;
        inline constexpr float DefaultUpdateFraction = 0.25f;
        inline constexpr float DefaultHysteresis = 0.90f;
        inline constexpr float DefaultViewBias = 0.15f;
        inline constexpr float DefaultNormalBias = 0.08f;
        inline constexpr uint64_t MaxAtlasBudgetBytes = 64ull * 1024ull * 1024ull;

        struct DDGIMemoryBudget {
            RHI::RHIDDGIAtlasExtent Extent{};
            uint64_t IrradianceBytes = 0;
            uint64_t DistanceBytes = 0;
            uint32_t CaptureWidth = 0;
            uint32_t CaptureHeight = 0;
            uint64_t CaptureScratchBytes = 0;
            uint64_t TotalLogicalBytes = 0;
            bool DeviceQueryAvailable = false;
            uint64_t DeviceIrradianceBytes = 0;
            uint64_t DeviceDistanceBytes = 0;
            uint64_t TotalDeviceReportedBytes = 0;
        };

        struct DDGIScrollStep {
            std::array<glm::ivec3, MaxCascades> OriginCell{};
            std::array<glm::ivec3, MaxCascades> ScrollOffset{};
            std::array<glm::ivec3, MaxCascades> DeltaCell{};
            std::array<bool, MaxCascades> FullReset{};
            bool AnyInvalidation = false;
        };

        KITE_API RHI::RHIDDGIAtlasExtent ComputeAtlasExtent(const glm::ivec3& dims, uint32_t cascadeCount = 1u);
        KITE_API bool ValidateGrid(const RenderDDGIProbeGrid& grid, std::string* outReason = nullptr);
        KITE_API glm::ivec3 ProbeIndexToCoord(uint32_t probeIndex, const glm::ivec3& dims);
        KITE_API uint32_t ProbeCoordToIndex(const glm::ivec3& coord, const glm::ivec3& dims);
        KITE_API glm::vec3 ProbeCoordToWorldPos(const glm::ivec3& coord, const RenderDDGIProbeGrid& grid);
        KITE_API glm::vec3 ProbeIndexToWorldPos(uint32_t probeIndex, const RenderDDGIProbeGrid& grid);
        KITE_API glm::ivec2 ProbeIndexToAtlasTile(uint32_t probeIndex, uint32_t atlasCols);
        KITE_API int32_t PositiveMod(int32_t value, int32_t modulus);
        KITE_API glm::ivec3 PositiveMod3(const glm::ivec3& value, const glm::ivec3& dims);
        KITE_API uint32_t ResolveEffectiveCascadeCount(const RenderDDGIProbeGrid& grid, std::string* outClampReason = nullptr);
        KITE_API glm::vec3 ComputeCascadeSpacing(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx);
        KITE_API glm::ivec3 ComputeCascadeOriginCell(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx, const glm::vec3& cameraPos);
        KITE_API glm::vec3 ComputeCascadeWorldOrigin(const RenderDDGIProbeGrid& grid, uint32_t cascadeIdx, const glm::vec3& cameraPos);
        KITE_API glm::ivec3 ComputeToroidalStorageCoord(const glm::ivec3& localCoord, const glm::ivec3& scrollOffset, const glm::ivec3& dims);
        KITE_API uint32_t PackUpdateBatchSlot(uint32_t globalProbeIdx, uint32_t cascadeIdx, bool resetSlot);
        KITE_API DDGIScrollStep EvaluateCascadeScrollStep(
            const RenderDDGIProbeGrid& grid,
            uint32_t cascadeCount,
            const glm::vec3& cameraPos,
            const DDGIHistoryFrame& previous);
        void ComputeCaptureScratchLayout(uint32_t maxProbesPerFrame, uint32_t& outCols, uint32_t& outRows,
                                         uint32_t& outWidth, uint32_t& outHeight);
        glm::ivec2 CaptureSlotToTile(uint32_t probeSlot, uint32_t faceIndex, uint32_t captureCols);
        uint32_t ComputeStaggeredUpdateCount(uint32_t probeCount, float updateFraction,
                                             uint32_t maxProbesPerFrame, bool resetSeed);
        KITE_API float ComputeProbeMaxDistance(const glm::vec3& gridSpacing);
        uint64_t ComputeStateHash(const RenderWorld& world, const SceneRenderSettings& settings);
        KITE_API DDGIMemoryBudget EstimateMemoryBudget(const glm::ivec3& dims,
                                              uint32_t maxProbesPerFrame = DefaultMaxProbesPerFrame,
                                              bool queryDevice = false,
                                              uint32_t cascadeCount = 1u);
        KITE_API void ResolveViewTargetOptions(const SceneRenderSettings& settings, bool isSubCapture,
                                      const RenderDDGIProbeGrid* authored,
                                      bool& outEnable, std::array<uint32_t, 3>& outGridDims,
                                      uint32_t* outCascadeCount = nullptr);
    }

    // M15 Unit 8 (S8.1 / U8-A): Log-luminance histogram & eye adaptation contract
    namespace AutoExposureContract {
        inline constexpr uint32_t HistogramBinCount = 256u;
        inline constexpr float MinLogLuminance = -10.0f;
        inline constexpr float MaxLogLuminance = 10.0f;
        inline constexpr float BlackPixelEpsilon = 1e-5f;

    }

    // M15 Unit 8 (S8.2 / U8-B): 6-level physically based additive Bloom contract
    namespace BloomContract {
        inline constexpr uint32_t PyramidLevels = 6u;
        inline constexpr float PyramidNormalization = 1.0f / static_cast<float>(PyramidLevels);

        struct MipExtent {
            uint32_t Width = 1u;
            uint32_t Height = 1u;
            bool operator==(const MipExtent&) const = default;
        };

        MipExtent ComputeMipExtent(uint32_t fullWidth, uint32_t fullHeight, uint32_t level);
    }

    // M15 Unit 8 (S8.4 / U8-D): TAA resolve, closest 3x3 dilation, disocclusion & AA mutual-exclusion contract
    namespace TAAContract {
        glm::mat4 ApplyProjectionJitter(glm::mat4 projection, const glm::vec2& jitter);
        struct TemporalOverlayPolicy {
            bool ApplySceneJitter = false;
            bool ExcludeTransparentFromVelocity = true;
            bool StampReactiveMask = false;
            bool DeferPhysicsDebugAfterTAA = false;
            bool ComposeUIAfterPostProcess = true;
            bool KeepEditorGizmosUnjittered = true;
        };
        TemporalOverlayPolicy ResolveTemporalOverlayPolicy(const SceneRenderSettings& settings);
    }

    // =========================================================================
    // View Target Policy Contract (M15-U10-03.5)
    // =========================================================================
    namespace ViewTargetContract {
        struct ViewTargetPolicyInput {
            uint32_t Width = 1;
            uint32_t Height = 1;
            RHI::RHITextureFormat ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            RHI::RHITextureFormat DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            RHI::RHITextureFormat NormalFormat = RHI::RHITextureFormat::RGBA16_FLOAT;
            bool EnableDepth = true;
            bool OwnPrimary = true;
            bool RenderAuxiliary = true;
            bool IsSubCapture = false;
            bool WantsSubsurface = false;
            const RenderVolumetricFog* VolumetricFog = nullptr;
            const RenderDDGIProbeGrid* DDGIProbeGrid = nullptr;
        };

        // Shared policy normalization: linear reflection and volumetric fog paths
        // require linear HDR radiance composition before tone mapping / gamma output.
        KITE_API SceneRenderSettings ResolveEffectiveSettings(
            const SceneRenderSettings& resolvedSettings,
            bool isSubCapture,
            bool hasDepth,
            const RenderVolumetricFog* fog);

        // Canonical RHIViewTargetDesc builder shared across RenderService,
        // RHISceneRenderer, and RHIViewportDescriptor so main, preview, sub-capture,
        // and quality presets never diverge on required target descriptors.
        KITE_API RHI::RHIViewTargetDesc BuildViewTargetDesc(
            const SceneRenderSettings& resolvedSettings,
            const ViewTargetPolicyInput& input);

        // Produces the expected descriptor when validating externally owned targets
        // (for example Editor/Preview viewports or test fixtures preserving extra targets).
        RHI::RHIViewTargetDesc DeriveExpectedViewTargetDesc(
            const RHI::RHIViewTargetDesc& requiredDesc,
            const RHI::RHIViewTargetDesc& currentTargetDesc);
    }

    // =========================================================================
    // Camera-Relative Large World Coordinates (LWC) Contract (M44-A1)
    // =========================================================================
    namespace LWCContract {
        inline constexpr double kLWCTileSizeMeters = 1024.0;

        inline glm::dvec3 SnapViewOriginToTile(const glm::dvec3& worldPosD,
                                               double tileSize = kLWCTileSizeMeters) noexcept {
            const double safeTile = (tileSize > 1.0) ? tileSize : kLWCTileSizeMeters;
            return glm::round(worldPosD / safeTile) * safeTile;
        }

        inline void DecomposeViewOrigin(const glm::dvec3& originD,
                                        bool active,
                                        glm::vec4& outTile,
                                        glm::vec4& outFrac,
                                        double tileSize = kLWCTileSizeMeters) noexcept {
            const double safeTile = (tileSize > 1.0) ? tileSize : kLWCTileSizeMeters;
            const glm::dvec3 tileD = glm::floor(originD / safeTile);
            const glm::dvec3 fracD = originD - tileD * safeTile;
            outTile = glm::vec4(static_cast<float>(tileD.x),
                                static_cast<float>(tileD.y),
                                static_cast<float>(tileD.z),
                                static_cast<float>(safeTile));
            outFrac = glm::vec4(static_cast<float>(fracD.x),
                                static_cast<float>(fracD.y),
                                static_cast<float>(fracD.z),
                                active ? 1.0f : 0.0f);
        }

        inline glm::mat4 RebaseViewProjectionForOriginShift(const glm::mat4& prevVP,
                                                            const glm::dvec3& prevOriginD,
                                                            const glm::dvec3& currOriginD) noexcept {
            const glm::vec3 delta = glm::vec3(currOriginD - prevOriginD);
            if (delta.x == 0.0f && delta.y == 0.0f && delta.z == 0.0f) {
                return prevVP;
            }
            return prevVP * glm::translate(glm::mat4(1.0f), delta);
        }

        inline glm::mat4 RebaseModelForOriginShift(const glm::mat4& prevModel,
                                                   const glm::dvec3& prevOriginD,
                                                   const glm::dvec3& currOriginD) noexcept {
            const glm::vec3 shift = glm::vec3(prevOriginD - currOriginD);
            if (shift.x == 0.0f && shift.y == 0.0f && shift.z == 0.0f) {
                return prevModel;
            }
            glm::mat4 out = prevModel;
            out[3] += glm::vec4(shift, 0.0f);
            return out;
        }
    }

} // namespace Kite
