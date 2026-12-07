#pragma once
#include <Kite/Export.hpp>

#include <Kite/VFXSchemaTypes.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    enum class VFXGraphStage : uint8_t {
        Spawn = 0,
        Initialize = 1,
        Update = 2,
        Output = 3
    };

    enum class VFXGraphPinType : uint8_t {
        Float = 0,
        Vec2 = 1,
        Vec3 = 2,
        Vec4 = 3,
        Bool = 4,
        Int = 5
    };

    enum class VFXGraphNodeKind : uint8_t {
        // Context sinks
        SpawnContext = 0,
        InitializeContext,
        UpdateContext,
        OutputContext,

        // Data & particle state sources
        Constant,
        ExposedParam,
        ParticleAge,
        ParticleRandom,
        ParticlePosition,
        ParticleVelocity,
        ParticleSize,
        ParticleColor,
        SimTime,
        DeltaTime,

        // Math & utility expressions
        Add,
        Sub,
        Mul,
        Div,
        Lerp,
        Clamp,
        Sin,
        Cos,
        Dot,
        Cross,
        Normalize,
        Length,
        VectorSplit,
        VectorCombine,
        SampleCurve,
        SampleGradient,
        CurlNoise3D,
        JoltRaycast
    };

    struct VFXGraphPinDesc {
        std::string PinId;
        VFXGraphPinType Type = VFXGraphPinType::Float;
        bool IsInput = false;
    };

    struct VFXGraphNode {
        std::string NodeId;
        VFXGraphNodeKind Kind = VFXGraphNodeKind::Constant;
        VFXGraphStage Stage = VFXGraphStage::Update;
        std::string Label;
        VFXTypedValue ConstantValue;
        VFXScalarCurve CurveValue = VFXScalarCurve::FromLinear(1.0f, 0.0f);
        VFXColorAlphaGradient GradientValue;
        std::string ParamId;
        // Layout-only coordinate for NodeCanvasWidget; excluded from semantic/structural hashes.
        glm::vec2 EditorPosition{0.0f};

        bool operator==(const VFXGraphNode&) const = default;
    };

    struct VFXGraphLink {
        std::string LinkId;
        std::string FromNodeId;
        std::string FromPinId;
        std::string ToNodeId;
        std::string ToPinId;

        bool operator==(const VFXGraphLink&) const = default;
    };

    struct VFXEmitterGraph {
        bool Enabled = false;
        std::vector<VFXGraphNode> Nodes;
        std::vector<VFXGraphLink> Links;

        bool operator==(const VFXEmitterGraph&) const = default;

        KITE_API bool HasCustomExpressions() const;
        KITE_API const VFXGraphNode* FindNode(std::string_view nodeId) const;
        KITE_API VFXGraphNode* FindNode(std::string_view nodeId);

        KITE_API static VFXEmitterGraph CreateDefaultStackEquivalent();
        KITE_API static std::vector<VFXGraphPinDesc> GetNodePins(VFXGraphNodeKind kind,
                                                        VFXValueType constantType = VFXValueType::Float);
    };

    VFXGraphPinType VFXValueTypeToPinType(VFXValueType type) noexcept;
    KITE_API const char* VFXGraphStageToString(VFXGraphStage stage) noexcept;
    VFXGraphStage StringToVFXGraphStage(std::string_view s) noexcept;
    KITE_API const char* VFXGraphPinTypeToString(VFXGraphPinType type) noexcept;
    VFXGraphPinType StringToVFXGraphPinType(std::string_view s) noexcept;
    KITE_API const char* VFXGraphNodeKindToString(VFXGraphNodeKind kind) noexcept;
    KITE_API VFXGraphNodeKind StringToVFXGraphNodeKind(std::string_view s) noexcept;

} // namespace Kite
