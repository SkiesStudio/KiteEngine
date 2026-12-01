#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <algorithm>
#include <chrono>
#include <functional>
#include <iostream>
#include <limits>
#include <locale>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

#define CHECK(value) do { if (!(value)) { std::cerr << "FAIL " << __LINE__ << ": " #value "\n"; return false; } } while (0)

namespace {
    using namespace Kite;
    std::string Fixture;
    std::filesystem::path Workspace;

    std::string& StringProperty(MaterialGraphNode& node, const std::string& name, bool attribute = false) {
        auto& properties = attribute ? node.Attributes : node.Properties;
        auto found = std::find_if(properties.begin(), properties.end(), [&](const auto& p){return p.Name == name;});
        if (found == properties.end()) throw std::runtime_error("Test property not found: " + name);
        return std::get<std::string>(found->Value);
    }

    MaterialGraphDocument Sample() {
        MaterialGraphDocument doc; MaterialGraphDiagnostic error;
        if (!MaterialGraph::Parse(Fixture, doc, &error)) throw std::runtime_error(error.Code + ": " + error.Message);
        return doc;
    }

    std::string Serialized(const MaterialGraphDocument& doc) {
        std::string source; MaterialGraphDiagnostic error;
        if (!MaterialGraph::Serialize(doc, source, &error)) throw std::runtime_error(error.Code + ": " + error.Message);
        return source;
    }

    std::string Key(const MaterialGraphDocument& doc) {
        MaterialGraphIR ir; MaterialGraphDiagnostic error;
        if (!MaterialGraph::Validate(doc, ir, &error)) throw std::runtime_error(error.Code + ": " + error.Message);
        return ir.SemanticKey;
    }

    std::string Replace(std::string source, const std::string& before, const std::string& after) {
        const auto start = source.find(before);
        if (start == std::string::npos) throw std::runtime_error("Test replacement not found: " + before);
        source.replace(start, before.size(), after); return source;
    }

    bool ParseError(const std::string& source, const std::string& code) {
        auto live = Sample(); const auto previous = Serialized(live);
        MaterialGraphDiagnostic error;
        CHECK(!MaterialGraph::Parse(source, live, &error));
        CHECK(error.Code == code); CHECK(!error.Message.empty());
        CHECK(error.Source.Line > 0 && error.Source.Column > 0);
        CHECK(Serialized(live) == previous);
        return true;
    }

    bool ValidationError(const std::function<void(MaterialGraphDocument&)>& edit, const std::string& code) {
        auto doc = Sample(); edit(doc);
        MaterialGraphIR ir; ir.SemanticKey = "previous IR"; ir.OutputNode = 4321;
        MaterialGraphDiagnostic error;
        CHECK(!MaterialGraph::Validate(doc, ir, &error)); CHECK(error.Code == code);
        CHECK(ir.SemanticKey == "previous IR" && ir.OutputNode == 4321);
        std::string source = "previous source";
        CHECK(!MaterialGraph::Serialize(doc, source, &error)); CHECK(source == "previous source");
        return true;
    }

    bool ApprovedExample() {
        auto doc = Sample();
        CHECK(doc.Identity == 1234567890123456789ULL && doc.Name == "M_RustMetal");
        CHECK(doc.Parameters.size() == 5 && doc.Nodes.size() == 12 && doc.Connections.size() == 12);
        CHECK(doc.Nodes[0].Source.Line > 1 && doc.Parameters[0].Source.Column > 1);
        CHECK(doc.Nodes[0].EditorPosition[0] == -800 && doc.Nodes[0].EditorPosition[1] == -200);
        CHECK(doc.Parameters[3].Default.Components[0] == 0.90f && doc.Parameters[4].Default.Components[0] == 0.25f);
        CHECK(StringProperty(doc.Nodes[3], "texturePath") == "textures/metal_base_d.png");
        CHECK(doc.Nodes.back().ID == 999 && doc.Nodes.back().Inputs.size() == 6);
        MaterialGraphIR ir; CHECK(MaterialGraph::Validate(doc, ir));
        CHECK(ir.Nodes.size() == 12 && ir.Parameters.size() == 5 && ir.OutputNode == 999);
        CHECK(ir.Nodes.back().ID == 999);
        auto source = Serialized(doc); MaterialGraphDocument second;
        CHECK(MaterialGraph::Parse(source, second)); CHECK(Serialized(second) == source); CHECK(Key(second) == ir.SemanticKey);
        CHECK(std::count(source.begin(), source.end(), '#') == 1);
        auto fresh = MaterialGraph::Create("Fresh"); CHECK(fresh.Identity != 0);
        CHECK(fresh.Nodes.size() == 1 && MaterialGraph::Validate(fresh, ir));
        return true;
    }

    bool LineWrappingAndEscapes() {
        auto base = Sample(); const auto key = Key(base);
        const auto start = Fixture.find("    Parameters {");
        const auto end = Fixture.find("    Graph {", start);
        const std::string prefix = Fixture.substr(0, start), suffix = Fixture.substr(end);
        for (const auto& declaration : std::vector<std::string>{
            "Parameter { default: 0.65, name: \"RustAmount\", type: \"Float\" }",
            "Parameter { name: \"RustAmount\", type: \"Float\",\n default: 0.65 }",
            "Parameter {\nname: \"RustAmount\"\ntype: \"Float\"\ndefault: 0.65\n}"}) {
            const std::string parameters = "Parameters {\n"
                "Parameter {name:\"BaseColorTint\",type:\"Float3\",default:[1,1,1]}\n"
                "Parameter {name:\"UV_Tiling\",type:\"Float2\",default:[2,2]}\n" + declaration +
                "\nParameter {name:\"BaseMetallic\",type:\"Float\",default:0.9}\n"
                "Parameter {name:\"BaseRoughness\",type:\"Float\",default:0.25}\n}\n";
            MaterialGraphDocument doc; CHECK(MaterialGraph::Parse(prefix + parameters + suffix, doc)); CHECK(Key(doc) == key);
        }
        auto doc = Sample(); doc.Name = "Material \"quoted\", [brackets] // /* literal */\nline\t\\end";
        const auto unusual = std::string("parameter \"x\", \\ /\n");
        const auto oldName = doc.Parameters[0].Name; doc.Parameters[0].Name = unusual;
        for (auto& node : doc.Nodes) if (!node.Attributes.empty() && StringProperty(node, "parameter", true) == oldName) StringProperty(node, "parameter", true) = unusual;
        MaterialGraphDocument roundtrip;
        CHECK(MaterialGraph::Parse(Serialized(doc), roundtrip));
        CHECK(roundtrip.Name == doc.Name && roundtrip.Parameters[0].Name == unusual);
        CHECK(Key(roundtrip) == Key(doc));
        CHECK(ValidationError([](auto& d){d.Name += '\0';}, "MG_STRING"));
        return true;
    }

