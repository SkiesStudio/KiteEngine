#include <Kite/MaterialLayer.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/UUID.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
namespace {

    bool SetLayerDiag(MaterialGraphDiagnostic* outError,
                      std::string code,
                      std::string message,
                      uint64_t nodeID = 0,
                      std::string field = "MaterialLayer") {
        if (outError) {
            *outError = MaterialGraphDiagnostic{
                std::move(code), std::move(message), {}, nodeID, std::move(field), "MaterialLayer"
            };
        }
        return false;
    }

    size_t ValueWidth(MaterialValueType t) {
        switch (t) {
            case MaterialValueType::Float:  return 1u;
            case MaterialValueType::Float2: return 2u;
            case MaterialValueType::Float3: return 3u;
            case MaterialValueType::Float4: return 4u;
            case MaterialValueType::MaterialAttributes: return 0u;
        }
        return 1u;
    }

    std::string TypeToString(MaterialValueType t) {
        switch (t) {
            case MaterialValueType::Float:  return "Float";
            case MaterialValueType::Float2: return "Float2";
            case MaterialValueType::Float3: return "Float3";
            case MaterialValueType::Float4: return "Float4";
            case MaterialValueType::MaterialAttributes: return "MaterialAttributes";
        }
        return "Float";
    }

    bool ParseTypeString(std::string_view text, MaterialValueType& outType) {
        if (text == "Float")  { outType = MaterialValueType::Float; return true; }
        if (text == "Float2") { outType = MaterialValueType::Float2; return true; }
        if (text == "Float3") { outType = MaterialValueType::Float3; return true; }
        if (text == "Float4") { outType = MaterialValueType::Float4; return true; }
        if (text == "MaterialAttributes") { outType = MaterialValueType::MaterialAttributes; return true; }
        return false;
    }

    std::string FormatFloat(float v) {
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << std::setprecision(7) << v;
        std::string s = ss.str();
        if (s == "-0") s = "0";
        return s;
    }

    std::string FormatVal(const MaterialValue& v) {
        if (v.Type == MaterialValueType::MaterialAttributes) {
            return "[]";
        }
        if (v.Type == MaterialValueType::Float) {
            return FormatFloat(v.Components.empty() ? 0.0f : v.Components[0]);
        }
        std::ostringstream ss;
        ss << "[";
        const size_t n = std::min<size_t>(v.Components.size(), 4u);
        for (size_t i = 0; i < n; ++i) {
            if (i > 0) ss << ", ";
            ss << FormatFloat(v.Components[i]);
        }
        ss << "]";
        return ss.str();
    }

    std::string FormatPropVal(const MaterialNodePropertyValue& v) {
        if (const auto* s = std::get_if<std::string>(&v)) return AssetDSL::QuoteString(*s);
        if (const auto* b = std::get_if<bool>(&v)) return *b ? "true" : "false";
        return FormatVal(std::get<MaterialValue>(v));
    }

