#include <Kite/VFXGraph.hpp>

namespace Kite {

    bool VFXEmitterGraph::HasCustomExpressions() const {
        if (!Enabled || Links.empty()) {
            return false;
        }
        for (const auto& link : Links) {
            const VFXGraphNode* dst = FindNode(link.ToNodeId);
            if (!dst) {
                continue;
            }
            if (dst->Kind == VFXGraphNodeKind::InitializeContext ||
                dst->Kind == VFXGraphNodeKind::UpdateContext) {
                return true;
            }
        }
        return false;
    }

    const VFXGraphNode* VFXEmitterGraph::FindNode(std::string_view nodeId) const {
        for (const auto& n : Nodes) {
            if (n.NodeId == nodeId) {
                return &n;
            }
        }
        return nullptr;
    }

    VFXGraphNode* VFXEmitterGraph::FindNode(std::string_view nodeId) {
        for (auto& n : Nodes) {
            if (n.NodeId == nodeId) {
                return &n;
            }
        }
        return nullptr;
    }

    VFXEmitterGraph VFXEmitterGraph::CreateDefaultStackEquivalent() {
        VFXEmitterGraph g;
        g.Enabled = true;

        VFXGraphNode spawn;
        spawn.NodeId = "ctx_spawn";
        spawn.Kind = VFXGraphNodeKind::SpawnContext;
        spawn.Stage = VFXGraphStage::Spawn;
        spawn.Label = "Spawn";
        spawn.EditorPosition = {40.0f, 80.0f};

        VFXGraphNode init;
        init.NodeId = "ctx_init";
        init.Kind = VFXGraphNodeKind::InitializeContext;
        init.Stage = VFXGraphStage::Initialize;
        init.Label = "Initialize";
        init.EditorPosition = {320.0f, 80.0f};

        VFXGraphNode update;
        update.NodeId = "ctx_update";
        update.Kind = VFXGraphNodeKind::UpdateContext;
        update.Stage = VFXGraphStage::Update;
        update.Label = "Update";
        update.EditorPosition = {600.0f, 80.0f};

        VFXGraphNode output;
        output.NodeId = "ctx_output";
        output.Kind = VFXGraphNodeKind::OutputContext;
        output.Stage = VFXGraphStage::Output;
        output.Label = "Output";
        output.EditorPosition = {880.0f, 80.0f};

        g.Nodes = {spawn, init, update, output};
        return g;
    }