    bool DSLRegression() {
        AssetDocument doc; std::string error;
        const std::string source = R"(Material {
            n: 42, enabled: true, next: -0.25
            path: "string, [a] // keep /* keep */ \"quote\" \\"
            vectors: [[1, 2, 3], [4, 5, 6]]
            strings: ["a,]", "b[//", "c"]
            Child { id: 999, value: 0.5, label: "inline" }
            // ignored closing tokens: } ]
            values: [1, /* } ] */ 2, 3]
        })";
        CHECK(AssetDSL::ParseSource(source, doc, &error));
        CHECK(doc.Root->GetUInt("n") == 42 && doc.Root->GetBool("enabled"));
        CHECK(doc.Root->GetFloat("next") == -0.25f);
        CHECK(doc.Root->GetString("path") == "string, [a] // keep /* keep */ \"quote\" \\");
        CHECK(doc.Root->Children[0]->GetUInt("id") == 999 && doc.Root->Children[0]->GetFloat("value") == 0.5f);
        CHECK(doc.Root->GetProperty("vectors")->AsVec3Array().size() == 2);
        CHECK(doc.Root->GetProperty("values")->AsFloatArray() == std::vector<float>({1,2,3}));
        CHECK(doc.Root->GetProperty("strings")->AsStringArray() == std::vector<std::string>({"a,]", "b[//", "c"}));
        const std::vector<std::string> escapedStrings={"a,b", "quote\"", "back\\slash", "line\nend", ""};
        doc.Root->SetStringArray("escaped", escapedStrings);
        CHECK(doc.Root->GetProperty("escaped")->AsStringArray()==escapedStrings);
        CHECK(AssetDSL::StripComments("1/*comment*/2").find("1  ") == 0);
        const auto serialized = AssetDSL::SerializeDocument(doc); AssetDocument again;
        CHECK(AssetDSL::ParseSource(serialized, again)); CHECK(again.Root->GetString("path") == doc.Root->GetString("path"));
        // Existing supported adjacent properties also remain parseable.
        CHECK(AssetDSL::ParseSource("Material { name: \"m\" roughness: 0.9 }", again));
        CHECK(again.Root->GetFloat("roughness") == 0.9f);
        return true;
    }

    bool SyntaxFailures() {
        AssetDocument live; CHECK(AssetDSL::ParseSource("Material { name: \"previous\" }", live));
        auto previousRoot = live.Root;
        for (const auto& source : std::vector<std::string>{
            "", "Material", "Material {", "Material { n: }", "Material { n: , x: 2 }", "Material { n: [1,2 }",
            "Material { n: [1,] }", "Material { n: [1 2] }", "Material { n: \"open }",
            "Material { n: \"bad\\q\" }", "Material { n: \"bad\nline\" }", "Material { /* open",
            "Material { n: 1, n: 2 }", "Material { n 42 }", "Material { @ }", "Material {} trailing", "Material {} Material {}",
            "Material , { name: \"m\" }", "Material { name, : \"m\" }", "Material { Child, {} }"}) {
            std::string error; AssetSourceLocation location;
            CHECK(!AssetDSL::ParseSource(source, live, &error, &location));
            CHECK(!error.empty() && location.Line > 0 && location.Column > 0); CHECK(live.Root == previousRoot);
        }
        std::string error; AssetSourceLocation location;
        CHECK(!AssetDSL::ParseSource("# identity\nMaterial {\n /* comment */\n @\n}", live, &error, &location));
        CHECK(location.Line == 4 && location.Column == 2 && location.Offset == 38);
        std::string nested = "Material {";
        for (int i=0; i<135; ++i) nested += " Child {";
        nested += std::string(136, '}');
        CHECK(!AssetDSL::ParseSource(nested, live, &error)); CHECK(error.find("128") != std::string::npos);
        CHECK(ParseError(Fixture + "extra", "MG_SYNTAX"));
        return true;
    }

    bool SchemaFailures() {
        CHECK(ParseError(Replace(Fixture, "schemaVersion: 1", "schemaVersion: 2"), "MG_VERSION"));
        CHECK(ParseError(Replace(Fixture, "schemaVersion: 1", "schemaVersion: 4294967297"), "MG_VERSION"));
        CHECK(ParseError(Replace(Fixture, "schemaVersion: 1", "schemaVersion: -1"), "MG_NUMBER"));
        CHECK(ParseError(Replace(Fixture, "schemaVersion: 1", "schemaVersion: 1.0"), "MG_NUMBER"));
        CHECK(ParseError(Replace(Fixture, "schemaVersion: 1", "schemaVersion: 18446744073709551616"), "MG_NUMBER"));
        CHECK(ParseError(Replace(Fixture, "Material {", "Texture {"), "MG_ROOT"));
        CHECK(ParseError(Replace(Fixture, "type: \"Graph\"", "type: \"Unknown\""), "MG_ROOT"));
        CHECK(ParseError(Replace(Fixture, "depthWrite: true", "depthWrite: 1"), "MG_BOOL"));
        CHECK(ParseError(Replace(Fixture, "schemaVersion: 1", "uuid: 42\nschemaVersion: 1"), "MG_FIELD"));
        CHECK(ParseError(Replace(Fixture, "    Parameters {", "    Parameters {}\n    Parameters {"), "MG_BLOCK"));
        CHECK(ParseError(Replace(Fixture, "Connections {", "Connections {}\nConnections {"), "MG_BLOCK"));
        CHECK(ParseError(Replace(Fixture, "name: \"BaseColorTint\"", "id: 1, name: \"BaseColorTint\""), "MG_FIELD"));
        CHECK(ParseError(Replace(Fixture, "parameter: \"UV_Tiling\"", "paramId: 1"), "MG_FIELD"));
        CHECK(ParseError(Replace(Fixture, "default: 0.65", "default: 0.65suffix"), "MG_NUMBER"));
        CHECK(ParseError(Replace(Fixture, "default: 0.65", "default: 1e99"), "MG_NUMBER"));
        CHECK(ParseError(Replace(Fixture, "default: 0.65", "default: NaN"), "MG_NUMBER"));
        CHECK(ParseError(Replace(Fixture, "default: [2.0, 2.0]", "default: [2.0]"), "MG_VALUE"));
        CHECK(ParseError(Replace(Fixture, "from: \"1.uv\"", "from: \"1.uv.extra\""), "MG_ENDPOINT"));
        CHECK(ParseError(Replace(Fixture, "# KiteFileIdentity: 1", "# KiteFileIdentity: 99"), "MG_IDENTITY"));
        CHECK(ParseError(Replace(Fixture, "# KiteFileIdentity: 1", "# KiteFileIdentity: -4294967295"), "MG_IDENTITY"));
        CHECK(ParseError(Replace(Fixture, "1234567890123456789", "0"), "MG_IDENTITY"));
        CHECK(ParseError(Replace(Fixture, "1234567890123456789", "18446744073709551616"), "MG_IDENTITY"));
        CHECK(ParseError(Fixture.substr(Fixture.find('\n')+1), "MG_IDENTITY"));
        return true;
    }

    bool GraphFailures() {
        CHECK(ValidationError([](auto& d){d.Nodes[0].ID = 0;}, "MG_NODE_ID"));
        CHECK(ValidationError([](auto& d){d.Nodes[1].ID = d.Nodes[0].ID;}, "MG_NODE_ID"));
        CHECK(ValidationError([](auto& d){d.Parameters[1].Name = d.Parameters[0].Name;}, "MG_PARAMETER"));
        CHECK(ValidationError([](auto& d){d.Parameters[1].Name.clear();}, "MG_PARAMETER"));
        CHECK(ValidationError([](auto& d){StringProperty(d.Nodes[1], "parameter", true) = "uv_tiling";}, "MG_PARAMETER"));
        CHECK(ValidationError([](auto& d){d.Nodes[1].Outputs[0].Type = MaterialValueType::Float;}, "MG_PIN"));
        CHECK(ValidationError([](auto& d){d.Nodes[0].Type = "InventedNode";}, "MG_NODE"));
        CHECK(ValidationError([](auto& d){d.Nodes[0].Attributes.push_back({"parameter", std::string("UV_Tiling"), {}});}, "MG_NODE"));
        CHECK(ValidationError([](auto& d){d.Nodes[0].Outputs[0].Name = "invented";}, "MG_PIN"));
        CHECK(ValidationError([](auto& d){d.Nodes[0].Inputs = d.Nodes[0].Outputs; d.Nodes[0].Outputs.clear();}, "MG_PIN"));
        CHECK(ValidationError([](auto& d){d.Nodes[0].Outputs[0].Default = MaterialValue{MaterialValueType::Float2, {1,1}};}, "MG_PIN"));
        CHECK(ValidationError([](auto& d){d.Nodes.back().Inputs[0].Default = MaterialValue{MaterialValueType::Float, {1}};}, "MG_VALUE"));
        CHECK(ValidationError([](auto& d){d.Parameters[0].Default.Components[0] = std::numeric_limits<float>::infinity();}, "MG_VALUE"));
        CHECK(ValidationError([](auto& d){d.Nodes.back().Inputs[3].Default.reset();}, "MG_INPUT"));
        CHECK(ValidationError([](auto& d){d.Nodes.pop_back();}, "MG_OUTPUT"));
        CHECK(ValidationError([](auto& d){auto node=d.Nodes.back();node.ID=1000;d.Nodes.push_back(node);}, "MG_OUTPUT"));
        CHECK(ValidationError([](auto& d){d.Connections[0].From.NodeID=99999;}, "MG_ENDPOINT"));
        CHECK(ValidationError([](auto& d){d.Connections[0].From.Pin="a";}, "MG_ENDPOINT"));
        CHECK(ValidationError([](auto& d){std::swap(d.Connections[0].From,d.Connections[0].To);}, "MG_ENDPOINT"));
        CHECK(ValidationError([](auto& d){d.Connections.push_back(d.Connections[0]);}, "MG_CONNECTION"));
        CHECK(ValidationError([](auto& d){d.Connections[0].From={3,"result"};}, "MG_CYCLE"));
        CHECK(ValidationError([](auto& d){
            auto a=d.Nodes[2], b=a; a.ID=80; b.ID=81; d.Nodes.push_back(a); d.Nodes.push_back(b);
            d.Connections.push_back({{80,"result"},{81,"a"},{}}); d.Connections.push_back({{81,"result"},{80,"a"},{}});
        }, "MG_CYCLE"));
        CHECK(ValidationError([](auto& d){d.Nodes[0].EditorPosition[0]=std::numeric_limits<float>::quiet_NaN();}, "MG_VALUE"));
        CHECK(ValidationError([](auto& d){d.ShadingModel="Unknown";}, "MG_SURFACE"));
        CHECK(ValidationError([](auto& d){d.SurfaceType="Translucent";}, "MG_SURFACE"));
        {
            const auto kOpaque = Key(Sample());
            auto cutout = Sample(); cutout.SurfaceType = "Cutout";
            auto trans = Sample(); trans.SurfaceType = "Transparent";
            auto add = Sample(); add.SurfaceType = "Additive";
            CHECK(Key(cutout) != kOpaque && Key(trans) != kOpaque && Key(add) != kOpaque && Key(trans) != Key(add));
        }
        CHECK(ValidationError([](auto& d){d.CullMode="Unknown";}, "MG_SURFACE"));
        return true;
    }

    bool DefaultsAndUnusedData() {
        auto doc=Sample(); doc.Parameters.push_back({"Unused", {MaterialValueType::Float,{0.75f}}, {}});
        auto unused=doc.Nodes[0]; unused.ID=500; doc.Nodes.push_back(unused);
        // Roughness now comes from its authored default; its ParameterRef becomes unused.
        doc.Connections.pop_back();
        MaterialGraphIR ir; CHECK(MaterialGraph::Validate(doc, ir));
        CHECK(ir.Nodes.size()==11 && ir.Parameters.size()==4);
        CHECK(std::none_of(ir.Nodes.begin(),ir.Nodes.end(),[](const auto& n){return n.ID==11 || n.ID==500;}));
        MaterialGraphDocument again; CHECK(MaterialGraph::Parse(Serialized(doc),again));
        CHECK(again.Nodes.size()==13 && again.Parameters.size()==6 && again.Connections.size()==11);
        CHECK(again.Nodes.back().EditorPosition==unused.EditorPosition);
        auto key=Key(doc); doc.Parameters.back().Default.Components[0]=0.33f;
        doc.Nodes.back().EditorPosition={1000,2000}; CHECK(Key(doc)==key);
        // Connected inputs ignore their authored defaults in IR, but keep them on disk.
        auto& connected=doc.Nodes[8].Inputs[0]; connected.Default->Components={0.125f,0.25f,0.5f};
        CHECK(Key(doc)==key); CHECK(MaterialGraph::Parse(Serialized(doc),again));
        CHECK(again.Nodes[8].Inputs[0].Default==connected.Default);
        connected.Default.reset(); CHECK(Key(doc)==key); CHECK(MaterialGraph::Parse(Serialized(doc),again));
        CHECK(!again.Nodes[8].Inputs[0].Default);
        return true;
    }

    bool ConversionsAndPolymorphism() {
        auto doc=Sample(); doc.Connections[9].From={10,"value"};
        MaterialGraphIR ir; CHECK(MaterialGraph::Validate(doc,ir));
        const auto& output=ir.Nodes.back();
        auto base=std::find_if(output.Inputs.begin(),output.Inputs.end(),[](const auto& p){return p.Name=="BaseColor";});
        CHECK(base!=output.Inputs.end() && base->Conversion==MaterialInputConversion::ScalarSplat && !base->Default);
        CHECK(ValidationError([](auto& d){d.Connections[9].From={1,"uv"};},"MG_CONNECTION_TYPE"));
        CHECK(ValidationError([](auto& d){d.Nodes[6].Inputs[2].Type=MaterialValueType::Float3;},"MG_PIN"));
        for (auto type:{MaterialValueType::Float,MaterialValueType::Float2,MaterialValueType::Float3,MaterialValueType::Float4}) {
            auto d=MaterialGraph::Create("Polymorphic");
            MaterialGraphNode n; n.ID=20; n.Type="Multiply";
            const auto width=static_cast<size_t>(type)+1;
            n.Inputs={{"a",type,MaterialValue{type,std::vector<float>(width,1)},{}},
                      {"b",MaterialValueType::Float,MaterialValue{MaterialValueType::Float,{2}}, {}}};
            n.Outputs={{"result",type,{},{}}}; d.Nodes.push_back(n);
            CHECK(MaterialGraph::Validate(d,ir)); CHECK(MaterialGraph::Parse(Serialized(d),doc));
        }
        CHECK(ValidationError([](auto& d){d.Nodes[2].Outputs[0].Type=MaterialValueType::Float4;},"MG_PIN"));
        return true;
    }

    bool ResourceContracts() {
        for (const auto& path:std::vector<std::string>{"", "../escape.png", "textures/../escape.png", "./t.png", "/root/t.png", "C:/t.png",
                                                     "textures\\t.png", "textures//t.png", "textures/", "textures/./t.png", "tex\nture.png"})
            CHECK(ValidationError([&](auto& d){StringProperty(d.Nodes[3], "texturePath")=path;},"MG_RESOURCE_PATH"));
        CHECK(ValidationError([](auto& d){StringProperty(d.Nodes[3], "colorSpace")="Gamma";},"MG_RESOURCE"));
        CHECK(ValidationError([](auto& d){StringProperty(d.Nodes[3], "sampler")="Unspecified";},"MG_RESOURCE"));
        CHECK(ValidationError([](auto& d){d.Nodes[3].Properties.clear();},"MG_RESOURCE_PATH"));
        // Metadata validation does not require texture files to exist before C12-04.
        auto d=Sample(); StringProperty(d.Nodes[3], "texturePath")="textures/missing.png";
        StringProperty(d.Nodes[3], "colorSpace")="Linear"; StringProperty(d.Nodes[3], "sampler")="PointClamp";
        MaterialGraphIR ir; CHECK(MaterialGraph::Validate(d,ir));
        return true;
    }

    bool CanonicalIR() {
        auto doc=Sample(); const auto key=Key(doc);
        std::reverse(doc.Nodes.begin(),doc.Nodes.end()); std::reverse(doc.Parameters.begin(),doc.Parameters.end());
        std::reverse(doc.Connections.begin(),doc.Connections.end());
        for(auto& n:doc.Nodes) {
            n.EditorPosition={42,84}; std::reverse(n.Inputs.begin(),n.Inputs.end()); std::reverse(n.Outputs.begin(),n.Outputs.end());
        }
        doc.Name="Renamed display name"; doc.Identity=987654321; CHECK(Key(doc)==key);
        doc.Parameters[0].Default.Components[0]+=0.1f; CHECK(Key(doc)!=key);
        doc=Sample(); StringProperty(doc.Nodes[3], "colorSpace")="Linear"; CHECK(Key(doc)!=key);
        doc=Sample(); doc.Nodes.back().Inputs[3].Default->Components={0,1,0}; CHECK(Key(doc)!=key);
        doc=Sample(); doc.CullMode="None"; CHECK(Key(doc)!=key);
        return true;
    }

    bool RegisteredNodeExtension() {
        MaterialNodeRegistry registry = MaterialNodeRegistry::Builtins();
        MaterialNodeDefinition definition;
        definition.Type="test.ColorOffset"; definition.Revision=7;
        definition.Signatures={{{{"color", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3,{0,0,0}}}},
                                {{"result", MaterialValueType::Float3, {}}}}};
        MaterialNodePropertyDefinition amount; amount.Name="amount";
        amount.Kind=MaterialPropertyKind::Number; amount.NumberType=MaterialValueType::Float3;
        MaterialNodePropertyDefinition enabled; enabled.Name="enabled"; enabled.Kind=MaterialPropertyKind::Boolean;
        MaterialNodePropertyDefinition label; label.Name="label"; label.Required=false; label.Default=std::string("unnamed");
        MaterialNodePropertyDefinition mode; mode.Name="mode"; mode.AllowedStrings={"Add", "Subtract"};
        definition.Properties={amount,enabled,label}; definition.Attributes={mode};
        MaterialGraphDiagnostic error;
        CHECK(registry.Register(definition,&error));
        CHECK(!MaterialNodeRegistry::Builtins().Find("test.ColorOffset"));
        CHECK(!registry.Register(definition,&error) && error.Code=="MG_DEFINITION");
        CHECK(registry.Find("test.ColorOffset")->Revision==7);

        auto doc=Sample();
        MaterialGraphNode extension; extension.ID=200; extension.Type=definition.Type;
        extension.Attributes={{"mode",std::string("Add"),{}}};
        extension.Properties={{"amount",MaterialValue{MaterialValueType::Float3,{0.1f,0.2f,0.3f}},{}},{"enabled",true,{}}};
        extension.Inputs={{"color",MaterialValueType::Float3,MaterialValue{MaterialValueType::Float3,{0,0,0}}, {}}};
        extension.Outputs={{"result",MaterialValueType::Float3,{},{}}};
        doc.Nodes.push_back(extension);
        const auto previousSource=doc.Connections[9].From;
        doc.Connections[9].From={200,"result"}; doc.Connections.push_back({previousSource,{200,"color"},{}});
        MaterialGraphIR ir; CHECK(MaterialGraph::Validate(doc,ir,&error,registry));
        const auto custom=std::find_if(ir.Nodes.begin(),ir.Nodes.end(),[](const auto& n){return n.ID==200;});
        CHECK(custom!=ir.Nodes.end() && custom->DefinitionRevision==7 && custom->Properties.size()==3);
        CHECK(custom->Attributes[0].first=="mode" && std::get<std::string>(custom->Attributes[0].second)=="Add");
        CHECK(doc.Nodes.back().Properties.size()==2); // Optional schema defaults do not rewrite authoring data.
        const auto originalKey=ir.SemanticKey;
        std::string text; CHECK(MaterialGraph::Serialize(doc,text,&error,registry));
        MaterialGraphDocument roundtrip; CHECK(MaterialGraph::Parse(text,roundtrip,&error,registry));
        CHECK(roundtrip.Nodes.back().Attributes.size()==1 && roundtrip.Nodes.back().Properties.size()==2);
        CHECK(MaterialGraph::Validate(roundtrip,ir,&error,registry) && ir.SemanticKey==originalKey);
        CHECK(!MaterialGraph::Parse(text,roundtrip,&error) && error.Code=="MG_NODE");
        const auto path=Workspace/"CustomGraph.kiteasset";
        CHECK(MaterialGraph::Save(path,doc,&error,registry)); CHECK(MaterialGraph::Load(path,roundtrip,&error,registry));

        // Every path receives the explicit registry; unknown nodes cannot bypass validation.
        std::string protectedText="previous";
        CHECK(!MaterialGraph::Serialize(doc,protectedText,&error) && protectedText=="previous");
        const auto bytes=FileSystem::ReadBinaryFile(path);
        CHECK(!MaterialGraph::Save(path,doc,&error) && FileSystem::ReadBinaryFile(path)==bytes);
        auto invalid=doc; invalid.Nodes.back().Properties[0].Value=MaterialValue{MaterialValueType::Float,{1}};
        CHECK(!MaterialGraph::Validate(invalid,ir,&error,registry) && error.Code=="MG_PROPERTY");
        invalid=doc; invalid.Nodes.back().Attributes[0].Value=std::string("Invented");
        CHECK(!MaterialGraph::Validate(invalid,ir,&error,registry) && error.Code=="MG_PROPERTY");
        invalid=doc; invalid.Nodes.back().Properties.pop_back();
        CHECK(!MaterialGraph::Validate(invalid,ir,&error,registry) && error.Field=="enabled");
        invalid=doc; invalid.Nodes.back().Properties.push_back(invalid.Nodes.back().Properties.front());
        CHECK(!MaterialGraph::Validate(invalid,ir,&error,registry) && error.Code=="MG_PROPERTY");

        // Registry copies own schemas; changing a node implementation revision changes IR identity.
        MaterialNodeRegistry next=MaterialNodeRegistry::Builtins(); definition.Revision=8;
        CHECK(next.Register(definition)); CHECK(MaterialGraph::Validate(doc,ir,&error,next)); CHECK(ir.SemanticKey!=originalKey);
        CHECK(MaterialGraph::Validate(doc,ir,&error,registry) && ir.SemanticKey==originalKey);

        // Parameter references are definition metadata, not a ParameterRef name check.
        MaterialNodeDefinition alias; alias.Type="test.ParameterAlias"; alias.ParameterAttribute="key";
        MaterialNodePropertyDefinition key; key.Name="key"; alias.Attributes={key};
        alias.Signatures={{{},{{"value",std::nullopt,{}}}}}; CHECK(registry.Register(alias));
        auto parameterDoc=Sample(); parameterDoc.Nodes[1].Type=alias.Type; parameterDoc.Nodes[1].Attributes[0].Name="key";
        CHECK(MaterialGraph::Validate(parameterDoc,ir,&error,registry) && ir.Parameters.size()==5);
        CHECK(MaterialGraph::Serialize(parameterDoc,text,&error,registry)); CHECK(MaterialGraph::Parse(text,roundtrip,&error,registry));
        return true;
    }

    bool RegistryRejectsInvalidDefinitions() {
        MaterialNodeDefinition valid; valid.Type="test.Valid"; valid.Signatures={{{},{{"value",MaterialValueType::Float,{}}}}};
        MaterialNodeRegistry registry;
        const std::vector<std::function<void(MaterialNodeDefinition&)>> edits={
            [](auto& d){d.Type.clear();}, [](auto& d){d.Revision=0;}, [](auto& d){d.Signatures.clear();},
            [](auto& d){d.Signatures[0].Outputs[0].Type.reset();},
            [](auto& d){d.Signatures[0].Outputs[0].Name="dot.pin";},
            [](auto& d){d.Signatures[0].Outputs.push_back(d.Signatures[0].Outputs[0]);},
            [](auto& d){d.Signatures.push_back(d.Signatures[0]);},
            [](auto& d){
                d.Signatures[0].Outputs.push_back({"other",MaterialValueType::Float2,{}});
                auto reordered=d.Signatures[0];std::reverse(reordered.Outputs.begin(),reordered.Outputs.end());d.Signatures.push_back(reordered);
            },
            [](auto& d){
                MaterialNodePropertyDefinition key;key.Name="key";d.Attributes={key};d.ParameterAttribute="key";
                auto wildcard=d.Signatures[0];wildcard.Outputs[0].Type.reset();d.Signatures.push_back(wildcard);
            },
            [](auto& d){d.ParameterAttribute="missing";},
            [](auto& d){d.Role=MaterialNodeRole::SurfaceOutput;},
            [](auto& d){MaterialNodePropertyDefinition p;p.Name="type";d.Attributes.push_back(p);},
            [](auto& d){MaterialNodePropertyDefinition p;p.Name="value";p.Default=std::string("bad required default");d.Properties.push_back(p);},
            [](auto& d){MaterialNodePropertyDefinition p;p.Name="value";p.Kind=MaterialPropertyKind::Boolean;p.AllowedStrings={"no"};d.Properties.push_back(p);},
            [](auto& d){MaterialNodePropertyDefinition p;p.Name="value";p.Kind=MaterialPropertyKind::Boolean;p.Required=false;p.Default=std::string("wrong kind");d.Properties.push_back(p);}
        };
        for(const auto& edit:edits) {
            auto bad=valid; edit(bad); MaterialGraphDiagnostic error;
            CHECK(!registry.Register(bad,&error) && error.Code=="MG_DEFINITION"); CHECK(!registry.Find("test.Valid"));
        }
        CHECK(registry.Register(valid)); CHECK(registry.Find("test.Valid"));
        return true;
    }

    struct CommaPunctuation:std::numpunct<char> { char do_decimal_point() const override { return ','; } };
    bool NumericRoundTrips() {
        auto doc=Sample();
        const auto previous=std::locale();
        struct Restore { std::locale Previous; ~Restore(){std::locale::global(Previous);} } restore{previous};
        std::locale::global(std::locale(previous,new CommaPunctuation));
        for (float value:{std::numeric_limits<float>::max(),std::numeric_limits<float>::min(),
                         std::numeric_limits<float>::denorm_min(),-0.0f,0.123456791f}) {
            doc.Parameters[4].Default.Components[0]=value;
            doc.Nodes[0].EditorPosition={value,value};
            const auto source=Serialized(doc); MaterialGraphDocument again;
            CHECK(MaterialGraph::Parse(source,again)); CHECK(again.Parameters[4].Default.Components[0]==value);
            CHECK(again.Nodes[0].EditorPosition[0]==value); CHECK(Key(again)==Key(doc));
        }
        doc=Sample(); const auto max=std::numeric_limits<uint64_t>::max(); doc.Identity=max; doc.Nodes.back().ID=max;
        for(auto& connection:doc.Connections) if(connection.To.NodeID==999) connection.To.NodeID=max;
        MaterialGraphDocument again; CHECK(MaterialGraph::Parse(Serialized(doc),again));
        CHECK(again.Identity==max && again.Nodes.back().ID==max);
        return true;
    }

    bool PersistenceAndRollback() {
        const auto path=Workspace/std::filesystem::path(L"Material_ki\u1ec3m_tra.kiteasset");
        auto doc=Sample(); MaterialGraphDiagnostic error;
        CHECK(MaterialGraph::Save(path,doc,&error));
        uint64_t identity=0; CHECK(FileSystem::ReadFileIdentity(path,identity) && identity==doc.Identity);
        doc.Name="Updated"; CHECK(MaterialGraph::Save(path,doc));
        const auto bytes=FileSystem::ReadBinaryFile(path);
        auto different=MaterialGraph::Create("Different asset"); CHECK(!MaterialGraph::Save(path,different,&error));
        CHECK(error.Code=="MG_IO" && FileSystem::ReadBinaryFile(path)==bytes);
        auto invalid=doc; invalid.Connections[0].From.Pin="missing";
        CHECK(!MaterialGraph::Save(path,invalid,&error)); CHECK(FileSystem::ReadBinaryFile(path)==bytes);
        MaterialGraphDocument loaded; CHECK(MaterialGraph::Load(path,loaded)); CHECK(Serialized(loaded)==Serialized(doc));
        const auto live=Serialized(loaded);
        CHECK(!MaterialGraph::Load(Workspace/"missing.kiteasset",loaded,&error)); CHECK(error.Code=="MG_IO"); CHECK(Serialized(loaded)==live);
        auto badPath=Workspace/"bad.kiteasset";
        CHECK(FileSystem::WriteTextFileAtomically(badPath,"# KiteFileIdentity: 99 123\nMaterial {}\n"));
        CHECK(!MaterialGraph::Load(badPath,loaded,&error)); CHECK(error.Code=="MG_IDENTITY" && Serialized(loaded)==live);
        CHECK(!MaterialGraph::Save(badPath,doc,&error)); CHECK(FileSystem::ReadTextFile(badPath).find("99 123")!=std::string::npos);
        auto directory=Workspace/"directory.kiteasset"; std::filesystem::create_directories(directory);
        CHECK(!MaterialGraph::Save(directory,doc,&error)); CHECK(std::filesystem::is_directory(directory));
#ifdef _WIN32
        HANDLE lock=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        CHECK(lock!=INVALID_HANDLE_VALUE);
        const bool saved=MaterialGraph::Save(path,doc,&error); CloseHandle(lock);
        CHECK(!saved && error.Code=="MG_IO" && FileSystem::ReadBinaryFile(path)==bytes);
#endif
        for (const auto& entry:std::filesystem::directory_iterator(Workspace)) {
            const auto extension=entry.path().extension();
            CHECK(extension!=".meta" && extension!=".uid" && extension!=".import" && extension!=".kiteregistry");
        }
        return true;
    }

    bool PackagedLoad() {
        auto doc=Sample(); auto text=Serialized(doc);
        const auto package=Workspace/"Graph.kitepak";
        PackageWriter writer; CHECK(writer.Begin(package));
        CHECK(writer.AddData("materials/Graph.kiteasset",text.data(),text.size(),Kite::UUID(doc.Identity)));
        CHECK(writer.Finish());
        FileSystem::SetAssetDirectory(Workspace/"absent-assets"); CHECK(FileSystem::MountPackage(package));
        struct Unmount { ~Unmount(){FileSystem::UnmountPackage();} } unmount;
        MaterialGraphDocument loaded; CHECK(MaterialGraph::Load("materials/Graph.kiteasset",loaded));
        CHECK(loaded.Identity==doc.Identity && Key(loaded)==Key(doc));
        return true;
    }

    bool ExpandedAuthoringNodes() {
        const auto& builtins = MaterialNodeRegistry::Builtins();
        for (const char* type : {
                 "InputUV", "ParameterRef", "Constant", "Multiply", "Add", "Subtract",
                 "OneMinus", "Clamp", "Power", "Lerp", "Split", "Combine",
                 "TilingAndOffset", "SampleTexture2D", "UnpackNormal", "BlendNormal",
                 "Fresnel", "PBRMasterOutput"}) {
            CHECK(builtins.Find(type) != nullptr);
        }

        auto makeNode = [](uint64_t id, std::string type,
                           std::vector<MaterialGraphPin> inputs = {},
                           std::vector<MaterialGraphPin> outputs = {},
                           std::vector<MaterialNodeProperty> props = {}) {
            MaterialGraphNode node;
            node.ID = id;
            node.Type = std::move(type);
            node.Inputs = std::move(inputs);
            node.Outputs = std::move(outputs);
            node.Properties = std::move(props);
            return node;
        };

        // Constant validation: scalar and vector round-trips plus mismatch/invalid checks.
        for (const auto& val : std::vector<MaterialValue>{
                 {MaterialValueType::Float, {0.5f}},
                 {MaterialValueType::Float2, {0.25f, 0.75f}},
                 {MaterialValueType::Float3, {0.1f, 0.2f, 0.3f}},
                 {MaterialValueType::Float4, {0.1f, 0.2f, 0.3f, 0.4f}}}) {
            auto doc = MaterialGraph::Create("ConstantWidths");
            doc.Nodes.push_back(makeNode(2, "Constant", {},
                {{"value", val.Type, {}, {}}},
                {{"value", val, {}}}));
            if (val.Type == MaterialValueType::Float) {
                doc.Connections.push_back({{2, "value"}, {1, "Roughness"}, {}});
            } else if (val.Type == MaterialValueType::Float3) {
                doc.Connections.push_back({{2, "value"}, {1, "BaseColor"}, {}});
            }
            MaterialGraphIR ir;
            CHECK(MaterialGraph::Validate(doc, ir));
            MaterialGraphDocument parsed;
            CHECK(MaterialGraph::Parse(Serialized(doc), parsed));
            CHECK(Serialized(parsed) == Serialized(doc));
            CHECK(Key(parsed) == ir.SemanticKey);
        }

        // Reject mismatched Constant value vs output pin type and missing Constant value.
        {
            auto bad = MaterialGraph::Create("BadConstant");
            bad.Nodes.push_back(makeNode(2, "Constant", {},
                {{"value", MaterialValueType::Float3, {}, {}}},
                {{"value", MaterialValue{MaterialValueType::Float2, {1.0f, 2.0f}}, {}}}));
            MaterialGraphIR ir;
            MaterialGraphDiagnostic err;
            CHECK(!MaterialGraph::Validate(bad, ir, &err) && err.Code == "MG_PROPERTY");

            bad.Nodes.back().Properties.clear();
            CHECK(!MaterialGraph::Validate(bad, ir, &err) && err.Code == "MG_PROPERTY");

            std::string badText =
                "# KiteFileIdentity: 1 9988776655\n"
                "Material {\n"
                "    schemaVersion: 1\n"
                "    name: \"BadConstScalar\"\n"
                "    type: \"Graph\"\n"
                "    shadingModel: \"DefaultLit\"\n"
                "    surfaceType: \"Opaque\"\n"
                "    cullMode: \"Back\"\n"
                "    depthWrite: true\n"
                "    Parameters {}\n"
                "    Graph {\n"
                "        Node {\n"
                "            id: 1\n"
                "            type: \"PBRMasterOutput\"\n"
                "            editorPos: [0, 0]\n"
                "            inputs {\n"
                "                Pin { name: \"BaseColor\", type: \"Float3\", default: [1, 1, 1] }\n"
                "                Pin { name: \"Metallic\", type: \"Float\", default: 0 }\n"
                "                Pin { name: \"Roughness\", type: \"Float\", default: 0.5 }\n"
                "                Pin { name: \"Normal\", type: \"Float3\", default: [0, 0, 1] }\n"
                "                Pin { name: \"Emission\", type: \"Float3\", default: [0, 0, 0] }\n"
                "                Pin { name: \"AO\", type: \"Float\", default: 1 }\n"
                "            }\n"
                "        }\n"
                "        Node {\n"
                "            id: 2\n"
                "            type: \"Constant\"\n"
                "            editorPos: [-200, 0]\n"
                "            properties { value: [1.0] }\n"
                "            outputs { Pin { name: \"value\", type: \"Float\" } }\n"
                "        }\n"
                "        Connections {}\n"
                "    }\n"
                "}\n";
            MaterialGraphDocument unused;
            CHECK(!MaterialGraph::Parse(badText, unused, &err) && err.Code == "MG_VALUE");
        }

        // Full expanded graph exercising all 11 new authoring nodes + scalar splat promotions.
        auto doc = MaterialGraph::Create("ExpandedAuthoringSet");
        doc.Parameters.push_back({"Tint", {MaterialValueType::Float3, {0.8f, 0.6f, 0.4f}}, {}});
        doc.Parameters.push_back({"Bias", {MaterialValueType::Float, {0.1f}}, {}});

        doc.Nodes.push_back(makeNode(2, "InputUV", {}, {{"uv", MaterialValueType::Float2, {}, {}}}));
        doc.Nodes.push_back(makeNode(3, "Constant", {},
            {{"value", MaterialValueType::Float2, {}, {}}},
            {{"value", MaterialValue{MaterialValueType::Float2, {2.0f, 3.0f}}, {}}}));
        doc.Nodes.push_back(makeNode(4, "Constant", {},
            {{"value", MaterialValueType::Float2, {}, {}}},
            {{"value", MaterialValue{MaterialValueType::Float2, {0.25f, 0.5f}}, {}}}));
        doc.Nodes.push_back(makeNode(5, "TilingAndOffset",
            {{"uv", MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, {0.0f, 0.0f}}, {}},
             {"tiling", MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, {1.0f, 1.0f}}, {}},
             {"offset", MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, {0.0f, 0.0f}}, {}}},
            {{"uv", MaterialValueType::Float2, {}, {}}}));
        doc.Nodes.push_back(makeNode(6, "Split",
            {{"in", MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, {0.0f, 0.0f}}, {}}},
            {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}}));
        doc.Nodes.push_back(makeNode(7, "OneMinus",
            {{"x", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}}},
            {{"result", MaterialValueType::Float, {}, {}}}));
        doc.Nodes.push_back(makeNode(8, "ParameterRef", {}, {{"value", MaterialValueType::Float, {}, {}}}, {}));
        doc.Nodes.back().Attributes = {{"parameter", std::string("Bias"), {}}};
        doc.Nodes.push_back(makeNode(9, "ParameterRef", {}, {{"value", MaterialValueType::Float3, {}, {}}}, {}));
        doc.Nodes.back().Attributes = {{"parameter", std::string("Tint"), {}}};
        doc.Nodes.push_back(makeNode(10, "Add",
            {{"a", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}}, {}},
             {"b", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}}},
            {{"result", MaterialValueType::Float3, {}, {}}}));
        doc.Nodes.push_back(makeNode(11, "Subtract",
            {{"a", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}}, {}},
             {"b", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}}},
            {{"result", MaterialValueType::Float3, {}, {}}}));
        doc.Nodes.push_back(makeNode(12, "Power",
            {{"base", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}}, {}},
             {"exponent", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}}, {}}},
            {{"result", MaterialValueType::Float3, {}, {}}}));
        doc.Nodes.push_back(makeNode(13, "Clamp",
            {{"x", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}}, {}},
             {"min", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}}, {}},
             {"max", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}}, {}}},
            {{"result", MaterialValueType::Float3, {}, {}}}));
        doc.Nodes.push_back(makeNode(14, "Combine",
            {{"r", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}},
             {"g", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}},
             {"b", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}},
             {"a", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {0.0f}}, {}}},
            {{"rgba", MaterialValueType::Float4, {}, {}},
             {"rgb", MaterialValueType::Float3, {}, {}},
             {"rg", MaterialValueType::Float2, {}, {}}}));
        doc.Nodes.push_back(makeNode(15, "BlendNormal",
            {{"base", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}}, {}},
             {"detail", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}}, {}},
             {"strength", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {1.0f}}, {}}},
            {{"normal", MaterialValueType::Float3, {}, {}}}));
        doc.Nodes.push_back(makeNode(16, "Fresnel",
            {{"normal", MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}}, {}},
             {"power", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {5.0f}}, {}}},
            {{"result", MaterialValueType::Float, {}, {}}}));

        doc.Connections = {
            {{2, "uv"}, {5, "uv"}, {}},
            {{3, "value"}, {5, "tiling"}, {}},
            {{4, "value"}, {5, "offset"}, {}},
            {{5, "uv"}, {6, "in"}, {}},
            {{6, "r"}, {7, "x"}, {}},
            {{9, "value"}, {10, "a"}, {}},
            {{8, "value"}, {10, "b"}, {}},
            {{10, "result"}, {11, "a"}, {}},
            {{7, "result"}, {11, "b"}, {}},
            {{11, "result"}, {12, "base"}, {}},
            {{7, "result"}, {12, "exponent"}, {}}, // ScalarSplat Float -> Float3
            {{12, "result"}, {13, "x"}, {}},
            {{8, "value"}, {13, "min"}, {}}, // ScalarSplat Float -> Float3
            {{6, "r"}, {14, "r"}, {}},
            {{6, "g"}, {14, "g"}, {}},
            {{7, "result"}, {14, "b"}, {}},
            {{14, "rgb"}, {15, "detail"}, {}},
            {{15, "normal"}, {16, "normal"}, {}},
            {{15, "normal"}, {1, "Normal"}, {}},
            {{13, "result"}, {1, "BaseColor"}, {}},
            {{16, "result"}, {1, "Roughness"}, {}},
        };

        MaterialGraphIR ir;
        CHECK(MaterialGraph::Validate(doc, ir));
        CHECK(ir.Parameters.size() == 2);
        const auto text = Serialized(doc);
        MaterialGraphDocument roundtrip;
        CHECK(MaterialGraph::Parse(text, roundtrip));
        CHECK(Serialized(roundtrip) == text);
        CHECK(Key(roundtrip) == ir.SemanticKey);

        // Changing Constant literal updates SemanticKey.
        auto edited = roundtrip;
        std::get<MaterialValue>(edited.Nodes[2].Properties[0].Value).Components[0] = 4.0f;
        CHECK(Key(edited) != ir.SemanticKey);
        return true;
    }

    bool SessionHistoryAndPersistence() {
        MaterialGraphSession session;
        CHECK(!session.IsDirty());
        CHECK(!session.CanSave());
        CHECK(!session.CanUndo() && !session.CanRedo());
        CHECK(session.WorkingRevision() == 0 && session.SavedRevision() == 0);
        CHECK(session.Document().Nodes.size() == 1 && session.Document().Nodes[0].Type == "PBRMasterOutput");

        const auto initialSemantic = Key(session.Document());

        // Polymorphic Add + Constant + ParameterRef + connection adaptation.
        CHECK(session.AddParameter("Tint", MaterialValue{MaterialValueType::Float3, {0.2f, 0.4f, 0.8f}}));
        const uint64_t tintID = session.AddNode("ParameterRef", {100.0f, 50.0f}, std::nullopt, {},
                                                {{"parameter", std::string("Tint"), {}}});
        CHECK(tintID != 0);
        const uint64_t addID = session.AddNode("Add", {300.0f, 50.0f});
        CHECK(addID != 0);
        CHECK(session.ConnectPins({tintID, "value"}, {addID, "a"}));
        CHECK(session.ConnectPins({addID, "result"}, {1, "BaseColor"}));

        const auto* adaptedAdd = session.FindNode(addID);
        CHECK(adaptedAdd && adaptedAdd->Outputs[0].Type == MaterialValueType::Float3);
        const auto postWireSemantic = Key(session.Document());
        CHECK(postWireSemantic != initialSemantic);

        // Drag coalescing: multiple position updates collapse into one undo step and preserve SemanticKey.
        const auto undoBeforeDrag = session.History().UndoCount();
        const auto revBeforeDrag = session.WorkingRevision();
        session.BeginDrag("Move Chain");
        CHECK(session.SetNodePosition(tintID, {120.0f, 80.0f}));
        CHECK(session.SetNodePosition(addID, {340.0f, 80.0f}));
        CHECK(session.SetNodePosition(tintID, {160.0f, 110.0f}));
        CHECK(session.History().UndoCount() == undoBeforeDrag);
        CHECK(session.CommitDrag());
        CHECK(session.History().UndoCount() == undoBeforeDrag + 1);
        CHECK(session.WorkingRevision() > revBeforeDrag);
        CHECK(Key(session.Document()) == postWireSemantic);

        // Cancelled drag reverts position cleanly with no undo entry.
        session.BeginDrag("Cancelled Move");
        CHECK(session.SetNodePosition(tintID, {999.0f, 999.0f}));
        CHECK(session.CancelTransaction());
        CHECK(session.FindNode(tintID)->EditorPosition[0] == 160.0f);
        CHECK(session.History().UndoCount() == undoBeforeDrag + 1);

        // Cycle, incompatible type, and deleting surface output fail cleanly without mutating working state.
        MaterialGraphDiagnostic diag;
        const auto revBeforeInvalid = session.WorkingRevision();
        const auto historyBeforeInvalid = session.History().UndoCount();
        CHECK(!session.ConnectPins({addID, "result"}, {addID, "b"}, true, &diag) && diag.Code == "MG_CYCLE");
        const uint64_t uvID = session.AddNode("InputUV", {100.0f, 200.0f});
        CHECK(uvID != 0);
        CHECK(!session.ConnectPins({uvID, "uv"}, {1, "Roughness"}, true, &diag) && !diag.Code.empty());
        const uint64_t masterID = 1;
        CHECK(!session.RemoveNodes(std::span{&masterID, 1}, &diag) && diag.Code == "MG_OUTPUT");
        CHECK(session.WorkingRevision() == revBeforeInvalid + 1); // only uvID AddNode succeeded

        // Undo drags back, redo restores, then branching clears stale redo.
        CHECK(session.Undo()); // removes InputUV
        CHECK(session.WorkingRevision() == revBeforeInvalid);
        CHECK(!session.FindNode(uvID));
        CHECK(session.Undo()); // undoes entire coalesced drag in one step
        CHECK(session.FindNode(tintID)->EditorPosition[0] == 100.0f);
        CHECK(session.Redo());
        CHECK(session.FindNode(tintID)->EditorPosition[0] == 160.0f);
        CHECK(session.SetPinDefault(addID, "b", MaterialValue{MaterialValueType::Float, {0.25f}}));
        CHECK(!session.CanRedo());

        // First SaveAs preserves freshly allocated document Identity and writes atomic # KiteFileIdentity.
        const auto fileA = Workspace / "SessionGraphA.kiteasset";
        const uint64_t identityA = session.Document().Identity;
        CHECK(session.SaveAs(fileA, &diag));
        CHECK(!session.IsDirty() && session.CanSave());
        CHECK(session.Document().Identity == identityA);
        uint64_t diskIdentityA = 0;
        CHECK(FileSystem::ReadFileIdentity(fileA, diskIdentityA) && diskIdentityA == identityA);
        CHECK(MaterialGraphSession::InspectMaterialAssetFile(fileA) == MaterialAssetFormat::Graph);

        // Flat Material asset inspection without calling Renderer/Material::Load.
        const auto flatFile = Workspace / "FlatMat.kiteasset";
        CHECK(FileSystem::WriteTextFileAtomically(flatFile, "Material {\n    name: \"Flat\"\n    roughness: 0.5\n}\n"));
        CHECK(MaterialGraphSession::InspectMaterialAssetFile(flatFile) == MaterialAssetFormat::Flat);
        CHECK(MaterialGraphSession::InspectMaterialAssetSource("Mesh {\n}\n") == MaterialAssetFormat::Unknown);

        // Undo after Save -> branching at same history depth must report dirty.
        const auto savedPinDefault = session.FindNode(addID)->Inputs[1].Default->Components[0];
        CHECK(session.Undo());
        CHECK(session.IsDirty());
        CHECK(session.SetPinDefault(addID, "b", MaterialValue{MaterialValueType::Float, {0.75f}}));
        CHECK(session.IsDirty());
        CHECK(!session.CanRedo());
        CHECK(session.DiscardChanges());
        CHECK(!session.IsDirty());
        CHECK(session.FindNode(addID)->Inputs[1].Default->Components[0] == savedPinDefault);

        // Atomic Save failure on locked / directory target preserves file and dirty flag.
        CHECK(session.RenameParameter("Tint", "AlbedoTint"));
        CHECK(session.IsDirty());
        const auto dirTarget = Workspace / "LockedDir.kiteasset";
        std::filesystem::create_directories(dirTarget);
        CHECK(!session.SaveAs(dirTarget, &diag) && diag.Code == "MG_IO");
        CHECK(session.IsDirty() && session.FilePath() == fileA);
#ifdef _WIN32
        const std::string originalA = FileSystem::ReadTextFile(fileA);
        HANDLE lock = CreateFileW(fileA.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        const bool lockedSave = session.Save(&diag);
        CloseHandle(lock);
        CHECK(!lockedSave && session.IsDirty() && FileSystem::ReadTextFile(fileA) == originalA);
#endif
        CHECK(session.Save(&diag) && !session.IsDirty());

        // SaveAs to a new file path rotates # KiteFileIdentity UUID and keeps undo/save consistent.
        const auto fileB = Workspace / "SessionGraphB.kiteasset";
        CHECK(session.SaveAs(fileB, &diag));
        const uint64_t identityB = session.Document().Identity;
        CHECK(identityB != 0 && identityB != identityA);
        uint64_t diskIdentityB = 0;
        CHECK(FileSystem::ReadFileIdentity(fileB, diskIdentityB) && diskIdentityB == identityB);
        CHECK(!session.IsDirty());
        CHECK(session.SetNodePosition(tintID, {220.0f, 140.0f}));
        CHECK(session.IsDirty());
        CHECK(session.Undo());
        CHECK(session.Document().Identity == identityB);
        CHECK(session.Save(&diag)); // Must preserve identityB without conflict

        // Reopen fileB cleanly in a fresh session.
        MaterialGraphSession reopened;
        CHECK(reopened.OpenDocument(fileB, &diag));
        CHECK(!reopened.IsDirty() && reopened.Document().Identity == identityB);
        CHECK(reopened.FindParameter("AlbedoTint") && !reopened.FindParameter("Tint"));
        return true;
    }

    bool CoatAnisotropyAndSignaturePromotion() {
        MaterialGraphSession session;
        session.NewDocument("MatD1CoatAniso");
        CHECK(session.FindNode(1)->Inputs.size() == 6);

        // Auto-promotes 6-pin PBRMasterOutput -> 10-pin Coat & Anisotropy when setting/connecting Clearcoat.
        const uint64_t coatID = session.AddNode("Constant", {200.0f, 120.0f});
        CHECK(session.SetNodeProperty(coatID, "value", MaterialValue{MaterialValueType::Float, {0.9f}}));
        CHECK(session.ConnectPins({coatID, "value"}, {1, "Clearcoat"}));
        CHECK(session.FindNode(1)->Inputs.size() == 10);
        CHECK(session.SetPinDefault(1, "ClearcoatRoughness", MaterialValue{MaterialValueType::Float, {0.15f}}));
        CHECK(session.SetPinDefault(1, "Anisotropy", MaterialValue{MaterialValueType::Float, {0.8f}}));
        CHECK(session.SetPinDefault(1, "AnisotropyRotation", MaterialValue{MaterialValueType::Float, {0.25f}}));

        // Further auto-promotes 10-pin -> 17-pin Extended signature when SheenColor is set.
        CHECK(session.SetPinDefault(1, "SheenColor", MaterialValue{MaterialValueType::Float3, {0.4f, 0.2f, 0.8f}}));
        CHECK(session.FindNode(1)->Inputs.size() == 17);
        CHECK(session.Undo()); // reverts SheenColor
        CHECK(session.Undo()); // reverts AnisotropyRotation
        CHECK(session.FindNode(1)->Inputs.size() == 10);

        MaterialHLSLSource hlsl;
        MaterialGraphDiagnostic diag;
        CHECK(MaterialGraphHLSL::Lower(session.Document(), hlsl, &diag));
        CHECK(hlsl.SurfaceFunction.find("surface.Clearcoat =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.ClearcoatRoughness =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.Anisotropy =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.AnisotropyRotation =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.FeatureFlags |= 8u") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.FeatureFlags |= 16u") != std::string::npos);

        // Explicit SetNodeSignature down to Core fails only if optional Clearcoat wire would break, succeeds after disconnect.
        CHECK(!session.SetNodeSignature(1, 0, &diag));
        CHECK(session.DisconnectInput({1, "Clearcoat"}));
        CHECK(session.SetNodeSignature(1, 0, &diag));
        CHECK(session.FindNode(1)->Inputs.size() == 6);
        return true;
    }

    bool TransparentCutoutAdditiveAndOpticalDiagnostics() {
        MaterialGraphSession session;
        session.NewDocument("MatD3SurfaceAndOptical");

        // Setting Opacity / RefractionStrength / Thickness / RefractionTint promotes PBRMasterOutput to Signature 4 (21 pins).
        CHECK(session.SetPinDefault(1, "Opacity", MaterialValue{MaterialValueType::Float, {0.25f}}));
        CHECK(session.FindNode(1)->Inputs.size() == 21);
        CHECK(session.SetPinDefault(1, "RefractionStrength", MaterialValue{MaterialValueType::Float, {1.0f}}));
        CHECK(session.SetPinDefault(1, "Thickness", MaterialValue{MaterialValueType::Float, {0.8f}}));
        CHECK(session.SetPinDefault(1, "RefractionTint", MaterialValue{MaterialValueType::Float3, {0.8f, 0.95f, 1.0f}}));
        CHECK(session.SetPinDefault(1, "AbsorptionColor", MaterialValue{MaterialValueType::Float3, {0.6f, 0.1f, 0.1f}}));
        CHECK(session.SetPinDefault(1, "IOR", MaterialValue{MaterialValueType::Float, {1.52f}}));
        CHECK(session.SetPinDefault(1, "Dispersion", MaterialValue{MaterialValueType::Float, {0.4f}}));

        auto hasWarn = [](const MaterialHLSLSource& src, std::string_view code) {
            for (const auto& w : src.Warnings) if (w.Code == code) return true;
            return false;
        };

        // Opaque / Cutout / Additive authoring optical refraction/absorption/dispersion emit explicit warnings.
        MaterialGraphDiagnostic diag;
        MaterialHLSLSource hlsl;
        for (const char* nonTrans : {"Opaque", "Cutout", "Additive"}) {
            MaterialGraphDocumentSettings s{session.Document().Name, "DefaultLit", nonTrans, "Back", true};
            CHECK(session.SetDocumentSettings(s, &diag));
            CHECK(MaterialGraphHLSL::Lower(session.Document(), hlsl, &diag));
            CHECK(hasWarn(hlsl, "MG_UNSUPPORTED_OPAQUE_ABSORPTION"));
            CHECK(hasWarn(hlsl, "MG_UNSUPPORTED_OPAQUE_DISPERSION"));
            CHECK(hasWarn(hlsl, "MG_UNSUPPORTED_OPAQUE_REFRACTION"));
            CHECK(!hlsl.UsesRefraction && !hlsl.UsesAbsorptionOrDispersion);
        }

        // Switching to Transparent clears unsupported optical warnings and activates refraction/transmission lowering.
        MaterialGraphDocumentSettings transSettings{session.Document().Name, "DefaultLit", "Transparent", "Back", false};
        CHECK(session.SetDocumentSettings(transSettings, &diag));
        CHECK(MaterialGraphHLSL::Lower(session.Document(), hlsl, &diag));
        CHECK(hlsl.Warnings.empty());
        CHECK(hlsl.UsesRefraction && hlsl.UsesAbsorptionOrDispersion);
        CHECK(hlsl.SurfaceType == "Transparent");
        CHECK(hlsl.SurfaceFunction.find("surface.SurfaceType = 2u;") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.Opacity =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.RefractionStrength =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.Thickness =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.RefractionTint =") != std::string::npos);
        CHECK(hlsl.SurfaceFunction.find("surface.FeatureFlags |= 32u") != std::string::npos);

        // Cutout lowers SurfaceType = 1u cleanly when optical refraction pins are neutral.
        CHECK(session.SetPinDefault(1, "RefractionStrength", MaterialValue{MaterialValueType::Float, {0.0f}}));
        CHECK(session.SetPinDefault(1, "AbsorptionColor", MaterialValue{MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}}));
        CHECK(session.SetPinDefault(1, "IOR", MaterialValue{MaterialValueType::Float, {1.5f}}));
        CHECK(session.SetPinDefault(1, "Dispersion", MaterialValue{MaterialValueType::Float, {0.0f}}));
        MaterialGraphDocumentSettings cutoutSettings{session.Document().Name, "DefaultLit", "Cutout", "None", true};
        CHECK(session.SetDocumentSettings(cutoutSettings, &diag));
        CHECK(MaterialGraphHLSL::Lower(session.Document(), hlsl, &diag));
        CHECK(hlsl.Warnings.empty() && hlsl.SurfaceType == "Cutout");
        CHECK(hlsl.SurfaceFunction.find("surface.SurfaceType = 1u;") != std::string::npos);
        return true;
    }

    bool ParticleContextNodes() {
        const auto& builtins = MaterialNodeRegistry::Builtins();
        for (const char* type : {
                 "ParticleColor", "ParticleAge", "ParticleVelocity", "ParticleRandom",
                 "ParticleCustomData", "FlipbookUV", "SoftParticleFade", "CameraDistanceFade"}) {
            CHECK(builtins.Find(type) != nullptr);
        }

        auto doc = MaterialGraph::Create("ParticleContextNodesRoundtrip");
        doc.Identity = 3141592653589793ULL;
        doc.SurfaceType = "Transparent";
        doc.CullMode = "None";
        doc.DepthWrite = false;

        auto addNode = [&](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                           std::vector<MaterialGraphPin> outputs) {
            MaterialGraphNode n;
            n.ID = id; n.Type = std::move(type);
            n.Inputs = std::move(inputs); n.Outputs = std::move(outputs);
            doc.Nodes.push_back(std::move(n));
        };
        auto pinF = [](std::string name, float v) -> MaterialGraphPin {
            return {std::move(name), MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {v}}, {}};
        };

        addNode(2, "ParticleColor", {},
            {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"a", MaterialValueType::Float, {}, {}}});
        addNode(3, "ParticleAge", {},
            {{"age", MaterialValueType::Float2, {}, {}}, {"normalized", MaterialValueType::Float, {}, {}}, {"seconds", MaterialValueType::Float, {}, {}}});
        addNode(4, "ParticleVelocity", {},
            {{"velocity", MaterialValueType::Float4, {}, {}}, {"xyz", MaterialValueType::Float3, {}, {}}, {"speed", MaterialValueType::Float, {}, {}}});
        addNode(5, "ParticleRandom", {}, {{"random", MaterialValueType::Float4, {}, {}}});
        addNode(6, "ParticleCustomData", {}, {{"data", MaterialValueType::Float4, {}, {}}});
        addNode(7, "FlipbookUV", {},
            {{"uv0", MaterialValueType::Float2, {}, {}}, {"uv1", MaterialValueType::Float2, {}, {}}, {"blend", MaterialValueType::Float, {}, {}}});
        addNode(8, "SoftParticleFade", {pinF("depthDistance", 0.5f)}, {{"fade", MaterialValueType::Float, {}, {}}});
        addNode(9, "CameraDistanceFade",
            {pinF("nearStart", 0.2f), pinF("nearEnd", 1.0f), pinF("farStart", 50.0f), pinF("farEnd", 100.0f)},
            {{"fade", MaterialValueType::Float, {}, {}}});

        // Promote output to include Opacity and connect particle channels cleanly.
        const auto* masterDef = builtins.Find("PBRMasterOutput");
        doc.Nodes[0].Inputs.clear();
        for (const auto& pin : masterDef->Signatures.back().Inputs) {
            doc.Nodes[0].Inputs.push_back({pin.Name, *pin.Type, pin.Default, {}});
        }
        addNode(10, "Multiply",
            {{ "a", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {1.0f}}, {} },
             { "b", MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {1.0f}}, {} }},
            {{ "result", MaterialValueType::Float, {}, {} }});
        doc.Connections = {
            {{2, "rgb"}, {1, "BaseColor"}, {}},
            {{8, "fade"}, {10, "a"}, {}},
            {{9, "fade"}, {10, "b"}, {}},
            {{10, "result"}, {1, "Opacity"}, {}},
            {{3, "normalized"}, {1, "Metallic"}, {}},
            {{4, "xyz"}, {1, "Emission"}, {}}
        };

        MaterialGraphIR ir;
        MaterialGraphDiagnostic err;
        CHECK(MaterialGraph::Validate(doc, ir, &err));
        const std::string text = Serialized(doc);
        MaterialGraphDocument parsed;
        CHECK(MaterialGraph::Parse(text, parsed, &err));
        CHECK(Serialized(parsed) == text);
        CHECK(Key(parsed) == ir.SemanticKey);
        return true;
    }
}