    bool ParseValString(std::string_view text, MaterialValueType type, MaterialValue& outVal) {
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
        outVal = {};
        outVal.Type = type;
        const size_t expected = ValueWidth(type);
        if (type == MaterialValueType::MaterialAttributes) {
            return text == "[]" || text == "default";
        }
        if (type == MaterialValueType::Float) {
            if (!text.empty() && text.front() == '[') {
                text.remove_prefix(1);
                if (!text.empty() && text.back() == ']') text.remove_suffix(1);
            }
            float f = 0.0f;
            auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), f);
            if (ec != std::errc{} || !std::isfinite(f)) return false;
            outVal.Components.push_back(f);
            return true;
        }
        if (text.size() < 2 || text.front() != '[' || text.back() != ']') return false;
        text = text.substr(1, text.size() - 2);
        std::string copy(text);
        std::replace(copy.begin(), copy.end(), ',', ' ');
        std::istringstream iss(copy);
        iss.imbue(std::locale::classic());
        float f = 0.0f;
        while (iss >> f) {
            if (!std::isfinite(f)) return false;
            outVal.Components.push_back(f);
        }
        return outVal.Components.size() == expected;
    }

    MaterialValue MakeVal(MaterialValueType type, std::initializer_list<float> comps) {
        MaterialValue v{};
        v.Type = type;
        v.Components.assign(comps.begin(), comps.end());
        return v;
    }

    MaterialNodePropertyValue ParseNodeProp(const AssetProperty& p,
                                            const std::vector<MaterialNodePropertyDefinition>& defs) {
        for (const auto& def : defs) {
            if (def.Name != p.Key) continue;
            if (def.Kind == MaterialPropertyKind::String) return p.AsString();
            if (def.Kind == MaterialPropertyKind::Boolean) return p.AsBool(false);
            if (def.Kind == MaterialPropertyKind::Number) {
                MaterialValue v{};
                const auto vec = p.AsFloatArray();
                if (!vec.empty() && vec.size() <= 4u) {
                    v.Type = static_cast<MaterialValueType>(vec.size() - 1u);
                    v.Components = vec;
                } else {
                    v.Type = MaterialValueType::Float;
                    v.Components = { p.AsFloat(0.0f) };
                }
                return v;
            }
        }
        if (p.RawValue == "true" || p.RawValue == "false") return p.AsBool(false);
        return p.AsString();
    }

    std::string NormalizePath(std::string_view p) {
        std::string s(p);
        std::replace(s.begin(), s.end(), '\\', '/');
        while (s.size() >= 2 && s[0] == '.' && s[1] == '/') s.erase(0, 2);
        return s;
    }

    const std::string* GetStringProp(const std::vector<MaterialNodeProperty>& props, std::string_view key) {
        for (const auto& prop : props) {
            if (prop.Name == key) {
                return std::get_if<std::string>(&prop.Value);
            }
        }
        return nullptr;
    }

    void SetStringProp(std::vector<MaterialNodeProperty>& props, std::string_view key, const std::string& val) {
        for (auto& prop : props) {
            if (prop.Name == key) {
                prop.Value = val;
                return;
            }
        }
        props.push_back({ std::string(key), val, {} });
    }

    bool DetectNodeCycle(const std::vector<MaterialGraphNode>& nodes,
                         const std::vector<MaterialGraphConnection>& connections,
                         std::string_view contextLabel,
                         MaterialGraphDiagnostic* outError) {
        std::unordered_map<uint64_t, std::vector<uint64_t>> adj;
        for (const auto& n : nodes) adj[n.ID];
        for (const auto& c : connections) {
            adj[c.From.NodeID].push_back(c.To.NodeID);
        }
        enum class Mark : uint8_t { Unvisited = 0, Visiting = 1, Done = 2 };
        std::unordered_map<uint64_t, Mark> state;
        std::function<bool(uint64_t)> dfs = [&](uint64_t u) -> bool {
            state[u] = Mark::Visiting;
            if (auto it = adj.find(u); it != adj.end()) {
                for (uint64_t v : it->second) {
                    const Mark m = state[v];
                    if (m == Mark::Visiting) {
                        return SetLayerDiag(outError, "MG_LAYER_CYCLE",
                                            "Cycle detected inside " + std::string(contextLabel) +
                                                " graph near node #" + std::to_string(v), v);
                    }
                    if (m == Mark::Unvisited && !dfs(v)) {
                        return false;
                    }
                }
            }
            state[u] = Mark::Done;
            return true;
        };
        for (const auto& n : nodes) {
            if (state[n.ID] == Mark::Unvisited && !dfs(n.ID)) {
                return false;
            }
        }
        return true;
    }

    void SerializeGraphAndParams(AssetBlock& root,
                                 const std::vector<MaterialGraphParameter>& parameters,
                                 const std::vector<MaterialGraphNode>& nodes,
                                 const std::vector<MaterialGraphConnection>& connections) {
        auto addChild = [](AssetBlock& parent, std::string type) {
            auto b = std::make_shared<AssetBlock>();
            b->Type = std::move(type);
            parent.Children.push_back(b);
            return b;
        };

        auto params = addChild(root, "Parameters");
        for (const auto& p : parameters) {
            auto b = addChild(*params, "Parameter");
            b->SetString("name", p.Name);
            b->SetString("type", TypeToString(p.Default.Type));
            b->Properties.push_back({ "default", FormatVal(p.Default) });
        }

        auto graph = addChild(root, "Graph");
        for (const auto& node : nodes) {
            auto b = addChild(*graph, "Node");
            b->Properties.push_back({ "id", std::to_string(node.ID) });
            b->SetString("type", node.Type);
            b->Properties.push_back({ "editorPos", FormatVal(MakeVal(MaterialValueType::Float2, { node.EditorPosition[0], node.EditorPosition[1] })) });
            for (const auto& attr : node.Attributes) b->Properties.push_back({ attr.Name, FormatPropVal(attr.Value) });
            if (!node.Properties.empty()) {
                auto pb = addChild(*b, "properties");
                for (const auto& prop : node.Properties) pb->Properties.push_back({ prop.Name, FormatPropVal(prop.Value) });
            }
            if (!node.Inputs.empty()) {
                auto ib = addChild(*b, "inputs");
                for (const auto& pin : node.Inputs) {
                    auto pb = addChild(*ib, "Pin");
                    pb->SetString("name", pin.Name);
                    pb->SetString("type", TypeToString(pin.Type));
                    if (pin.Default) pb->Properties.push_back({ "default", FormatVal(*pin.Default) });
                }
            }
            if (!node.Outputs.empty()) {
                auto ob = addChild(*b, "outputs");
                for (const auto& pin : node.Outputs) {
                    auto pb = addChild(*ob, "Pin");
                    pb->SetString("name", pin.Name);
                    pb->SetString("type", TypeToString(pin.Type));
                }
            }
        }
        auto conns = addChild(*graph, "Connections");
        for (const auto& c : connections) {
            auto b = addChild(*conns, "Connection");
            b->SetString("from", std::to_string(c.From.NodeID) + "." + c.From.Pin);
            b->SetString("to", std::to_string(c.To.NodeID) + "." + c.To.Pin);
        }
    }

    bool ParseGraphAndParams(const AssetBlock& root,
                             std::vector<MaterialGraphParameter>& outParams,
                             std::vector<MaterialGraphNode>& outNodes,
                             std::vector<MaterialGraphConnection>& outConnections,
                             MaterialGraphDiagnostic* outError) {
        const auto& registry = MaterialNodeRegistry::Builtins();
        for (const auto& child : root.Children) {
            if (!child) continue;
            if (child->Type == "Parameters") {
                for (const auto& b : child->Children) {
                    if (!b || b->Type != "Parameter") continue;
                    MaterialValueType pt = MaterialValueType::Float;
                    if (!ParseTypeString(b->GetString("type", "Float"), pt)) {
                        return SetLayerDiag(outError, "MG_LAYER_PARSE", "Invalid parameter type in MaterialLayer asset");
                    }
                    MaterialValue pv{};
                    if (const auto* dp = b->GetProperty("default")) {
                        if (!ParseValString(dp->RawValue, pt, pv)) {
                            return SetLayerDiag(outError, "MG_LAYER_PARSE", "Invalid parameter default in MaterialLayer asset");
                        }
                    } else {
                        pv.Type = pt;
                        pv.Components.assign(ValueWidth(pt), 0.0f);
                    }
                    outParams.push_back({ b->GetString("name", ""), std::move(pv), b->Source });
                }
            } else if (child->Type == "Graph") {
                for (const auto& gb : child->Children) {
                    if (!gb) continue;
                    if (gb->Type == "Node") {
                        MaterialGraphNode node{};
                        node.ID = gb->GetUInt("id", 0ull);
                        node.Type = gb->GetString("type", "");
                        const auto* def = registry.Find(node.Type);
                        if (!def) {
                            return SetLayerDiag(outError, "MG_NODE", "Unregistered node type '" + node.Type + "'", node.ID);
                        }
                        if (const auto* ep = gb->GetProperty("editorPos")) {
                            MaterialValue ev{};
                            if (ParseValString(ep->RawValue, MaterialValueType::Float2, ev) && ev.Components.size() == 2u) {
                                node.EditorPosition = { ev.Components[0], ev.Components[1] };
                            }
                        }
                        for (const auto& prop : gb->Properties) {
                            if (prop.Key != "id" && prop.Key != "type" && prop.Key != "editorPos") {
                                node.Attributes.push_back({ prop.Key, ParseNodeProp(prop, def->Attributes), prop.Source });
                            }
                        }
                        for (const auto& nb : gb->Children) {
                            if (!nb) continue;
                            if (nb->Type == "properties") {
                                for (const auto& prop : nb->Properties) {
                                    node.Properties.push_back({ prop.Key, ParseNodeProp(prop, def->Properties), prop.Source });
                                }
                            } else if (nb->Type == "inputs" || nb->Type == "outputs") {
                                const bool isOut = (nb->Type == "outputs");
                                for (const auto& pb : nb->Children) {
                                    if (!pb || pb->Type != "Pin") continue;
                                    MaterialGraphPin pin{};
                                    pin.Name = pb->GetString("name", "");
                                    if (!ParseTypeString(pb->GetString("type", "Float"), pin.Type)) {
                                        return SetLayerDiag(outError, "MG_PIN", "Invalid pin type on MaterialLayer node", node.ID);
                                    }
                                    if (!isOut) {
                                        if (const auto* dp = pb->GetProperty("default")) {
                                            MaterialValue dv{};
                                            if (ParseValString(dp->RawValue, pin.Type, dv)) pin.Default = std::move(dv);
                                        }
                                    }
                                    if (isOut) node.Outputs.push_back(std::move(pin));
                                    else node.Inputs.push_back(std::move(pin));
                                }
                            }
                        }
                        outNodes.push_back(std::move(node));
                    } else if (gb->Type == "Connections") {
                        for (const auto& cb : gb->Children) {
                            if (!cb || cb->Type != "Connection") continue;
                            auto splitEp = [](const std::string& raw, MaterialGraphEndpoint& ep) -> bool {
                                const auto dot = raw.find('.');
                                if (dot == std::string::npos || dot == 0 || dot + 1 >= raw.size()) return false;
                                uint64_t nid = 0;
                                auto [end, ec] = std::from_chars(raw.data(), raw.data() + dot, nid);
                                if (ec != std::errc{} || end != raw.data() + dot || nid == 0) return false;
                                ep.NodeID = nid;
                                ep.Pin = raw.substr(dot + 1);
                                return true;
                            };
                            MaterialGraphConnection conn{};
                            if (!splitEp(cb->GetString("from", ""), conn.From) ||
                                !splitEp(cb->GetString("to", ""), conn.To)) {
                                return SetLayerDiag(outError, "MG_ENDPOINT", "Malformed connection endpoint in MaterialLayer asset");
                            }
                            outConnections.push_back(std::move(conn));
                        }
                    }
                }
            }
        }
        return true;
    }

    MaterialGraphNode MakeParamRefNode(uint64_t id, const std::string& paramName, MaterialValueType type) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "ParameterRef";
        n.Attributes.push_back({ "parameter", paramName, {} });
        n.Outputs.push_back({ "value", type, {} });
        return n;
    }

    MaterialGraphNode MakeCoreAttributesNode(uint64_t id) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "MakeMaterialAttributes";
        if (const auto* def = MaterialNodeRegistry::Builtins().Find("MakeMaterialAttributes");
            def && !def->Signatures.empty()) {
            for (const auto& p : def->Signatures.front().Inputs) {
                n.Inputs.push_back({ p.Name, p.Type.value_or(MaterialValueType::Float), p.Default, {} });
            }
        }
        n.Outputs.push_back({ "attributes", MaterialValueType::MaterialAttributes, {} });
        return n;
    }

    MaterialGraphNode MakeBreakCoreAttributesNode(uint64_t id) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "BreakMaterialAttributes";
        n.Inputs.push_back({ "attributes", MaterialValueType::MaterialAttributes, MaterialValue{ MaterialValueType::MaterialAttributes, {} }, {} });
        if (const auto* def = MaterialNodeRegistry::Builtins().Find("BreakMaterialAttributes");
            def && !def->Signatures.empty()) {
            for (const auto& p : def->Signatures.front().Outputs) {
                n.Outputs.push_back({ p.Name, p.Type.value_or(MaterialValueType::Float), {} });
            }
        }
        return n;
    }

    MaterialGraphNode MakeAttrFuncInputNode(uint64_t id, const std::string& name) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "FunctionInput";
        n.Properties.push_back({ "name", name, {} });
        n.Properties.push_back({ "defaultValue", MakeVal(MaterialValueType::Float, { 0.0f }), {} });
        n.Outputs.push_back({ "value", MaterialValueType::MaterialAttributes, {} });
        return n;
    }

    MaterialGraphNode MakeAttrFuncOutputNode(uint64_t id, const std::string& name) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "FunctionOutput";
        n.Properties.push_back({ "name", name, {} });
        n.Inputs.push_back({ "value", MaterialValueType::MaterialAttributes, MaterialValue{ MaterialValueType::MaterialAttributes, {} }, {} });
        return n;
    }

    MaterialLayerDocument BuildStandardPBRBuiltinLayer(uint64_t identity,
                                                      std::string name,
                                                      MaterialValue baseColor,
                                                      float roughness,
                                                      float metallic,
                                                      float ao,
                                                      float height) {
        using T = MaterialValueType;
        MaterialLayerDocument doc{};
        doc.Identity = identity;
        doc.Version = 1;
        doc.Name = std::move(name);
        doc.Category = "Surface";
        const MaterialValue defNormal = MakeVal(T::Float3, { 0.0f, 0.0f, 1.0f });
        doc.Parameters = {
            { "BaseColor", baseColor, {} },
            { "Metallic", MakeVal(T::Float, { metallic }), {} },
            { "Roughness", MakeVal(T::Float, { roughness }), {} },
            { "Normal", defNormal, {} },
            { "AO", MakeVal(T::Float, { ao }), {} },
            { "Height", MakeVal(T::Float, { height }), {} }
        };
        doc.Nodes = {
            MakeParamRefNode(1, "BaseColor", T::Float3),
            MakeParamRefNode(2, "Metallic", T::Float),
            MakeParamRefNode(3, "Roughness", T::Float),
            MakeParamRefNode(4, "Normal", T::Float3),
            MakeParamRefNode(5, "AO", T::Float),
            MakeParamRefNode(6, "Height", T::Float),
            MakeCoreAttributesNode(7),
            MakeAttrFuncOutputNode(8, "attributes")
        };
        doc.Connections = {
            { { 1, "value" }, { 7, "BaseColor" } },
            { { 2, "value" }, { 7, "Metallic" } },
            { { 3, "value" }, { 7, "Roughness" } },
            { { 4, "value" }, { 7, "Normal" } },
            { { 5, "value" }, { 7, "AO" } },
            { { 6, "value" }, { 7, "Displacement" } },
            { { 7, "attributes" }, { 8, "value" } }
        };
        return doc;
    }

    MaterialLayerBlendDocument BuildWeightBlendBuiltin() {
        using T = MaterialValueType;
        MaterialLayerBlendDocument doc{};
        doc.Identity = 360410ull;
        doc.Version = 1;
        doc.Name = "MLB_WeightBlend";
        doc.Category = "Blend";
        doc.BlendMode = "Linear";
        doc.BlendNormalsRNM = true;
        doc.Parameters = {
            { "BlendAlpha", MakeVal(T::Float, { 0.5f }), {} }
        };

        MaterialGraphNode blendNode{};
        blendNode.ID = 4;
        blendNode.Type = "BlendMaterialAttributes";
        blendNode.Properties = {
            { "blendMode", std::string("Linear"), {} },
            { "blendNormalsRNM", true, {} }
        };
        blendNode.Inputs = {
            { "a", T::MaterialAttributes, MakeVal(T::MaterialAttributes, {}), {} },
            { "b", T::MaterialAttributes, MakeVal(T::MaterialAttributes, {}), {} },
            { "alpha", T::Float, MakeVal(T::Float, { 0.5f }), {} }
        };
        blendNode.Outputs = { { "result", T::MaterialAttributes, {} } };

        doc.Nodes = {
            MakeAttrFuncInputNode(1, "bottom"),
            MakeAttrFuncInputNode(2, "top"),
            MakeParamRefNode(3, "BlendAlpha", T::Float),
            std::move(blendNode),
            MakeAttrFuncOutputNode(5, "result")
        };
        doc.Connections = {
            { { 1, "value" }, { 4, "a" } },
            { { 2, "value" }, { 4, "b" } },
            { { 3, "value" }, { 4, "alpha" } },
            { { 4, "result" }, { 5, "value" } }
        };
        return doc;
    }

    MaterialLayerBlendDocument BuildHeightLerpRNMBuiltin() {
        using T = MaterialValueType;
        MaterialLayerBlendDocument doc{};
        doc.Identity = 360411ull;
        doc.Version = 1;
        doc.Name = "MLB_HeightLerpRNM";
        doc.Category = "Blend";
        doc.BlendMode = "HeightLerp";
        doc.BlendNormalsRNM = true;
        doc.Parameters = {
            { "BlendAlpha", MakeVal(T::Float, { 0.5f }), {} },
            { "HeightContrast", MakeVal(T::Float, { 0.2f }), {} }
        };

        MaterialGraphNode blendNode{};
        blendNode.ID = 6;
        blendNode.Type = "BlendMaterialAttributes";
        blendNode.Properties = {
            { "blendMode", std::string("HeightLerp"), {} },
            { "blendNormalsRNM", true, {} }
        };
        blendNode.Inputs = {
            { "a", T::MaterialAttributes, MakeVal(T::MaterialAttributes, {}), {} },
            { "b", T::MaterialAttributes, MakeVal(T::MaterialAttributes, {}), {} },
            { "alpha", T::Float, MakeVal(T::Float, { 0.5f }), {} },
            { "height", T::Float, MakeVal(T::Float, { 0.5f }), {} },
            { "contrast", T::Float, MakeVal(T::Float, { 0.2f }), {} }
        };
        blendNode.Outputs = { { "result", T::MaterialAttributes, {} } };

        doc.Nodes = {
            MakeAttrFuncInputNode(1, "bottom"),
            MakeAttrFuncInputNode(2, "top"),
            MakeBreakCoreAttributesNode(3),
            MakeParamRefNode(4, "BlendAlpha", T::Float),
            MakeParamRefNode(5, "HeightContrast", T::Float),
            std::move(blendNode),
            MakeAttrFuncOutputNode(7, "result")
        };
        doc.Connections = {
            { { 1, "value" }, { 6, "a" } },
            { { 2, "value" }, { 6, "b" } },
            { { 2, "value" }, { 3, "attributes" } },
            { { 3, "Displacement" }, { 6, "height" } },
            { { 4, "value" }, { 6, "alpha" } },
            { { 5, "value" }, { 6, "contrast" } },
            { { 6, "result" }, { 7, "value" } }
        };
        return doc;
    }

    const std::unordered_map<std::string, MaterialLayerDocument>& BuiltinLayerMap() {
        static const std::unordered_map<std::string, MaterialLayerDocument> map = [] {
            using T = MaterialValueType;
            std::unordered_map<std::string, MaterialLayerDocument> m;
            m.emplace("builtin://layers/ML_SimplePBR",
                      BuildStandardPBRBuiltinLayer(360401ull, "ML_SimplePBR",
                                                   MakeVal(T::Float3, { 0.8f, 0.8f, 0.8f }), 0.5f, 0.0f, 1.0f, 0.5f));
            m.emplace("builtin://layers/ML_Soil",
                      BuildStandardPBRBuiltinLayer(360402ull, "ML_Soil",
                                                   MakeVal(T::Float3, { 0.28f, 0.20f, 0.13f }), 0.85f, 0.0f, 0.90f, 0.35f));
            m.emplace("builtin://layers/ML_Grass",
                      BuildStandardPBRBuiltinLayer(360403ull, "ML_Grass",
                                                   MakeVal(T::Float3, { 0.18f, 0.34f, 0.11f }), 0.65f, 0.0f, 0.95f, 0.72f));
            m.emplace("builtin://layers/ML_Wetness",
                      BuildStandardPBRBuiltinLayer(360404ull, "ML_Wetness",
                                                   MakeVal(T::Float3, { 0.09f, 0.08f, 0.07f }), 0.08f, 0.0f, 0.85f, 0.25f));
            return m;
        }();
        return map;
    }

    const std::unordered_map<std::string, MaterialLayerBlendDocument>& BuiltinBlendMap() {
        static const std::unordered_map<std::string, MaterialLayerBlendDocument> map = [] {
            std::unordered_map<std::string, MaterialLayerBlendDocument> m;
            m.emplace("builtin://blends/MLB_WeightBlend", BuildWeightBlendBuiltin());
            m.emplace("builtin://blends/MLB_HeightLerpRNM", BuildHeightLerpRNMBuiltin());
            return m;
        }();
        return map;
    }

    bool IsTextureNodeType(std::string_view type) {
        return type == "SampleTexture2D" || type == "TextureParameter2D" ||
               type == "SampleTexture2DLOD" || type == "TriplanarSample" ||
               type == "ParallaxOcclusionMapping";
    }

    std::string ScopeName(bool scope, bool isBlend, uint64_t layerID, std::string_view raw) {
        if (!scope) return std::string(raw);
        return isBlend ? MakeScopedBlendParam(layerID, raw) : MakeScopedLayerParam(layerID, raw);
    }

    void RewriteNodeParameterScope(MaterialGraphNode& node, bool scope, bool isBlend, uint64_t layerID) {
        if (!scope) return;
        if (node.Type == "ParameterRef") {
            if (const auto* s = GetStringProp(node.Attributes, "parameter"); s && !s->empty()) {
                SetStringProp(node.Attributes, "parameter", ScopeName(true, isBlend, layerID, *s));
            }
        } else if (IsTextureNodeType(node.Type)) {
            if (const auto* s = GetStringProp(node.Properties, "parameterName"); s && !s->empty()) {
                SetStringProp(node.Properties, "parameterName", ScopeName(true, isBlend, layerID, *s));
            }
        } else if (node.Type == "StaticSwitch") {
            if (const auto* s = GetStringProp(node.Properties, "name"); s && !s->empty()) {
                SetStringProp(node.Properties, "name", ScopeName(true, isBlend, layerID, *s));
            }
        }
    }

} // namespace

    std::string MakeScopedLayerParam(uint64_t layerID, std::string_view paramName) {
        return "Layer_" + std::to_string(layerID) + "__" + std::string(paramName);
    }

    std::string MakeScopedBlendParam(uint64_t layerID, std::string_view paramName) {
        return "Blend_" + std::to_string(layerID) + "__" + std::string(paramName);
    }

    bool ParseScopedLayerParam(std::string_view scopedName,
                               bool& outIsBlend,
                               uint64_t& outLayerID,
                               std::string_view& outLocalParam) {
        bool isBlend = false;
        std::string_view rest;
        if (scopedName.starts_with("Layer_")) {
            isBlend = false;
            rest = scopedName.substr(6);
        } else if (scopedName.starts_with("Blend_")) {
            isBlend = true;
            rest = scopedName.substr(6);
        } else {
            return false;
        }
        const size_t sep = rest.find("__");
        if (sep == std::string_view::npos || sep == 0 || sep + 2u >= rest.size()) {
            return false;
        }
        uint64_t parsedID = 0;
        const std::string_view idSlice = rest.substr(0, sep);
        auto [end, ec] = std::from_chars(idSlice.data(), idSlice.data() + idSlice.size(), parsedID);
        if (ec != std::errc{} || end != idSlice.data() + idSlice.size() || parsedID == 0) {
            return false;
        }
        outIsBlend = isBlend;
        outLayerID = parsedID;
        outLocalParam = rest.substr(sep + 2u);
        return true;
    }

    MaterialLayerDocument MaterialLayerCodec::Create(std::string name, std::string category) {
        MaterialLayerDocument doc = BuildStandardPBRBuiltinLayer(
            static_cast<uint64_t>(UUID()),
            name.empty() ? std::string("NewMaterialLayer") : std::move(name),
            MakeVal(MaterialValueType::Float3, { 0.8f, 0.8f, 0.8f }),
            0.5f, 0.0f, 1.0f, 0.5f);
        doc.Category = category.empty() ? std::string("Surface") : std::move(category);
        return doc;
    }

    std::string MaterialLayerCodec::Serialize(const MaterialLayerDocument& doc) {
        AssetDocument asset{ AssetKind::MaterialLayer, std::make_shared<AssetBlock>() };
        auto& root = *asset.Root;
        root.Type = "MaterialLayer";
        root.SetString("name", doc.Name.empty() ? "NewMaterialLayer" : doc.Name);
        root.SetString("category", doc.Category.empty() ? "Surface" : doc.Category);
        root.Properties.push_back({ "version", std::to_string(std::max(1u, doc.Version)) });
        SerializeGraphAndParams(root, doc.Parameters, doc.Nodes, doc.Connections);

        std::string prefix;
        if (doc.Identity != 0) {
            prefix = "# KiteFileIdentity: 1 " + std::to_string(doc.Identity) + "\n\n";
        }
        return prefix + AssetDSL::SerializeDocument(asset);
    }

    bool MaterialLayerCodec::Parse(std::string_view source,
                                   MaterialLayerDocument& outDoc,
                                   MaterialGraphDiagnostic* outError) {
        if (outError) *outError = {};
        uint64_t identity = 0;
        FileSystem::ParseFileIdentity(source, identity);

        AssetDocument doc;
        std::string parseErr;
        if (!AssetDSL::ParseSource(source, doc, &parseErr) || !doc.Root) {
            return SetLayerDiag(outError, "MG_LAYER_PARSE",
                                parseErr.empty() ? "Failed parsing MaterialLayer DSL" : parseErr);
        }
        if (doc.Kind != AssetKind::MaterialLayer && doc.Root->Type != "MaterialLayer") {
            return SetLayerDiag(outError, "MG_LAYER_PARSE",
                                "Expected AssetKind::MaterialLayer, found '" + doc.Root->Type + "'");
        }

        MaterialLayerDocument parsed{};
        parsed.Identity = identity;
        parsed.Version = std::max(1u, doc.Root->GetUInt("version", 1u));
        parsed.Name = doc.Root->GetString("name", "NewMaterialLayer");
        parsed.Category = doc.Root->GetString("category", "Surface");
        if (!ParseGraphAndParams(*doc.Root, parsed.Parameters, parsed.Nodes, parsed.Connections, outError)) {
            return false;
        }
        if (!DetectNodeCycle(parsed.Nodes, parsed.Connections, "MaterialLayer", outError)) {
            return false;
        }

        const bool hasAttrOutput = std::any_of(parsed.Nodes.begin(), parsed.Nodes.end(), [](const MaterialGraphNode& n) {
            if (n.Type != "FunctionOutput") return false;
            const auto* name = GetStringProp(n.Properties, "name");
            const bool isAttr = !n.Inputs.empty() && n.Inputs.front().Type == MaterialValueType::MaterialAttributes;
            return isAttr && (!name || *name == "attributes");
        });
        if (!hasAttrOutput) {
            return SetLayerDiag(outError, "MG_LAYER_OUTPUT",
                                "MaterialLayer '" + parsed.Name + "' requires a MaterialAttributes FunctionOutput");
        }

        outDoc = std::move(parsed);
        return true;
    }

    bool MaterialLayerCodec::Load(const std::filesystem::path& filepath,
                                  MaterialLayerDocument& outDoc,
                                  MaterialGraphDiagnostic* outError) {
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(filepath);
        const std::filesystem::path& effective = resolved.empty() ? filepath : resolved;
        const std::string text = FileSystem::ReadTextFile(effective);
        if (text.empty()) {
            return SetLayerDiag(outError, "MG_LAYER_MISSING",
                                "MaterialLayer file missing or empty: " + PathToUtf8(filepath));
        }
        if (!Parse(text, outDoc, outError)) return false;
        if (outDoc.Identity == 0) {
            uint64_t id = 0;
            if (FileSystem::ReadFileIdentity(effective, id)) outDoc.Identity = id;
        }
        return true;
    }

    bool MaterialLayerCodec::Save(const std::filesystem::path& filepath,
                                  const MaterialLayerDocument& doc,
                                  std::string* outError) {
        const std::string serialized = Serialize(doc);
        if (doc.Identity != 0) {
            return FileSystem::WriteIdentifiedTextFile(filepath, serialized, outError, doc.Identity);
        }
        return FileSystem::WriteTextFileAtomically(filepath, serialized, outError);
    }

    MaterialLayerBlendDocument MaterialLayerBlendCodec::Create(std::string name,
                                                               std::string blendMode,
                                                               bool blendNormalsRNM) {
        MaterialLayerBlendDocument doc = (blendMode == "HeightLerp")
            ? BuildHeightLerpRNMBuiltin()
            : BuildWeightBlendBuiltin();
        doc.Identity = static_cast<uint64_t>(UUID());
        if (!name.empty()) doc.Name = std::move(name);
        doc.BlendNormalsRNM = blendNormalsRNM;
        for (auto& n : doc.Nodes) {
            if (n.Type == "BlendMaterialAttributes") {
                for (auto& prop : n.Properties) {
                    if (prop.Name == "blendNormalsRNM") prop.Value = blendNormalsRNM;
                }
            }
        }
        return doc;
    }

    std::string MaterialLayerBlendCodec::Serialize(const MaterialLayerBlendDocument& doc) {
        AssetDocument asset{ AssetKind::MaterialLayerBlend, std::make_shared<AssetBlock>() };
        auto& root = *asset.Root;
        root.Type = "MaterialLayerBlend";
        root.SetString("name", doc.Name.empty() ? "NewMaterialLayerBlend" : doc.Name);
        root.SetString("category", doc.Category.empty() ? "Blend" : doc.Category);
        root.Properties.push_back({ "version", std::to_string(std::max(1u, doc.Version)) });
        root.SetString("blendMode", doc.BlendMode.empty() ? "Linear" : doc.BlendMode);
        root.Properties.push_back({ "blendNormalsRNM", doc.BlendNormalsRNM ? "true" : "false" });
        SerializeGraphAndParams(root, doc.Parameters, doc.Nodes, doc.Connections);

        std::string prefix;
        if (doc.Identity != 0) {
            prefix = "# KiteFileIdentity: 1 " + std::to_string(doc.Identity) + "\n\n";
        }
        return prefix + AssetDSL::SerializeDocument(asset);
    }

    bool MaterialLayerBlendCodec::Parse(std::string_view source,
                                        MaterialLayerBlendDocument& outDoc,
                                        MaterialGraphDiagnostic* outError) {
        if (outError) *outError = {};
        uint64_t identity = 0;
        FileSystem::ParseFileIdentity(source, identity);

        AssetDocument doc;
        std::string parseErr;
        if (!AssetDSL::ParseSource(source, doc, &parseErr) || !doc.Root) {
            return SetLayerDiag(outError, "MG_LAYER_BLEND_PARSE",
                                parseErr.empty() ? "Failed parsing MaterialLayerBlend DSL" : parseErr);
        }
        if (doc.Kind != AssetKind::MaterialLayerBlend && doc.Root->Type != "MaterialLayerBlend") {
            return SetLayerDiag(outError, "MG_LAYER_BLEND_PARSE",
                                "Expected AssetKind::MaterialLayerBlend, found '" + doc.Root->Type + "'");
        }

        MaterialLayerBlendDocument parsed{};
        parsed.Identity = identity;
        parsed.Version = std::max(1u, doc.Root->GetUInt("version", 1u));
        parsed.Name = doc.Root->GetString("name", "NewMaterialLayerBlend");
        parsed.Category = doc.Root->GetString("category", "Blend");
        parsed.BlendMode = doc.Root->GetString("blendMode", "Linear");
        parsed.BlendNormalsRNM = doc.Root->GetBool("blendNormalsRNM", true);
        if (!ParseGraphAndParams(*doc.Root, parsed.Parameters, parsed.Nodes, parsed.Connections, outError)) {
            return false;
        }
        if (!DetectNodeCycle(parsed.Nodes, parsed.Connections, "MaterialLayerBlend", outError)) {
            return false;
        }

        bool hasBottom = false;
        bool hasTop = false;
        bool hasResult = false;
        for (const auto& n : parsed.Nodes) {
            if (n.Type == "FunctionInput") {
                const auto* name = GetStringProp(n.Properties, "name");
                const bool isAttr = !n.Outputs.empty() && n.Outputs.front().Type == MaterialValueType::MaterialAttributes;
                if (isAttr && name && *name == "bottom") hasBottom = true;
                if (isAttr && name && *name == "top") hasTop = true;
            } else if (n.Type == "FunctionOutput") {
                const auto* name = GetStringProp(n.Properties, "name");
                const bool isAttr = !n.Inputs.empty() && n.Inputs.front().Type == MaterialValueType::MaterialAttributes;
                if (isAttr && (!name || *name == "result")) hasResult = true;
            }
        }
        if (!hasBottom || !hasTop || !hasResult) {
            return SetLayerDiag(outError, "MG_LAYER_BLEND_IO",
                                "MaterialLayerBlend '" + parsed.Name +
                                    "' requires MaterialAttributes FunctionInputs ('bottom', 'top') and FunctionOutput ('result')");
        }

        outDoc = std::move(parsed);
        return true;
    }

    bool MaterialLayerBlendCodec::Load(const std::filesystem::path& filepath,
                                       MaterialLayerBlendDocument& outDoc,
                                       MaterialGraphDiagnostic* outError) {
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(filepath);
        const std::filesystem::path& effective = resolved.empty() ? filepath : resolved;
        const std::string text = FileSystem::ReadTextFile(effective);
        if (text.empty()) {
            return SetLayerDiag(outError, "MG_LAYER_BLEND_MISSING",
                                "MaterialLayerBlend file missing or empty: " + PathToUtf8(filepath));
        }
        if (!Parse(text, outDoc, outError)) return false;
        if (outDoc.Identity == 0) {
            uint64_t id = 0;
            if (FileSystem::ReadFileIdentity(effective, id)) outDoc.Identity = id;
        }
        return true;
    }

    bool MaterialLayerBlendCodec::Save(const std::filesystem::path& filepath,
                                       const MaterialLayerBlendDocument& doc,
                                       std::string* outError) {
        const std::string serialized = Serialize(doc);
        if (doc.Identity != 0) {
            return FileSystem::WriteIdentifiedTextFile(filepath, serialized, outError, doc.Identity);
        }
        return FileSystem::WriteTextFileAtomically(filepath, serialized, outError);
    }

    bool MaterialLayerRegistry::IsBuiltinLayerPath(std::string_view path) {
        return path.rfind(kBuiltinLayerPrefix, 0) == 0;
    }

    bool MaterialLayerRegistry::IsBuiltinBlendPath(std::string_view path) {
        return path.rfind(kBuiltinBlendPrefix, 0) == 0;
    }

    const MaterialLayerDocument* MaterialLayerRegistry::FindBuiltinLayer(std::string_view path) {
        const std::string norm = NormalizePath(path);
        const auto& m = BuiltinLayerMap();
        auto it = m.find(norm);
        return (it != m.end()) ? &it->second : nullptr;
    }

    const MaterialLayerBlendDocument* MaterialLayerRegistry::FindBuiltinBlend(std::string_view path) {
        const std::string norm = NormalizePath(path);
        const auto& m = BuiltinBlendMap();
        auto it = m.find(norm);
        return (it != m.end()) ? &it->second : nullptr;
    }

    std::vector<std::string> MaterialLayerRegistry::ListBuiltinLayerPaths() {
        std::vector<std::string> out;
        for (const auto& [k, _] : BuiltinLayerMap()) out.push_back(k);
        std::sort(out.begin(), out.end());
        return out;
    }

    std::vector<std::string> MaterialLayerRegistry::ListBuiltinBlendPaths() {
        std::vector<std::string> out;
        for (const auto& [k, _] : BuiltinBlendMap()) out.push_back(k);
        std::sort(out.begin(), out.end());
        return out;
    }

    bool MaterialLayerRegistry::DefaultLayerLookup(std::string_view layerPath,
                                                     MaterialLayerDocument& outDoc,
                                                     MaterialGraphDiagnostic* outError) {
        const std::string norm = NormalizePath(layerPath);
        if (const auto* builtin = FindBuiltinLayer(norm)) {
            outDoc = *builtin;
            return true;
        }
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(norm));
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            return SetLayerDiag(outError, "MG_LAYER_MISSING", "MaterialLayer not found: " + norm);
        }
        return MaterialLayerCodec::Load(resolved, outDoc, outError);
    }

    bool MaterialLayerRegistry::DefaultBlendLookup(std::string_view blendPath,
                                                     MaterialLayerBlendDocument& outDoc,
                                                     MaterialGraphDiagnostic* outError) {
        const std::string norm = NormalizePath(blendPath);
        if (const auto* builtin = FindBuiltinBlend(norm)) {
            outDoc = *builtin;
            return true;
        }
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(norm));
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            return SetLayerDiag(outError, "MG_LAYER_BLEND_MISSING", "MaterialLayerBlend not found: " + norm);
        }
        return MaterialLayerBlendCodec::Load(resolved, outDoc, outError);
    }

    bool MaterialLayerStackCompiler::LowerStack(
        const std::vector<MaterialLayerStackEntry>& stack,
        const MaterialLayerCompileOptions& options,
        MaterialLayerLowerResult& outResult,
        MaterialGraphDiagnostic* outError,
        const MaterialLayerLookupFn& layerLookup,
        const MaterialLayerBlendLookupFn& blendLookup,
        const MaterialFunctionLookupFn& functionLookup,
        const MaterialNodeRegistry& nodeRegistry) {
        if (outError) *outError = {};

        const MaterialLayerLookupFn& lLookup = layerLookup ? layerLookup : MaterialLayerLookupFn(MaterialLayerRegistry::DefaultLayerLookup);
        const MaterialLayerBlendLookupFn& bLookup = blendLookup ? blendLookup : MaterialLayerBlendLookupFn(MaterialLayerRegistry::DefaultBlendLookup);
        const MaterialFunctionLookupFn& fLookup = functionLookup ? functionLookup : MaterialFunctionLookupFn(MaterialFunctionRegistry::DefaultLookup);

        std::unordered_set<uint64_t> seenLayerIDs;
        std::vector<const MaterialLayerStackEntry*> activeEntries;
        for (const auto& entry : stack) {
            if (entry.LayerID == 0) {
                return SetLayerDiag(outError, "MG_LAYER_INVALID_ID", "Material layer entry has invalid zero LayerID");
            }
            if (!seenLayerIDs.insert(entry.LayerID).second) {
                return SetLayerDiag(outError, "MG_LAYER_DUPLICATE_ID",
                                    "Duplicate MaterialLayer LayerID #" + std::to_string(entry.LayerID));
            }
            if (entry.Enabled) {
                activeEntries.push_back(&entry);
            }
        }
        if (activeEntries.empty()) {
            return SetLayerDiag(outError, "MG_LAYER_EMPTY", "Material layer stack has no enabled layers");
        }
        if (activeEntries.size() > options.Budget.MaxLayers) {
            return SetLayerDiag(outError, "MG_LAYER_BUDGET_EXCEEDED",
                                "Enabled layer count (" + std::to_string(activeEntries.size()) +
                                    ") exceeds platform budget (" + std::to_string(options.Budget.MaxLayers) + ")");
        }

        struct LoadedStage {
            const MaterialLayerStackEntry* Entry = nullptr;
            MaterialLayerDocument Layer;
            bool HasBlend = false;
            MaterialLayerBlendDocument Blend;
        };

        std::vector<LoadedStage> stages;
        stages.reserve(activeEntries.size());
        std::set<std::string> dependencies;
        uint32_t totalTextures = 0u;
        uint32_t totalSwitches = 0u;

        for (size_t idx = 0; idx < activeEntries.size(); ++idx) {
            const auto& entry = *activeEntries[idx];
            if (entry.LayerAssetPath.empty()) {
                return SetLayerDiag(outError, "MG_LAYER_MISSING",
                                    "Layer #" + std::to_string(entry.LayerID) + " has empty LayerAssetPath");
            }

            LoadedStage st{};
            st.Entry = &entry;
            MaterialGraphDiagnostic loadDiag{};
            if (!lLookup(entry.LayerAssetPath, st.Layer, &loadDiag)) {
                return SetLayerDiag(outError,
                                    loadDiag.Code.empty() ? "MG_LAYER_MISSING" : loadDiag.Code,
                                    loadDiag.Message.empty() ? ("Missing MaterialLayer: " + entry.LayerAssetPath) : loadDiag.Message,
                                    0, "layerAsset");
            }
            dependencies.insert(NormalizePath(entry.LayerAssetPath));

            // Expand any MaterialFunctionCall nodes inside this layer upfront to reject cycles/missing funcs early
            {
                MaterialGraphDocument layerExpand{};
                layerExpand.Identity = st.Layer.Identity ? st.Layer.Identity : 1ull;
                layerExpand.Name = st.Layer.Name;
                layerExpand.Parameters = st.Layer.Parameters;
                layerExpand.Nodes = st.Layer.Nodes;
                layerExpand.Connections = st.Layer.Connections;
                MaterialGraphDocument expandedLayer{};
                std::vector<std::string> refs;
                if (!MaterialGraphFunctionInliner::ExpandDocument(layerExpand, expandedLayer, refs, fLookup, outError)) {
                    return false;
                }
                st.Layer.Parameters = std::move(expandedLayer.Parameters);
                st.Layer.Nodes = std::move(expandedLayer.Nodes);
                st.Layer.Connections = std::move(expandedLayer.Connections);
                for (const auto& r : refs) dependencies.insert(NormalizePath(r));
            }

            if (!DetectNodeCycle(st.Layer.Nodes, st.Layer.Connections, st.Layer.Name, outError)) {
                return false;
            }
            for (const auto& n : st.Layer.Nodes) {
                if (IsTextureNodeType(n.Type)) ++totalTextures;
                if (n.Type == "StaticSwitch") ++totalSwitches;
            }

            if (idx > 0u) {
                if (entry.BlendAssetPath.empty()) {
                    return SetLayerDiag(outError, "MG_LAYER_BLEND_MISSING",
                                        "Layer #" + std::to_string(entry.LayerID) + " requires a BlendAssetPath");
                }
                st.HasBlend = true;
                if (!bLookup(entry.BlendAssetPath, st.Blend, &loadDiag)) {
                    return SetLayerDiag(outError,
                                        loadDiag.Code.empty() ? "MG_LAYER_BLEND_MISSING" : loadDiag.Code,
                                        loadDiag.Message.empty() ? ("Missing MaterialLayerBlend: " + entry.BlendAssetPath) : loadDiag.Message,
                                        0, "blendAsset");
                }
                dependencies.insert(NormalizePath(entry.BlendAssetPath));

                MaterialGraphDocument blendExpand{};
                blendExpand.Identity = st.Blend.Identity ? st.Blend.Identity : 1ull;
                blendExpand.Name = st.Blend.Name;
                blendExpand.Parameters = st.Blend.Parameters;
                blendExpand.Nodes = st.Blend.Nodes;
                blendExpand.Connections = st.Blend.Connections;
                MaterialGraphDocument expandedBlend{};
                std::vector<std::string> refs;
                if (!MaterialGraphFunctionInliner::ExpandDocument(blendExpand, expandedBlend, refs, fLookup, outError)) {
                    return false;
                }
                st.Blend.Parameters = std::move(expandedBlend.Parameters);
                st.Blend.Nodes = std::move(expandedBlend.Nodes);
                st.Blend.Connections = std::move(expandedBlend.Connections);
                for (const auto& r : refs) dependencies.insert(NormalizePath(r));

                if (!DetectNodeCycle(st.Blend.Nodes, st.Blend.Connections, st.Blend.Name, outError)) {
                    return false;
                }
                for (const auto& n : st.Blend.Nodes) {
                    if (IsTextureNodeType(n.Type)) ++totalTextures;
                    if (n.Type == "StaticSwitch") ++totalSwitches;
                }
                if (!entry.MaskTexturePath.empty()) {
                    ++totalTextures;
                    dependencies.insert(NormalizePath(entry.MaskTexturePath));
                }
            }

            stages.push_back(std::move(st));
        }

        if (totalTextures > options.Budget.MaxTextureSlots) {
            return SetLayerDiag(outError, "MG_LAYER_BUDGET_EXCEEDED",
                                "Layer stack texture count (" + std::to_string(totalTextures) +
                                    ") exceeds platform budget (" + std::to_string(options.Budget.MaxTextureSlots) + ")");
        }
        if (totalSwitches > options.Budget.MaxStaticSwitches) {
            return SetLayerDiag(outError, "MG_LAYER_BUDGET_EXCEEDED",
                                "Layer stack static switch count (" + std::to_string(totalSwitches) +
                                    ") exceeds platform budget (" + std::to_string(options.Budget.MaxStaticSwitches) + ")");
        }

        const bool singleLayerFastPath = (stages.size() == 1u);
        const bool scopeSingle = options.ScopeSingleLayerParameters;
        const bool scopeParams = (!singleLayerFastPath) || scopeSingle;

        MaterialGraphDocument outDoc{};
        outDoc.Identity = options.OutputIdentity ? options.OutputIdentity : 1ull;
        outDoc.SchemaVersion = 1;
        outDoc.Name = options.OutputName.empty() ? std::string("LayeredMaterial") : options.OutputName;
        outDoc.ShadingModel = options.ShadingModel;
        outDoc.SurfaceType = options.SurfaceType;
        outDoc.CullMode = options.CullMode;
        outDoc.DepthWrite = options.DepthWrite;

        MaterialGraphNode masterOut{};
        masterOut.ID = 1ull;
        masterOut.Type = "PBRMasterOutput";
        masterOut.Inputs.push_back({
            "MaterialAttributes",
            MaterialValueType::MaterialAttributes,
            MakeVal(MaterialValueType::MaterialAttributes, {}),
            {}
        });
        outDoc.Nodes.push_back(masterOut);
        uint64_t nextNodeID = 2ull;

        std::map<std::string, MaterialValue> effScalars;
        std::map<std::string, std::string> effTextures;
        std::map<std::string, bool> effSwitches;
        std::unordered_set<std::string> registeredParams;
        std::ostringstream permStream;
        permStream << "layers=" << stages.size() << "|fast=" << (singleLayerFastPath ? '1' : '0');

        auto addParamUnique = [&](const std::string& name, const MaterialValue& defVal) {
            if (registeredParams.insert(name).second) {
                outDoc.Parameters.push_back({ name, defVal, {} });
            }
        };

        auto inlineLayerNodes = [&](const MaterialLayerDocument& layer, uint64_t layerID, MaterialGraphEndpoint& outAttrEp) -> bool {
            for (const auto& p : layer.Parameters) {
                addParamUnique(ScopeName(scopeParams, false, layerID, p.Name), p.Default);
            }
            std::unordered_map<uint64_t, uint64_t> idRemap;
            uint64_t attrOutNodeID = 0;
            for (const auto& n : layer.Nodes) {
                if (n.Type == "FunctionOutput") {
                    const auto* outName = GetStringProp(n.Properties, "name");
                    if (!outName || *outName == "attributes") {
                        attrOutNodeID = n.ID;
                    }
                    continue;
                }
                MaterialGraphNode cloned = n;
                cloned.ID = nextNodeID++;
                idRemap[n.ID] = cloned.ID;
                RewriteNodeParameterScope(cloned, scopeParams, false, layerID);
                outDoc.Nodes.push_back(std::move(cloned));
            }
            if (attrOutNodeID == 0) {
                return SetLayerDiag(outError, "MG_LAYER_OUTPUT",
                                    "MaterialLayer '" + layer.Name + "' missing FunctionOutput 'attributes'");
            }
            bool foundAttrConn = false;
            for (const auto& c : layer.Connections) {
                if (c.To.NodeID == attrOutNodeID) {
                    auto fromIt = idRemap.find(c.From.NodeID);
                    if (fromIt == idRemap.end()) {
                        return SetLayerDiag(outError, "MG_LAYER_OUTPUT",
                                            "Invalid FunctionOutput producer in MaterialLayer '" + layer.Name + "'");
                    }
                    outAttrEp = { fromIt->second, c.From.Pin };
                    foundAttrConn = true;
                    continue;
                }
                auto fromIt = idRemap.find(c.From.NodeID);
                auto toIt = idRemap.find(c.To.NodeID);
                if (fromIt != idRemap.end() && toIt != idRemap.end()) {
                    outDoc.Connections.push_back({ { fromIt->second, c.From.Pin }, { toIt->second, c.To.Pin }, {} });
                }
            }
            if (!foundAttrConn) {
                return SetLayerDiag(outError, "MG_LAYER_OUTPUT",
                                    "MaterialLayer '" + layer.Name + "' FunctionOutput 'attributes' is unconnected");
            }
            return true;
        };

        auto inlineBlendNodes = [&](const MaterialLayerBlendDocument& blend,
                                    const MaterialLayerStackEntry& entry,
                                    const MaterialGraphEndpoint& bottomEp,
                                    const MaterialGraphEndpoint& topEp,
                                    MaterialGraphEndpoint& outResultEp) -> bool {
            const uint64_t layerID = entry.LayerID;
            for (const auto& p : blend.Parameters) {
                addParamUnique(ScopeName(true, true, layerID, p.Name), p.Default);
            }

            std::unordered_map<uint64_t, uint64_t> idRemap;
            std::unordered_map<uint64_t, MaterialGraphEndpoint> inputSub;
            uint64_t resultOutNodeID = 0;
            std::vector<uint64_t> clonedBlendAttrNodeIDs;

            for (const auto& n : blend.Nodes) {
                if (n.Type == "FunctionInput") {
                    const auto* inName = GetStringProp(n.Properties, "name");
                    if (inName && *inName == "bottom") {
                        inputSub[n.ID] = bottomEp;
                    } else if (inName && *inName == "top") {
                        inputSub[n.ID] = topEp;
                    }
                    continue;
                }
                if (n.Type == "FunctionOutput") {
                    const auto* outName = GetStringProp(n.Properties, "name");
                    if (!outName || *outName == "result") {
                        resultOutNodeID = n.ID;
                    }
                    continue;
                }
                MaterialGraphNode cloned = n;
                cloned.ID = nextNodeID++;
                idRemap[n.ID] = cloned.ID;
                RewriteNodeParameterScope(cloned, true, true, layerID);
                if (cloned.Type == "BlendMaterialAttributes" || cloned.Type == "MaterialLayerBlend") {
                    clonedBlendAttrNodeIDs.push_back(cloned.ID);
                }
                outDoc.Nodes.push_back(std::move(cloned));
            }
            if (resultOutNodeID == 0) {
                return SetLayerDiag(outError, "MG_LAYER_BLEND_IO",
                                    "MaterialLayerBlend '" + blend.Name + "' missing FunctionOutput 'result'");
            }

            std::vector<MaterialGraphConnection> addedConns;
            bool foundResultConn = false;
            for (const auto& c : blend.Connections) {
                MaterialGraphEndpoint resolvedFrom{};
                if (auto subIt = inputSub.find(c.From.NodeID); subIt != inputSub.end()) {
                    resolvedFrom = subIt->second;
                } else if (auto mapIt = idRemap.find(c.From.NodeID); mapIt != idRemap.end()) {
                    resolvedFrom = { mapIt->second, c.From.Pin };
                } else {
                    continue;
                }
                if (c.To.NodeID == resultOutNodeID) {
                    outResultEp = resolvedFrom;
                    foundResultConn = true;
                    continue;
                }
                if (auto toIt = idRemap.find(c.To.NodeID); toIt != idRemap.end()) {
                    addedConns.push_back({ resolvedFrom, { toIt->second, c.To.Pin }, {} });
                }
            }
            if (!foundResultConn) {
                return SetLayerDiag(outError, "MG_LAYER_BLEND_IO",
                                    "MaterialLayerBlend '" + blend.Name + "' FunctionOutput 'result' is unconnected");
            }

            // Optional mask texture modulation: Blend_<id>__MaskTexture channel * alpha
            if (!entry.MaskTexturePath.empty() && !clonedBlendAttrNodeIDs.empty()) {
                const std::string maskParam = ScopeName(true, true, layerID, "MaskTexture");
                std::string channel = entry.MaskChannel.empty() ? std::string("r") : entry.MaskChannel;
                for (char& ch : channel) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (channel != "r" && channel != "g" && channel != "b" && channel != "a") {
                    channel = "r";
                }

                MaterialGraphNode uvNode{};
                uvNode.ID = nextNodeID++;
                uvNode.Type = "InputUV";
                uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {} });

                MaterialGraphNode texNode{};
                texNode.ID = nextNodeID++;
                texNode.Type = "SampleTexture2DLOD";
                texNode.Properties = {
                    { "parameterName", maskParam, {} },
                    { "texturePath", NormalizePath(entry.MaskTexturePath), {} },
                    { "colorSpace", std::string("Linear"), {} },
                    { "sampler", std::string("LinearRepeat"), {} },
                    { "fallback", std::string("White"), {} }
                };
                texNode.Inputs = {
                    { "uv", MaterialValueType::Float2, MakeVal(MaterialValueType::Float2, { 0.0f, 0.0f }), {} },
                    { "lod", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 0.0f }), {} }
                };
                texNode.Outputs = {
                    { "rgba", MaterialValueType::Float4, {} },
                    { "rgb", MaterialValueType::Float3, {} },
                    { "a", MaterialValueType::Float, {} }
                };

                MaterialGraphNode splitNode{};
                splitNode.ID = nextNodeID++;
                splitNode.Type = "Split";
                splitNode.Inputs = { { "in", MaterialValueType::Float4, MakeVal(MaterialValueType::Float4, { 1.0f, 1.0f, 1.0f, 1.0f }), {} } };
                splitNode.Outputs = {
                    { "r", MaterialValueType::Float, {} },
                    { "g", MaterialValueType::Float, {} },
                    { "b", MaterialValueType::Float, {} },
                    { "a", MaterialValueType::Float, {} }
                };

                outDoc.Nodes.push_back(uvNode);
                outDoc.Nodes.push_back(texNode);
                outDoc.Nodes.push_back(splitNode);
                addedConns.push_back({ { uvNode.ID, "uv" }, { texNode.ID, "uv" }, {} });
                addedConns.push_back({ { texNode.ID, "rgba" }, { splitNode.ID, "in" }, {} });

                for (uint64_t blendAttrID : clonedBlendAttrNodeIDs) {
                    MaterialGraphNode mulNode{};
                    mulNode.ID = nextNodeID++;
                    mulNode.Type = "Multiply";
                    mulNode.Inputs = {
                        { "a", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} },
                        { "b", MaterialValueType::Float, MakeVal(MaterialValueType::Float, { 1.0f }), {} }
                    };
                    mulNode.Outputs = { { "result", MaterialValueType::Float, {} } };
                    outDoc.Nodes.push_back(mulNode);

                    bool replacedExisting = false;
                    for (auto& c : addedConns) {
                        if (c.To.NodeID == blendAttrID && c.To.Pin == "alpha") {
                            addedConns.push_back({ c.From, { mulNode.ID, "a" }, {} });
                            c.From = { mulNode.ID, "result" };
                            replacedExisting = true;
                            break;
                        }
                    }
                    if (!replacedExisting) {
                        addedConns.push_back({ { mulNode.ID, "result" }, { blendAttrID, "alpha" }, {} });
                    }
                    addedConns.push_back({ { splitNode.ID, channel }, { mulNode.ID, "b" }, {} });
                }
            }

            for (auto& c : addedConns) {
                outDoc.Connections.push_back(std::move(c));
            }
            return true;
        };

        MaterialGraphEndpoint currentAttrEp{};
        for (size_t idx = 0; idx < stages.size(); ++idx) {
            const auto& st = stages[idx];
            const auto& entry = *st.Entry;
            const uint64_t lid = entry.LayerID;

            MaterialGraphEndpoint layerAttrEp{};
            if (!inlineLayerNodes(st.Layer, lid, layerAttrEp)) {
                return false;
            }

            for (const auto& [k, v] : entry.LayerScalarOverrides) {
                effScalars[ScopeName(scopeParams, false, lid, k)] = v;
            }
            for (const auto& [k, v] : entry.LayerTextureOverrides) {
                const std::string normTex = NormalizePath(v);
                effTextures[ScopeName(scopeParams, false, lid, k)] = normTex;
                if (!normTex.empty()) dependencies.insert(normTex);
            }
            for (const auto& [k, v] : entry.LayerStaticSwitchOverrides) {
                effSwitches[ScopeName(scopeParams, false, lid, k)] = v;
            }

            permStream << ";L#" << lid << "=" << NormalizePath(entry.LayerAssetPath)
                       << "@v" << st.Layer.Version;
            if (!entry.LayerStaticSwitchOverrides.empty()) {
                permStream << "{";
                for (const auto& [sw, val] : entry.LayerStaticSwitchOverrides) {
                    permStream << sw << "=" << (val ? '1' : '0') << ",";
                }
                permStream << "}";
            }

            if (idx == 0u) {
                currentAttrEp = layerAttrEp;
            } else {
                MaterialGraphEndpoint blendedEp{};
                if (!inlineBlendNodes(st.Blend, entry, currentAttrEp, layerAttrEp, blendedEp)) {
                    return false;
                }
                currentAttrEp = blendedEp;

                for (const auto& [k, v] : entry.BlendScalarOverrides) {
                    effScalars[ScopeName(true, true, lid, k)] = v;
                }
                for (const auto& [k, v] : entry.BlendTextureOverrides) {
                    const std::string normTex = NormalizePath(v);
                    effTextures[ScopeName(true, true, lid, k)] = normTex;
                    if (!normTex.empty()) dependencies.insert(normTex);
                }

                permStream << "+B=" << NormalizePath(entry.BlendAssetPath)
                           << "@v" << st.Blend.Version;
                if (!entry.MaskTexturePath.empty()) {
                    permStream << "+M=" << entry.MaskChannel;
                }
            }
        }

        outDoc.Connections.push_back({ currentAttrEp, { 1ull, "MaterialAttributes" }, {} });

        if (!effSwitches.empty()) {
            const std::vector<std::pair<std::string, bool>> swVec(effSwitches.begin(), effSwitches.end());
            outDoc = MaterialGraph::ApplyStaticSwitchOverrides(outDoc, swVec);
        }

        MaterialGraphIR ir{};
        if (!MaterialGraph::Validate(outDoc, ir, outError, nodeRegistry)) {
            return false;
        }

        outResult = {};
        outResult.Document = std::move(outDoc);
        outResult.SingleLayerFastPath = singleLayerFastPath;
        outResult.StackPermutationKey = permStream.str();
        outResult.DependencyPaths.assign(dependencies.begin(), dependencies.end());
        outResult.EffectiveScalarOverrides = std::move(effScalars);
        outResult.EffectiveTextureOverrides = std::move(effTextures);
        outResult.EffectiveStaticSwitchOverrides = std::move(effSwitches);
        return true;
    }

} // namespace Kite
