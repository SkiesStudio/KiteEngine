#pragma once

#include <Kite/VFXCommon.hpp>
#include <Kite/VFXParameterDistribution.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    enum class VFXAuthoringMode : uint8_t {
        ModuleStack = 0,
        VisualGraph = 1
    };

    enum class VFXBoundsPolicy : uint8_t {
        AuthoredConservative = 0,
        AutoFitInStudio = 1
    };

    enum class VFXSignificancePolicy : uint8_t {
        Cosmetic = 0,
        AuthoritativeGameplay = 1
    };

    enum class VFXSignificanceTier : uint8_t {
        High = 0,
        Medium = 1,
        Low = 2,
        CulledOffscreen = 3
    };

    enum class VFXOffscreenPolicy : uint8_t {
        PauseAndHold = 0,
        SleepAfterDrain = 1
    };

    enum class VFXOffscreenResolution : uint8_t {
        Full = 0,
        Half = 1,
        Quarter = 2
    };

    enum class VFXQualityLevel : uint8_t {
        Low = 0,
        Medium = 1,
        High = 2,
        Ultra = 3
    };

    enum class VFXExecutionRoute : uint8_t {
        Auto = 0,
        CPU = 1,
        GPU = 2
    };

    enum class VFXOutputKind : uint8_t {
        Billboard = 0,
        Ribbon = 1,
        Mesh = 2,
        Beam = 3,
        Decal = 4
    };

    enum class VFXRibbonUVMode : uint8_t {
        Stretch = 0,
        Wrap = 1
    };

    enum class VFXRibbonAlignment : uint8_t {
        CameraFacing = 0,
        Axial = 1
    };

    struct VFXRibbonConfig {
        float Width = 0.25f;
        float MinVertexDistance = 0.05f;
        float MaxLifetime = 1.0f;
        uint32_t MaxNodesPerTrail = 64u;
        float MaxMiterRatio = 2.0f;
        float UVTileLength = 1.0f;
        VFXRibbonUVMode UVMode = VFXRibbonUVMode::Stretch;
        VFXRibbonAlignment Alignment = VFXRibbonAlignment::CameraFacing;
        glm::vec3 AxialAxis{0.0f, 1.0f, 0.0f};
        bool TaperTailWidth = true;
        bool FadeTailAlpha = true;

        bool operator==(const VFXRibbonConfig&) const = default;
    };

    struct VFXBeamConfig {
        glm::vec3 StartOffset{0.0f, 0.0f, 0.0f};
        glm::vec3 EndOffset{0.0f, 0.0f, 5.0f};
        uint32_t SegmentCount = 16u;
        float Width = 0.15f;
        float NoiseAmplitude = 0.0f;
        float NoiseFrequency = 2.0f;
        float NoiseScrollSpeed = 4.0f;
        float UVTileLength = 1.0f;
        VFXRibbonUVMode UVMode = VFXRibbonUVMode::Stretch;
        VFXRibbonAlignment Alignment = VFXRibbonAlignment::CameraFacing;
        glm::vec3 AxialAxis{0.0f, 1.0f, 0.0f};
        bool TaperEnds = false;
        bool UseParticleEndpoints = false;
        uint32_t MaxParticleBeams = 16u;

        bool operator==(const VFXBeamConfig&) const = default;
    };

    struct VFXDecalConfig {
        std::string MaterialPath;
        glm::vec3 BoxExtents{1.0f, 1.0f, 1.0f};
        float Opacity = 1.0f;
        int32_t Priority = 0;
        int32_t SortOrder = 0;
        uint32_t LayerMask = 0xFFFFFFFFu;
        uint32_t ChannelMask = 0xFu;
        float FadeDistance = 100.0f;
        float FadeRange = 10.0f;
        float AngleFadeStart = 0.05f;
        float AngleFadeEnd = 0.25f;
        glm::vec2 UVScale{1.0f, 1.0f};
        glm::vec2 UVOffset{0.0f, 0.0f};
        bool AlignToVelocity = false;
        bool AffectStaticMeshes = true;
        bool AffectSkeletalMeshes = true;
        uint32_t MaxDecalsPerEmitter = 32u;

        bool operator==(const VFXDecalConfig&) const = default;
    };

    enum class VFXValueType : uint8_t {
        Bool = 0,
        Int,
        Float,
        Vec2,
        Vec3,
        Vec4,
        Color,
        Curve,
        Gradient
    };

    struct VFXTypedValue {
        VFXValueType Type = VFXValueType::Float;
        bool BoolVal = false;
        int32_t IntVal = 0;
        glm::vec4 VecVal{0.0f};

        bool operator==(const VFXTypedValue&) const = default;

        static VFXTypedValue FromBool(bool v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Bool;
            out.BoolVal = v;
            return out;
        }
        static VFXTypedValue FromInt(int32_t v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Int;
            out.IntVal = v;
            return out;
        }
        static VFXTypedValue FromFloat(float v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Float;
            out.VecVal.x = v;
            return out;
        }
        static VFXTypedValue FromVec2(const glm::vec2& v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Vec2;
            out.VecVal = glm::vec4(v, 0.0f, 0.0f);
            return out;
        }
        static VFXTypedValue FromVec3(const glm::vec3& v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Vec3;
            out.VecVal = glm::vec4(v, 0.0f);
            return out;
        }
        static VFXTypedValue FromVec4(const glm::vec4& v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Vec4;
            out.VecVal = v;
            return out;
        }
        static VFXTypedValue FromColor(const glm::vec4& v) {
            VFXTypedValue out;
            out.Type = VFXValueType::Color;
            out.VecVal = v;
            return out;
        }
        static VFXTypedValue FromCurve() {
            VFXTypedValue out;
            out.Type = VFXValueType::Curve;
            return out;
        }
        static VFXTypedValue FromGradient() {
            VFXTypedValue out;
            out.Type = VFXValueType::Gradient;
            return out;
        }
    };

    struct VFXExposedParameter {
        std::string ParamId;
        std::string DisplayName;
        VFXValueType Type = VFXValueType::Float;
        VFXTypedValue DefaultValue;
        VFXScalarCurve CurveValue = VFXScalarCurve::FromLinear(1.0f, 0.0f);
        VFXColorAlphaGradient GradientValue;
        bool HasRange = false;
        float MinRange = 0.0f;
        float MaxRange = 1.0f;
        std::string Tooltip;

        bool operator==(const VFXExposedParameter&) const = default;
    };

    struct VFXEventLink {
        std::string ChannelId;
        std::string SourceEmitterId;
        SubEmitterTrigger Trigger = SubEmitterTrigger::Collision;
        std::string TargetEmitterId;
        uint32_t SpawnCount = 1;
        bool InheritPosition = true;
        bool InheritVelocity = false;
        bool InheritColor = true;
        float Probability = 1.0f;

        bool operator==(const VFXEventLink&) const = default;
    };

    struct VFXQualityScaling {
        float LowMultiplier = 0.35f;
        float MediumMultiplier = 0.65f;
        float HighMultiplier = 1.0f;
        float UltraMultiplier = 1.25f;

        bool operator==(const VFXQualityScaling&) const = default;
    };

    struct VFXEditorNodeLayout {
        std::string NodeId;
        glm::vec2 GraphPosition{0.0f};
        bool Collapsed = false;

        bool operator==(const VFXEditorNodeLayout&) const = default;
    };

    struct VFXEditorLayout {
        std::vector<VFXEditorNodeLayout> Nodes;
        std::vector<std::string> CommentFrames;
        std::vector<std::string> EditorOnlyRefs;

        bool operator==(const VFXEditorLayout&) const = default;
    };

    enum class VFXDependencyRole : uint8_t {
        RequiredForRuntime = 0,
        EditorOnly = 1
    };

    enum class VFXDependencyKind : uint8_t {
        Texture = 0,
        NormalMap,
        Material,
        MeshSurfaceGeometry,
        RenderedMesh,
        ChildEffect,
        EditorReference,
        FlowMap,
        VectorField
    };

    struct VFXAssetDependency {
        VFXDependencyKind Kind = VFXDependencyKind::Texture;
        VFXDependencyRole Role = VFXDependencyRole::RequiredForRuntime;
        std::string Path;
        uint64_t AssetUUID = 0;
        std::string EmitterId;

        bool operator==(const VFXAssetDependency&) const = default;
    };

    struct VFXInstanceHandle {
        uint32_t Slot = 0;
        uint32_t Generation = 0;

        bool IsValid() const { return Generation != 0; }
        bool operator==(const VFXInstanceHandle&) const = default;
    };

    enum class VFXBindingMode : uint8_t {
        Reference = 0,
        Inline = 1
    };

    struct VFXParameterOverride {
        std::string ParamId;
        VFXTypedValue Value;

        bool operator==(const VFXParameterOverride&) const = default;
    };

    struct VFXMaterialOverride {
        std::string EmitterId;
        std::string MaterialPath;
        uint64_t MaterialAssetUUID = 0;

        bool operator==(const VFXMaterialOverride&) const = default;
    };

    using VFXParameterOverrides = std::vector<VFXParameterOverride>;
    using VFXMaterialOverrides = std::vector<VFXMaterialOverride>;

    enum class VFXBindableTarget : uint8_t {
        EmissionRate = 0,
        GravityModifier,
        Drag,
        Buoyancy,
        StartColor,
        ConstantAcceleration,
        Wind,
        WindInfluence,
        StartSizeScale,
        InitialSpeedScale,
        LifetimeScale,
        LightingEnabled,
        BurstCount,
        CurlNoiseStrength
    };

    struct VFXParameterBinding {
        std::string ParamId;
        std::string EmitterId;
        VFXBindableTarget Target = VFXBindableTarget::EmissionRate;

        bool operator==(const VFXParameterBinding&) const = default;
    };

} // namespace Kite
