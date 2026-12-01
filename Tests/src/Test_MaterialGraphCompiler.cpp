#include "TestWorkspace.hpp"
#include "MaterialGraphTestDraw.hpp"
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <cmath>
#include <Kite/LightingComponents.hpp>

#define CHECK(value) do { if(!(value)) {std::cerr<<"FAIL "<<__LINE__<<": " #value "\n";return false;} } while(0)
namespace {
    using namespace Kite;
    using namespace Kite::RHI;
    std::string Fixture;
    std::filesystem::path Workspace;

    // Tiny deterministic fixture/capture encoder: PNG RGBA8, filter 0, uncompressed
    // DEFLATE blocks. Uses production CRC32 and atomic writes, no new vendor library.
    bool WritePNG(const std::filesystem::path& path,uint32_t width,uint32_t height,const std::vector<uint8_t>& rgba) {
        if(!width||!height||uint64_t(width)*height*4!=rgba.size())return false;
        std::vector<uint8_t> png{137,80,78,71,13,10,26,10};
        auto big=[](std::vector<uint8_t>& bytes,uint32_t value){for(int shift:{24,16,8,0})bytes.push_back(static_cast<uint8_t>(value>>shift));};
        auto chunk=[&](const char* type,const std::vector<uint8_t>& data) {
            big(png,static_cast<uint32_t>(data.size()));const auto start=png.size();
            png.insert(png.end(),type,type+4);png.insert(png.end(),data.begin(),data.end());
            big(png,PackageWriter::CalculateCRC32(png.data()+start,png.size()-start));
        };
        std::vector<uint8_t> header;big(header,width);big(header,height);header.insert(header.end(),{8,6,0,0,0});chunk("IHDR",header);
        std::vector<uint8_t> raw;
        for(uint32_t y=0;y<height;++y){raw.push_back(0);raw.insert(raw.end(),rgba.begin()+size_t(y)*width*4,rgba.begin()+size_t(y+1)*width*4);}
        std::vector<uint8_t> zlib{0x78,0x01};
        for(size_t offset=0;offset<raw.size();) {
            const auto length=static_cast<uint16_t>(std::min<size_t>(65535,raw.size()-offset));const auto inverse=static_cast<uint16_t>(~length);
            zlib.push_back(offset+length==raw.size()?1:0);
            zlib.insert(zlib.end(),{static_cast<uint8_t>(length),static_cast<uint8_t>(length>>8),static_cast<uint8_t>(inverse),static_cast<uint8_t>(inverse>>8)});
            zlib.insert(zlib.end(),raw.begin()+offset,raw.begin()+offset+length);offset+=length;
        }
        uint32_t a=1,b=0;for(auto value:raw){a=(a+value)%65521;b=(b+a)%65521;}big(zlib,(b<<16)|a);
        chunk("IDAT",zlib);chunk("IEND",{});
        return FileSystem::WriteBinaryFileAtomically(path,png.data(),png.size());
    }

