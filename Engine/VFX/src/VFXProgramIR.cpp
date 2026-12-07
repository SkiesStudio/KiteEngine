#include <Kite/VFXProgramIR.hpp>
#include <Kite/CurlNoise.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {
        inline void FnvMixBytes(uint64_t& h, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                h ^= static_cast<uint64_t>(bytes[i]);
                h *= 1099511628211ULL;
            }
        }
        template <typename T>
        inline void FnvMixVal(uint64_t& h, const T& val) {
            FnvMixBytes(h, &val, sizeof(T));
        }
        inline void FnvMixFloat(uint64_t& h, float v) {
            const float norm = (v == 0.0f) ? 0.0f : v;
            FnvMixVal(h, std::bit_cast<uint32_t>(norm));
        }
        inline void FnvMixStr(uint64_t& h, std::string_view s) {
            const uint64_t len = s.size();
            FnvMixVal(h, len);
            if (len > 0) FnvMixBytes(h, s.data(), len);
        }

        std::string FormatPrewarmKey(uint64_t structuralHash) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "vfx_cs_v1_%016llx", static_cast<unsigned long long>(structuralHash));
            return std::string(buf);
        }

        bool IsNumericScalarOrVec(VFXGraphPinType t) {
            return t == VFXGraphPinType::Float || t == VFXGraphPinType::Vec2 ||
                   t == VFXGraphPinType::Vec3 || t == VFXGraphPinType::Vec4;
        }

        VFXGraphPinType WiderNumericType(VFXGraphPinType a, VFXGraphPinType b) {
            return (static_cast<uint8_t>(a) >= static_cast<uint8_t>(b)) ? a : b;
        }

        bool IsBinaryMathKind(VFXGraphNodeKind k) {
            return k == VFXGraphNodeKind::Add || k == VFXGraphNodeKind::Sub ||
                   k == VFXGraphNodeKind::Mul || k == VFXGraphNodeKind::Div;
        }

        const VFXGraphPinDesc* FindPin(const std::vector<VFXGraphPinDesc>& pins, std::string_view id) {
            for (const auto& p : pins) {
                if (p.PinId == id) return &p;
            }
            return nullptr;
        }

        const VFXExposedParameter* FindExposedParam(const ParticleEffectDefinition& effect, std::string_view id) {
            for (const auto& p : effect.ExposedParameters) {
                if (p.ParamId == id) return &p;
            }
            return nullptr;
        }

        struct ResolvedValue {
            VFXGraphPinType Type = VFXGraphPinType::Float;
            glm::vec4 Vec{0.0f};
            bool BoolVal = false;
            int32_t IntVal = 0;
        };

        glm::vec4 ToVec4Broadcast(const ResolvedValue& v) {
            if (v.Type == VFXGraphPinType::Float) return glm::vec4(v.Vec.x);
            return v.Vec;
        }

        void ExecuteStageCpu(const VFXIrStageProgram& stage,
                             const VFXIrEvalContext& ctx,
                             const VFXLutAtlas* graphLut,
                             std::vector<ResolvedValue>& regs) {
            regs.assign(stage.Instructions.size(), ResolvedValue{});
            auto getReg = [&](int32_t r, const ResolvedValue& def = {}) -> ResolvedValue {
                return (r >= 0 && static_cast<size_t>(r) < regs.size()) ? regs[static_cast<size_t>(r)] : def;
            };

            for (size_t idx = 0; idx < stage.Instructions.size(); ++idx) {
                const VFXIrInstruction& ins = stage.Instructions[idx];
                ResolvedValue out{};
                out.Type = ins.OutType;
                const float normAge = std::clamp(ctx.Age / std::max(ctx.Lifetime, 1e-4f), 0.0f, 1.0f);

                switch (ins.Op) {
                    case VFXGraphNodeKind::Constant:
                    case VFXGraphNodeKind::ExposedParam:
                        out.Vec = ins.ConstVec;
                        out.BoolVal = ins.ConstBool;
                        out.IntVal = ins.ConstInt;
                        break;
                    case VFXGraphNodeKind::ParticleAge:
                        out.Vec.x = (ins.SubIndex == 1u) ? ctx.Age : normAge;
                        break;
                    case VFXGraphNodeKind::ParticleRandom:
                        out.Vec.x = VFXHashPRNG::Float01(
                            ctx.InstanceSeed, ctx.EmitterSalt, ctx.ParticleUID, VFXParamSalt::CustomData, ins.SubIndex);
                        break;
                    case VFXGraphNodeKind::ParticlePosition:
                        out.Vec = glm::vec4(ctx.Position, 0.0f);
                        break;
                    case VFXGraphNodeKind::ParticleVelocity:
                        out.Vec = glm::vec4(ctx.Velocity, 0.0f);
                        break;
                    case VFXGraphNodeKind::ParticleSize:
                        out.Vec.x = ctx.Size;
                        break;
                    case VFXGraphNodeKind::ParticleColor:
                        out.Vec = ctx.Color;
                        break;
                    case VFXGraphNodeKind::SimTime:
                        out.Vec.x = ctx.SimTime;
                        break;
                    case VFXGraphNodeKind::DeltaTime:
                        out.Vec.x = ctx.DeltaTime;
                        break;
                    case VFXGraphNodeKind::Add: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        out.Vec = ToVec4Broadcast(a) + ToVec4Broadcast(b);
                        break;
                    }
                    case VFXGraphNodeKind::Sub: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        out.Vec = ToVec4Broadcast(a) - ToVec4Broadcast(b);
                        break;
                    }
                    case VFXGraphNodeKind::Mul: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        out.Vec = ToVec4Broadcast(a) * ToVec4Broadcast(b);
                        break;
                    }
                    case VFXGraphNodeKind::Div: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        const glm::vec4 av = ToVec4Broadcast(a);
                        const glm::vec4 bv = ToVec4Broadcast(b);
                        for (int c = 0; c < 4; ++c) {
                            const float d = (std::abs(bv[c]) > 1e-6f) ? bv[c] : (bv[c] < 0.0f ? -1e-6f : 1e-6f);
                            out.Vec[c] = av[c] / d;
                        }
                        break;
                    }
                    case VFXGraphNodeKind::Lerp: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        ResolvedValue defT{};
                        defT.Vec.x = 0.5f;
                        const auto t = getReg(ins.SrcC, defT);
                        out.Vec = glm::mix(ToVec4Broadcast(a), ToVec4Broadcast(b), t.Vec.x);
                        break;
                    }
                    case VFXGraphNodeKind::Clamp: {
                        const auto v = getReg(ins.SrcA);
                        ResolvedValue defMin{}, defMax{};
                        defMin.Vec = glm::vec4(0.0f);
                        defMax.Vec = glm::vec4(1.0f);
                        const auto mn = getReg(ins.SrcB, defMin);
                        const auto mx = getReg(ins.SrcC, defMax);
                        out.Vec = glm::clamp(v.Vec, ToVec4Broadcast(mn), ToVec4Broadcast(mx));
                        break;
                    }
                    case VFXGraphNodeKind::Sin:
                        out.Vec.x = std::sin(getReg(ins.SrcA).Vec.x);
                        break;
                    case VFXGraphNodeKind::Cos:
                        out.Vec.x = std::cos(getReg(ins.SrcA).Vec.x);
                        break;
                    case VFXGraphNodeKind::Dot: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        out.Vec.x = glm::dot(glm::vec3(a.Vec), glm::vec3(b.Vec));
                        break;
                    }
                    case VFXGraphNodeKind::Cross: {
                        const auto a = getReg(ins.SrcA);
                        const auto b = getReg(ins.SrcB);
                        out.Vec = glm::vec4(glm::cross(glm::vec3(a.Vec), glm::vec3(b.Vec)), 0.0f);
                        break;
                    }
                    case VFXGraphNodeKind::Normalize: {
                        const glm::vec3 v(getReg(ins.SrcA).Vec);
                        const float len = glm::length(v);
                        out.Vec = glm::vec4((len > 1e-6f) ? (v / len) : glm::vec3(0.0f, 1.0f, 0.0f), 0.0f);
                        break;
                    }
                    case VFXGraphNodeKind::Length:
                        out.Vec.x = glm::length(glm::vec3(getReg(ins.SrcA).Vec));
                        break;
                    case VFXGraphNodeKind::VectorSplit: {
                        const auto v = getReg(ins.SrcA);
                        const uint32_t comp = std::min(ins.SubIndex, 3u);
                        out.Vec.x = v.Vec[comp];
                        break;
                    }
                    case VFXGraphNodeKind::VectorCombine: {
                        out.Vec.x = getReg(ins.SrcA).Vec.x;
                        out.Vec.y = getReg(ins.SrcB).Vec.x;
                        out.Vec.z = getReg(ins.SrcC).Vec.x;
                        out.Vec.w = getReg(ins.SrcD).Vec.x;
                        break;
                    }
                    case VFXGraphNodeKind::CurlNoise3D: {
                        const glm::vec3 pos(getReg(ins.SrcA).Vec);
                        ResolvedValue defF{};
                        defF.Vec.x = 1.0f;
                        const float freq = getReg(ins.SrcB, defF).Vec.x;
                        out.Vec = glm::vec4(CurlNoise::Evaluate(pos, freq), 0.0f);
                        break;
                    }
                    case VFXGraphNodeKind::SampleCurve: {
                        const float t = getReg(ins.SrcA).Vec.x;
                        out.Vec.x = graphLut ? graphLut->SampleRow(ins.SubIndex, t).x : 0.0f;
                        break;
                    }
                    case VFXGraphNodeKind::SampleGradient: {
                        const float t = getReg(ins.SrcA).Vec.x;
                        out.Vec = graphLut ? graphLut->SampleRow(ins.SubIndex, t) : glm::vec4(1.0f);
                        break;
                    }
                    case VFXGraphNodeKind::JoltRaycast:
                        out.BoolVal = false;
                        break;
                    default:
                        break;
                }
                regs[idx] = out;
            }
        }
    } // namespace

    glm::vec4 VFXEffectCompiler::PackExposedParamValue(const VFXTypedValue& val) {
        switch (val.Type) {
            case VFXValueType::Bool:
                return glm::vec4(val.BoolVal ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
            case VFXValueType::Int:
                return glm::vec4(static_cast<float>(val.IntVal), 0.0f, 0.0f, 0.0f);
            case VFXValueType::Vec2:
                return glm::vec4(val.VecVal.x, val.VecVal.y, 0.0f, 0.0f);
            case VFXValueType::Vec3:
                return glm::vec4(val.VecVal.x, val.VecVal.y, val.VecVal.z, 0.0f);
            case VFXValueType::Vec4:
            case VFXValueType::Color:
                return val.VecVal;
            case VFXValueType::Float:
            default:
                return glm::vec4(val.VecVal.x, 0.0f, 0.0f, 0.0f);
        }
    }

    std::vector<VFXExposedParamBinding> VFXEffectCompiler::BuildExposedParamBindings(const ParticleEffectDefinition& effect) {
        std::vector<const VFXExposedParameter*> sortedParams;
        sortedParams.reserve(effect.ExposedParameters.size());
        for (const auto& ep : effect.ExposedParameters) {
            sortedParams.push_back(&ep);
        }
        std::sort(sortedParams.begin(), sortedParams.end(),
            [](const VFXExposedParameter* a, const VFXExposedParameter* b) {
                return a->ParamId < b->ParamId;
            });

        std::vector<VFXExposedParamBinding> bindings;
        bindings.reserve(sortedParams.size());
        for (size_t i = 0; i < sortedParams.size(); ++i) {
            const auto* ep = sortedParams[i];
            VFXExposedParamBinding b;
            b.ParamId = ep->ParamId;
            b.Type = ep->Type;
            b.SlotIndex = static_cast<uint32_t>(i);
            b.DefaultPacked = PackExposedParamValue(ep->DefaultValue);
            bindings.push_back(std::move(b));
        }
        return bindings;
    }

    bool VFXEffectCompiler::AppendGraphLutAtlas(const ParticleEffectDefinition& effect,
                                                const VFXEmitterGraph& graph,
                                                VFXLutAtlas& inOutAtlas,
                                                uint32_t* outBaseRow,
                                                std::unordered_map<std::string, uint32_t>* outNodeRowMap) {
        if (outNodeRowMap) outNodeRowMap->clear();
        const uint32_t baseRow = inOutAtlas.GetRowCount();
        if (outBaseRow) *outBaseRow = baseRow;
        if (!graph.Enabled) {
            return true;
        }
        std::vector<const VFXGraphNode*> lutNodes;
        lutNodes.reserve(graph.Nodes.size());
        for (const auto& node : graph.Nodes) {
            if (node.Kind == VFXGraphNodeKind::SampleCurve || node.Kind == VFXGraphNodeKind::SampleGradient) {
                lutNodes.push_back(&node);
            }
        }
        std::sort(lutNodes.begin(), lutNodes.end(), [](const VFXGraphNode* a, const VFXGraphNode* b) {
            return a->NodeId < b->NodeId;
        });

        for (const VFXGraphNode* node : lutNodes) {
            uint32_t rowIdx = 0u;
            if (node->Kind == VFXGraphNodeKind::SampleCurve) {
                const VFXScalarCurve* curve = &node->CurveValue;
                if (!node->ParamId.empty()) {
                    if (const auto* ep = FindExposedParam(effect, node->ParamId);
                        ep && ep->Type == VFXValueType::Curve) {
                        curve = &ep->CurveValue;
                    }
                }
                rowIdx = inOutAtlas.AddScalarCurveRow(*curve);
            } else {
                const VFXColorAlphaGradient* grad = &node->GradientValue;
                if (!node->ParamId.empty()) {
                    if (const auto* ep = FindExposedParam(effect, node->ParamId);
                        ep && ep->Type == VFXValueType::Gradient) {
                        grad = &ep->GradientValue;
                    }
                }
                rowIdx = inOutAtlas.AddLinearGradientRow(*grad);
            }
            if (outNodeRowMap) {
                outNodeRowMap->emplace(node->NodeId, rowIdx - baseRow);
            }
        }
        return true;
    }

    bool VFXEffectCompiler::CollectGraphLutAtlas(const ParticleEffectDefinition& effect,
                                                 const EmitterDefinition& emitter,
                                                 VFXLutAtlas& outAtlas,
                                                 std::unordered_map<std::string, uint32_t>* outNodeRowMap) {
        outAtlas.Clear();
        return AppendGraphLutAtlas(effect, emitter.VisualGraph, outAtlas, nullptr, outNodeRowMap);
    }

    uint64_t VFXEffectCompiler::ComputeStructuralHash(const ParticleEffectDefinition& effect,
                                                      const EmitterDefinition& emitter) {
        uint64_t h = 14695981039346656037ULL;
        FnvMixStr(h, emitter.Id);
        FnvMixVal(h, emitter.VisualGraph.Enabled);
        FnvMixVal(h, static_cast<uint8_t>(emitter.OutputKind));
        FnvMixVal(h, static_cast<uint8_t>(emitter.RequestedRoute));

        const auto exposedBindings = BuildExposedParamBindings(effect);

        std::vector<VFXGraphNode> nodes = emitter.VisualGraph.Nodes;
        std::sort(nodes.begin(), nodes.end(), [](const VFXGraphNode& a, const VFXGraphNode& b) {
            return a.NodeId < b.NodeId;
        });
        for (const auto& n : nodes) {
            // Note: EditorPosition, Label, and runtime ExposedParam values are intentionally excluded!
            FnvMixStr(h, n.NodeId);
            FnvMixVal(h, static_cast<uint8_t>(n.Kind));
            FnvMixVal(h, static_cast<uint8_t>(n.Stage));
            FnvMixStr(h, n.ParamId);
            if (n.Kind == VFXGraphNodeKind::ExposedParam) {
                if (const auto* ep = FindExposedParam(effect, n.ParamId)) {
                    FnvMixVal(h, static_cast<uint8_t>(ep->Type));
                    uint32_t slotIndex = 0u;
                    for (const auto& b : exposedBindings) {
                        if (b.ParamId == n.ParamId) {
                            slotIndex = b.SlotIndex;
                            break;
                        }
                    }
                    FnvMixVal(h, slotIndex);
                }
            } else {
                FnvMixVal(h, static_cast<uint8_t>(n.ConstantValue.Type));
                FnvMixVal(h, n.ConstantValue.BoolVal);
                FnvMixVal(h, n.ConstantValue.IntVal);
                FnvMixFloat(h, n.ConstantValue.VecVal.x);
                FnvMixFloat(h, n.ConstantValue.VecVal.y);
                FnvMixFloat(h, n.ConstantValue.VecVal.z);
                FnvMixFloat(h, n.ConstantValue.VecVal.w);
            }
        }

        std::vector<VFXGraphLink> links = emitter.VisualGraph.Links;
        std::sort(links.begin(), links.end(), [](const VFXGraphLink& a, const VFXGraphLink& b) {
            if (a.ToNodeId != b.ToNodeId) return a.ToNodeId < b.ToNodeId;
            if (a.ToPinId != b.ToPinId) return a.ToPinId < b.ToPinId;
            if (a.FromNodeId != b.FromNodeId) return a.FromNodeId < b.FromNodeId;
            return a.FromPinId < b.FromPinId;
        });
        for (const auto& l : links) {
            FnvMixStr(h, l.FromNodeId);
            FnvMixStr(h, l.FromPinId);
            FnvMixStr(h, l.ToNodeId);
            FnvMixStr(h, l.ToPinId);
        }

        return h == 0ull ? 1ull : h;
    }

    bool VFXEffectCompiler::CompileEmitter(const ParticleEffectDefinition& effect,
                                           const EmitterDefinition& emitter,
                                           uint64_t semanticRevision,
                                           VFXCompiledEmitterIR& outIR,
                                           std::vector<VFXGraphDiagnostic>& outDiagnostics) {
        outIR = {};
        outIR.EmitterId = emitter.Id;
        outIR.SemanticRevision = semanticRevision;
        outDiagnostics.clear();

        auto pushErr = [&](const std::string& nodeId, const std::string& pinId,
                           const std::string& code, const std::string& msg) {
            VFXGraphDiagnostic d;
            d.Severity = VFXDiagnosticSeverity::Error;
            d.SemanticRevision = semanticRevision;
            d.EmitterId = emitter.Id;
            d.NodeId = nodeId;
            d.PinId = pinId;
            d.Code = code;
            d.Message = msg;
            outDiagnostics.push_back(std::move(d));
        };

        const uint64_t structHash = ComputeStructuralHash(effect, emitter);
        outIR.StructuralHash = structHash;
        outIR.ExposedParamBindings = BuildExposedParamBindings(effect);
        std::unordered_map<std::string, uint32_t> exposedSlotById;
        for (const auto& b : outIR.ExposedParamBindings) {
            exposedSlotById.emplace(b.ParamId, b.SlotIndex);
        }

        if (!emitter.VisualGraph.Enabled || !emitter.VisualGraph.HasCustomExpressions()) {
            outIR.PrewarmKey = "vfx_uber_cs_v1";
            outIR.UsesCustomShader = false;
            outIR.Valid = true;
            return true;
        }

        outIR.PrewarmKey = FormatPrewarmKey(structHash);

        // 1. Validate unique nodes, route rules, and exposed parameter lookups
        std::unordered_map<std::string, const VFXGraphNode*> nodeMap;
        for (const auto& node : emitter.VisualGraph.Nodes) {
            if (node.NodeId.empty() || nodeMap.find(node.NodeId) != nodeMap.end()) {
                pushErr(node.NodeId, "", "VFX_GRAPH_DUPLICATE_NODE",
                        "Duplicate or empty node ID '" + node.NodeId + "'.");
                continue;
            }
            nodeMap.emplace(node.NodeId, &node);

            if (node.Kind == VFXGraphNodeKind::JoltRaycast &&
                emitter.RequestedRoute == VFXExecutionRoute::GPU) {
                pushErr(node.NodeId, "hit", "VFX_GRAPH_ROUTE_VIOLATION",
                        "JoltRaycast node requires CPU execution and cannot execute on a GPU-pinned emitter.");
            }
            if (node.Kind == VFXGraphNodeKind::ExposedParam &&
                !FindExposedParam(effect, node.ParamId)) {
                pushErr(node.NodeId, "value", "VFX_GRAPH_UNKNOWN_PARAM",
                        "ExposedParam node references missing Blackboard parameter '" + node.ParamId + "'.");
            }
            if (node.Kind == VFXGraphNodeKind::SampleCurve && !node.ParamId.empty()) {
                const auto* ep = FindExposedParam(effect, node.ParamId);
                if (!ep) {
                    pushErr(node.NodeId, "t", "VFX_GRAPH_UNKNOWN_PARAM",
                            "SampleCurve node references missing Blackboard Curve '" + node.ParamId + "'.");
                } else if (ep->Type != VFXValueType::Curve) {
                    pushErr(node.NodeId, "t", "VFX_GRAPH_TYPE_MISMATCH",
                            "SampleCurve Blackboard parameter '" + node.ParamId + "' must have type Curve.");
                }
            }
            if (node.Kind == VFXGraphNodeKind::SampleGradient && !node.ParamId.empty()) {
                const auto* ep = FindExposedParam(effect, node.ParamId);
                if (!ep) {
                    pushErr(node.NodeId, "t", "VFX_GRAPH_UNKNOWN_PARAM",
                            "SampleGradient node references missing Blackboard Gradient '" + node.ParamId + "'.");
                } else if (ep->Type != VFXValueType::Gradient) {
                    pushErr(node.NodeId, "t", "VFX_GRAPH_TYPE_MISMATCH",
                            "SampleGradient Blackboard parameter '" + node.ParamId + "' must have type Gradient.");
                }
            }
        }

        // 2. Validate pins & build incoming link map: (ToNodeId, ToPinId) -> Link*
        struct DestPinKey {
            std::string NodeId;
            std::string PinId;
            bool operator==(const DestPinKey&) const = default;
        };
        struct DestPinHash {
            size_t operator()(const DestPinKey& k) const noexcept {
                return std::hash<std::string>{}(k.NodeId) ^ (std::hash<std::string>{}(k.PinId) * 0x9e3779b97f4a7c15ull);
            }
        };
        std::unordered_map<DestPinKey, const VFXGraphLink*, DestPinHash> incomingByPin;
        std::unordered_map<std::string, std::vector<const VFXGraphLink*>> incomingByNode;

        auto getNodePinsResolved = [&](const VFXGraphNode& n) -> std::vector<VFXGraphPinDesc> {
            VFXValueType valType = n.ConstantValue.Type;
            if (n.Kind == VFXGraphNodeKind::ExposedParam) {
                if (const auto* ep = FindExposedParam(effect, n.ParamId)) {
                    valType = ep->Type;
                }
            }
            return VFXEmitterGraph::GetNodePins(n.Kind, valType);
        };

        for (const auto& link : emitter.VisualGraph.Links) {
            const auto fromIt = nodeMap.find(link.FromNodeId);
            const auto toIt = nodeMap.find(link.ToNodeId);
            if (fromIt == nodeMap.end()) {
                pushErr(link.FromNodeId, link.FromPinId, "VFX_GRAPH_MISSING_PIN",
                        "Link references missing source node '" + link.FromNodeId + "'.");
                continue;
            }
            if (toIt == nodeMap.end()) {
                pushErr(link.ToNodeId, link.ToPinId, "VFX_GRAPH_MISSING_PIN",
                        "Link references missing target node '" + link.ToNodeId + "'.");
                continue;
            }
            const auto fromPins = getNodePinsResolved(*fromIt->second);
            const auto toPins = getNodePinsResolved(*toIt->second);
            const VFXGraphPinDesc* fp = FindPin(fromPins, link.FromPinId);
            const VFXGraphPinDesc* tp = FindPin(toPins, link.ToPinId);
            if (!fp || fp->IsInput) {
                pushErr(link.FromNodeId, link.FromPinId, "VFX_GRAPH_MISSING_PIN",
                        "Invalid source output pin '" + link.FromPinId + "' on node '" + link.FromNodeId + "'.");
                continue;
            }
            if (!tp || !tp->IsInput) {
                pushErr(link.ToNodeId, link.ToPinId, "VFX_GRAPH_MISSING_PIN",
                        "Invalid destination input pin '" + link.ToPinId + "' on node '" + link.ToNodeId + "'.");
                continue;
            }

            const DestPinKey pk{link.ToNodeId, link.ToPinId};
            if (incomingByPin.find(pk) != incomingByPin.end()) {
                pushErr(link.ToNodeId, link.ToPinId, "VFX_GRAPH_DUPLICATE_INPUT",
                        "Input pin '" + link.ToPinId + "' already has an incoming link.");
                continue;
            }
            incomingByPin.emplace(pk, &link);
            incomingByNode[link.ToNodeId].push_back(&link);
        }

        if (!outDiagnostics.empty()) {
            return false;
        }

        // 3. Cycle check over all graph edges (Backwards DFS from every node)
        enum class VisitState : uint8_t { Unvisited = 0, Visiting = 1, Visited = 2 };
        std::unordered_map<std::string, VisitState> visitState;
        std::function<bool(const std::string&)> detectCycle = [&](const std::string& nodeId) -> bool {
            visitState[nodeId] = VisitState::Visiting;
            const auto it = incomingByNode.find(nodeId);
            if (it != incomingByNode.end()) {
                for (const VFXGraphLink* l : it->second) {
                    const VisitState st = visitState[l->FromNodeId];
                    if (st == VisitState::Visiting) {
                        pushErr(l->ToNodeId, l->ToPinId, "VFX_GRAPH_CYCLE",
                                "Cycle detected involving link from '" + l->FromNodeId + "." + l->FromPinId +
                                "' to '" + l->ToNodeId + "." + l->ToPinId + "'.");
                        return true;
                    }
                    if (st == VisitState::Unvisited && detectCycle(l->FromNodeId)) {
                        return true;
                    }
                }
            }
            visitState[nodeId] = VisitState::Visited;
            return false;
        };
        for (const auto& n : emitter.VisualGraph.Nodes) {
            if (visitState[n.NodeId] == VisitState::Unvisited) {
                if (detectCycle(n.NodeId)) {
                    return false;
                }
            }
        }

        // 4. Deduce effective output type per (NodeId, OutputPinId) and check all type rules
        std::unordered_map<std::string, VFXGraphPinType> inferredNodeType;
        std::function<VFXGraphPinType(const std::string&, const std::string&)> resolveOutputType;

        auto getIncoming = [&](const std::string& nodeId, const std::string& pinId) -> const VFXGraphLink* {
            const auto it = incomingByPin.find(DestPinKey{nodeId, pinId});
            return (it != incomingByPin.end()) ? it->second : nullptr;
        };

        resolveOutputType = [&](const std::string& nodeId, const std::string& outPinId) -> VFXGraphPinType {
            const VFXGraphNode* node = nodeMap[nodeId];
            if (node->Kind == VFXGraphNodeKind::ExposedParam) {
                if (const auto* ep = FindExposedParam(effect, node->ParamId)) {
                    return VFXValueTypeToPinType(ep->Type);
                }
            }
            if (node->Kind == VFXGraphNodeKind::Constant) {
                return VFXValueTypeToPinType(node->ConstantValue.Type);
            }
            if (IsBinaryMathKind(node->Kind) || node->Kind == VFXGraphNodeKind::Lerp || node->Kind == VFXGraphNodeKind::Clamp) {
                const auto itCache = inferredNodeType.find(nodeId);
                if (itCache != inferredNodeType.end()) {
                    return itCache->second;
                }
                if (IsBinaryMathKind(node->Kind)) {
                    const VFXGraphLink* la = getIncoming(nodeId, "a");
                    const VFXGraphLink* lb = getIncoming(nodeId, "b");
                    const VFXGraphPinType ta = la ? resolveOutputType(la->FromNodeId, la->FromPinId) : VFXGraphPinType::Float;
                    const VFXGraphPinType tb = lb ? resolveOutputType(lb->FromNodeId, lb->FromPinId) : VFXGraphPinType::Float;
                    if (!IsNumericScalarOrVec(ta)) {
                        pushErr(nodeId, "a", "VFX_GRAPH_TYPE_MISMATCH", "Math operator expects Float or Vec2..Vec4 on pin 'a'.");
                    } else if (!IsNumericScalarOrVec(tb)) {
                        pushErr(nodeId, "b", "VFX_GRAPH_TYPE_MISMATCH", "Math operator expects Float or Vec2..Vec4 on pin 'b'.");
                    } else if (ta != tb && ta != VFXGraphPinType::Float && tb != VFXGraphPinType::Float) {
                        pushErr(nodeId, "b", "VFX_GRAPH_TYPE_MISMATCH",
                                std::string("Incompatible vector dimensions: ") + VFXGraphPinTypeToString(ta) +
                                " vs " + VFXGraphPinTypeToString(tb) + ".");
                    }
                    const VFXGraphPinType res = WiderNumericType(ta, tb);
                    inferredNodeType[nodeId] = res;
                    return res;
                }
                if (node->Kind == VFXGraphNodeKind::Lerp) {
                    const VFXGraphLink* la = getIncoming(nodeId, "a");
                    const VFXGraphLink* lb = getIncoming(nodeId, "b");
                    const VFXGraphLink* lt = getIncoming(nodeId, "t");
                    const VFXGraphPinType ta = la ? resolveOutputType(la->FromNodeId, la->FromPinId) : VFXGraphPinType::Float;
                    const VFXGraphPinType tb = lb ? resolveOutputType(lb->FromNodeId, lb->FromPinId) : VFXGraphPinType::Float;
                    if (lt) {
                        const VFXGraphPinType tt = resolveOutputType(lt->FromNodeId, lt->FromPinId);
                        if (tt != VFXGraphPinType::Float) {
                            pushErr(nodeId, "t", "VFX_GRAPH_TYPE_MISMATCH", "Lerp factor 't' requires Float.");
                        }
                    }
                    if (!IsNumericScalarOrVec(ta) || !IsNumericScalarOrVec(tb) ||
                        (ta != tb && ta != VFXGraphPinType::Float && tb != VFXGraphPinType::Float)) {
                        pushErr(nodeId, "b", "VFX_GRAPH_TYPE_MISMATCH", "Lerp inputs 'a' and 'b' must have compatible numeric types.");
                    }
                    const VFXGraphPinType res = WiderNumericType(ta, tb);
                    inferredNodeType[nodeId] = res;
                    return res;
                }
                // Clamp
                const VFXGraphLink* lv = getIncoming(nodeId, "value");
                const VFXGraphLink* lmin = getIncoming(nodeId, "min");
                const VFXGraphLink* lmax = getIncoming(nodeId, "max");
                const VFXGraphPinType tv = lv ? resolveOutputType(lv->FromNodeId, lv->FromPinId) : VFXGraphPinType::Float;
                if (lmin) {
                    const VFXGraphPinType tmin = resolveOutputType(lmin->FromNodeId, lmin->FromPinId);
                    if (tmin != VFXGraphPinType::Float && tmin != tv) {
                        pushErr(nodeId, "min", "VFX_GRAPH_TYPE_MISMATCH", "Clamp 'min' incompatible with 'value'.");
                    }
                }
                if (lmax) {
                    const VFXGraphPinType tmax = resolveOutputType(lmax->FromNodeId, lmax->FromPinId);
                    if (tmax != VFXGraphPinType::Float && tmax != tv) {
                        pushErr(nodeId, "max", "VFX_GRAPH_TYPE_MISMATCH", "Clamp 'max' incompatible with 'value'.");
                    }
                }
                inferredNodeType[nodeId] = tv;
                return tv;
            }

            // Validate fixed-pin inputs for non-polymorphic nodes recursively
            const auto pins = getNodePinsResolved(*node);
            for (const auto& p : pins) {
                if (!p.IsInput) continue;
                const VFXGraphLink* l = getIncoming(nodeId, p.PinId);
                if (!l) continue;
                const VFXGraphPinType srcType = resolveOutputType(l->FromNodeId, l->FromPinId);
                if (node->Kind == VFXGraphNodeKind::VectorSplit && p.PinId == "v") {
                    if (srcType != VFXGraphPinType::Vec2 && srcType != VFXGraphPinType::Vec3 && srcType != VFXGraphPinType::Vec4) {
                        pushErr(nodeId, p.PinId, "VFX_GRAPH_TYPE_MISMATCH", "VectorSplit requires Vec2, Vec3, or Vec4 input.");
                    }
                } else if (srcType != p.Type) {
                    pushErr(nodeId, p.PinId, "VFX_GRAPH_TYPE_MISMATCH",
                            std::string("Pin '") + p.PinId + "' expects " + VFXGraphPinTypeToString(p.Type) +
                            " but connected to " + VFXGraphPinTypeToString(srcType) + ".");
                }
            }

            const VFXGraphPinDesc* outPin = FindPin(pins, outPinId);
            return outPin ? outPin->Type : VFXGraphPinType::Float;
        };

        std::unordered_map<std::string, uint32_t> graphLutRowByNode;
        (void)CollectGraphLutAtlas(effect, emitter, outIR.BakedGraphLut, &graphLutRowByNode);

        // 5. Lower InitializeContext & UpdateContext cones into flat register IR + cross-stage check
        auto lowerContextStage = [&](VFXGraphNodeKind ctxKind, VFXIrStageProgram& outStage, bool forbidUpdateOnlyInputs) {
            const VFXGraphNode* ctxNode = nullptr;
            for (const auto& n : emitter.VisualGraph.Nodes) {
                if (n.Kind == ctxKind) {
                    ctxNode = &n;
                    break;
                }
            }
            if (!ctxNode) return;

            std::unordered_map<std::string, int32_t> emittedRegByKey;
            std::function<int32_t(const std::string&, const std::string&)> emitExpr =
                [&](const std::string& nodeId, const std::string& outPinId) -> int32_t {
                const std::string key = nodeId + "." + outPinId;
                if (const auto it = emittedRegByKey.find(key); it != emittedRegByKey.end()) {
                    return it->second;
                }

                const VFXGraphNode* node = nodeMap[nodeId];
                if (forbidUpdateOnlyInputs &&
                    (node->Kind == VFXGraphNodeKind::ParticleAge || node->Kind == VFXGraphNodeKind::DeltaTime)) {
                    pushErr(node->NodeId, outPinId, "VFX_GRAPH_STAGE_VIOLATION",
                            "ParticleAge/DeltaTime cannot be evaluated during Spawn or Initialize stage.");
                    return -1;
                }

                VFXIrInstruction ins{};
                ins.Op = node->Kind;
                ins.OutType = resolveOutputType(nodeId, outPinId);

                if (node->Kind == VFXGraphNodeKind::Constant) {
                    ins.ConstVec = node->ConstantValue.VecVal;
                    ins.ConstBool = node->ConstantValue.BoolVal;
                    ins.ConstInt = node->ConstantValue.IntVal;
                } else if (node->Kind == VFXGraphNodeKind::ExposedParam) {
                    if (const auto* ep = FindExposedParam(effect, node->ParamId)) {
                        ins.ConstVec = ep->DefaultValue.VecVal;
                        ins.ConstBool = ep->DefaultValue.BoolVal;
                        ins.ConstInt = ep->DefaultValue.IntVal;
                    }
                    if (const auto sit = exposedSlotById.find(node->ParamId); sit != exposedSlotById.end()) {
                        ins.SubIndex = sit->second;
                        if (ins.SubIndex >= kVFXMaxExposedParamSlots) {
                            pushErr(node->NodeId, "value", "VFX_GRAPH_TOO_MANY_EXPOSED_PARAMS",
                                    "Exposed parameter slot exceeds 16-slot CBV limit.");
                        }
                    }
                } else if (node->Kind == VFXGraphNodeKind::ParticleAge) {
                    ins.SubIndex = (outPinId == "seconds") ? 1u : 0u;
                } else if (node->Kind == VFXGraphNodeKind::ParticleRandom) {
                    ins.SubIndex = VFXHashPRNG::HashString32(node->NodeId) & 0xFFFFu;
                } else if (node->Kind == VFXGraphNodeKind::VectorSplit) {
                    if (outPinId == "y") ins.SubIndex = 1u;
                    else if (outPinId == "z") ins.SubIndex = 2u;
                    else if (outPinId == "w") ins.SubIndex = 3u;
                    else ins.SubIndex = 0u;
                } else if (node->Kind == VFXGraphNodeKind::SampleCurve ||
                           node->Kind == VFXGraphNodeKind::SampleGradient) {
                    if (const auto rit = graphLutRowByNode.find(node->NodeId); rit != graphLutRowByNode.end()) {
                        ins.SubIndex = rit->second;
                    }
                }

                auto emitInput = [&](const char* pinName, VFXGraphPinType* outInType = nullptr) -> int32_t {
                    const VFXGraphLink* l = getIncoming(nodeId, pinName);
                    if (!l) return -1;
                    if (outInType) *outInType = resolveOutputType(l->FromNodeId, l->FromPinId);
                    return emitExpr(l->FromNodeId, l->FromPinId);
                };

                switch (node->Kind) {
                    case VFXGraphNodeKind::Add:
                    case VFXGraphNodeKind::Sub:
                    case VFXGraphNodeKind::Mul:
                    case VFXGraphNodeKind::Div:
                    case VFXGraphNodeKind::Dot:
                    case VFXGraphNodeKind::Cross:
                        ins.SrcA = emitInput("a", &ins.InTypeA);
                        ins.SrcB = emitInput("b", &ins.InTypeB);
                        break;
                    case VFXGraphNodeKind::Lerp:
                        ins.SrcA = emitInput("a", &ins.InTypeA);
                        ins.SrcB = emitInput("b", &ins.InTypeB);
                        ins.SrcC = emitInput("t");
                        break;
                    case VFXGraphNodeKind::Clamp:
                        ins.SrcA = emitInput("value", &ins.InTypeA);
                        ins.SrcB = emitInput("min");
                        ins.SrcC = emitInput("max");
                        break;
                    case VFXGraphNodeKind::Sin:
                    case VFXGraphNodeKind::Cos:
                        ins.SrcA = emitInput("x");
                        break;
                    case VFXGraphNodeKind::Normalize:
                    case VFXGraphNodeKind::Length:
                    case VFXGraphNodeKind::VectorSplit:
                        ins.SrcA = emitInput("v", &ins.InTypeA);
                        break;
                    case VFXGraphNodeKind::VectorCombine:
                        ins.SrcA = emitInput("x");
                        ins.SrcB = emitInput("y");
                        ins.SrcC = emitInput("z");
                        ins.SrcD = emitInput("w");
                        break;
                    case VFXGraphNodeKind::CurlNoise3D:
                        ins.SrcA = emitInput("position");
                        ins.SrcB = emitInput("frequency");
                        break;
                    case VFXGraphNodeKind::SampleCurve:
                    case VFXGraphNodeKind::SampleGradient:
                        ins.SrcA = emitInput("t");
                        break;
                    case VFXGraphNodeKind::JoltRaycast:
                        ins.SrcA = emitInput("origin");
                        ins.SrcB = emitInput("direction");
                        break;
                    default:
                        break;
                }

                const uint32_t reg = static_cast<uint32_t>(outStage.Instructions.size());
                ins.Reg = reg;
                outStage.Instructions.push_back(ins);
                emittedRegByKey.emplace(key, static_cast<int32_t>(reg));
                return static_cast<int32_t>(reg);
            };

            const auto ctxPins = getNodePinsResolved(*ctxNode);
            for (const auto& p : ctxPins) {
                const VFXGraphLink* l = getIncoming(ctxNode->NodeId, p.PinId);
                if (!l) continue;
                const VFXGraphPinType srcType = resolveOutputType(l->FromNodeId, l->FromPinId);
                if (srcType != p.Type) {
                    pushErr(ctxNode->NodeId, p.PinId, "VFX_GRAPH_TYPE_MISMATCH",
                            std::string("Context input '") + p.PinId + "' expects " + VFXGraphPinTypeToString(p.Type) +
                            " but connected to " + VFXGraphPinTypeToString(srcType) + ".");
                    continue;
                }
                const int32_t r = emitExpr(l->FromNodeId, l->FromPinId);
                if (ctxKind == VFXGraphNodeKind::InitializeContext) {
                    if (p.PinId == "positionOffset") outStage.RegPositionOffset = r;
                    else if (p.PinId == "velocityOffset") outStage.RegVelocityOffset = r;
                    else if (p.PinId == "sizeOverride") outStage.RegSizeOverride = r;
                    else if (p.PinId == "colorOverride") outStage.RegColorOverride = r;
                } else if (ctxKind == VFXGraphNodeKind::UpdateContext) {
                    if (p.PinId == "accelOffset") outStage.RegAccelOffset = r;
                    else if (p.PinId == "sizeScale") outStage.RegSizeScale = r;
                    else if (p.PinId == "colorMultiply") outStage.RegColorMultiply = r;
                    else if (p.PinId == "kill") outStage.RegKillCondition = r;
                    else if (p.PinId == "customData") outStage.RegCustomData = r;
                }
            }
        };

        lowerContextStage(VFXGraphNodeKind::InitializeContext, outIR.InitStage, true);
        lowerContextStage(VFXGraphNodeKind::UpdateContext, outIR.UpdateStage, false);

        if (!outDiagnostics.empty()) {
            outIR.Valid = false;
            return false;
        }

        outIR.UsesCustomShader = outIR.InitStage.HasAnySink() || outIR.UpdateStage.HasAnySink();
        outIR.Valid = true;
        return true;
    }

    VFXIrInitOutputs VFXEffectCompiler::EvaluateInitializeCpu(const VFXCompiledEmitterIR& ir,
                                                              const VFXIrEvalContext& ctx) {
        VFXIrInitOutputs out{};
        if (!ir.Valid) return out;
        thread_local std::vector<ResolvedValue> regs;
        regs.clear();
        ExecuteStageCpu(ir.InitStage, ctx, &ir.BakedGraphLut, regs);

        if (ir.InitStage.RegPositionOffset >= 0) {
            out.HasPositionOffset = true;
            out.PositionOffset = glm::vec3(regs[ir.InitStage.RegPositionOffset].Vec);
        }
        if (ir.InitStage.RegVelocityOffset >= 0) {
            out.HasVelocityOffset = true;
            out.VelocityOffset = glm::vec3(regs[ir.InitStage.RegVelocityOffset].Vec);
        }
        if (ir.InitStage.RegSizeOverride >= 0) {
            out.HasSizeOverride = true;
            out.SizeOverride = regs[ir.InitStage.RegSizeOverride].Vec.x;
        }
        if (ir.InitStage.RegColorOverride >= 0) {
            out.HasColorOverride = true;
            out.ColorOverride = regs[ir.InitStage.RegColorOverride].Vec;
        }
        return out;
    }

    VFXIrUpdateOutputs VFXEffectCompiler::EvaluateUpdateCpu(const VFXCompiledEmitterIR& ir,
                                                            const VFXIrEvalContext& ctx) {
        VFXIrUpdateOutputs out{};
        if (!ir.Valid) return out;
        thread_local std::vector<ResolvedValue> regs;
        regs.clear();
        ExecuteStageCpu(ir.UpdateStage, ctx, &ir.BakedGraphLut, regs);

        if (ir.UpdateStage.RegAccelOffset >= 0) {
            out.HasAccelOffset = true;
            out.AccelOffset = glm::vec3(regs[ir.UpdateStage.RegAccelOffset].Vec);
        }
        if (ir.UpdateStage.RegSizeScale >= 0) {
            out.HasSizeScale = true;
            out.SizeScale = regs[ir.UpdateStage.RegSizeScale].Vec.x;
        }
        if (ir.UpdateStage.RegColorMultiply >= 0) {
            out.HasColorMultiply = true;
            out.ColorMultiply = regs[ir.UpdateStage.RegColorMultiply].Vec;
        }
        if (ir.UpdateStage.RegKillCondition >= 0) {
            out.HasKill = true;
            out.Kill = regs[ir.UpdateStage.RegKillCondition].BoolVal;
        }
        if (ir.UpdateStage.RegCustomData >= 0) {
            out.HasCustomData = true;
            out.CustomData = regs[ir.UpdateStage.RegCustomData].Vec;
        }
        return out;
    }

} // namespace Kite