int main(int argc,char** argv) {
    if(argc!=3) {std::cerr<<"Expected fixture and writable build workspace\n";return 2;}
    Fixture=Kite::FileSystem::ReadTextFile(std::filesystem::u8path(argv[1]));
    Workspace=std::filesystem::u8path(argv[2])/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(Workspace);
    Kite::FileSystem::SetAssetDirectory(Workspace);
    const std::vector<std::pair<const char*,std::function<bool()>>> cases={
        {"approved example",ApprovedExample},{"line wrapping and escapes",LineWrappingAndEscapes},
        {"AssetDSL consumers",DSLRegression},{"syntax failure rollback",SyntaxFailures},{"schema rejection",SchemaFailures},
        {"graph rejection and IR rollback",GraphFailures},{"defaults and unused preservation",DefaultsAndUnusedData},
        {"conversions and polymorphism",ConversionsAndPolymorphism},{"resource metadata",ResourceContracts},
        {"canonical IR",CanonicalIR},{"numeric precision and locale",NumericRoundTrips},
        {"registered node extension",RegisteredNodeExtension},{"invalid node definitions",RegistryRejectsInvalidDefinitions},
        {"identity-safe persistence rollback",PersistenceAndRollback},{"packaged native load",PackagedLoad},
        {"expanded authoring nodes",ExpandedAuthoringNodes},
        {"session history and atomic persistence",SessionHistoryAndPersistence},
        {"coat anisotropy and signature promotion",CoatAnisotropyAndSignaturePromotion},
        {"transparent cutout additive and optical diagnostics",TransparentCutoutAdditiveAndOpticalDiagnostics},
        {"particle context nodes",ParticleContextNodes}};
    unsigned failures=0;
    for(const auto& [name,run]:cases) {
        try {if(run()) std::cout<<"PASS "<<name<<"\n";else {++failures;std::cerr<<"FAIL "<<name<<"\n";}}
        catch(const std::exception& e){++failures;std::cerr<<"FAIL "<<name<<": "<<e.what()<<"\n";}
    }
    std::cout<<cases.size()-failures<<"/"<<cases.size()<<" passed\n";
    return failures?1:0;
}