    MaterialGraphDocument Sample() {
        MaterialGraphDocument doc;MaterialGraphDiagnostic error;
        if(!MaterialGraph::Parse(Fixture,doc,&error))throw std::runtime_error(error.Code+": "+error.Message);
        return doc;
    }
    std::string& Property(MaterialGraphNode& node,const std::string& name,bool attribute=false) {
        auto& properties=attribute?node.Attributes:node.Properties;
        for(auto& p:properties)if(p.Name==name)return std::get<std::string>(p.Value);
        throw std::runtime_error("Missing fixture property");
    }
    bool Compile(const MaterialGraphDocument& doc,RHIShaderFormat format,CompiledMaterialGraphProgram& program) {
        MaterialGraphDiagnostic error;
        if(!MaterialGraphProgram::Compile(doc,format,program,&error)) {std::cerr<<error.Code<<" node "<<error.NodeID<<": "<<error.Message<<"\n";return false;}
        return true;
    }
    bool CompilerPolicy() {
        CHECK(!RHIDevice::Get().IsInitialized());
        auto sample=Sample();MaterialGraphDiagnostic error;
        for(auto format:{RHIShaderFormat::DXIL,RHIShaderFormat::SPIRV}) {
            CompiledMaterialGraphProgram program;CHECK(Compile(sample,format,program));
            CHECK(program.Vertex.IsValid()&&program.Fragment.IsValid()&&program.NormalFragment.IsValid());
            CHECK(program.Vertex.Format==format&&program.Fragment.Format==format&&program.NormalFragment.Format==format);
            CHECK(program.Graph.Parameters.size()==5&&program.Graph.Textures.size()==2&&program.DefaultProperties.size()==7);
            CHECK(program.Reflection.FindConstantBuffer("EngineObject")&&program.Reflection.FindConstantBuffer("MaterialParameters"));
            auto editableReflection=program.Reflection;
            StripMaterialSurfaceEngineBindings(editableReflection);
            const auto declared=ShaderPropertyParser::ParseFromHLSL(program.HLSL,&editableReflection);
            const auto plan=BuildMaterialBindingPlan(editableReflection,{},declared);
            CHECK(std::holds_alternative<MaterialBindingPlan>(plan));
            const auto& bindings=std::get<MaterialBindingPlan>(plan);
            CHECK(bindings.Textures.size()==2&&bindings.Samplers.size()==2);
            for (const auto& buffer : editableReflection.ConstantBuffers) CHECK(!IsMaterialSurfaceEngineBuffer(buffer));
            const auto* visibility=program.Reflection.FindResource("u_ForwardOcclusion");
            CHECK(visibility&&IsMaterialSurfaceEngineResource(*visibility));
            auto wrongAddress=*visibility;wrongAddress.BindPoint=3;
            CHECK(!IsMaterialSurfaceEngineResource(wrongAddress));
            for(const auto& texture:bindings.Textures)CHECK(texture.Role==TextureRole::Color);
            for(const auto& sampler:bindings.Samplers)CHECK(sampler.Policy==ShaderSamplerPolicy::LinearRepeat);
            uint32_t magic=0;std::memcpy(&magic,program.Fragment.Data.data(),sizeof(magic));
            CHECK(format==RHIShaderFormat::SPIRV?magic==0x07230203:magic==0x43425844);
            CHECK(program.SkinnedVertex.IsValid()&&program.SkinnedVertex.Format==format);
            const auto* skinCB=program.SkinnedReflection.FindConstantBuffer("SkinnedDrawConstants");
            const auto* skinPalette=program.SkinnedReflection.FindResource("g_SkinBonePalette");
            CHECK(skinCB&&skinCB->Space==0&&skinCB->BindPoint==10&&skinCB->Size==16&&IsMaterialSurfaceEngineBuffer(*skinCB));
            CHECK(skinPalette&&skinPalette->Space==6&&skinPalette->BindPoint==0&&
                  skinPalette->Type==RHIResourceType::StructuredBuffer&&IsMaterialSurfaceEngineResource(*skinPalette));
            CHECK(!program.Reflection.FindConstantBuffer("SkinnedDrawConstants")&&
                  !program.Reflection.FindResource("g_SkinBonePalette"));
            {
                auto hasSemantic=[](const RHIShaderReflection& r, std::string_view name) {
                    return std::any_of(r.VertexInputs.begin(),r.VertexInputs.end(),[&](const auto& attr){
                        return attr.SemanticName==name;
                    });
                };
                CHECK(hasSemantic(program.SkinnedReflection,"BLENDINDICES")&&
                      hasSemantic(program.SkinnedReflection,"BLENDWEIGHT"));
                CHECK(!hasSemantic(program.Reflection,"BLENDINDICES")&&
                      !hasSemantic(program.Reflection,"BLENDWEIGHT"));
                std::string engineDiag;
                CHECK(ValidateMaterialSurfaceEngineBuffers(program.SkinnedReflection,engineDiag));
                auto skinnedEditable=program.SkinnedReflection;
                StripMaterialSurfaceEngineBindings(skinnedEditable);
                for (const auto& buffer : skinnedEditable.ConstantBuffers) CHECK(!IsMaterialSurfaceEngineBuffer(buffer));
                for (const auto& resource : skinnedEditable.Resources) CHECK(!IsMaterialSurfaceEngineResource(resource));
                CHECK(!skinnedEditable.FindConstantBuffer("SkinnedDrawConstants")&&
                      !skinnedEditable.FindResource("g_SkinBonePalette"));
                skinnedEditable.VertexInputs=editableReflection.VertexInputs;
                const auto skinnedPlan=BuildMaterialBindingPlan(skinnedEditable,{},declared);
                CHECK(std::holds_alternative<MaterialBindingPlan>(skinnedPlan));
                const auto& skinnedBindings=std::get<MaterialBindingPlan>(skinnedPlan);
                CHECK(skinnedBindings.Buffers==bindings.Buffers&&
                      skinnedBindings.Uniforms==bindings.Uniforms&&
                      skinnedBindings.Textures==bindings.Textures&&
                      skinnedBindings.Samplers==bindings.Samplers&&
                      skinnedBindings.PropertySchema==bindings.PropertySchema);
            }
        }
        MaterialHLSLSource original;CHECK(MaterialGraphHLSL::Lower(sample,original));
        auto moved=sample;for(auto& node:moved.Nodes)node.EditorPosition={1,2};moved.Name="Renamed";
        std::reverse(moved.Nodes.begin(),moved.Nodes.end());std::reverse(moved.Connections.begin(),moved.Connections.end());
        MaterialHLSLSource second;CHECK(MaterialGraphHLSL::Lower(moved,second));
        CHECK(original.Declarations==second.Declarations&&original.SurfaceFunction==second.SurfaceFunction&&original.SemanticKey==second.SemanticKey);
        moved=sample;moved.Parameters[2].Default.Components[0]=0.125f;
        CHECK(MaterialGraphHLSL::Lower(moved,second));
        CHECK(original.SurfaceFunction==second.SurfaceFunction&&original.Declarations==second.Declarations&&original.SemanticKey!=second.SemanticKey);
        const auto malicious=std::string("name\"; return hacked; //\n");
        sample.Parameters[1].Name=malicious;Property(sample.Nodes[1],"parameter",true)=malicious;
        CompiledMaterialGraphProgram renamed;CHECK(Compile(sample,RHIShaderFormat::DXIL,renamed));
        CHECK(renamed.HLSL.find("hacked")==std::string::npos);
        CHECK(std::any_of(renamed.Graph.Parameters.begin(),renamed.Graph.Parameters.end(),[&](const auto& p){return p.Name==malicious;}));
        auto invalid=Sample();invalid.Connections[0].From.NodeID=99999;
        renamed.HLSL="previous";renamed.Vertex.Data={1,2,3};
        CHECK(!MaterialGraphProgram::Compile(invalid,RHIShaderFormat::DXIL,renamed,&error));
        CHECK(error.Code=="MG_ENDPOINT"&&renamed.HLSL=="previous"&&renamed.Vertex.Data==std::vector<uint8_t>({1,2,3}));
        CHECK(!MaterialGraphProgram::Compile(Sample(),RHIShaderFormat::DXBC,renamed,&error)&&error.Code=="MG_SHADER_FORMAT");
        CHECK(renamed.HLSL=="previous");
        auto sampler=Sample();Property(sampler.Nodes[3],"sampler")="PointClamp";
        CHECK(MaterialGraphProgram::Compile(sampler,RHIShaderFormat::DXIL,renamed,&error));
        CHECK(renamed.Graph.Textures[0].Sampler=="PointClamp");
        auto splat=Sample();splat.Connections[9].From={10,"value"};CHECK(Compile(splat,RHIShaderFormat::SPIRV,renamed));
        {
            auto makeExpanded=[&](float blendStrength, float fresnelPower) {
                auto expanded=MaterialGraph::Create("Expanded authoring shader");
                expanded.CullMode="None";
                auto addNode=[&](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                                 std::vector<MaterialGraphPin> outputs, std::vector<MaterialNodeProperty> props={}) {
                    MaterialGraphNode node;
                    node.ID=id;
                    node.Type=std::move(type);
                    node.Inputs=std::move(inputs);
                    node.Outputs=std::move(outputs);
                    node.Properties=std::move(props);
                    expanded.Nodes.push_back(std::move(node));
                };
                auto pinF=[](std::string name, float v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {v}}, {}};
                };
                auto pinV2=[](std::string name, std::vector<float> v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, std::move(v)}, {}};
                };
                auto pinV3=[](std::string name, std::vector<float> v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, std::move(v)}, {}};
                };
                auto pinV4=[](std::string name, std::vector<float> v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float4, MaterialValue{MaterialValueType::Float4, std::move(v)}, {}};
                };
                addNode(2, "InputUV", {}, {{"uv", MaterialValueType::Float2, {}, {}}});
                addNode(3, "Constant", {}, {{"value", MaterialValueType::Float4, {}, {}}},
                        {{"value", MaterialValue{MaterialValueType::Float4, {0.25f, 0.5f, 0.75f, 1.0f}}, {}}});
                addNode(4, "Constant", {}, {{"value", MaterialValueType::Float, {}, {}}},
                        {{"value", MaterialValue{MaterialValueType::Float, {0.2f}}, {}}});
                addNode(5, "TilingAndOffset", {pinV2("uv", {0.0f, 0.0f}), pinV2("tiling", {2.0f, 2.0f}), pinV2("offset", {0.1f, 0.2f})},
                        {{"uv", MaterialValueType::Float2, {}, {}}});
                addNode(6, "Split", {pinV4("in", {0.0f, 0.0f, 0.0f, 0.0f})},
                        {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}},
                         {"b", MaterialValueType::Float, {}, {}}, {"a", MaterialValueType::Float, {}, {}}});
                addNode(7, "Combine", {pinF("r", 0.0f), pinF("g", 0.0f), pinF("b", 0.25f), pinF("a", 1.0f)},
                        {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}},
                         {"rg", MaterialValueType::Float2, {}, {}}});
                // Scalar splat promotion: Float3 (a) + Float (b) -> Float3
                addNode(8, "Add", {pinV3("a", {0.0f, 0.0f, 0.0f}), pinF("b", 0.1f)},
                        {{"result", MaterialValueType::Float3, {}, {}}});
                // Scalar splat promotion: Float (a) - Float3 (b) -> Float3
                addNode(9, "Subtract", {pinF("a", 1.0f), pinV3("b", {0.0f, 0.0f, 0.0f})},
                        {{"result", MaterialValueType::Float3, {}, {}}});
                addNode(10, "OneMinus", {pinV3("x", {0.0f, 0.0f, 0.0f})},
                        {{"result", MaterialValueType::Float3, {}, {}}});
                // Inverted Clamp bounds (min=0.8 > max=0.2) must still clamp safely to [0.2, 0.8].
                addNode(11, "Clamp", {pinV3("x", {0.0f, 0.0f, 0.0f}), pinV3("min", {0.8f, 0.8f, 0.8f}), pinV3("max", {0.2f, 0.2f, 0.2f})},
                        {{"result", MaterialValueType::Float3, {}, {}}});
                // Negative base with fractional exponent must guard via max(base, 1e-6).
                addNode(12, "Power", {pinF("base", -0.5f), pinF("exponent", 0.5f)},
                        {{"result", MaterialValueType::Float, {}, {}}});
                addNode(13, "BlendNormal",
                        {pinV3("base", {0.0f, 0.0f, 1.0f}), pinV3("detail", {0.6f, 0.0f, 0.8f}), pinF("strength", blendStrength)},
                        {{"normal", MaterialValueType::Float3, {}, {}}});
                addNode(14, "Fresnel", {pinV3("normal", {0.0f, 0.0f, 1.0f}), pinF("power", fresnelPower)},
                        {{"result", MaterialValueType::Float, {}, {}}});
                addNode(15, "Split", {pinV2("in", {0.0f, 0.0f})},
                        {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}});
                // Route all nodes cleanly into PBRMasterOutput (id=1).
                expanded.Connections = {
                    {{2, "uv"}, {5, "uv"}, {}},
                    {{5, "uv"}, {15, "in"}, {}},
                    {{15, "r"}, {1, "Metallic"}, {}},
                    {{3, "value"}, {6, "in"}, {}},
                    {{6, "r"}, {7, "r"}, {}},
                    {{6, "g"}, {7, "g"}, {}},
                    {{7, "rgb"}, {8, "a"}, {}},
                    {{4, "value"}, {8, "b"}, {}},
                    {{8, "result"}, {9, "b"}, {}},
                    {{9, "result"}, {10, "x"}, {}},
                    {{10, "result"}, {11, "x"}, {}},
                    {{11, "result"}, {1, "BaseColor"}, {}},
                    {{12, "result"}, {1, "Roughness"}, {}},
                    {{13, "normal"}, {14, "normal"}, {}},
                    {{13, "normal"}, {1, "Normal"}, {}},
                    {{14, "result"}, {1, "Emission"}, {}}
                };
                return expanded;
            };
            auto expanded=makeExpanded(1.0f, 2.0f);
            for(auto format:{RHIShaderFormat::DXIL,RHIShaderFormat::SPIRV}) {
                CompiledMaterialGraphProgram compiled;
                CHECK(Compile(expanded,format,compiled));
                CHECK(compiled.Vertex.IsValid()&&compiled.Fragment.IsValid()&&compiled.NormalFragment.IsValid());
                CHECK(compiled.HLSL.find("KiteSafeNormal")!=std::string::npos);
                CHECK(compiled.HLSL.find("KiteEvaluateWorldNormalFromTBN")!=std::string::npos);
            }
            // Mismatched Constant property type must fail cleanly without corrupting previous program output.
            auto badConst=expanded;
            auto it=std::find_if(badConst.Nodes.begin(),badConst.Nodes.end(),[](const auto& n){return n.ID==3;});
            CHECK(it!=badConst.Nodes.end());
            it->Properties[0].Value=MaterialValue{MaterialValueType::Float2, {0.1f, 0.2f}};
            CompiledMaterialGraphProgram preserved;
            preserved.HLSL="preserved";
            MaterialGraphDiagnostic constErr;
            CHECK(!MaterialGraphProgram::Compile(badConst,RHIShaderFormat::DXIL,preserved,&constErr));
            CHECK(constErr.Code=="MG_PROPERTY"&&constErr.NodeID==3&&preserved.HLSL=="preserved");

            // Layout-only drag transactions via MaterialGraphSession preserve ShaderKey & LayoutKey,
            // while changing a Constant value updates ShaderKey.
            MaterialGraphSession session;
            CHECK(session.LoadDocument(expanded));
            CompiledMaterialGraphProgram baselineProg, draggedProg, editedProg;
            CHECK(Compile(session.Document(), RHIShaderFormat::DXIL, baselineProg));
            session.BeginDrag("Move nodes");
            CHECK(session.SetNodePosition(3, {420.0f, 180.0f}));
            CHECK(session.SetNodePosition(4, {420.0f, 320.0f}));
            CHECK(session.CommitDrag());
            CHECK(Compile(session.Document(), RHIShaderFormat::DXIL, draggedProg));
            CHECK(draggedProg.ShaderKey == baselineProg.ShaderKey && draggedProg.LayoutKey == baselineProg.LayoutKey);
            CHECK(session.SetNodeProperty(4, "value", MaterialValue{MaterialValueType::Float, {0.42f}}));
            CHECK(Compile(session.Document(), RHIShaderFormat::DXIL, editedProg));
            CHECK(editedProg.ShaderKey != baselineProg.ShaderKey);
        }
        std::cout<<"PASS DXIL/SPIR-V compilation, metadata, determinism, hostile names, rollback, sampler rejection, splats, and expanded M16 nodes\n";
        CHECK(!RHIDevice::Get().IsInitialized());return true;
    }

    bool RegistryPolicy() {
        auto definitions=MaterialNodeRegistry::Builtins();auto lowerings=MaterialHLSLRegistry::Builtins();
        MaterialNodeDefinition definition;definition.Type="test.Saturate";
        definition.Signatures={{{{"color",MaterialValueType::Float3,MaterialValue{MaterialValueType::Float3,{0.2f,0.4f,0.6f}}}},{{"value",MaterialValueType::Float3,{}}}}};
        CHECK(definitions.Register(definition));
        auto doc=Sample();MaterialGraphNode node;node.ID=200;node.Type=definition.Type;node.Source={500,41,3};
        node.Inputs={{"color",MaterialValueType::Float3,MaterialValue{MaterialValueType::Float3,{0.2f,0.4f,0.6f}}, {}}};
        node.Outputs={{"value",MaterialValueType::Float3,{},{}}};doc.Nodes.push_back(node);doc.Connections[9].From={200,"value"};
        MaterialGraphDiagnostic error;CompiledMaterialGraphProgram program;program.HLSL="previous";
        CHECK(!MaterialGraphProgram::Compile(doc,RHIShaderFormat::DXIL,program,&error,definitions,lowerings));
        CHECK(error.Code=="MG_HLSL_NODE"&&error.NodeID==200&&program.HLSL=="previous");
        MaterialHLSLNodeLowering lowering;lowering.Type=definition.Type;
        lowering.Emit=[](const auto& context,auto& output,auto&){output.Outputs["value"]="saturate("+context.Inputs.at("color")+")";return true;};
        CHECK(lowerings.Register(lowering));CHECK(!lowerings.Register(lowering,&error)&&error.Code=="MG_HLSL_DEFINITION");
        for(auto format:{RHIShaderFormat::DXIL,RHIShaderFormat::SPIRV})
            CHECK(MaterialGraphProgram::Compile(doc,format,program,&error,definitions,lowerings));
        auto stale=MaterialHLSLRegistry::Builtins();lowering.DefinitionRevision=2;CHECK(stale.Register(lowering));
        CHECK(!MaterialGraphProgram::Compile(doc,RHIShaderFormat::DXIL,program,&error,definitions,stale)&&error.Code=="MG_HLSL_REVISION");
        auto broken=MaterialHLSLRegistry::Builtins();lowering.DefinitionRevision=1;
        lowering.Emit=[](const auto&,auto& output,auto&){output.Outputs["value"]="missing_identifier";return true;};
        CHECK(broken.Register(lowering));program.HLSL="previous";
        CHECK(!MaterialGraphProgram::Compile(doc,RHIShaderFormat::DXIL,program,&error,definitions,broken));
        CHECK((error.Code=="MG_DXC_VERTEX"||error.Code=="MG_DXC_FRAGMENT")&&error.NodeID==200&&program.HLSL=="previous");
        auto missingOutput=MaterialHLSLRegistry::Builtins();lowering.Emit=[](const auto&,auto&,auto&){return true;};CHECK(missingOutput.Register(lowering));
        CHECK(!MaterialGraphProgram::Compile(doc,RHIShaderFormat::DXIL,program,&error,definitions,missingOutput)&&error.Code=="MG_HLSL_OUTPUT");
        auto throwing=MaterialHLSLRegistry::Builtins();
        lowering.Emit=[](const MaterialHLSLNodeContext&,MaterialHLSLNodeEmission&,MaterialGraphDiagnostic&)->bool {throw std::runtime_error("emitter exception");};
        CHECK(throwing.Register(lowering));program.HLSL="previous";
        CHECK(!MaterialGraphProgram::Compile(doc,RHIShaderFormat::DXIL,program,&error,definitions,throwing));
        CHECK(error.Code=="MG_HLSL_EMIT"&&error.NodeID==200&&error.Source.Line==41&&program.HLSL=="previous");
        auto unknownException=MaterialHLSLRegistry::Builtins();
        lowering.Emit=[](const MaterialHLSLNodeContext&,MaterialHLSLNodeEmission&,MaterialGraphDiagnostic&)->bool {throw 7;};
        CHECK(unknownException.Register(lowering));
        CHECK(!MaterialGraphProgram::Compile(doc,RHIShaderFormat::DXIL,program,&error,definitions,unknownException)&&error.NodeID==200&&program.HLSL=="previous");
        std::cout<<"PASS custom registered lowering, revisions, DXC node diagnostics and malformed emitter rollback\n";
        return true;
    }

    std::string ParameterSymbol(const MaterialHLSLSource& source,const std::string& name) {
        for(const auto& parameter:source.Parameters)if(parameter.Name==name)return parameter.Symbol;
        throw std::runtime_error("Missing fixture parameter");
    }
    std::string Reference(const MaterialHLSLSource& source) {
        auto texture=[&](uint64_t id)->const MaterialHLSLTexture& {for(const auto& t:source.Textures)if(t.NodeID==id)return t;throw std::runtime_error("Missing fixture texture");};
        const auto& a=texture(4);const auto& b=texture(5);
        const std::string function="MaterialSurface KiteEvaluateMaterial(float2 uv) {\n"
            "float2 tiled=uv*"+ParameterSymbol(source,"UV_Tiling")+";\n"
            "float3 metal="+a.TextureSymbol+".Sample("+a.SamplerSymbol+",tiled).rgb;\n"
            "float3 rust="+b.TextureSymbol+".Sample("+b.SamplerSymbol+",tiled).rgb;\n"
            "MaterialSurface s; s.BaseColor=lerp(metal,rust,"+ParameterSymbol(source,"RustAmount")+")*"+ParameterSymbol(source,"BaseColorTint")+";\n"
            "s.Metallic="+ParameterSymbol(source,"BaseMetallic")+";s.Roughness="+ParameterSymbol(source,"BaseRoughness")+";\n"
            "s.Normal=float3(0,0,1);s.Emission=float3(0,0,0);s.AO=1;\n"
            "s.Clearcoat=0;s.ClearcoatRoughness=0.04;s.Anisotropy=0;s.AnisotropyRotation=0;\n"
            "s.SheenColor=float3(0,0,0);s.SheenRoughness=-1;\n"
            "s.SubsurfaceColor=float3(0,0,0);s.SubsurfaceRadius=0;\n"
            "s.AbsorptionColor=float3(0,0,0);s.IOR=1.5;s.Dispersion=0;s.FeatureFlags=0u;return s;}\n";
        return AssembleMaterialSurfaceShader(source.Declarations,function);
    }

    bool Native(RHIType backend) {
        JobSystem::Init(1);
        struct JobsShutdown {~JobsShutdown(){ScriptHotReloadManager::Get().Shutdown();JobSystem::Shutdown();}} jobs;
        CHECK(JobSystem::IsInitialized());
        const auto initialErrors=GetRHIValidationErrorCount();
        auto& device=RHIDevice::Get();RHIDeviceDesc init;init.PreferredBackend=backend;init.AllowFallback=false;init.Headless=true;
        init.EnableNRIValidation=true;init.EnableValidation=RHIDevice::IsGraphicsAPIValidationAvailable(backend);
        CHECK(device.Init(init)&&device.GetBackend()==backend&&!device.IsSoftwareAdapter());
        struct DeviceShutdown {~DeviceShutdown(){RHIDevice::Get().WaitIdle();RHIDevice::Get().Shutdown();}} shutdown;
        const auto assets=Workspace/"assets";std::filesystem::create_directories(assets/"textures");
        FileSystem::SetAssetDirectory(assets);
        std::vector<uint8_t> metal(8*8*4),rust(metal.size());
        for(size_t i=0;i<64;++i) {
            const bool alternate=((i%8)/2+(i/8)/2)%2!=0;
            const std::array<uint8_t,4> ma=alternate?std::array<uint8_t,4>{80,160,220,255}:std::array<uint8_t,4>{200,180,80,255};
            const std::array<uint8_t,4> ru=alternate?std::array<uint8_t,4>{220,55,30,255}:std::array<uint8_t,4>{80,20,10,255};
            std::copy(ma.begin(),ma.end(),metal.begin()+i*4);std::copy(ru.begin(),ru.end(),rust.begin()+i*4);
        }
        CHECK(WritePNG(assets/"textures/metal_base_d.png",8,8,metal));
        CHECK(WritePNG(assets/"textures/rust_d.png",8,8,rust));
        const auto format=backend==RHIType::Vulkan?RHIShaderFormat::SPIRV:RHIShaderFormat::DXIL;
        auto doc=Sample();CompiledMaterialGraphProgram program;CHECK(Compile(doc,format,program));
        const auto generated=assets/"generated.hlsl",reference=assets/"reference.hlsl";
        CHECK(FileSystem::WriteTextFileAtomically(generated,program.HLSL));CHECK(FileSystem::WriteTextFileAtomically(reference,Reference(program.Graph)));
        CHECK(FileSystem::WriteTextFileAtomically(Workspace/"baseline_graph.hlsl",program.HLSL));
        CHECK(FileSystem::WriteTextFileAtomically(Workspace/"baseline_reference.hlsl",Reference(program.Graph)));
        CHECK(program.Vertex.SaveToFile(Workspace/"graph.vs.bin")&&program.Fragment.SaveToFile(Workspace/"graph.ps.bin"));
        auto scene=std::make_shared<Scene>();auto entity=scene->CreateEntity("Graph fixture sphere");
        entity.AddComponent<MeshInstance3D>().RHIMeshAsset=RHIMeshRegistry::Get().GetSphere();
        auto& material=entity.AddComponent<MaterialComponent>();material.UseCustomShader=true;material.CustomShaderPath="generated.hlsl";material.CustomProperties=program.DefaultProperties;
        auto sun=scene->CreateEntity("Fixture sun");sun.AddComponent<DirectionalLightComponent>().CastShadows=false;scene->UpdateWorldTransforms();
        RHISceneRenderer renderer;CHECK(renderer.Init(device,false));
        constexpr uint32_t width=128;RHITexture color,depth;
        CHECK(color.Init(RHITextureDesc::RenderTarget2D(width,width))&&depth.Init(RHITextureDesc::DepthStencil2D(width,width)));
        RHIBuffer readback;RHIBufferDesc read;read.Size=width*width*4;read.MemoryLocation=RHIMemoryLocation::HostReadback;CHECK(readback.Init(read));
        RHICommandBuffer copy;CHECK(copy.Init());PerspectiveCamera camera(45,1);camera.SetPerspective(45,1);camera.SetPosition({0,0,4});
        SceneRenderSettings settings;settings.EnableSkybox=settings.EnableParticles=settings.EnableShadows=false;
        settings.EnableStudioLightLobes=false;settings.ClearColor={0,0,0,1};
        auto render=[&](const std::string& path)->std::vector<uint8_t> {
            material.CustomShaderPath=path;renderer.RenderScene(scene,camera,&color,&depth,settings);
            if(!renderer.WasLastRenderSuccessful()||material.CustomShaderGeneration==0||!material.CustomShaderDiagnostic.empty()) {
                std::cerr<<"Custom graph draw failed: "<<material.CustomShaderDiagnostic<<"\n";return {};
            }
            if(!copy.Reset()||!copy.Begin())return {};
            copy.TransitionTexture(color.GetNative(),RHIResourceLayout::ShaderResource,RHIResourceLayout::CopySource);
            nri::TextureDataLayoutDesc layout{};layout.rowPitch=width*4;layout.slicePitch=width*width*4;
            nri::TextureRegionDesc region{};region.width=region.height=width;region.depth=1;
            copy.ReadbackTextureToBuffer(*readback.GetNative(),layout,*color.GetNative(),region);
            copy.TransitionTexture(color.GetNative(),RHIResourceLayout::CopySource,RHIResourceLayout::ShaderResource);
            if(!copy.End()||!copy.Submit()||!device.WaitIdle())return {};
            const auto* data=readback.Map();if(!data)return {};
            std::vector<uint8_t> pixels(read.Size);std::memcpy(pixels.data(),data,pixels.size());readback.Unmap();return pixels;
        };
        const auto graph=render("generated.hlsl");CHECK(graph.size()==read.Size);
        const auto expected=render("reference.hlsl");CHECK(expected.size()==graph.size());
        unsigned maximumError=0;uint64_t energy=0;
        for(size_t i=0;i<graph.size();++i)if(i%4!=3) {maximumError=std::max(maximumError,static_cast<unsigned>(std::abs(int(graph[i])-int(expected[i]))));energy+=graph[i];}
        CHECK(maximumError<=1&&energy>10000);
        CHECK(WritePNG(Workspace/"graph.png",width,width,graph));
        CHECK(WritePNG(Workspace/"reference.png",width,width,expected));
        auto setFloat=[&](const char* name,float value) {const auto symbol=ParameterSymbol(program.Graph,name);for(auto& p:material.CustomProperties)if(p.Desc.Name==symbol){p.FloatVal=value;p.Vec4Val.x=value;}};
        setFloat("RustAmount",0);const auto bare=render("generated.hlsl");CHECK(!bare.empty()&&bare!=graph);
        setFloat("RustAmount",1);const auto rusted=render("generated.hlsl");CHECK(!rusted.empty()&&rusted!=bare);
        setFloat("BaseRoughness",0.95f);const auto rough=render("generated.hlsl");CHECK(!rough.empty()&&rough!=rusted);
        setFloat("BaseMetallic",0);const auto dielectric=render("generated.hlsl");CHECK(!dielectric.empty()&&dielectric!=rough);
        const auto uvSymbol=ParameterSymbol(program.Graph,"UV_Tiling");
        for(auto& p:material.CustomProperties)if(p.Desc.Name==uvSymbol)p.Vec4Val={1,1,0,0};
        const auto retiled=render("generated.hlsl");CHECK(!retiled.empty()&&retiled!=dielectric);
        const auto tintSymbol=ParameterSymbol(program.Graph,"BaseColorTint");
        for(auto& p:material.CustomProperties)if(p.Desc.Name==tintSymbol)p.Vec4Val={0.2f,0.8f,0.3f,0};
        const auto tinted=render("generated.hlsl");CHECK(!tinted.empty()&&tinted!=retiled);
        CHECK(WritePNG(Workspace/"tinted.png",width,width,tinted));
        for(auto& p:material.CustomProperties)if(p.Desc.Name==tintSymbol)p.Vec4Val={1,1,1,0};
        auto surfaceDefault=[&](const std::string& name,std::vector<float> value){for(auto& pin:doc.Nodes.back().Inputs)if(pin.Name==name)pin.Default->Components=std::move(value);};
        auto updateSource=[&](){return Compile(doc,format,program)&&FileSystem::WriteTextFileAtomically(generated,program.HLSL);};
        const auto normalBase=render("generated.hlsl");CHECK(!normalBase.empty());
        surfaceDefault("Normal",{0.5f,0,0.8660254f});CHECK(updateSource());
        const auto tilted=render("generated.hlsl");CHECK(!tilted.empty()&&tilted!=normalBase);
        surfaceDefault("AO",{0});CHECK(updateSource());
        const auto noAO=render("generated.hlsl");CHECK(!noAO.empty()&&noAO!=tilted);
        surfaceDefault("Emission",{0.1f,0.05f,0.0f});CHECK(updateSource());
        const auto emissive=render("generated.hlsl");CHECK(!emissive.empty()&&emissive!=noAO);
        CHECK(WritePNG(Workspace/"emissive.png",width,width,emissive));

        // Independent numeric oracle, rather than a second shader sharing graph logic:
        // hardware sRGB decodes texels BEFORE bilinear filtering. Both midpoint and
        // uniform-gray checks are needed to distinguish no-decode and late-decode.
        auto oracle=MaterialGraph::Create("sRGB filtering oracle");
        for(auto& pin:oracle.Nodes[0].Inputs) {
            if(pin.Name=="BaseColor")pin.Default->Components={0,0,0};
            if(pin.Name=="Metallic")pin.Default->Components={1};
        }
        auto sampleNode=Sample().Nodes[3];sampleNode.ID=2;
        sampleNode.Inputs[0].Default->Components={0.5f,0.5f};Property(sampleNode,"texturePath")="textures/filter.png";
        oracle.Nodes.push_back(sampleNode);oracle.Connections.push_back({{2,"rgb"},{1,"Emission"},{}});
        sun.GetComponent<DirectionalLightComponent>().Intensity=0;
        // Compare texture filtering in linear radiance with an explicit identity output transform.
        settings.EnableToneMapping=true;settings.ToneMappingMode=3;settings.Gamma=1;
        CHECK(WritePNG(assets/"textures/filter.png",2,1,{0,0,0,255,255,255,255,255}));
        CompiledMaterialGraphProgram oracleProgram;CHECK(Compile(oracle,format,oracleProgram));
        const auto filterSource=assets/"filter.hlsl";CHECK(FileSystem::WriteTextFileAtomically(filterSource,oracleProgram.HLSL));
        material.CustomProperties=oracleProgram.DefaultProperties;
        const auto filtered=render("filter.hlsl");CHECK(!filtered.empty());
        const size_t center=(width/2*width+width/2)*4;
        CHECK(std::abs(int(filtered[center])-128)<=1);
        CHECK(WritePNG(Workspace/"srgb_midpoint.png",width,width,filtered));
        CHECK(WritePNG(assets/"textures/gray.png",2,1,{128,128,128,255,128,128,128,255}));
        Property(oracle.Nodes.back(),"texturePath")="textures/gray.png";
        CHECK(Compile(oracle,format,oracleProgram));CHECK(FileSystem::WriteTextFileAtomically(filterSource,oracleProgram.HLSL));
        material.CustomProperties=oracleProgram.DefaultProperties;
        const auto srgbGray=render("filter.hlsl");CHECK(!srgbGray.empty()&&std::abs(int(srgbGray[center])-55)<=1);
        CHECK(WritePNG(Workspace/"srgb_gray.png",width,width,srgbGray));
        Property(oracle.Nodes.back(),"colorSpace")="Linear";
        CHECK(Compile(oracle,format,oracleProgram));CHECK(FileSystem::WriteTextFileAtomically(filterSource,oracleProgram.HLSL));
        material.CustomProperties=oracleProgram.DefaultProperties;
        const auto linearGray=render("filter.hlsl");CHECK(!linearGray.empty()&&std::abs(int(linearGray[center])-128)<=1);
        CHECK(WritePNG(Workspace/"linear_gray.png",width,width,linearGray));
        std::ofstream measurements(Workspace/"measurements.txt");measurements<<"backend="<<RHITypeToString(backend)<<"\nsize=128x128\nreference_max_error="<<maximumError<<"\nrgb_energy="<<energy<<"\nparameter_changes=6\nsurface_changes=3\nsrgb_midpoint="<<int(filtered[center])<<"\nsrgb_gray="<<int(srgbGray[center])<<"\nlinear_gray="<<int(linearGray[center])<<"\n";measurements.close();CHECK(bool(measurements));
        // A stale compatibility mirror must not override the native material's
        // canonical engine inputs. Verify actual bytes at the shader output.
        const std::string canonicalSource=R"(
cbuffer EngineObject : register(b0, space0) {
    column_major float4x4 u_Model; float4 u_BaseColor; float4 u_BaseUV; float4 u_Params;
};
cbuffer EngineScene : register(b1, space0) { column_major float4x4 u_ViewProjection; float4 u_CameraPosition; };
cbuffer MaterialParameters : register(b2, space0) {
    // [Default(1)]
    float Gain;
};
Texture2D u_BaseMap : register(t0, space1); SamplerState u_Sampler : register(s0, space1);
struct Input {float3 Position:POSITION; float2 UV:TEXCOORD0;};
struct Pixel {float4 Position:SV_Position; float2 UV:TEXCOORD0;};
Pixel VSMain(Input i) {Pixel p;p.Position=mul(u_ViewProjection,mul(u_Model,float4(i.Position,1)));p.UV=i.UV*u_BaseUV.xy+u_BaseUV.zw;return p;}
float4 PSMain(Pixel p):SV_Target0 {return float4(u_BaseColor.r,u_Params.x,u_Params.y,1)*float4(Gain,Gain,Gain,1);}
)";
        const auto canonicalPath=assets/"canonical-inputs.hlsl";
        CHECK(FileSystem::WriteTextFileAtomically(canonicalPath,canonicalSource));
        RHIMaterialDesc canonicalDesc;canonicalDesc.CullMode=CullMode::None;
        canonicalDesc.BaseColor={0.2f,0.4f,0.6f,1};canonicalDesc.Roughness=-2;canonicalDesc.Metallic=3;
        auto canonicalMaterial=std::make_shared<RHIMaterial>(canonicalDesc);
        {
            auto incompatible=std::make_shared<RHITexture>();
            CHECK(incompatible->Init(RHITextureDesc::Cubemap(1)));
            RHIMaterial invalidMap;invalidMap.SetTexture(RHITextureSlot::Albedo,incompatible);
            CHECK(!MaterialResolver::Resolve(invalidMap).Valid);
            auto attachmentOnly=RHITextureDesc::RenderTarget2D(1,1);attachmentOnly.Usage=RHITextureUsage::ColorAttachment;
            CHECK(incompatible->Init(attachmentOnly));
            CHECK(!MaterialResolver::Resolve(invalidMap).Valid);
        }
        RenderWorld rawWorld;RenderMeshInstance rawMesh;rawMesh.EntityID=123;
        rawMesh.NativeView=RHIMeshRegistry::Get().GetSphere()->CaptureView();
        rawMesh.Material.RHIMaterialAsset=canonicalMaterial;rawMesh.Material.UseCustomShader=true;
        rawMesh.Material.CustomShaderPath=canonicalPath.string();
        rawMesh.Material.AlbedoColor={1,0,1,1};rawMesh.Material.Roughness=1;rawMesh.Material.Metallic=0;
        rawWorld.Meshes={rawMesh};
        auto rawRender=[&]()->std::vector<uint8_t>{
            renderer.RenderWorldView(rawWorld,camera,&color,&depth,settings);
            if(!renderer.WasLastRenderSuccessful())return {};
            if(!copy.Reset()||!copy.Begin())return {};
            nri::TextureDataLayoutDesc layout{};layout.rowPitch=width*4;layout.slicePitch=width*width*4;
            nri::TextureRegionDesc region{};region.width=region.height=width;region.depth=1;
            copy.ReadbackTextureToBuffer(*readback.GetNative(),layout,*color.GetNative(),region);
            if(!copy.End()||!copy.Submit()||!device.WaitIdle())return {};
            const auto* data=readback.Map();if(!data)return {};
            std::vector<uint8_t> result(read.Size);std::memcpy(result.data(),data,result.size());readback.Unmap();return result;
        };
        auto canonicalPixels=rawRender();CHECK(!canonicalPixels.empty());
        CHECK(std::abs(int(canonicalPixels[center])-51)<=1 && std::abs(int(canonicalPixels[center+1])-10)<=1 && canonicalPixels[center+2]==255);
        const auto firstMaterial=renderer.GetDiagnostics().GetFrame().MaterialGeneration;
        CHECK(renderer.GetDiagnostics().GetFrame().Materials.size()==1);
        CHECK(renderer.GetDiagnostics().GetFrame().Materials[0].Evaluation==SurfaceEvaluation::CustomShader &&
            renderer.GetDiagnostics().GetFrame().Materials[0].ShaderGeneration!=0);
        rawWorld.Meshes[0].WorldTransform[3].x=0.05f;CHECK(!rawRender().empty());
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration==firstMaterial);
        ShaderPropertyInstance gain;gain.Desc.Name="Gain";gain.FloatVal=0.5f;
        rawWorld.Meshes[0].Material.CustomProperties={gain};
        canonicalPixels=rawRender();CHECK(!canonicalPixels.empty()&&std::abs(int(canonicalPixels[center])-26)<=1);
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration!=firstMaterial);
        const auto parameterMaterial=renderer.GetDiagnostics().GetFrame().MaterialGeneration;
        CHECK(!rawRender().empty()&&renderer.GetDiagnostics().GetFrame().MaterialGeneration==parameterMaterial);
        // Bind an explicitly assigned native base texture with no source path.
        auto nativeBase=std::make_shared<RHITexture>();auto nativeDesc=RHITextureDesc::RenderTarget2D(1,1);
        nativeDesc.Usage=RHITextureUsage::ShaderResource;CHECK(nativeBase->Init(nativeDesc));
        const std::array<uint8_t,4> nativePixel{32,96,160,255};
        nri::TextureSubresourceUploadDesc sub{};sub.slices=nativePixel.data();sub.sliceNum=1;sub.rowPitch=sub.slicePitch=4;
        nri::TextureUploadDesc upload{};upload.texture=nativeBase->GetNative();upload.subresources=&sub;upload.planes=nri::PlaneBits::COLOR;
        upload.after={nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE,nri::StageBits::FRAGMENT_SHADER};
        CHECK(device.UploadData(&upload,1,nullptr,0)==nri::Result::SUCCESS);
        canonicalMaterial->SetTexture(RHITextureSlot::Albedo,nativeBase);
        auto textureSource=canonicalSource;
        const std::string oldOutput="return float4(u_BaseColor.r,u_Params.x,u_Params.y,1)*float4(Gain,Gain,Gain,1);";
        textureSource.replace(textureSource.find(oldOutput),oldOutput.size(),"return u_BaseMap.Sample(u_Sampler,p.UV);");
        CHECK(FileSystem::WriteTextFileAtomically(canonicalPath,textureSource));
        auto nativePixels=rawRender();CHECK(!nativePixels.empty());
        for(size_t c=0;c<3;++c)CHECK(std::abs(int(nativePixels[center+c])-int(nativePixel[c]))<=1);
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration!=parameterMaterial);
        const auto inPlaceGeneration=renderer.GetDiagnostics().GetFrame().MaterialGeneration;
        const std::array<uint8_t,4> inPlacePixel{16,112,208,255};sub.slices=inPlacePixel.data();
        CHECK(device.UploadData(&upload,1,nullptr,0)==nri::Result::SUCCESS);
        rawWorld.Meshes[0].Material.ContentRevision++;
        const auto inPlacePixels=rawRender();CHECK(!inPlacePixels.empty());
        for(size_t c=0;c<3;++c)CHECK(std::abs(int(inPlacePixels[center+c])-int(inPlacePixel[c]))<=1);
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration!=inPlaceGeneration);
        // Path-cache reload and neutral/last-good fallbacks participate in the
        // effective material identity, even when the authored path is unchanged.
        const auto pathTexture=assets/"textures/canonical-reload.png";
        CHECK(WritePNG(pathTexture,1,1,{160,40,24,255}));
        canonicalMaterial->SetTexture(RHITextureSlot::Albedo,{},"textures/canonical-reload.png");
        auto pathPixels=rawRender();CHECK(!pathPixels.empty());
        auto decoded=[](int value){const double x=value/255.0;return int(std::lround(255*(x<=0.04045?x/12.92:std::pow((x+0.055)/1.055,2.4))));};
        CHECK(std::abs(int(pathPixels[center])-decoded(160))<=1);
        const auto pathGeneration=renderer.GetDiagnostics().GetFrame().MaterialGeneration;
        const auto pathProgram=renderer.GetDiagnostics().GetFrame().Materials[0].ShaderGeneration;
        CHECK(WritePNG(pathTexture,1,1,{24,180,50,255}));
        auto reloadedPixels=rawRender();CHECK(!reloadedPixels.empty()&&std::abs(int(reloadedPixels[center+1])-decoded(180))<=1);
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration!=pathGeneration &&
            renderer.GetDiagnostics().GetFrame().Materials[0].ShaderGeneration==pathProgram);
        const auto lastGoodGeneration=renderer.GetDiagnostics().GetFrame().MaterialGeneration;
        CHECK(FileSystem::WriteTextFileAtomically(pathTexture,"broken"));
        CHECK(rawRender()==reloadedPixels && renderer.GetDiagnostics().GetFrame().Materials[0].Fallback);
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration==lastGoodGeneration);
        canonicalMaterial->SetTexture(RHITextureSlot::Albedo,{},"textures/created-after-fallback.png");
        auto neutralPixels=rawRender();CHECK(!neutralPixels.empty()&&neutralPixels[center]==255);
        CHECK(renderer.GetDiagnostics().GetFrame().Materials[0].Fallback);
        const auto fallbackGeneration=renderer.GetDiagnostics().GetFrame().MaterialGeneration;
        CHECK(WritePNG(assets/"textures/created-after-fallback.png",1,1,{64,128,192,255}));
        auto recoveredPixels=rawRender();CHECK(!recoveredPixels.empty()&&std::abs(int(recoveredPixels[center])-decoded(64))<=1);
        CHECK(renderer.GetDiagnostics().GetFrame().MaterialGeneration!=fallbackGeneration &&
            !renderer.GetDiagnostics().GetFrame().Materials[0].Fallback);
        canonicalMaterial->GetDesc().ClearcoatStrength=0.5f;CHECK(!rawRender().empty());
        CHECK(renderer.GetDiagnostics().GetFrame().Materials[0].UnsupportedFeatures & static_cast<uint32_t>(SurfaceFeature::Clearcoat));
        CHECK(!renderer.GetDiagnostics().GetFrame().Fallbacks.empty());
        canonicalMaterial->GetDesc().Roughness=std::numeric_limits<float>::quiet_NaN();
        CHECK(rawRender().empty()&&!renderer.WasLastRenderSuccessful());
        CHECK(renderer.GetDiagnostics().GetFrame().Materials.size()==1&&!renderer.GetDiagnostics().GetFrame().Materials[0].Valid);
        CHECK(renderer.GetDiagnostics().GetFrame().Passes.empty());
        canonicalMaterial->GetDesc().Roughness=0.5f;canonicalMaterial->GetDesc().ClearcoatStrength=0;
        CHECK(!rawRender().empty());
        // Parameter rejection falls back to the same canonical built-in surface.
        CHECK(FileSystem::WriteTextFileAtomically(canonicalPath,canonicalSource));
        gain.FloatVal=std::numeric_limits<float>::quiet_NaN();rawWorld.Meshes[0].Material.CustomProperties={gain};
        CHECK(!rawRender().empty());
        CHECK(renderer.GetDiagnostics().GetFrame().Materials[0].Evaluation==SurfaceEvaluation::BuiltIn &&
            renderer.GetDiagnostics().GetFrame().Materials[0].ShaderGeneration==0);
        CHECK(renderer.GetMaterialDiagnostics().at(123).find("SurfacePropertyFinite")!=std::string::npos);
        {
            MaterialGraphTarget graphTarget;
            graphTarget.Format=backend==RHIType::Vulkan?RHIShaderFormat::SPIRV:RHIShaderFormat::DXIL;
            graphTarget.Native=true;
            graphTarget.Backend=backend;
            auto makeNativeGraph=[&](bool testFresnel, float blendStrength) {
                auto doc=MaterialGraph::Create(testFresnel?"Native Fresnel RNM":"Native Math Channels");
                doc.CullMode="None";
                for(auto& input:doc.Nodes[0].Inputs) {
                    if(input.Name=="BaseColor")input.Default->Components={0.0f,0.0f,0.0f};
                    if(input.Name=="AO")input.Default->Components={0.0f};
                    if(input.Name=="Metallic")input.Default->Components={0.0f};
                }
                auto addNode=[&](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                                 std::vector<MaterialGraphPin> outputs, std::vector<MaterialNodeProperty> props={}) {
                    MaterialGraphNode node;
                    node.ID=id;node.Type=std::move(type);
                    node.Inputs=std::move(inputs);node.Outputs=std::move(outputs);
                    node.Properties=std::move(props);
                    doc.Nodes.push_back(std::move(node));
                };
                auto pinF=[](std::string name, float v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {v}}, {}};
                };
                auto pinV2=[](std::string name, std::vector<float> v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, std::move(v)}, {}};
                };
                auto pinV3=[](std::string name, std::vector<float> v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, std::move(v)}, {}};
                };
                auto pinV4=[](std::string name, std::vector<float> v) -> MaterialGraphPin {
                    return {std::move(name), MaterialValueType::Float4, MaterialValue{MaterialValueType::Float4, std::move(v)}, {}};
                };
                if(!testFresnel) {
                    // Exercise Constant, Split, Combine, Add(Float3+Float), Subtract(Float-Float3),
                    // OneMinus, inverted Clamp([0.5,0.8]), Power(-0.5, 0.5), TilingAndOffset.
                    addNode(2, "Constant", {}, {{"value", MaterialValueType::Float4, {}, {}}},
                            {{"value", MaterialValue{MaterialValueType::Float4, {0.2f, 0.3f, 0.9f, 1.0f}}, {}}});
                    addNode(3, "Split", {pinV4("in", {0.0f, 0.0f, 0.0f, 0.0f})},
                            {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}},
                             {"b", MaterialValueType::Float, {}, {}}, {"a", MaterialValueType::Float, {}, {}}});
                    addNode(4, "Combine", {pinF("r", 0.0f), pinF("g", 0.0f), pinF("b", 0.8f), pinF("a", 1.0f)},
                            {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}},
                             {"rg", MaterialValueType::Float2, {}, {}}});
                    addNode(5, "Constant", {}, {{"value", MaterialValueType::Float, {}, {}}},
                            {{"value", MaterialValue{MaterialValueType::Float, {0.2f}}, {}}});
                    addNode(6, "Add", {pinV3("a", {0.0f, 0.0f, 0.0f}), pinF("b", 0.0f)}, {{"result", MaterialValueType::Float3, {}, {}}});
                    addNode(7, "Subtract", {pinF("a", 1.0f), pinV3("b", {0.0f, 0.0f, 0.0f})}, {{"result", MaterialValueType::Float3, {}, {}}});
                    addNode(8, "OneMinus", {pinV3("x", {0.0f, 0.0f, 0.0f})}, {{"result", MaterialValueType::Float3, {}, {}}});
                    addNode(9, "Clamp", {pinV3("x", {0.0f, 0.0f, 0.0f}), pinV3("min", {0.8f, 0.8f, 0.8f}), pinV3("max", {0.5f, 0.5f, 0.5f})},
                            {{"result", MaterialValueType::Float3, {}, {}}});
                    addNode(10, "Power", {pinF("base", -0.5f), pinF("exponent", 0.5f)}, {{"result", MaterialValueType::Float, {}, {}}});
                    addNode(11, "InputUV", {}, {{"uv", MaterialValueType::Float2, {}, {}}});
                    addNode(12, "TilingAndOffset", {pinV2("uv", {0.0f, 0.0f}), pinV2("tiling", {2.0f, 2.0f}), pinV2("offset", {0.25f, 0.5f})},
                            {{"uv", MaterialValueType::Float2, {}, {}}});
                    addNode(13, "Split", {pinV2("in", {0.0f, 0.0f})},
                            {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}});
                    doc.Connections={
                        {{2, "value"}, {3, "in"}, {}},
                        {{3, "r"}, {4, "r"}, {}},
                        {{3, "g"}, {4, "g"}, {}},
                        {{4, "rgb"}, {6, "a"}, {}},
                        {{5, "value"}, {6, "b"}, {}},
                        {{6, "result"}, {7, "b"}, {}},
                        {{7, "result"}, {8, "x"}, {}},
                        {{8, "result"}, {9, "x"}, {}},
                        {{9, "result"}, {1, "Emission"}, {}},
                        {{10, "result"}, {1, "Roughness"}, {}},
                        {{11, "uv"}, {12, "uv"}, {}},
                        {{12, "uv"}, {13, "in"}, {}},
                        {{13, "r"}, {1, "Metallic"}, {}}
                    };
                } else {
                    addNode(2, "BlendNormal",
                            {pinV3("base", {0.0f, 0.0f, 1.0f}), pinV3("detail", {0.6f, 0.0f, 0.8f}), pinF("strength", blendStrength)},
                            {{"normal", MaterialValueType::Float3, {}, {}}});
                    addNode(3, "Fresnel", {pinV3("normal", {0.0f, 0.0f, 1.0f}), pinF("power", 1.0f)},
                            {{"result", MaterialValueType::Float, {}, {}}});
                    doc.Connections={
                        {{2, "normal"}, {3, "normal"}, {}},
                        {{2, "normal"}, {1, "Normal"}, {}},
                        {{3, "result"}, {1, "Emission"}, {}}
                    };
                }
                return doc;
            };
            auto drawCenter=[&](const MaterialGraphDocument& graphDoc, std::array<int, 3> expected) -> bool {
                MaterialGraphRuntime graphRuntime(graphDoc.Identity, graphTarget);
                if(!graphRuntime.Reload(graphDoc)) {
                    std::cerr<<"Native graph reload failed: "<<graphRuntime.Diagnostic().Code<<" "<<graphRuntime.Diagnostic().Message<<"\n";
                    return false;
                }
                const auto pixels=Kite::Tests::DrawMaterialGraph(graphRuntime.Ready());
                if(pixels.size()!=64*64*4)return false;
                const size_t px=(32*64+32)*4;
                if(pixels[px+3]!=255)return false;
                for(size_t c=0;c<3;++c)if(std::abs(int(pixels[px+c])-expected[c])>2) {
                    std::cerr<<"Pixel mismatch c="<<c<<" got="<<int(pixels[px+c])<<" expected="<<expected[c]<<"\n";
                    return false;
                }
                return true;
            };
            CHECK(drawCenter(makeNativeGraph(false, 0.0f), {128, 128, 204}));
            CHECK(drawCenter(makeNativeGraph(true, 0.0f), {0, 0, 0}));
            CHECK(drawCenter(makeNativeGraph(true, 1.0f), {51, 51, 51}));
        }
        CHECK(device.WaitIdle());renderer.Shutdown();scene.reset();RHIMeshRegistry::Get().Shutdown();MaterialCache::ClearAll();
        CHECK(GetRHIValidationErrorCount()==initialErrors);
        std::cout<<"PASS native "<<RHITypeToString(backend)<<" reference image max error "<<maximumError<<", all five parameters and three surface defaults, no fallback\n";
        return true;
    }

    bool ParticleStageNodesPolicy() {
        auto doc = MaterialGraph::Create("ParticleCompilerNodes");
        doc.SurfaceType = "Transparent";
        doc.CullMode = "None";
        doc.DepthWrite = false;
        const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        doc.Nodes[0].Inputs.clear();
        for (const auto& pin : masterDef->Signatures.back().Inputs) {
            doc.Nodes[0].Inputs.push_back({pin.Name, *pin.Type, pin.Default, {}});
        }
        auto addNode = [&](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                           std::vector<MaterialGraphPin> outputs) {
            MaterialGraphNode n; n.ID = id; n.Type = std::move(type);
            n.Inputs = std::move(inputs); n.Outputs = std::move(outputs);
            doc.Nodes.push_back(std::move(n));
        };
        auto pinF = [](std::string name, float v) -> MaterialGraphPin {
            return {std::move(name), MaterialValueType::Float, MaterialValue{MaterialValueType::Float, {v}}, {}};
        };
        auto pinV3 = [](std::string name, std::vector<float> v) -> MaterialGraphPin {
            return {std::move(name), MaterialValueType::Float3, MaterialValue{MaterialValueType::Float3, std::move(v)}, {}};
        };
        auto pinV4 = [](std::string name, std::vector<float> v) -> MaterialGraphPin {
            return {std::move(name), MaterialValueType::Float4, MaterialValue{MaterialValueType::Float4, std::move(v)}, {}};
        };
        addNode(2, "ParticleColor", {}, {{"rgba", MaterialValueType::Float4, {}, {}}, {"rgb", MaterialValueType::Float3, {}, {}}, {"a", MaterialValueType::Float, {}, {}}});
        addNode(3, "ParticleAge", {}, {{"age", MaterialValueType::Float2, {}, {}}, {"normalized", MaterialValueType::Float, {}, {}}, {"seconds", MaterialValueType::Float, {}, {}}});
        addNode(4, "ParticleVelocity", {}, {{"velocity", MaterialValueType::Float4, {}, {}}, {"xyz", MaterialValueType::Float3, {}, {}}, {"speed", MaterialValueType::Float, {}, {}}});
        addNode(5, "ParticleRandom", {}, {{"random", MaterialValueType::Float4, {}, {}}});
        addNode(6, "ParticleCustomData", {}, {{"data", MaterialValueType::Float4, {}, {}}});
        addNode(7, "FlipbookUV", {}, {{"uv0", MaterialValueType::Float2, {}, {}}, {"uv1", MaterialValueType::Float2, {}, {}}, {"blend", MaterialValueType::Float, {}, {}}});
        addNode(8, "SoftParticleFade", {pinF("depthDistance", 0.5f)}, {{"fade", MaterialValueType::Float, {}, {}}});
        addNode(9, "CameraDistanceFade",
            {pinF("nearStart", 0.2f), pinF("nearEnd", 1.0f), pinF("farStart", 100.0f), pinF("farEnd", 200.0f)},
            {{"fade", MaterialValueType::Float, {}, {}}});
        addNode(10, "Split", {pinV4("in", {0, 0, 0, 0})},
            {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}, {"b", MaterialValueType::Float, {}, {}}, {"a", MaterialValueType::Float, {}, {}}});
        addNode(11, "Split", {pinV4("in", {0, 0, 0, 0})},
            {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}, {"b", MaterialValueType::Float, {}, {}}, {"a", MaterialValueType::Float, {}, {}}});
        addNode(12, "Add", {pinV3("a", {0, 0, 0}), pinV3("b", {0, 0, 0})}, {{"result", MaterialValueType::Float3, {}, {}}});
        addNode(13, "Multiply", {pinF("a", 1.0f), pinF("b", 1.0f)}, {{"result", MaterialValueType::Float, {}, {}}});
        addNode(14, "Multiply", {pinF("a", 1.0f), pinF("b", 1.0f)}, {{"result", MaterialValueType::Float, {}, {}}});
        addNode(15, "Split", {{ "in", MaterialValueType::Float2, MaterialValue{MaterialValueType::Float2, {0, 0}}, {} }},
            {{"r", MaterialValueType::Float, {}, {}}, {"g", MaterialValueType::Float, {}, {}}});
        doc.Connections = {
            {{2, "rgb"}, {12, "a"}, {}},
            {{4, "xyz"}, {12, "b"}, {}},
            {{12, "result"}, {1, "BaseColor"}, {}},
            {{5, "random"}, {10, "in"}, {}},
            {{10, "r"}, {1, "Metallic"}, {}},
            {{6, "data"}, {11, "in"}, {}},
            {{11, "r"}, {1, "Roughness"}, {}},
            {{7, "uv0"}, {15, "in"}, {}},
            {{15, "r"}, {1, "AO"}, {}},
            {{3, "normalized"}, {13, "a"}, {}},
            {{8, "fade"}, {13, "b"}, {}},
            {{13, "result"}, {14, "a"}, {}},
            {{9, "fade"}, {14, "b"}, {}},
            {{14, "result"}, {1, "Opacity"}, {}}
        };

        for (auto format : {RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV}) {
            CompiledMaterialGraphProgram compiled;
            CHECK(Compile(doc, format, compiled));
            CHECK(compiled.ParticleBillboardVertex.IsValid() &&
                  compiled.ParticleRibbonVertex.IsValid() &&
                  compiled.ParticleMeshVertex.IsValid() &&
                  compiled.ParticleFragment.IsValid() &&
                  compiled.ParticleReactiveFragment.IsValid() &&
                  compiled.ParticleNormalFragment.IsValid());
            CHECK(compiled.ParticleBillboardReflection.VertexInputs.empty());
            CHECK(compiled.ParticleRibbonReflection.VertexInputs.empty());
            CHECK(compiled.ParticleMeshReflection.VertexInputs.size() == 5u);
            CHECK(compiled.ParticleBillboardReflection.FindResource("g_VFXParticles") != nullptr);
            CHECK(compiled.ParticleBillboardReflection.FindResource("g_VFXDrawIndices") != nullptr);
            CHECK(compiled.ParticleBillboardReflection.FindResource("g_VFXCustomData") != nullptr);
            CHECK(compiled.ParticleMeshReflection.FindResource("g_VFXParticles") != nullptr);
            CHECK(compiled.ParticleMeshReflection.FindResource("g_VFXDrawIndices") != nullptr);
            CHECK(compiled.ParticleMeshReflection.FindResource("g_VFXCustomData") != nullptr);
            CHECK(compiled.ParticleRibbonReflection.FindResource("g_VFXRibbonNodes") != nullptr);
            for (const auto* refl : {
                    &compiled.ParticleBillboardReflection,
                    &compiled.ParticleRibbonReflection,
                    &compiled.ParticleMeshReflection}) {
                const auto* drawCB = refl->FindConstantBuffer("VFXDrawConstantsBuffer");
                CHECK(drawCB && drawCB->Space == 0 && drawCB->BindPoint == 11 && drawCB->Size == 256u);
                CHECK(refl->FindResource("g_VFXEmitterHeaders") != nullptr);
                const auto autoLayout = refl->BuildPipelineLayoutDesc(8);
                CHECK(autoLayout.RootConstants.empty());
                CHECK(autoLayout.DescriptorSets.size() <= 7u);
                CHECK(ComputeAutoPipelineLayoutRootDwords(autoLayout) <= 64u);
            }
            // Non-particle reflections must never leak VFX space7/b11 bindings.
            CHECK(!compiled.Reflection.FindConstantBuffer("VFXDrawConstantsBuffer"));
            CHECK(!compiled.Reflection.FindResource("g_VFXParticles"));
            CHECK(!compiled.SkinnedReflection.FindConstantBuffer("VFXDrawConstantsBuffer"));
            CHECK(!compiled.SkinnedReflection.FindResource("g_VFXParticles"));
        }
        std::cout << "PASS MaterialGraph Particle* nodes DXIL/SPIR-V lowering, b11/space7 reflection & root DWORD budget\n";
        return true;
    }
}

int main(int argc,char** argv) {
    if(argc!=4)return 2;
    Kite::Tests::InitializeWorkspace();
    Fixture=FileSystem::ReadTextFile(std::filesystem::u8path(argv[2]));
    Workspace=std::filesystem::u8path(argv[3])/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(Workspace);
    try {
        const std::string mode=argv[1];bool success=false;
        if(mode=="policy")success=CompilerPolicy()&&RegistryPolicy()&&ParticleStageNodesPolicy();
        else if(mode=="dx12")success=Native(RHIType::Direct3D12);
        else if(mode=="vulkan")success=Native(RHIType::Vulkan);
        else return 2;
        if(mode!="policy"&&GetRHIValidationErrorCount()!=0)success=false;
        RHIShaderCompiler::Get().Shutdown();return success?0:1;
    }catch(const std::exception& e){std::cerr<<"FAIL exception "<<e.what()<<"\n";return 1;}
}
