#pragma once
#include <Kite/Types.hpp>
#include <Kite/LocalShadowSettings.hpp>
#include <Kite/RayTracingData.hpp>
#include <Kite/MeshVisibility.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/UUID.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {
    class Material;
    struct KiteMeshSource;
    struct StaticMeshletData;
    struct VirtualGeometryPageData;
    namespace RHI {
        class RHIMesh;
        class RHIMeshView;
        class RHISkinnedMesh;
        class RHISkinnedMeshView;
        class RHIMaterial;
        class RHITexture;
    }

    enum class RenderLightType : uint8_t {
        Directional,
        Point,
        Spot
    };

    struct RenderCamera {
        glm::vec3 Position{ 0.0f, 0.0f, 5.0f };
        glm::dvec3 WorldPositionD{ 0.0, 0.0, 5.0 };
        glm::mat4 ViewMatrix{ 1.0f };
        glm::mat4 ProjectionMatrix{ 1.0f };
        glm::mat4 ViewProjectionMatrix{ 1.0f };
        float NearClip = 0.1f;
        float FarClip = 1000.0f;
        float FOV = 45.0f;
        float AspectRatio = 1.777778f;
    };

    enum class RenderGraphOverrideType : uint8_t {
        Float = 0,
        Float2 = 1,
        Float3 = 2,
        Float4 = 3
    };

    struct RenderGraphOverride {
        std::string Name;
        RenderGraphOverrideType Type = RenderGraphOverrideType::Float;
        std::array<float, 4> Value{};

        bool operator==(const RenderGraphOverride&) const = default;
    };

    struct RenderProceduralTextureOverride {
        std::string SlotName;
        std::shared_ptr<const RHI::RHITexture> Texture;
        uint64_t ContentRevision = 0;

        bool operator==(const RenderProceduralTextureOverride&) const = default;
    };

    struct RenderGraphTextureOverride {
        std::string ParameterName;
        std::string TexturePath;
        uint64_t ContentRevision = 0;

        bool operator==(const RenderGraphTextureOverride&) const = default;
    };

    struct RenderMaterialData {
        // Runtime owners increment this after in-place native texture writes.
        // Path reloads and native generation replacement are tracked automatically.
        uint64_t ContentRevision = 0;
        UUID MaterialUUID = 0;
        std::string MaterialPath;
        std::shared_ptr<const Material> MaterialAsset;
        std::shared_ptr<const RHI::RHIMaterial> RHIMaterialAsset;
        glm::vec4 AlbedoColor{ 1.0f };
        glm::vec4 SecondaryColor{ 1.0f };
        glm::vec2 TileScale{ 1.0f, 1.0f };
        int PatternMode = 0;
        float Roughness = 0.5f;
        float Metallic = 0.0f;
        float Emission = 0.0f;
        std::string AlbedoMapPath;
        std::string NormalMapPath;
        std::string MetallicRoughnessMapPath;
        std::string EmissiveMapPath;
        std::vector<ShaderPropertyInstance> CustomProperties;
        glm::vec2 UVScale{1};
        glm::vec2 UVOffset{0};
        float AO = 1;
        bool UseAlbedoMap = false;
        bool UseCustomShader = false;
        std::string CustomShaderPath;
        bool UseMaterialGraph = false;
        std::string MaterialInstancePath;
        std::string GraphPermutationKey;
        std::vector<RenderGraphOverride> GraphOverrides;
        std::vector<RenderGraphTextureOverride> GraphTextureOverrides;
        std::vector<RenderProceduralTextureOverride> ProceduralTextureOverrides;
        bool MaterialInstanceError = false;
        std::string MaterialInstanceDiagnostic;
        bool SheenEnabled = false;
        glm::vec3 SheenColor{ 1.0f };
        float SheenRoughness = 0.5f;
        bool SubsurfaceEnabled = false;
        glm::vec3 SubsurfaceColor{ 1.0f, 0.8f, 0.7f };
        float SubsurfaceRadius = 1.0f;
        bool AbsorptionEnabled = false;
        glm::vec3 AbsorptionColor{ 0.0f };
        float Dispersion = 0.0f;
        bool UsesDisplacement = false;
        float MaxDisplacementExtent = 0.0f;
        float DisplacementCenter = 0.5f;
        bool HasTerrainTessMetadata = false;
        glm::vec4 TerrainLayerTiling0{ 0.25f, 0.25f, 0.25f, 0.25f };
        glm::vec4 TerrainLayerTiling1{ 0.25f, 0.25f, 0.25f, 0.25f };
        glm::vec4 TerrainChunkSplatRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    };

    inline constexpr uint32_t kInvalidRenderTableIndex = UINT32_MAX;

    struct RenderMeshRecord {
        std::string MeshURI;
        std::string StreamingKitebinPath;
        UUID MeshSourceUUID = 0;
        std::shared_ptr<const KiteMeshSource> Source;
        std::optional<BuiltinMeshId> BuiltinId;
        std::shared_ptr<RHI::RHIMesh> NativeMesh;
        std::shared_ptr<const RHI::RHIMeshView> NativeView;
        std::shared_ptr<const StaticMeshletData> OptionalMeshlets;
        std::shared_ptr<const std::vector<uint8_t>> CBVHBlob;
        std::shared_ptr<const VirtualGeometryPageData> InMemoryVPAG;
        uint64_t ProceduralAssetKey = 0ull;
        uint64_t ProceduralContentRevision = 0ull;
    };

    struct RenderVirtualSplatPage {
        int32_t TileX = 0;
        int32_t TileZ = 0;
        uint64_t ContentRevision = 0ull;
        uint32_t PageResolution = 0u;
        uint32_t Flags = 0u;
        std::shared_ptr<const std::vector<uint8_t>> Splat0RGBA;
        std::shared_ptr<const std::vector<uint8_t>> Splat1RGBA;
    };

    using RenderMaterialRecord = RenderMaterialData;

    struct alignas(16) RenderSplineSampleGPU {
        glm::vec4 PositionAndArcLength{ 0.0f };
        glm::vec4 TangentAndRoll{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 UpAndWidthScale{ 0.0f, 1.0f, 0.0f, 1.0f };
        glm::vec4 RightAndHeightScale{ 1.0f, 0.0f, 0.0f, 1.0f };
    };
    static_assert(sizeof(RenderSplineSampleGPU) == 64, "RenderSplineSampleGPU must be 64 bytes");

    struct RenderSplineDeformDesc {
        uint32_t WorldMeshIndex = UINT32_MAX;
        uint32_t DeformAxis = 0u; // 0=AutoLongest, 1=PosZ, 2=NegZ, 3=PosX, 4=NegX
        float SegmentStartArc = 0.0f;
        float SegmentEndArc = 1.0f;
        float SourceAxisMin = 0.0f;
        float SourceAxisMax = 1.0f;
        float LateralOffset = 0.0f;
        float VerticalOffset = 0.0f;
        bool ScaleToWidth = false;
        uint64_t SplineRevision = 0ull;
        std::shared_ptr<const std::vector<RenderSplineSampleGPU>> Samples;
    };

    struct MeshExtractionStats {
        uint32_t Active = 0;
        uint32_t Candidates = 0;
        uint32_t AlwaysIncluded = 0;
        uint32_t RequestedMask = 0;
        uint32_t ScratchBytes = 0;
        uint64_t BoundsTimeNs = 0;
        uint64_t QueryTimeNs = 0;
        bool UsedGrid = false;
        bool ScratchFallback = false;
    };

    struct RenderMeshInstance {
        uint32_t EntityID = 0;
        UUID StableUUID = 0;
        uint64_t SubInstanceKey = 0ull;
        uint32_t MeshIndex = kInvalidRenderTableIndex;
        uint32_t MaterialIndex = kInvalidRenderTableIndex;
        uint32_t SubmeshMaterialOffset = 0u;
        uint32_t SubmeshMaterialCount = 0u;
        uint64_t TransformEpoch = 0ull;
        glm::mat4 WorldTransform{ 1.0f };
        glm::mat4 PrevWorldTransform{ 1.0f };
        uint32_t DecalReceiverMask = 0xFFFFFFFFu;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        float MaxWPOExtent = 0.0f;
        float MaxDisplacementExtent = 0.0f;
        bool HasMotionHistory = false;
        bool CastsShadows = true;
        RTParticipationMode RTParticipation = RTParticipationMode::Default;
        bool CastRTShadows = true;
        bool VisibleInRTReflections = true;
        float MaxDrawDistance = 0.0f;
        float MinScreenSizePx = 0.0f;
        uint32_t WorldPartitionLayer = 0;
        HLODParticipationMode HLODParticipation = HLODParticipationMode::Include;
        uint32_t CandidateViewMask = UINT32_MAX;
        bool Selected = false;
        bool IsHLODProxy = false;
        bool DisableHiZInstanceCull = false;
        bool DisableShadowDistanceCull = false;
    };
    static_assert(std::is_trivially_copyable_v<RenderMeshInstance>,
                  "RenderMeshInstance must remain trivially copyable with zero heap allocations");

    struct RenderEntityUUIDEntry {
        uint32_t EntityID = 0;
        UUID StableUUID = 0;
    };
    static_assert(std::is_trivially_copyable_v<RenderEntityUUIDEntry>,
                  "RenderEntityUUIDEntry must remain trivially copyable");

    class RenderEntityUUIDTable {
    public:
        void Clear() noexcept {
            m_Entries.clear();
            m_Sorted = true;
        }
        void Reserve(size_t count) { m_Entries.reserve(count); }
        bool Empty() const noexcept { return m_Entries.empty(); }
        size_t Size() const noexcept { return m_Entries.size(); }

        void Set(uint32_t entityID, UUID uuid) {
            if (!m_Entries.empty() && m_Entries.back().EntityID == entityID) {
                m_Entries.back().StableUUID = uuid;
                return;
            }
            if (!m_Entries.empty() && entityID <= m_Entries.back().EntityID) {
                m_Sorted = false;
            }
            m_Entries.push_back(RenderEntityUUIDEntry{ entityID, uuid });
        }

        void Finalize() {
            if (m_Sorted || m_Entries.size() <= 1u) {
                m_Sorted = true;
                return;
            }
            std::stable_sort(m_Entries.begin(), m_Entries.end(),
                [](const RenderEntityUUIDEntry& a, const RenderEntityUUIDEntry& b) {
                    return a.EntityID < b.EntityID;
                });
            size_t out = 0u;
            for (size_t i = 0u; i < m_Entries.size(); ++i) {
                if (out > 0u && m_Entries[out - 1u].EntityID == m_Entries[i].EntityID) {
                    m_Entries[out - 1u].StableUUID = m_Entries[i].StableUUID;
                } else {
                    m_Entries[out++] = m_Entries[i];
                }
            }
            m_Entries.resize(out);
            m_Sorted = true;
        }

        std::optional<UUID> Find(uint32_t entityID) const noexcept {
            if (m_Entries.empty()) return std::nullopt;
            if (m_Entries.back().EntityID == entityID) return m_Entries.back().StableUUID;
            if (m_Sorted) {
                auto it = std::lower_bound(m_Entries.begin(), m_Entries.end(), entityID,
                    [](const RenderEntityUUIDEntry& entry, uint32_t id) { return entry.EntityID < id; });
                if (it != m_Entries.end() && it->EntityID == entityID) {
                    return it->StableUUID;
                }
                return std::nullopt;
            }
            for (auto it = m_Entries.rbegin(); it != m_Entries.rend(); ++it) {
                if (it->EntityID == entityID) return it->StableUUID;
            }
            return std::nullopt;
        }

        bool Contains(uint32_t entityID) const noexcept {
            return Find(entityID).has_value();
        }

    private:
        std::vector<RenderEntityUUIDEntry> m_Entries;
        bool m_Sorted = true;
    };

    struct RenderDirectionalLight {
        glm::vec3 Direction{ 0.45f, 1.0f, 0.65f };
        glm::vec3 Color{ 1.0f, 0.98f, 0.92f };
        // Dimensionless multiplier: 1.0 maps to the 100,000 lx sun reference.
        float Intensity = 1.0f;
        float AmbientIntensity = 0.28f;
        // Physical angular radius of the solar disk in radians (0.53 degrees diameter).
        float SolarAngularRadius = 0.00462512f;
        bool UseTemperature = false;
        float TemperatureK = 6500.0f;
        bool AtmosphereSunLight = true;
        int AtmosphereSunIndex = 0;
        bool CastsShadows = true;
        int ShadowQuality = 1;
        float ShadowBias = 0.0012f, ShadowSlopeBias = 0.0020f, ShadowNormalBias = 0.0150f, ShadowFilterRadius = 2;
        float MaxShadowDistance = 150, CascadeSplitLambda = 0.85f;
        float Exposure = 1, Gamma = 2.2f;
        int ToneMappingMode = 0;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        uint32_t CookieBindlessIndex = 0u;
        float CookieScale = 20.0f;
        std::string CookieTexturePath;
    };

    struct RenderPointLight {
        LocalShadowSettings Shadows;
        uint32_t EntityID = 0;
        glm::vec3 Position{ 0.0f };
        glm::vec3 Color{ 1.0f };
        // Dimensionless multiplier of the local scene-linear calibration.
        float Intensity = 1.0f;
        float Radius = 10.0f;
        float Falloff = 1.0f;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        uint32_t IESBindlessIndex = 0u;
        std::string IESProfilePath;
    };

    struct RenderSpotLight {
        LocalShadowSettings Shadows;
        uint32_t EntityID = 0;
        glm::vec3 Position{ 0.0f };
        glm::vec3 Direction{ 0.0f, -1.0f, 0.0f };
        glm::vec3 Color{ 1.0f, 0.98f, 0.92f };
        // Dimensionless multiplier of the local scene-linear calibration.
        float Intensity = 8.0f;
        float Range = 35.0f;
        float InnerAngle = 18.0f; // degrees
        float OuterAngle = 32.0f; // degrees
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        uint32_t IESBindlessIndex = 0u;
        uint32_t CookieBindlessIndex = 0u;
        std::string IESProfilePath;
        std::string CookieTexturePath;
    };

    struct RenderReflectionProbe {
        uint64_t EntityID = 0;
        glm::vec3 Position{ 0.0f };
        glm::vec3 BoxExtents{ 10.0f };
        glm::vec3 BoxOffset{ 0.0f };
        float Radius = 10.0f;
        float Intensity = 1.0f;
        int Shape = 0; // 0: Box, 1: Sphere
        bool ParallaxCorrected = true;
        std::string CubemapPath;
        bool DynamicCapture = false;
        uint32_t CaptureResolution = 128;
        bool CaptureShadows = true;
        float CaptureNearPlane = 0.1f;
        float CaptureFarPlane = 100.0f;
        ReflectionProbeCaptureMode CaptureMode = ReflectionProbeCaptureMode::Automatic;
        ReflectionProbeStorageMode StorageMode = ReflectionProbeStorageMode::Auto;
        UUID StableUUID = 0;
        glm::mat4 WorldTransform{ 1.0f };
        float BlendDistance = 0.0f; // 0 = auto (sphere: Radius, box: length(BoxExtents * 0.5))
    };

    struct RenderRectLight {
        LocalShadowSettings Shadows{ false, 0.001f, 0.004f, 0.015f, 1.5f, 0.05f };
        uint64_t EntityID = 0;
        glm::vec3 Position{ 0.0f };
        glm::vec3 Direction{ 0.0f, 0.0f, -1.0f };
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
        glm::vec3 Color{ 1.0f };
        float Intensity = 10.0f;
        float Width = 2.0f;
        float Height = 1.0f;
        float Range = 20.0f;
        bool TwoSided = false;
        AreaLightShape Shape = AreaLightShape::Rectangle;
        AreaLightShadowPolicy ShadowPolicy = AreaLightShadowPolicy::UnshadowedAnalyticLTC;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        uint32_t CookieBindlessIndex = 0u;
        std::string CookieTexturePath;
    };

    struct RenderPlanarReflector {
        uint64_t EntityID = 0;
        UUID StableUUID = 0;
        bool Enabled = true;
        glm::mat4 WorldTransform{ 1.0f };
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        glm::vec3 Tangent{ 1.0f, 0.0f, 0.0f };
        glm::vec3 Bitangent{ 0.0f, 0.0f, 1.0f };
        glm::vec2 HalfExtents{ 5.0f, 5.0f };
        float ResolutionScale = 0.5f;
        float ClipPlaneOffset = 0.0f;
        float EdgeFadeDistance = 0.15f;
        float MaxRoughness = 0.45f;
        float Intensity = 1.0f;
        float CaptureNearPlane = 0.1f;
        float CaptureFarPlane = 1000.0f;
        bool CaptureShadows = true;
        bool CaptureSkybox = true;
        bool ClipToExtents = true;
        PlanarReflectionCaptureMode CaptureMode = PlanarReflectionCaptureMode::Automatic;
    };

    struct RenderDecalVolume {
        uint32_t EntityID = 0;
        UUID StableUUID = 0;
        glm::mat4 WorldTransform{ 1.0f };
        glm::mat4 WorldToLocal{ 1.0f };
        glm::vec3 BoundsCenter{ 0.0f };
        float BoundsRadius = 0.0f;
        std::string MaterialPath;
        UUID MaterialHandle = 0;
        int32_t Priority = 0;
        int32_t SortOrder = 0;
        uint32_t LayerMask = 0xFFFFFFFFu;
        DecalChannelMask ChannelMask = DecalChannelMask::All;
        DecalNormalBlendMode NormalBlendMode = DecalNormalBlendMode::ReorientedNormalMapping;
        float FadeDistance = 100.0f;
        float FadeRange = 10.0f;
        float AngleFadeStart = 0.05f;
        float AngleFadeEnd = 0.25f;
        glm::vec4 TintColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        float Opacity = 1.0f;
        bool OverrideRoughness = false;
        float RoughnessOverride = 0.5f;
        bool OverrideMetallic = false;
        float MetallicOverride = 0.0f;
        float NormalStrength = 1.0f;
        glm::vec2 UVScale{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        bool AffectStaticMeshes = true;
        bool AffectSkeletalMeshes = true;
        bool EditorOnly = false;
        bool Selected = false;
        float DistanceToCamera = 0.0f;
    };

    struct RenderVolumetricFog {
        bool Enabled = false;
        float Density = 0.02f;
        float HeightFalloff = 0.1f;
        float ScatteringAsymmetry = 0.7f;
        glm::vec3 Color{ 0.8f, 0.85f, 0.9f };
        float MaxDistance = 100.0f;
        float Intensity = 1.0f;
    };

    struct RenderDDGIProbeGrid {
        bool Enabled = false;
        glm::ivec3 GridDimensions{ 16, 8, 16 };
        glm::vec3 GridSpacing{ 2.0f, 2.0f, 2.0f };
        glm::vec3 GridOrigin{ 0.0f, 0.0f, 0.0f };
        float EnergyMultiplier = 1.0f;
        int RaysPerProbe = 128;
        float UpdateFraction = 0.25f;
        int MaxProbesPerFrame = 8;
        float Hysteresis = 0.90f;
        float ViewBias = 0.15f;
        float NormalBias = 0.08f;
        int CascadeCount = 3;
        float CascadeSpacingScale = 3.0f;
        bool FollowCamera = true;
        float CascadeBlendFraction = 0.15f;
        bool EnableProbeRelocation = true;
        bool EnableProbeClassification = true;
        float RelocationMinFrontfaceDist = 0.25f;
        float RelocationMaxOffsetFraction = 0.45f;
        bool UseCoarseLODCapture = true;
        DDGIBackendMode BackendMode = DDGIBackendMode::RasterCapture;
    };

    struct RenderSkyboxData {
        bool Authored = false;
        bool Enabled = false;
        // Background sky visibility is independent from environment lighting.
        bool EnvironmentLighting = false;
        bool SyncWithSun = true;
        float CustomAzimuth = 45, CustomElevation = 50;
        bool HemisphereAmbient = true;
        float SunSize = 0.02f, SunGlow = 1, Turbidity = 2;
        int Type = 2; // 0: Atmospheric Procedural, 1: Cubemap / HDRI, 2: PhysicalAtmosphere (Hillaire 2020)
        glm::vec4 SunDirection{ 0.45f, 1.0f, 0.65f, 0.0f };
        glm::vec4 SunColor{ 1.0f, 0.98f, 0.92f, 1.0f };
        glm::vec4 ZenithColor{ 0.2f, 0.35f, 0.6f, 1.0f };
        glm::vec4 HorizonColor{ 0.6f, 0.7f, 0.8f, 1.0f };
        glm::vec4 GroundColor{ 0.15f, 0.12f, 0.1f, 1.0f };
        std::string HDRPath;
        float Intensity = 1.0f;
        float Exposure = 1.0f;
        // Authored HDR environment rotation in degrees around world +Y. This
        // does not alter the procedural sun direction controls.
        float EnvironmentRotation = 0.0f;

        // Hillaire 2020 Physical Atmosphere parameters
        float PhysicalSunAngularRadius = 0.00462512f;
        float PlanetRadiusKm = 6360.0f;
        float AtmosphereHeightKm = 100.0f;
        glm::vec3 RayleighScattering{ 0.005802f, 0.013558f, 0.033100f };
        float RayleighScaleHeightKm = 8.0f;
        float MieScattering = 0.003996f;
        float MieExtinction = 0.004440f;
        glm::vec3 MieScatteringCoeff{ 0.003996f, 0.003996f, 0.003996f };
        glm::vec3 MieAbsorptionCoeff{ 0.000444f, 0.000444f, 0.000444f };
        float MieScaleHeightKm = 1.2f;
        float MieAnisotropy = 0.8f;
        glm::vec3 OzoneAbsorption{ 0.000650f, 0.001881f, 0.000085f };
        float OzoneCenterKm = 25.0f;
        float OzoneWidthKm = 15.0f;
        glm::vec3 GroundAlbedo{ 0.3f, 0.3f, 0.3f };
        glm::vec3 LowerHemisphereColor{ 0.025f, 0.028f, 0.035f };
        bool LowerHemisphereIsSolidColor = false;
        float AerialPerspectiveDistanceKm = 32.0f;
        float AerialPerspectiveStartDistanceKm = 0.0f;
        float AerialPerspectiveIntensity = 1.0f;
        float AtmosphericWeatherTurbidity = 1.0f;
    };

    struct RenderVolumetricClouds {
        bool Authored = false;
        bool Enabled = true;
        float BottomAltitudeKm = 1.5f;
        float TopAltitudeKm = 5.0f;
        float Coverage = 0.52f;
        float Density = 0.045f;
        float DetailErosion = 0.35f;
        float SilverLiningIntensity = 0.8f;
        float SilverLiningSpread = 0.6f;
        float MultiScatterContribution = 0.5f;
        float WindSpeedScale = 1.0f;
        float ShadowExtentMeters = 8000.0f;
        float ShadowIntensity = 0.85f;
        float TemporalBlendFactor = 0.88f;
        uint32_t MaxRaymarchSteps = 48u;
        glm::vec3 Albedo{ 1.0f, 1.0f, 1.0f };
    };

    enum class SkinningRoutePolicy : uint8_t {
        VertexShader = 0,
        ComputePreDeformedVB = 1
    };

    struct RenderPackedBoneMatrix3x4 {
        glm::vec4 Row0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 Row1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 Row2{ 0.0f, 0.0f, 1.0f, 0.0f };
    };
    static_assert(sizeof(RenderPackedBoneMatrix3x4) == 48, "RenderPackedBoneMatrix3x4 must be 48 bytes");

    struct RenderSkinningRoutingSummary {
        uint32_t TotalVisibleSkins = 0;
        uint32_t VertexShaderSkinnedCount = 0;
        uint32_t ComputePreDeformedCount = 0;
        uint32_t DeferredRTOmittedCount = 0;
        std::string OmissionReason;
    };

    struct RenderSkinLODEntry {
        std::shared_ptr<RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> NativeView;
        uint32_t ActiveBoneCount = 0;
        bool CompactPrefixPalette = false;
        float RelativeError = 0.0f;
        float ObjectSpaceError = 0.0f;
    };

    struct alignas(16) RenderActiveMorphWeight {
        uint32_t TargetIndex = 0u;
        float CurrWeight = 0.0f;
        float PrevWeight = 0.0f;
        uint32_t Reserved = 0u;
    };
    static_assert(sizeof(RenderActiveMorphWeight) == 16u, "RenderActiveMorphWeight must be 16 bytes");

    struct RenderSkinInstance {
        static constexpr uint8_t kSurfaceMaskOpaqueCutout = 0x1u;
        static constexpr uint8_t kSurfaceMaskTransparent = 0x2u;
        static constexpr uint8_t kSurfaceMaskAll = 0x3u;

        uint32_t EntityID = 0;
        UUID StableUUID = 0;
        std::string Tag;
        std::string MeshURI;
        uint32_t InstanceGeneration = 0;
        uint64_t ContinuityEpoch = 0;
        uint32_t RequestedLOD = 0;
        uint32_t SelectedLOD = 0;
        bool LockSelectedLOD = false;
        bool CompactPrefixPalette = false;
        uint32_t ActiveBoneCount = 0;
        bool UsedLODFallback = false;
        std::string LODDiagnostic;
        SkinningRoutePolicy RoutePolicy = SkinningRoutePolicy::VertexShader;
        uint8_t CaptureSurfaceMask = kSurfaceMaskAll;
        std::shared_ptr<RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> NativeView;
        std::vector<RenderSkinLODEntry> LODEntries;
        std::shared_ptr<const void> SourceSkinnedMesh;
        std::vector<RenderMaterialData> SubmeshMaterials;
        glm::mat4 WorldTransform{1};
        glm::mat4 PrevWorldTransform{1};
        bool HasMotionHistory = false;
        glm::vec4 Color{1};
        std::vector<glm::mat4> BoneMatrices;
        std::vector<RenderPackedBoneMatrix3x4> CurrPalette;
        std::vector<RenderPackedBoneMatrix3x4> PrevPalette;
        glm::vec3 WorldBoundsMin{ 0.0f };
        glm::vec3 WorldBoundsMax{ 0.0f };
        bool HasValidBounds = false;
        uint32_t DecalReceiverMask = 0xFFFFFFFFu;
        uint32_t LightChannelMask = 0xFFFFFFFFu;
        float MaxWPOExtent = 0.0f;
        bool CastsShadows = true;
        RTParticipationMode RTParticipation = RTParticipationMode::Default;
        bool CastRTShadows = true;
        bool VisibleInRTReflections = true;
        bool Selected = false;
        bool Visible = true;
        bool EnableNaniteDeformation = false;
        uint8_t SkinningMode = 0u; // 0=LBS, 1=DualQuaternion, 2=HybridLBSDQS
        float HybridDQSBlendFactor = 0.5f;
        std::vector<RenderActiveMorphWeight> ActiveMorphWeights;
        glm::vec3 MorphMaxAbsLocalDelta{ 0.0f };
        bool HasPrevMorphWeights = false;
        std::vector<float> MorphWeights;
        std::vector<float> PrevMorphWeights;
        std::shared_ptr<const std::vector<glm::vec4>> MorphTargetDeltas;
        uint32_t MorphTargetCount = 0u;
    };
    struct RenderFoliageInstancePOD {
        float TransformRow0[4]{ 1.0f, 0.0f, 0.0f, 0.0f };
        float TransformRow1[4]{ 0.0f, 1.0f, 0.0f, 0.0f };
        float TransformRow2[4]{ 0.0f, 0.0f, 1.0f, 0.0f };
        uint32_t Seed = 0;
        uint32_t GroundColorTintRGBA8 = 0xFFFFFFFFu;
        float ScaleBias = 1.0f;
        uint32_t DensityAndMaskFlags = 0x1u;
    };
    static_assert(sizeof(RenderFoliageInstancePOD) == 64 &&
                  std::is_standard_layout_v<RenderFoliageInstancePOD> &&
                  std::is_trivially_copyable_v<RenderFoliageInstancePOD>);

    enum class RenderFoliageShadowPolicy : uint8_t {
        Full = 0,
        NearOnly = 1,
        None = 2
    };

    struct RenderInstancedBatch {
        uint64_t OwnerId = 0;
        uint64_t BatchId = 0;
        uint64_t ContentRevision = 0;
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        RenderFoliageShadowPolicy ShadowPolicy = RenderFoliageShadowPolicy::Full;
        bool Visible = true;
        bool EnableNanite = true;
        float CullDistance = 250.0f;
        float ScaleToZeroStart = 200.0f;
        float DitherTransitionWidth = 8.0f;
        std::string SpeciesId;
        std::string MaterialPath;
        std::string StreamingKitebinPath;
        RenderMaterialData Material;
        std::array<std::string, 4> MeshPaths{};
        std::array<float, 4> LODDistances{ 25.0f, 75.0f, 150.0f, 250.0f };
        uint32_t LODCount = 1;
        std::shared_ptr<RHI::RHIMesh> NativeMesh;
        std::shared_ptr<const RHI::RHIMeshView> NativeView;
        std::array<std::shared_ptr<RHI::RHIMesh>, 4> LODNativeMeshes{};
        std::array<std::shared_ptr<const RHI::RHIMeshView>, 4> LODNativeViews{};
        std::string ImpostorAlbedoPath;
        std::string ImpostorNormalPath;
        std::string ImpostorDepthPath;
        std::shared_ptr<const RHI::RHITexture> ImpostorAlbedoTexture;
        std::shared_ptr<const RHI::RHITexture> ImpostorNormalTexture;
        std::shared_ptr<const RHI::RHITexture> ImpostorDepthTexture;
        std::shared_ptr<const std::vector<RenderFoliageInstancePOD>> Instances;
        std::vector<uint64_t> VisibilityBitmask;
    };

    struct RenderFoliageBendStamp {
        uint64_t OwnerId = 0;
        uint64_t StampId = 0;
        glm::vec3 Position{ 0.0f };
        float Radius = 1.0f;
        glm::vec3 Velocity{ 0.0f };
        float Strength = 1.0f;
    };

    struct RenderGrassBendMapState {
        glm::vec2 WorldOriginXZ{ -32.0f, -32.0f };
        float CoverageMeters = 64.0f;
        uint32_t Resolution = 512u;
        float RecoveryRate = 1.5f;
        std::shared_ptr<const RHI::RHITexture> Texture;
        uint64_t ContentRevision = 0;
    };

    enum class RenderWaterBodyKind : uint8_t {
        Ocean = 0,
        Lake = 1,
        River = 2,
        Volume = 3
    };

    namespace RenderWaterFlags {
        inline constexpr uint32_t Visible                 = 1u << 0;
        inline constexpr uint32_t InfiniteHorizon         = 1u << 1;
        inline constexpr uint32_t EnableFFT               = 1u << 2;
        inline constexpr uint32_t EnableReflections       = 1u << 3;
        inline constexpr uint32_t EnableCaustics          = 1u << 4;
        inline constexpr uint32_t Active                  = 1u << 5;
        inline constexpr uint32_t AffectsCameraUnderwater = 1u << 6;
    }

    struct RenderWaterBody {
        uint64_t OwnerId = 0;
        uint64_t WaterId = 0;
        uint64_t EntityHandle = 0;
        uint64_t MeshProxyId = 0;
        uint64_t ContentRevision = 0;
        RenderWaterBodyKind Kind = RenderWaterBodyKind::Ocean;
        uint32_t Flags = 0u;
        glm::vec3 Position{ 0.0f }; // LWC rebased relative to ViewOriginD
        glm::dvec3 AbsWorldOriginD{ 0.0 };
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        float SwellAmplitude = 0.85f;
        float SwellWavelength = 42.0f;
        float SwellSteepness = 0.55f;
        float Choppiness = 0.65f;
        float WindCoupling = 1.0f;
        float WindDirectionDeg = 35.0f;
        uint32_t WaveOctaves = 6u;
        float ClipmapRadiusMeters = 32768.0f;
        float ClipmapBaseCellMeters = 0.15f;
        uint32_t ClipmapRingCount = 10u;
        float DepthMeters = 12.0f;
        float ShorelineWidth = 1.5f;
        float FlowSpeed = 0.0f;
        float FluidDensity = 1000.0f;
        glm::vec3 AbsorptionRGB{ 0.35f, 0.09f, 0.05f };
        glm::vec3 ScatterRGB{ 0.02f, 0.14f, 0.18f };
        float Turbidity = 0.18f;
        float SubsurfaceStrength = 0.65f;
        float IndexOfRefraction = 1.333f;
        float RefractionDistortion = 0.35f;
        float NormalStrength = 1.0f;
        float Roughness = 0.04f;
        float FoamDepthFadeMeters = 1.2f;
        float FoamCrestThreshold = 0.55f;
        float CausticsIntensity = 1.0f;
        float ShorelineWetnessHeight = 0.45f;
        std::string MaterialPath;
        std::shared_ptr<const RHI::RHIMesh> NativeMesh;
        std::shared_ptr<const RHI::RHIMeshView> NativeView;
        glm::mat4 MeshWorldTransform{ 1.0f };
        glm::mat4 PrevMeshWorldTransform{ 1.0f };
        bool HasMeshTransform = false;
    };

    struct RenderWaterWakeStamp {
        uint64_t OwnerId = 0;
        uint64_t StampId = 0;
        glm::vec3 Position{ 0.0f }; // LWC rebased relative to ViewOriginD
        float RadiusMeters = 1.0f;
        glm::vec2 VelocityXZ{ 0.0f };
        float Strength = 1.0f;
        float TurbidityDeposit = 0.0f;
        uint32_t Flags = 0u;
    };

    enum class RenderTerrainDeformKind : uint8_t {
        Crater = 0,
        WheelTrack = 1,
        MudSink = 2,
        Flatten = 3
    };

    enum RenderTerrainDeformFlags : uint32_t {
        RenderTerrainDeformFlagAffectsPhysics = 1u << 0,
        RenderTerrainDeformFlagPersistDelta = 1u << 1,
        RenderTerrainDeformFlagFlattenFoliage = 1u << 2,
        RenderTerrainDeformFlagSpawnDebris = 1u << 3
    };

    enum RenderTerrainClipmapFlags : uint32_t {
        RenderTerrainClipmapFlagVisible = 1u << 0,
        RenderTerrainClipmapFlagCastsShadows = 1u << 1,
        RenderTerrainClipmapFlagEnableRTProxy = 1u << 2,
        RenderTerrainClipmapFlagEnableAsyncDeform = 1u << 3
    };

    struct RenderTerrainClipmap {
        uint64_t OwnerId = 0;
        uint64_t ClipmapId = 0;
        uint64_t EntityHandle = 0;
        uint64_t ContentRevision = 1;
        uint32_t Flags = 0u;
        uint32_t ClipmapRings = 8u;
        glm::dvec3 AbsOriginD{ 0.0 };
        glm::vec3 Position{ 0.0f }; // LWC rebased relative to ViewOriginD
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        float SpacingMeters = 2.0f;
        float BaseCellMeters = 0.5f;
        float ClipmapRadiusMeters = 16384.0f;
        float ElevationMeters = 0.0f;
        float MinHeightMeters = -500.0f;
        float MaxHeightMeters = 2000.0f;
        uint32_t TileVertsPerSide = 129u;
        uint32_t AtlasGridTilesX = 1u;
        uint32_t AtlasGridTilesZ = 1u;
        uint32_t AtlasTexWidth = 1u;
        uint32_t AtlasTexHeight = 1u;
        float DeformGridMeters = 128.0f;
        uint32_t DeformResolution = 1024u;
        float CollisionDeformThreshold = 0.15f;
        float RTProxyRadiusMeters = 192.0f;
        uint32_t LayerCount = 1u;
        std::string MaterialPath;
        std::array<float, 8> LayerTiling{ 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f };
        float POMHeightScale = 0.05f;
        std::shared_ptr<const RHI::RHITexture> HeightmapAtlasTex;
        std::shared_ptr<const RHI::RHITexture> Splat0AtlasTex;
        std::shared_ptr<const RHI::RHITexture> Splat1AtlasTex;
        std::shared_ptr<const RHI::RHITexture> HoleMaskTex;
        std::shared_ptr<const RHI::RHITexture> AlbedoArrayTex;
        std::shared_ptr<const RHI::RHITexture> NormalArrayTex;
        std::shared_ptr<const RHI::RHITexture> ORMArrayTex;
    };

    struct RenderTerrainDeformStamp {
        uint64_t OwnerId = 0;
        uint64_t StampId = 0;
        glm::vec3 Position{ 0.0f };     // LWC rebased relative to ViewOriginD
        glm::vec3 PrevPosition{ 0.0f }; // LWC rebased relative to ViewOriginD
        float RadiusMeters = 2.0f;
        float DepthDeltaMeters = -0.8f;
        float RimHeightMeters = 0.2f;
        float ScorchOrMudFactor = 0.8f;
        RenderTerrainDeformKind Kind = RenderTerrainDeformKind::Crater;
        uint32_t Flags = 0u;
    };

    struct RenderDebugLine {
        std::shared_ptr<void> OwnerLease;
        glm::vec3 From{0}, To{0};
        glm::vec4 Color{1};
        bool DepthTest = true;
    };

    // A discarded frame never acknowledges a pending coverage change.
    struct RenderCoverageReceipt {
        virtual ~RenderCoverageReceipt() = default;
        virtual void Accept() const = 0;
    };

    // Immutable extracted snapshot of a scene ready for rendering.
    // Retains zero mutable references to the ECS registry or Scene.
    class RenderWorld {
    public:
        std::shared_ptr<const RenderCoverageReceipt> CoverageReceipt;
        RenderWorld() = default;
        ~RenderWorld() = default;

        RenderWorld(const RenderWorld&) = default;
        RenderWorld& operator=(const RenderWorld&) = default;
        RenderWorld(RenderWorld&&) noexcept = default;
        RenderWorld& operator=(RenderWorld&&) noexcept = default;

        void Clear() {
            CoverageReceipt.reset();
            MeshExtraction = {};
            Meshes.clear();
            MeshTable.clear();
            MaterialTable.clear();
            SubmeshMaterialIndices.clear();
            Skins.clear();
            SplineDeforms.clear();
            InstancedBatches.clear();
            FoliageBendStamps.clear();
            VirtualSplatPages.clear();
            WaterBodies.clear();
            WaterWakeStamps.clear();
            TerrainClipmaps.clear();
            TerrainDeformStamps.clear();
            GrassBendMap = RenderGrassBendMapState{};
            PendingProceduralResources.reset();
            VFX.Clear();
            DebugLines.clear();
            ErrorMessage.clear();
            DirectionalLight.reset();
            AdditionalDirectionalLights.clear();
            PointLights.clear();
            SpotLights.clear();
            ReflectionProbes.clear();
            RectLights.clear();
            PlanarReflectors.clear();
            Decals.clear();
            VolumetricFog.reset();
            DDGIProbeGrid.reset();
            Wind = {};
            EntityToStableUUID.Clear();
            Camera = RenderCamera{};
            Skybox = RenderSkyboxData{};
            VolumetricClouds = RenderVolumetricClouds{};
            SceneTime = 0.0f;
            PrevSceneTime = 0.0f;
            ViewOriginD = glm::dvec3(0.0);
            PrevViewOriginD = glm::dvec3(0.0);
            HasViewOrigin = false;
            HasPrevViewOrigin = false;
            SceneRevision = 0;
            ViewSceneRevision.reset();
            SceneInstanceID = 0;
            SceneLifetimeEpoch = 0;
            ReflectionCaptureSource.reset();
            SkipTargetTextureId.clear();
            TotalEntities = 0;
        }

        void ResetForReuse() {
            Clear();
        }

        uint32_t AddMeshRecord(RenderMeshRecord record) {
            const uint32_t index = static_cast<uint32_t>(MeshTable.size());
            MeshTable.push_back(std::move(record));
            return index;
        }

        uint32_t AddMaterialRecord(RenderMaterialRecord record) {
            const uint32_t index = static_cast<uint32_t>(MaterialTable.size());
            MaterialTable.push_back(std::move(record));
            return index;
        }

        RenderMeshInstance& EmplaceMeshInstance(RenderMeshInstance inst,
                                                RenderMeshRecord meshRecord,
                                                RenderMaterialRecord materialRecord = {}) {
            if (inst.MeshIndex == kInvalidRenderTableIndex) {
                inst.MeshIndex = AddMeshRecord(std::move(meshRecord));
            }
            if (inst.MaterialIndex == kInvalidRenderTableIndex) {
                inst.MaterialIndex = AddMaterialRecord(std::move(materialRecord));
            }
            Meshes.push_back(inst);
            return Meshes.back();
        }

        void SetInstanceSubmeshMaterials(RenderMeshInstance& inst, std::span<const uint32_t> materialIndices) {
            if (materialIndices.empty()) {
                inst.SubmeshMaterialOffset = 0u;
                inst.SubmeshMaterialCount = 0u;
                return;
            }
            inst.SubmeshMaterialOffset = static_cast<uint32_t>(SubmeshMaterialIndices.size());
            inst.SubmeshMaterialCount = static_cast<uint32_t>(materialIndices.size());
            SubmeshMaterialIndices.insert(SubmeshMaterialIndices.end(), materialIndices.begin(), materialIndices.end());
            if (inst.MaterialIndex == kInvalidRenderTableIndex) {
                inst.MaterialIndex = materialIndices.front();
            }
        }

        void SetInstanceSubmeshMaterials(RenderMeshInstance& inst, std::span<const RenderMaterialRecord> materials) {
            if (materials.empty()) {
                inst.SubmeshMaterialOffset = 0u;
                inst.SubmeshMaterialCount = 0u;
                return;
            }
            inst.SubmeshMaterialOffset = static_cast<uint32_t>(SubmeshMaterialIndices.size());
            inst.SubmeshMaterialCount = static_cast<uint32_t>(materials.size());
            SubmeshMaterialIndices.reserve(SubmeshMaterialIndices.size() + materials.size());
            for (const auto& mat : materials) {
                SubmeshMaterialIndices.push_back(AddMaterialRecord(mat));
            }
            if (inst.MaterialIndex == kInvalidRenderTableIndex) {
                inst.MaterialIndex = SubmeshMaterialIndices[inst.SubmeshMaterialOffset];
            }
        }

        const RenderMeshRecord* FindMeshRecord(const RenderMeshInstance& inst) const noexcept {
            return inst.MeshIndex < MeshTable.size() ? &MeshTable[inst.MeshIndex] : nullptr;
        }

        RenderMeshRecord* FindMeshRecord(const RenderMeshInstance& inst) noexcept {
            return inst.MeshIndex < MeshTable.size() ? &MeshTable[inst.MeshIndex] : nullptr;
        }

        const RenderMaterialRecord& GetMaterialRecord(const RenderMeshInstance& inst) const noexcept {
            static const RenderMaterialRecord kDefaultMaterial{};
            return inst.MaterialIndex < MaterialTable.size() ? MaterialTable[inst.MaterialIndex] : kDefaultMaterial;
        }

        const RenderMaterialRecord& GetSubmeshMaterialRecord(const RenderMeshInstance& inst, size_t submeshIdx) const noexcept {
            if (submeshIdx < inst.SubmeshMaterialCount) {
                const size_t entryOffset = static_cast<size_t>(inst.SubmeshMaterialOffset) + submeshIdx;
                if (entryOffset < SubmeshMaterialIndices.size()) {
                    const uint32_t matIdx = SubmeshMaterialIndices[entryOffset];
                    if (matIdx < MaterialTable.size()) {
                        return MaterialTable[matIdx];
                    }
                }
            }
            return GetMaterialRecord(inst);
        }

        size_t GetSubmeshMaterialCount(const RenderMeshInstance& inst) const noexcept {
            return inst.SubmeshMaterialCount;
        }

        bool IsEmpty() const { return Meshes.empty() && Skins.empty() && InstancedBatches.empty() && WaterBodies.empty() && TerrainClipmaps.empty() && VFX.IsEmpty() && DebugLines.empty() && Decals.empty() && !PendingProceduralResources && !(Skybox.Authored && Skybox.Enabled) && !(VolumetricClouds.Authored && VolumetricClouds.Enabled) && PointLights.empty() && SpotLights.empty() && !DirectionalLight.has_value() && AdditionalDirectionalLights.empty(); }
        size_t GetMeshCount() const { return Meshes.size(); }
        size_t GetPointLightCount() const { return PointLights.size(); }
        size_t GetSpotLightCount() const { return SpotLights.size(); }
        size_t GetDirectionalLightCount() const { return (DirectionalLight.has_value() ? 1 : 0) + AdditionalDirectionalLights.size(); }

        std::optional<UUID> FindStableUUID(uint32_t entityID) const {
            return EntityToStableUUID.Find(entityID);
        }

        RenderSkinningRoutingSummary SummarizeSkinningRouting() const;

    public:
        RenderCamera Camera;
        MeshExtractionStats MeshExtraction;
        std::vector<RenderMeshInstance> Meshes;
        std::vector<RenderMeshRecord> MeshTable;
        std::vector<RenderMaterialRecord> MaterialTable;
        std::vector<uint32_t> SubmeshMaterialIndices;
        std::vector<RenderSkinInstance> Skins;
        std::vector<RenderSplineDeformDesc> SplineDeforms;
        std::vector<RenderInstancedBatch> InstancedBatches;
        std::vector<RenderFoliageBendStamp> FoliageBendStamps;
        std::vector<RenderVirtualSplatPage> VirtualSplatPages;
        std::vector<RenderWaterBody> WaterBodies;
        std::vector<RenderWaterWakeStamp> WaterWakeStamps;
        std::vector<RenderTerrainClipmap> TerrainClipmaps;
        std::vector<RenderTerrainDeformStamp> TerrainDeformStamps;
        RenderGrassBendMapState GrassBendMap;
        std::shared_ptr<void> PendingProceduralResources;
        RenderVFXSnapshot VFX;
        std::vector<RenderDebugLine> DebugLines;
        std::string ErrorMessage;
        std::optional<RenderDirectionalLight> DirectionalLight;
        std::vector<RenderDirectionalLight> AdditionalDirectionalLights;
        std::vector<RenderPointLight> PointLights;
        std::vector<RenderSpotLight> SpotLights;
        std::vector<RenderReflectionProbe> ReflectionProbes;
        std::vector<RenderRectLight> RectLights;
        std::vector<RenderPlanarReflector> PlanarReflectors;
        std::vector<RenderDecalVolume> Decals;
        std::optional<RenderVolumetricFog> VolumetricFog;
        std::optional<RenderDDGIProbeGrid> DDGIProbeGrid;
        RenderSkyboxData Skybox;
        RenderVolumetricClouds VolumetricClouds;
        RenderWindEnvironment Wind{};

        RenderEntityUUIDTable EntityToStableUUID;
        float SceneTime = 0.0f;
        float PrevSceneTime = 0.0f;
        glm::dvec3 ViewOriginD{ 0.0 };
        glm::dvec3 PrevViewOriginD{ 0.0 };
        bool HasViewOrigin = false;
        bool HasPrevViewOrigin = false;
        uint64_t SceneRevision = 0;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        struct SceneIdentity {
            uint64_t Instance = 0;
            uint64_t LifetimeEpoch = 0;
        };
        // A scene-matched product view can sample the source scene's published probe cubemaps.
        std::optional<SceneIdentity> ReflectionCaptureSource;
        std::string SkipTargetTextureId;
        uint32_t TotalEntities = 0;
        // Extracted scenes keep view resets tied to structural edits, separate from pose publication.
        std::optional<uint64_t> ViewSceneRevision;
    };
}