    std::vector<VFXGraphPinDesc> VFXEmitterGraph::GetNodePins(VFXGraphNodeKind kind, VFXValueType constantType) {
        using P = VFXGraphPinDesc;
        using T = VFXGraphPinType;
        switch (kind) {
            case VFXGraphNodeKind::SpawnContext:
                return {P{"rateScale", T::Float, true}};
            case VFXGraphNodeKind::InitializeContext:
                return {
                    P{"positionOffset", T::Vec3, true},
                    P{"velocityOffset", T::Vec3, true},
                    P{"sizeOverride", T::Float, true},
                    P{"colorOverride", T::Vec4, true}
                };
            case VFXGraphNodeKind::UpdateContext:
                return {
                    P{"accelOffset", T::Vec3, true},
                    P{"sizeScale", T::Float, true},
                    P{"colorMultiply", T::Vec4, true},
                    P{"kill", T::Bool, true},
                    P{"customData", T::Vec4, true}
                };
            case VFXGraphNodeKind::OutputContext:
                return {P{"emissiveScale", T::Float, true}};
            case VFXGraphNodeKind::Constant:
            case VFXGraphNodeKind::ExposedParam:
                return {P{"value", VFXValueTypeToPinType(constantType), false}};
            case VFXGraphNodeKind::ParticleAge:
                return {
                    P{"normalized", T::Float, false},
                    P{"seconds", T::Float, false}
                };
            case VFXGraphNodeKind::ParticleRandom:
            case VFXGraphNodeKind::ParticleSize:
            case VFXGraphNodeKind::SimTime:
            case VFXGraphNodeKind::DeltaTime:
                return {P{"value", T::Float, false}};
            case VFXGraphNodeKind::ParticlePosition:
            case VFXGraphNodeKind::ParticleVelocity:
                return {P{"value", T::Vec3, false}};
            case VFXGraphNodeKind::ParticleColor:
                return {P{"value", T::Vec4, false}};
            case VFXGraphNodeKind::Add:
            case VFXGraphNodeKind::Sub:
            case VFXGraphNodeKind::Mul:
            case VFXGraphNodeKind::Div:
                return {
                    P{"a", T::Float, true},
                    P{"b", T::Float, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::Lerp:
                return {
                    P{"a", T::Float, true},
                    P{"b", T::Float, true},
                    P{"t", T::Float, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::Clamp:
                return {
                    P{"value", T::Float, true},
                    P{"min", T::Float, true},
                    P{"max", T::Float, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::Sin:
            case VFXGraphNodeKind::Cos:
                return {
                    P{"x", T::Float, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::Dot:
                return {
                    P{"a", T::Vec3, true},
                    P{"b", T::Vec3, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::Cross:
                return {
                    P{"a", T::Vec3, true},
                    P{"b", T::Vec3, true},
                    P{"out", T::Vec3, false}
                };
            case VFXGraphNodeKind::Normalize:
                return {
                    P{"v", T::Vec3, true},
                    P{"out", T::Vec3, false}
                };
            case VFXGraphNodeKind::Length:
                return {
                    P{"v", T::Vec3, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::VectorSplit:
                return {
                    P{"v", T::Vec4, true},
                    P{"x", T::Float, false},
                    P{"y", T::Float, false},
                    P{"z", T::Float, false},
                    P{"w", T::Float, false}
                };
            case VFXGraphNodeKind::VectorCombine:
                return {
                    P{"x", T::Float, true},
                    P{"y", T::Float, true},
                    P{"z", T::Float, true},
                    P{"w", T::Float, true},
                    P{"vec2", T::Vec2, false},
                    P{"vec3", T::Vec3, false},
                    P{"vec4", T::Vec4, false}
                };
            case VFXGraphNodeKind::SampleCurve:
                return {
                    P{"t", T::Float, true},
                    P{"out", T::Float, false}
                };
            case VFXGraphNodeKind::SampleGradient:
                return {
                    P{"t", T::Float, true},
                    P{"out", T::Vec4, false}
                };
            case VFXGraphNodeKind::CurlNoise3D:
                return {
                    P{"position", T::Vec3, true},
                    P{"frequency", T::Float, true},
                    P{"out", T::Vec3, false}
                };
            case VFXGraphNodeKind::JoltRaycast:
                return {
                    P{"origin", T::Vec3, true},
                    P{"direction", T::Vec3, true},
                    P{"hit", T::Bool, false}
                };
            default:
                return {};
        }
    }

    VFXGraphPinType VFXValueTypeToPinType(VFXValueType type) noexcept {
        switch (type) {
            case VFXValueType::Bool:     return VFXGraphPinType::Bool;
            case VFXValueType::Int:      return VFXGraphPinType::Int;
            case VFXValueType::Float:
            case VFXValueType::Curve:    return VFXGraphPinType::Float;
            case VFXValueType::Vec2:     return VFXGraphPinType::Vec2;
            case VFXValueType::Vec3:     return VFXGraphPinType::Vec3;
            case VFXValueType::Vec4:
            case VFXValueType::Color:
            case VFXValueType::Gradient:
            default:                     return VFXGraphPinType::Vec4;
        }
    }

    const char* VFXGraphStageToString(VFXGraphStage stage) noexcept {
        switch (stage) {
            case VFXGraphStage::Spawn:      return "Spawn";
            case VFXGraphStage::Initialize: return "Initialize";
            case VFXGraphStage::Update:     return "Update";
            case VFXGraphStage::Output:
            default:                        return "Output";
        }
    }

    VFXGraphStage StringToVFXGraphStage(std::string_view s) noexcept {
        if (s == "Spawn") return VFXGraphStage::Spawn;
        if (s == "Initialize") return VFXGraphStage::Initialize;
        if (s == "Output") return VFXGraphStage::Output;
        return VFXGraphStage::Update;
    }

    const char* VFXGraphPinTypeToString(VFXGraphPinType type) noexcept {
        switch (type) {
            case VFXGraphPinType::Vec2:  return "Vec2";
            case VFXGraphPinType::Vec3:  return "Vec3";
            case VFXGraphPinType::Vec4:  return "Vec4";
            case VFXGraphPinType::Bool:  return "Bool";
            case VFXGraphPinType::Int:   return "Int";
            case VFXGraphPinType::Float:
            default:                     return "Float";
        }
    }

    VFXGraphPinType StringToVFXGraphPinType(std::string_view s) noexcept {
        if (s == "Vec2") return VFXGraphPinType::Vec2;
        if (s == "Vec3") return VFXGraphPinType::Vec3;
        if (s == "Vec4") return VFXGraphPinType::Vec4;
        if (s == "Bool") return VFXGraphPinType::Bool;
        if (s == "Int") return VFXGraphPinType::Int;
        return VFXGraphPinType::Float;
    }

    const char* VFXGraphNodeKindToString(VFXGraphNodeKind kind) noexcept {
        switch (kind) {
            case VFXGraphNodeKind::SpawnContext:      return "SpawnContext";
            case VFXGraphNodeKind::InitializeContext: return "InitializeContext";
            case VFXGraphNodeKind::UpdateContext:     return "UpdateContext";
            case VFXGraphNodeKind::OutputContext:     return "OutputContext";
            case VFXGraphNodeKind::Constant:          return "Constant";
            case VFXGraphNodeKind::ExposedParam:      return "ExposedParam";
            case VFXGraphNodeKind::ParticleAge:       return "ParticleAge";
            case VFXGraphNodeKind::ParticleRandom:    return "ParticleRandom";
            case VFXGraphNodeKind::ParticlePosition:  return "ParticlePosition";
            case VFXGraphNodeKind::ParticleVelocity:  return "ParticleVelocity";
            case VFXGraphNodeKind::ParticleSize:      return "ParticleSize";
            case VFXGraphNodeKind::ParticleColor:     return "ParticleColor";
            case VFXGraphNodeKind::SimTime:           return "SimTime";
            case VFXGraphNodeKind::DeltaTime:         return "DeltaTime";
            case VFXGraphNodeKind::Add:               return "Add";
            case VFXGraphNodeKind::Sub:               return "Sub";
            case VFXGraphNodeKind::Mul:               return "Mul";
            case VFXGraphNodeKind::Div:               return "Div";
            case VFXGraphNodeKind::Lerp:              return "Lerp";
            case VFXGraphNodeKind::Clamp:             return "Clamp";
            case VFXGraphNodeKind::Sin:               return "Sin";
            case VFXGraphNodeKind::Cos:               return "Cos";
            case VFXGraphNodeKind::Dot:               return "Dot";
            case VFXGraphNodeKind::Cross:             return "Cross";
            case VFXGraphNodeKind::Normalize:         return "Normalize";
            case VFXGraphNodeKind::Length:            return "Length";
            case VFXGraphNodeKind::VectorSplit:       return "VectorSplit";
            case VFXGraphNodeKind::VectorCombine:     return "VectorCombine";
            case VFXGraphNodeKind::SampleCurve:       return "SampleCurve";
            case VFXGraphNodeKind::SampleGradient:    return "SampleGradient";
            case VFXGraphNodeKind::CurlNoise3D:       return "CurlNoise3D";
            case VFXGraphNodeKind::JoltRaycast:       return "JoltRaycast";
            default:                                  return "Constant";
        }
    }

    VFXGraphNodeKind StringToVFXGraphNodeKind(std::string_view s) noexcept {
        if (s == "SpawnContext") return VFXGraphNodeKind::SpawnContext;
        if (s == "InitializeContext") return VFXGraphNodeKind::InitializeContext;
        if (s == "UpdateContext") return VFXGraphNodeKind::UpdateContext;
        if (s == "OutputContext") return VFXGraphNodeKind::OutputContext;
        if (s == "ExposedParam") return VFXGraphNodeKind::ExposedParam;
        if (s == "ParticleAge") return VFXGraphNodeKind::ParticleAge;
        if (s == "ParticleRandom") return VFXGraphNodeKind::ParticleRandom;
        if (s == "ParticlePosition") return VFXGraphNodeKind::ParticlePosition;
        if (s == "ParticleVelocity") return VFXGraphNodeKind::ParticleVelocity;
        if (s == "ParticleSize") return VFXGraphNodeKind::ParticleSize;
        if (s == "ParticleColor") return VFXGraphNodeKind::ParticleColor;
        if (s == "SimTime") return VFXGraphNodeKind::SimTime;
        if (s == "DeltaTime") return VFXGraphNodeKind::DeltaTime;
        if (s == "Add") return VFXGraphNodeKind::Add;
        if (s == "Sub") return VFXGraphNodeKind::Sub;
        if (s == "Mul") return VFXGraphNodeKind::Mul;
        if (s == "Div") return VFXGraphNodeKind::Div;
        if (s == "Lerp") return VFXGraphNodeKind::Lerp;
        if (s == "Clamp") return VFXGraphNodeKind::Clamp;
        if (s == "Sin") return VFXGraphNodeKind::Sin;
        if (s == "Cos") return VFXGraphNodeKind::Cos;
        if (s == "Dot") return VFXGraphNodeKind::Dot;
        if (s == "Cross") return VFXGraphNodeKind::Cross;
        if (s == "Normalize") return VFXGraphNodeKind::Normalize;
        if (s == "Length") return VFXGraphNodeKind::Length;
        if (s == "VectorSplit") return VFXGraphNodeKind::VectorSplit;
        if (s == "VectorCombine") return VFXGraphNodeKind::VectorCombine;
        if (s == "SampleCurve") return VFXGraphNodeKind::SampleCurve;
        if (s == "SampleGradient") return VFXGraphNodeKind::SampleGradient;
        if (s == "CurlNoise3D") return VFXGraphNodeKind::CurlNoise3D;
        if (s == "JoltRaycast") return VFXGraphNodeKind::JoltRaycast;
        return VFXGraphNodeKind::Constant;
    }

} // namespace Kite
