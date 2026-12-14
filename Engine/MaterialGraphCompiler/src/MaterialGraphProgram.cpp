#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/CustomShaderInterface.hpp>
#include <Kite/MaterialBindingPlan.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISlangCompiler.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace Kite {
namespace {
    MaterialGraphDiagnostic CompileError(const MaterialGraphDocument& document, std::string message, const char* code, std::string stage = {}) {
        MaterialGraphDiagnostic error{code, std::move(message), document.Source, 0, {}, std::move(stage)};
        constexpr std::string_view prefix="mg_node_";
        const auto position=error.Message.find(prefix);
        if (position!=std::string::npos) {
            const char* first=error.Message.data()+position+prefix.size();
            uint64_t id=0; const auto parsed=std::from_chars(first,error.Message.data()+error.Message.size(),id);
            if (parsed.ec==std::errc{}) for(const auto& node:document.Nodes) if(node.ID==id) {error.NodeID=id;error.Source=node.Source;break;}
        }
        return error;
    }

    std::vector<ShaderPropertyInstance> Defaults(const MaterialHLSLSource& source, const RHI::RHIShaderReflection& reflection) {
        std::vector<ShaderPropertyInstance> properties;
        for(const auto& parameter:source.Parameters) {
            ShaderPropertyInstance property;
            property.Desc.Name=parameter.Symbol; property.Desc.DisplayName=parameter.Name;
            property.Desc.ConstantBufferName="MaterialParameters";
            switch(parameter.Default.Type) {
                case MaterialValueType::Float: property.Desc.Type=ShaderPropertyType::Float; break;
                case MaterialValueType::Float2: property.Desc.Type=ShaderPropertyType::Float2; break;
                case MaterialValueType::Float3: property.Desc.Type=ShaderPropertyType::Float3; break;
                case MaterialValueType::Float4: property.Desc.Type=ShaderPropertyType::Float4; break;
                case MaterialValueType::MaterialAttributes: break;
            }
            property.FloatVal=parameter.Default.Components[0]; property.Desc.DefaultFloat=property.FloatVal;
            property.Vec4Val=glm::vec4(0);
            for(size_t i=0;i<parameter.Default.Components.size();++i) property.Vec4Val[static_cast<glm::length_t>(i)]=parameter.Default.Components[i];
            property.Desc.DefaultVec4=property.Vec4Val;
            if(const auto* buffer=reflection.FindConstantBuffer("MaterialParameters"))
                for(const auto& variable:buffer->Variables) if(variable.Name==parameter.Symbol) {property.Desc.Offset=variable.Offset;property.Desc.Size=variable.Size;break;}
            properties.push_back(std::move(property));
        }
        for(const auto& texture:source.Textures) {
            ShaderPropertyInstance property; property.Desc.Name=texture.TextureSymbol;
            property.Desc.Type=texture.IsTextureArray?ShaderPropertyType::Texture2DArray:ShaderPropertyType::Texture2D;
            property.Desc.DisplayName=texture.Path;
            property.TexturePath=texture.Path; property.Desc.DefaultTexturePath=texture.Path;
            property.Desc.TextureColorSpace=texture.ColorSpace=="sRGB"?ShaderTextureColorSpace::SRGB:ShaderTextureColorSpace::Linear;
            property.Desc.SamplerName=texture.SamplerSymbol;ParseShaderSamplerPolicy(texture.Sampler,property.Desc.SamplerPolicy);
            properties.push_back(std::move(property));
        }
        return properties;
    }

    bool Fail(MaterialGraphDiagnostic* error, const char* code, std::string message, std::string field = {}, std::string stage = {}) {
        if(error)*error={code,std::move(message),{},0,std::move(field),std::move(stage)};
        return false;
    }

    bool ValidateOverrides(const MaterialGraphInstance& instance, const std::vector<MaterialGraphParameter>& schema,
                           MaterialGraphDiagnostic* error) {
        for(const auto& [name,value]:instance.Overrides) {
            const auto found=std::find_if(schema.begin(),schema.end(),[&](const auto& p){return p.Name==name;});
            if(found==schema.end())return Fail(error,"MG_INSTANCE_PARAMETER","Unknown override parameter: "+name,name);
            if(value.Type!=found->Default.Type || value.Components.size()!=static_cast<size_t>(value.Type)+1 ||
               std::any_of(value.Components.begin(),value.Components.end(),[](float v){return !std::isfinite(v);}))
                return Fail(error,"MG_INSTANCE_TYPE","Override must match the declared finite numeric type: "+name,name);
        }
        return true;
    }
}

    bool MaterialGraphProgram::Compile(const MaterialGraphDocument& document, RHI::RHIShaderFormat format,
                                      CompiledMaterialGraphProgram& outProgram, MaterialGraphDiagnostic* error,
                                      const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings,
                                      MaterialGraphCompilerBackend compiler, RHI::RHIType backend) {
        CompiledMaterialGraphProgram candidate;
        if (!Prepare(document,format,candidate,error,definitions,lowerings,compiler,backend) ||
            !CompilePrepared(document,candidate,error) || !Finalize(candidate,error)) return false;
        outProgram=std::move(candidate); return true;
    }

    bool MaterialGraphProgram::EnumerateCompileDescs(
        const MaterialGraphDocument& document,
        RHI::RHIShaderFormat format,
        std::vector<RHI::RHIShaderCompileDesc>& outDescs,
        MaterialGraphDiagnostic* error,
        const MaterialNodeRegistry& definitions,
        const MaterialHLSLRegistry& lowerings,
        RHI::RHIType backend) {
        outDescs.clear();
        CompiledMaterialGraphProgram candidate;
        if (!Prepare(document, format, candidate, error, definitions, lowerings, MaterialGraphCompilerBackend::DXC, backend)) {
            return false;
        }
        auto makeDesc = [&](const char* entry, RHI::RHIShaderStage stage, std::vector<RHI::RHIShaderMacro> macros = {}) {
            RHI::RHIShaderCompileDesc desc;
            desc.Source = candidate.HLSL;
            desc.SourcePath = "mg_generated_material.hlsl";
            desc.Format = candidate.Vertex.Format;
            desc.Stage = stage;
            desc.EntryPoint = entry;
            desc.Macros = std::move(macros);
            return desc;
        };
        outDescs.reserve(16);
        outDescs.push_back(makeDesc("VSMain", RHI::RHIShaderStage::Vertex));
        outDescs.push_back(makeDesc("VSMainSkinned", RHI::RHIShaderStage::Vertex, {{"KITE_SKINNED_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("PSMain", RHI::RHIShaderStage::Fragment));
        outDescs.push_back(makeDesc("PSNormalMain", RHI::RHIShaderStage::Fragment, {{"KITE_NORMAL_PASS", "1"}}));
        outDescs.push_back(makeDesc("PSReflectionMain", RHI::RHIShaderStage::Fragment));
        outDescs.push_back(makeDesc("PSSSSMain", RHI::RHIShaderStage::Fragment));
        outDescs.push_back(makeDesc("PSReflectionSSSMain", RHI::RHIShaderStage::Fragment));
        outDescs.push_back(makeDesc("VSMainParticleBillboard", RHI::RHIShaderStage::Vertex,
            {{"KITE_PARTICLE_VERTEX", "1"}, {"KITE_PARTICLE_BILLBOARD_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("VSMainParticleRibbon", RHI::RHIShaderStage::Vertex,
            {{"KITE_PARTICLE_VERTEX", "1"}, {"KITE_PARTICLE_RIBBON_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("VSMainParticleMesh", RHI::RHIShaderStage::Vertex,
            {{"KITE_PARTICLE_VERTEX", "1"}, {"KITE_PARTICLE_MESH_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("PSMainParticle", RHI::RHIShaderStage::Fragment, {{"KITE_PARTICLE_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("PSParticleReactiveMain", RHI::RHIShaderStage::Fragment, {{"KITE_PARTICLE_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("PSParticleNormalMain", RHI::RHIShaderStage::Fragment, {{"KITE_PARTICLE_VERTEX", "1"}}));
        outDescs.push_back(makeDesc("PSReceiverPrepMain", RHI::RHIShaderStage::Fragment,
            {{"KITE_STAGE1_RECEIVER_PREP", "1"}}));
        const bool isCutout = (candidate.SurfaceType == "Cutout" || candidate.SurfaceType == "AlphaCutout");
        if (isCutout) {
            outDescs.push_back(makeDesc("PSDepthOnlyMain", RHI::RHIShaderStage::Fragment,
                {{"KITE_DEPTH_ONLY_PREPASS", "1"}}));
        }
        if (candidate.BindlessEligibility.Eligible && !candidate.BindlessHLSL.empty()) {
            auto makeBindlessDesc = [&](const char* entry, RHI::RHIShaderStage stage,
                                        std::vector<RHI::RHIShaderMacro> macros = {}) {
                RHI::RHIShaderCompileDesc d;
                d.Source = candidate.BindlessHLSL;
                d.SourcePath = "mg_generated_bindless_material.hlsl";
                d.Format = candidate.BindlessFragment.Format;
                d.Stage = stage;
                d.EntryPoint = entry;
                d.Macros.push_back({"KITE_MATERIAL_GRAPH_BINDLESS_SPACE9", "1"});
                for (auto& m : macros) {
                    d.Macros.push_back(std::move(m));
                }
                return d;
            };
            outDescs.push_back(makeBindlessDesc("VSMain", RHI::RHIShaderStage::Vertex));
            outDescs.push_back(makeBindlessDesc("VSMain", RHI::RHIShaderStage::Vertex,
                {{"KITE_MATERIAL_GRAPH_BINDLESS_INDIRECT_INSTANCE_STREAM", "1"}}));
            outDescs.push_back(makeBindlessDesc("PSMain", RHI::RHIShaderStage::Fragment));
            outDescs.push_back(makeBindlessDesc("PSNormalMain", RHI::RHIShaderStage::Fragment, {{"KITE_NORMAL_PASS", "1"}}));
            outDescs.push_back(makeBindlessDesc("PSReflectionMain", RHI::RHIShaderStage::Fragment));
            outDescs.push_back(makeBindlessDesc("PSSSSMain", RHI::RHIShaderStage::Fragment));
            outDescs.push_back(makeBindlessDesc("PSReflectionSSSMain", RHI::RHIShaderStage::Fragment));
            outDescs.push_back(makeBindlessDesc("PSReceiverPrepMain", RHI::RHIShaderStage::Fragment, {{"KITE_STAGE1_RECEIVER_PREP", "1"}}));
            if (isCutout) {
                outDescs.push_back(makeBindlessDesc("PSDepthOnlyMain", RHI::RHIShaderStage::Fragment, {{"KITE_DEPTH_ONLY_PREPASS", "1"}}));
            }
        }
        if (candidate.VisMaterialEvalEligibility.Eligible && !candidate.VisMaterialEvalHLSL.empty()) {
            RHI::RHIShaderCompileDesc visEvalDesc;
            visEvalDesc.Source = candidate.VisMaterialEvalHLSL;
            visEvalDesc.SourcePath = "VisMaterialGraphEvaluate_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
            visEvalDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
            visEvalDesc.Format = candidate.VisMaterialEvalCS.Format;
            visEvalDesc.Stage = RHI::RHIShaderStage::Compute;
            visEvalDesc.EntryPoint = "CSMain";
            visEvalDesc.ShaderModel = "6_0";
            visEvalDesc.HLSLVersion = "2021";
            outDescs.push_back(std::move(visEvalDesc));

            if (candidate.HasVisWPO && !candidate.VisWPORasterHLSL.empty() && !candidate.VisWPOMeshHLSL.empty() &&
                !candidate.VisStage1ExtractWPOHLSL.empty()) {
                RHI::RHIShaderCompileDesc wpoVsDesc;
                wpoVsDesc.Source = candidate.VisWPORasterHLSL;
                wpoVsDesc.SourcePath = "VisBufferRasterWPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                wpoVsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                wpoVsDesc.Format = candidate.VisWPORasterVS.Format;
                wpoVsDesc.Stage = RHI::RHIShaderStage::Vertex;
                wpoVsDesc.EntryPoint = "VSIndirectMain";
                wpoVsDesc.ShaderModel = "6_0";
                wpoVsDesc.HLSLVersion = "2021";
                if (isCutout) wpoVsDesc.Macros = { { "KITE_VIS_CUTOUT", "1" } };
                outDescs.push_back(std::move(wpoVsDesc));

                RHI::RHIShaderCompileDesc wpoMsDesc;
                wpoMsDesc.Source = candidate.VisWPOMeshHLSL;
                wpoMsDesc.SourcePath = "VisBufferMeshShaderWPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                wpoMsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                wpoMsDesc.Format = candidate.VisWPOMeshMS.Format;
                wpoMsDesc.Stage = RHI::RHIShaderStage::Mesh;
                wpoMsDesc.EntryPoint = "MSMain";
                wpoMsDesc.ShaderModel = "6_5";
                wpoMsDesc.HLSLVersion = "2021";
                if (isCutout) wpoMsDesc.Macros = { { "KITE_VIS_CUTOUT", "1" } };
                outDescs.push_back(std::move(wpoMsDesc));

                RHI::RHIShaderCompileDesc wpoS1Desc;
                wpoS1Desc.Source = candidate.VisStage1ExtractWPOHLSL;
                wpoS1Desc.SourcePath = "VisBufferStage1ExtractWPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                wpoS1Desc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                wpoS1Desc.Format = candidate.VisStage1ExtractWPOCS.Format;
                wpoS1Desc.Stage = RHI::RHIShaderStage::Compute;
                wpoS1Desc.EntryPoint = "CSMain";
                wpoS1Desc.ShaderModel = "6_0";
                wpoS1Desc.HLSLVersion = "2021";
                outDescs.push_back(std::move(wpoS1Desc));

                if (!candidate.VSMWPORasterHLSL.empty()) {
                    RHI::RHIShaderCompileDesc vsmVsDesc;
                    vsmVsDesc.Source = candidate.VSMWPORasterHLSL;
                    vsmVsDesc.SourcePath = "VSMClusterRasterHW_WPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                    vsmVsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                    vsmVsDesc.Format = candidate.VSMWPORasterVS.Format;
                    vsmVsDesc.Stage = RHI::RHIShaderStage::Vertex;
                    vsmVsDesc.EntryPoint = "VSFallbackMain";
                    vsmVsDesc.ShaderModel = "6_0";
                    vsmVsDesc.HLSLVersion = "2021";
                    vsmVsDesc.Macros = {
                        { "KITE_VSM_HW_VERTEX_FALLBACK", "1" },
                        { "KITE_VSM_HW_USE_SPACE9", "1" },
                        { "KITE_VSM_GRAPH_WPO", "1" }
                    };
                    outDescs.push_back(std::move(vsmVsDesc));

                    RHI::RHIShaderCompileDesc vsmMsDesc;
                    vsmMsDesc.Source = candidate.VSMWPORasterHLSL;
                    vsmMsDesc.SourcePath = "VSMClusterRasterHW_WPOMesh_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                    vsmMsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                    vsmMsDesc.Format = candidate.VSMWPOMeshMS.Format;
                    vsmMsDesc.Stage = RHI::RHIShaderStage::Mesh;
                    vsmMsDesc.EntryPoint = "MSMain";
                    vsmMsDesc.ShaderModel = "6_5";
                    vsmMsDesc.HLSLVersion = "2021";
                    vsmMsDesc.Macros = {
                        { "KITE_VSM_HW_MESH_SHADER", "1" },
                        { "KITE_VSM_HW_USE_SPACE9", "1" },
                        { "KITE_VSM_GRAPH_WPO", "1" }
                    };
                    outDescs.push_back(std::move(vsmMsDesc));
                }
            }
            if (candidate.HasVisCutout && !candidate.VisCutoutGraphHLSL.empty()) {
                RHI::RHIShaderCompileDesc cutPsDesc;
                cutPsDesc.Source = candidate.VisCutoutGraphHLSL;
                cutPsDesc.SourcePath = "VisBufferRasterCutoutGraph_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                cutPsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                cutPsDesc.Format = candidate.VisCutoutGraphPS.Format;
                cutPsDesc.Stage = RHI::RHIShaderStage::Fragment;
                cutPsDesc.EntryPoint = "PSMain";
                cutPsDesc.ShaderModel = "6_0";
                cutPsDesc.HLSLVersion = "2021";
                outDescs.push_back(std::move(cutPsDesc));

                RHI::RHIShaderCompileDesc cutMsPsDesc;
                cutMsPsDesc.Source = candidate.VisCutoutGraphHLSL;
                cutMsPsDesc.SourcePath = "VisBufferMeshCutoutGraph_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                cutMsPsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                cutMsPsDesc.Format = candidate.VisCutoutMeshGraphPS.Format;
                cutMsPsDesc.Stage = RHI::RHIShaderStage::Fragment;
                cutMsPsDesc.EntryPoint = "PSMeshMain";
                cutMsPsDesc.ShaderModel = "6_5";
                cutMsPsDesc.HLSLVersion = "2021";
                cutMsPsDesc.Macros = { { "KITE_VIS_MESH_SHADER", "1" } };
                outDescs.push_back(std::move(cutMsPsDesc));
            }
        }
        return true;
    }

    bool MaterialGraphProgram::ValidatePrewarmedReflections(
        const MaterialGraphDocument& document,
        RHI::RHIShaderFormat format,
        const std::vector<RHI::RHIShaderReflection>& stageReflections,
        MaterialGraphDiagnostic* error,
        const MaterialNodeRegistry& definitions,
        const MaterialHLSLRegistry& lowerings,
        RHI::RHIType backend) {
        CompiledMaterialGraphProgram candidate;
        if (!Prepare(document, format, candidate, error, definitions, lowerings, MaterialGraphCompilerBackend::DXC, backend)) {
            return false;
        }
        const bool isCutout = (candidate.SurfaceType == "Cutout" || candidate.SurfaceType == "AlphaCutout");
        const bool hasBindlessFrag = candidate.BindlessEligibility.Eligible && !candidate.BindlessHLSL.empty();
        const bool hasVisEvalCS = candidate.VisMaterialEvalEligibility.Eligible && !candidate.VisMaterialEvalHLSL.empty();
        const bool hasVisWPO = hasVisEvalCS && candidate.HasVisWPO &&
                               !candidate.VisWPORasterHLSL.empty() && !candidate.VisWPOMeshHLSL.empty() &&
                               !candidate.VisStage1ExtractWPOHLSL.empty();
        const bool hasVSMWPO = hasVisWPO && !candidate.VSMWPORasterHLSL.empty();
        const bool hasVisCutout = hasVisEvalCS && candidate.HasVisCutout && !candidate.VisCutoutGraphHLSL.empty();
        const size_t expectedCount = 14u + (isCutout ? 1u : 0u) +
                                     (hasBindlessFrag ? (isCutout ? 9u : 8u) : 0u) +
                                     (hasVisEvalCS ? 1u : 0u) +
                                     (hasVisWPO ? (hasVSMWPO ? 5u : 3u) : 0u) +
                                     (hasVisCutout ? 2u : 0u);
        if (stageReflections.size() != expectedCount) {
            if (error) {
                *error = CompileError(
                    document,
                    "Expected " + std::to_string(expectedCount) + " MaterialGraph stage reflections for validation (got " +
                    std::to_string(stageReflections.size()) + ")",
                    "MG_REFL_COUNT",
                    "Validate");
            }
            return false;
        }
        candidate.ParticleBillboardVertex.Data = { 1 };
        candidate.ParticleRibbonVertex.Data = { 1 };
        candidate.ParticleMeshVertex.Data = { 1 };
        candidate.Reflection = RHI::RHIShaderReflection::Merge({ stageReflections[0], stageReflections[2] });
        candidate.SkinnedReflection = RHI::RHIShaderReflection::Merge({ stageReflections[1], stageReflections[2] });
        candidate.ReceiverPrepReflection = RHI::RHIShaderReflection::Merge({ stageReflections[0], stageReflections[13] });
        candidate.SkinnedReceiverPrepReflection = RHI::RHIShaderReflection::Merge({ stageReflections[1], stageReflections[13] });
        size_t nextIdx = 14u;
        if (isCutout) {
            candidate.DepthOnlyFragment.Data = { 1 };
            candidate.DepthOnlyReflection = RHI::RHIShaderReflection::Merge({ stageReflections[0], stageReflections[nextIdx] });
            candidate.SkinnedDepthOnlyReflection = RHI::RHIShaderReflection::Merge({ stageReflections[1], stageReflections[nextIdx] });
            ++nextIdx;
        }
        candidate.ParticleBillboardReflection = RHI::RHIShaderReflection::Merge({ stageReflections[7], stageReflections[10] });
        candidate.ParticleRibbonReflection = RHI::RHIShaderReflection::Merge({ stageReflections[8], stageReflections[10] });
        candidate.ParticleMeshReflection = RHI::RHIShaderReflection::Merge({ stageReflections[9], stageReflections[10] });
        if (hasBindlessFrag) {
            const size_t bindlessVsIdx = nextIdx++;
            candidate.BindlessVertex.Data = { 1 };
            ++nextIdx;
            candidate.BindlessIndirectVertex.Data = { 1 };
            candidate.BindlessFragment.Data = { 1 };
            candidate.BindlessReflection = RHI::RHIShaderReflection::Merge({ stageReflections[bindlessVsIdx], stageReflections[nextIdx++] });
            candidate.BindlessNormalFragment.Data = { 1 };
            ++nextIdx;
            candidate.BindlessReflectionFragment.Data = { 1 };
            ++nextIdx;
            candidate.BindlessSSSFragment.Data = { 1 };
            ++nextIdx;
            candidate.BindlessReflectionSSSFragment.Data = { 1 };
            ++nextIdx;
            candidate.BindlessReceiverPrepFragment.Data = { 1 };
            candidate.BindlessReceiverPrepReflection = RHI::RHIShaderReflection::Merge({ stageReflections[bindlessVsIdx], stageReflections[nextIdx++] });
            if (isCutout) {
                candidate.BindlessDepthOnlyFragment.Data = { 1 };
                candidate.BindlessDepthOnlyReflection = RHI::RHIShaderReflection::Merge({ stageReflections[bindlessVsIdx], stageReflections[nextIdx++] });
            }
        }
        if (hasVisEvalCS) {
            candidate.VisMaterialEvalCS.Data = { 1 };
            candidate.VisMaterialEvalReflection = stageReflections[nextIdx++];
            if (hasVisWPO) {
                candidate.VisWPORasterVS.Data = { 1 };
                candidate.VisWPOMeshMS.Data = { 1 };
                candidate.VisStage1ExtractWPOCS.Data = { 1 };
            }
        }
        return Finalize(candidate, error);
    }

    bool MaterialGraphProgram::Prepare(const MaterialGraphDocument& document, RHI::RHIShaderFormat format,
                                     CompiledMaterialGraphProgram& candidate, MaterialGraphDiagnostic* error,
                                     const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings,
                                     MaterialGraphCompilerBackend compiler, RHI::RHIType backend) {
        if(error) *error={};
        auto fail=[&](std::string message,const char* code,std::string stage="Route") {if(error)*error=CompileError(document,std::move(message),code,std::move(stage));return false;};
        if(format!=RHI::RHIShaderFormat::DXIL && format!=RHI::RHIShaderFormat::SPIRV)
            return fail("Material graphs require the DXIL or SPIR-V compiler backend","MG_SHADER_FORMAT");
        (void)backend;
        if(compiler!=MaterialGraphCompilerBackend::DXC && compiler!=MaterialGraphCompilerBackend::Slang)
            return fail("Unknown material graph compiler backend","MG_SHADER_COMPILER");
        if(!MaterialGraphHLSL::Lower(document,candidate.Graph,error,definitions,lowerings)) return false;
        candidate.HLSL=AssembleMaterialSurfaceShader(candidate.Graph.Declarations,candidate.Graph.SurfaceFunction);
        if (compiler == MaterialGraphCompilerBackend::DXC) {
            MaterialGraphDiagnostic bindlessDiag;
            if (MaterialGraphHLSL::EvaluateBindlessEligibility(document, candidate.BindlessEligibility, &bindlessDiag, definitions, lowerings) &&
                MaterialGraphHLSL::LowerBindless(document, candidate.BindlessGraph, &candidate.BindlessEligibility, &bindlessDiag, definitions, lowerings)) {
                candidate.BindlessHLSL = AssembleMaterialSurfaceShader(candidate.BindlessGraph.Declarations, candidate.BindlessGraph.SurfaceFunction);
                candidate.BindlessVertex.Format = format;
                candidate.BindlessIndirectVertex.Format = format;
                candidate.BindlessFragment.Format = format;
                candidate.BindlessNormalFragment.Format = format;
                candidate.BindlessReflectionFragment.Format = format;
                candidate.BindlessSSSFragment.Format = format;
                candidate.BindlessReflectionSSSFragment.Format = format;
                candidate.BindlessReceiverPrepFragment.Format = format;
                candidate.BindlessDepthOnlyFragment.Format = format;
            } else {
                candidate.BindlessEligibility.Eligible = false;
                if (candidate.BindlessEligibility.Reason.empty()) {
                    candidate.BindlessEligibility.Reason = bindlessDiag.Message;
                }
            }

            MaterialGraphDiagnostic visEvalDiag;
            if (MaterialGraphHLSL::EvaluateBindlessComputeEligibility(document, candidate.VisMaterialEvalEligibility, &visEvalDiag, definitions, lowerings) &&
                MaterialGraphHLSL::LowerBindlessCompute(document, candidate.VisMaterialEvalGraph, &candidate.VisMaterialEvalEligibility, &visEvalDiag, definitions, lowerings)) {
                candidate.VisMaterialEvalHLSL = AssembleVisMaterialGraphEvaluateShader(
                    candidate.VisMaterialEvalGraph.Declarations,
                    candidate.VisMaterialEvalGraph.SurfaceFunction);
                candidate.VisMaterialEvalCS.Format = format;
                candidate.VisMaterialEvalLayoutHash = candidate.VisMaterialEvalGraph.ComputeLayoutHash;
                candidate.VisMaterialEvalLayoutHashHex = candidate.VisMaterialEvalGraph.ComputeLayoutHashHex;
                const uint32_t folded = static_cast<uint32_t>(
                    (candidate.VisMaterialEvalLayoutHash & 0xFFFFFFFFull) ^
                    (candidate.VisMaterialEvalLayoutHash >> 32u));
                candidate.VisMaterialEvalLayoutHash32 = (folded == 0u) ? 1u : folded;
                if (candidate.VisMaterialEvalGraph.SurfaceType == "Cutout" ||
                    candidate.VisMaterialEvalGraph.SurfaceType == "AlphaCutout") {
                    candidate.HasVisCutout = true;
                    candidate.VisCutoutGraphHLSL = AssembleVisBufferCutoutGraphPS(
                        candidate.VisMaterialEvalGraph.Declarations,
                        candidate.VisMaterialEvalGraph.SurfaceFunction);
                    candidate.VisCutoutGraphPS.Format = format;
                    candidate.VisCutoutMeshGraphPS.Format = format;
                }
                if (candidate.VisMaterialEvalGraph.UsesWPO) {
                    candidate.HasVisWPO = true;
                    candidate.VisWPORasterHLSL = AssembleVisBufferWPORasterShader(
                        candidate.VisMaterialEvalGraph.Declarations,
                        candidate.VisMaterialEvalGraph.WPOFunction);
                    candidate.VisWPOMeshHLSL = AssembleVisBufferWPOMeshShader(
                        candidate.VisMaterialEvalGraph.Declarations,
                        candidate.VisMaterialEvalGraph.WPOFunction);
                    candidate.VisStage1ExtractWPOHLSL = AssembleVisBufferStage1ExtractWPOShader(
                        candidate.VisMaterialEvalGraph.Declarations,
                        candidate.VisMaterialEvalGraph.WPOFunction);
                    candidate.VSMWPORasterHLSL = AssembleVSMClusterRasterWPOShader(
                        candidate.VisMaterialEvalGraph.Declarations,
                        candidate.VisMaterialEvalGraph.WPOFunction);
                    candidate.VisWPORasterVS.Format = format;
                    candidate.VisWPOMeshMS.Format = format;
                    candidate.VisStage1ExtractWPOCS.Format = format;
                    candidate.VSMWPORasterVS.Format = format;
                    candidate.VSMWPOMeshMS.Format = format;
                }
            } else {
                candidate.VisMaterialEvalEligibility.Eligible = false;
                if (candidate.VisMaterialEvalEligibility.Reason.empty()) {
                    candidate.VisMaterialEvalEligibility.Reason = visEvalDiag.Message;
                }
            }
        } else {
            candidate.BindlessEligibility.Eligible = false;
            candidate.BindlessEligibility.Reason = "MG_BINDLESS_COMPILER: bindless lowering uses DXC backend";
            candidate.VisMaterialEvalEligibility.Eligible = false;
            candidate.VisMaterialEvalEligibility.Reason = candidate.BindlessEligibility.Reason;
        }
        candidate.ParameterSchema=document.Parameters;
        candidate.SurfaceType=document.SurfaceType;
        candidate.CullMode=document.CullMode; candidate.DepthWrite=document.DepthWrite;
        candidate.Vertex.Format=candidate.SkinnedVertex.Format=candidate.ParticleBillboardVertex.Format=
            candidate.ParticleRibbonVertex.Format=candidate.ParticleMeshVertex.Format=candidate.Fragment.Format=format;
        candidate.ParticleFragment.Format=candidate.ParticleReactiveFragment.Format=candidate.ParticleNormalFragment.Format=format;
        candidate.Compiler=compiler;
        std::string compilerIdentity="DXC:graph-contract-1";
        if(compiler==MaterialGraphCompilerBackend::Slang) {
            std::string unavailable;
            if(!RHI::RHISlangCompiler::Get().IsAvailable(&unavailable))return fail(unavailable,"MG_COMPILER_UNAVAILABLE");
            compilerIdentity=RHI::RHISlangCompiler::Get().Identity();
        }
        // Collision-free, process-local content identity. The fixed compiler contract
        // is part of this version: SM6_0, HLSL2021, O3, VSMain/PSMain/PSNormalMain,
        // Vulkan1.3 DX layout.
        candidate.ShaderKey="MaterialGraphShader:12:"+std::to_string(compilerIdentity.size())+":"+compilerIdentity+":"+std::to_string(static_cast<unsigned>(format))+":"+
            std::to_string(candidate.Graph.CompilerKey.size())+":"+candidate.Graph.CompilerKey+":"+
            candidate.VisMaterialEvalLayoutHashHex+":"+candidate.HLSL;
        return true;
    }

    bool MaterialGraphProgram::CompilePrepared(const MaterialGraphDocument& document, CompiledMaterialGraphProgram& candidate,
                                             MaterialGraphDiagnostic* error) {
        auto fail=[&](std::string message,const char* code,std::string stage) {if(error)*error=CompileError(document,std::move(message),code,std::move(stage));return false;};
        auto& compiler=RHI::RHIShaderCompiler::Get();
        const bool slang=candidate.Compiler==MaterialGraphCompilerBackend::Slang;
        RHI::RHIShaderCompileDesc description; description.Source=candidate.HLSL;
        description.SourcePath="mg_generated_material.hlsl"; description.Format=candidate.Vertex.Format;
        description.Stage=RHI::RHIShaderStage::Vertex; description.EntryPoint="VSMain";
        auto compile=[&](){return slang?RHI::RHISlangCompiler::Get().Compile(description):compiler.Compile(description);};
        auto vertex=compile();
        if(!vertex.Success || !vertex.Bytecode.IsValid()) return fail("Vertex compilation failed: "+vertex.ErrorMessage,slang?"MG_SLANG_VERTEX":"MG_DXC_VERTEX","ShaderCompile:Vertex");
        description.EntryPoint="VSMainSkinned";
        description.Macros={{"KITE_SKINNED_VERTEX","1"}};
        auto skinnedVertex=compile();
        description.Macros.clear();
        if(!skinnedVertex.Success || !skinnedVertex.Bytecode.IsValid()) return fail("Skinned vertex compilation failed: "+skinnedVertex.ErrorMessage,slang?"MG_SLANG_VERTEX":"MG_DXC_VERTEX","ShaderCompile:VertexSkinned");
        description.EntryPoint="PSMain";
        description.Stage=RHI::RHIShaderStage::Fragment;
        auto fragment=compile();
        if(!fragment.Success || !fragment.Bytecode.IsValid()) return fail("Fragment compilation failed: "+fragment.ErrorMessage,slang?"MG_SLANG_FRAGMENT":"MG_DXC_FRAGMENT","ShaderCompile:Fragment");
        description.EntryPoint="PSNormalMain";
        description.Macros={{"KITE_NORMAL_PASS","1"}};
        auto normal=compile();
        description.Macros.clear();
        if(!normal.Success || !normal.Bytecode.IsValid()) return fail("Normal fragment compilation failed: "+normal.ErrorMessage,slang?"MG_SLANG_NORMAL":"MG_DXC_NORMAL","ShaderCompile:Normal");
        description.EntryPoint="PSReceiverPrepMain";
        description.Macros={{"KITE_STAGE1_RECEIVER_PREP","1"}};
        auto receiverPrepFrag=compile();
        description.Macros.clear();
        if(!receiverPrepFrag.Success || !receiverPrepFrag.Bytecode.IsValid()) return fail("Receiver prep fragment compilation failed: "+receiverPrepFrag.ErrorMessage,slang?"MG_SLANG_RECEIVER_PREP":"MG_DXC_RECEIVER_PREP","ShaderCompile:ReceiverPrep");
        const bool isCutoutGraph = (candidate.SurfaceType == "Cutout" || candidate.SurfaceType == "AlphaCutout");
        RHI::RHIShaderCompileResult depthOnlyFrag;
        if (isCutoutGraph) {
            description.EntryPoint="PSDepthOnlyMain";
            description.Macros={{"KITE_DEPTH_ONLY_PREPASS","1"}};
            depthOnlyFrag=compile();
            description.Macros.clear();
            if(!depthOnlyFrag.Success || !depthOnlyFrag.Bytecode.IsValid()) return fail("Depth-only fragment compilation failed: "+depthOnlyFrag.ErrorMessage,slang?"MG_SLANG_DEPTH_ONLY":"MG_DXC_DEPTH_ONLY","ShaderCompile:DepthOnly");
        }
        description.EntryPoint="PSReflectionMain";
        auto reflectionFrag=compile();
        if(!reflectionFrag.Success || !reflectionFrag.Bytecode.IsValid()) return fail("Reflection fragment compilation failed: "+reflectionFrag.ErrorMessage,slang?"MG_SLANG_REFLECTION":"MG_DXC_REFLECTION","ShaderCompile:Reflection");
        description.EntryPoint="PSSSSMain";
        auto sssFrag=compile();
        if(!sssFrag.Success || !sssFrag.Bytecode.IsValid()) return fail("SSS fragment compilation failed: "+sssFrag.ErrorMessage,slang?"MG_SLANG_SSS":"MG_DXC_SSS","ShaderCompile:SSS");
        description.EntryPoint="PSReflectionSSSMain";
        auto reflectionSSSFrag=compile();
        if(!reflectionSSSFrag.Success || !reflectionSSSFrag.Bytecode.IsValid()) return fail("Reflection SSS fragment compilation failed: "+reflectionSSSFrag.ErrorMessage,slang?"MG_SLANG_REFLECTION_SSS":"MG_DXC_REFLECTION_SSS","ShaderCompile:ReflectionSSS");
        description.Stage=RHI::RHIShaderStage::Vertex;
        description.EntryPoint="VSMainParticleBillboard";
        description.Macros={{"KITE_PARTICLE_VERTEX","1"},{"KITE_PARTICLE_BILLBOARD_VERTEX","1"}};
        auto particleBillboardVS=compile();
        if(!particleBillboardVS.Success || !particleBillboardVS.Bytecode.IsValid()) return fail("Particle billboard vertex compilation failed: "+particleBillboardVS.ErrorMessage,slang?"MG_SLANG_VERTEX":"MG_DXC_VERTEX","ShaderCompile:VertexParticleBillboard");
        description.EntryPoint="VSMainParticleRibbon";
        description.Macros={{"KITE_PARTICLE_VERTEX","1"},{"KITE_PARTICLE_RIBBON_VERTEX","1"}};
        auto particleRibbonVS=compile();
        if(!particleRibbonVS.Success || !particleRibbonVS.Bytecode.IsValid()) return fail("Particle ribbon vertex compilation failed: "+particleRibbonVS.ErrorMessage,slang?"MG_SLANG_VERTEX":"MG_DXC_VERTEX","ShaderCompile:VertexParticleRibbon");
        description.EntryPoint="VSMainParticleMesh";
        description.Macros={{"KITE_PARTICLE_VERTEX","1"},{"KITE_PARTICLE_MESH_VERTEX","1"}};
        auto particleMeshVS=compile();
        if(!particleMeshVS.Success || !particleMeshVS.Bytecode.IsValid()) return fail("Particle mesh vertex compilation failed: "+particleMeshVS.ErrorMessage,slang?"MG_SLANG_VERTEX":"MG_DXC_VERTEX","ShaderCompile:VertexParticleMesh");
        description.Stage=RHI::RHIShaderStage::Fragment;
        description.EntryPoint="PSMainParticle";
        description.Macros={{"KITE_PARTICLE_VERTEX","1"}};
        auto particleFrag=compile();
        if(!particleFrag.Success || !particleFrag.Bytecode.IsValid()) return fail("Particle fragment compilation failed: "+particleFrag.ErrorMessage,slang?"MG_SLANG_FRAGMENT":"MG_DXC_FRAGMENT","ShaderCompile:ParticleFragment");
        description.EntryPoint="PSParticleReactiveMain";
        auto particleReactiveFrag=compile();
        if(!particleReactiveFrag.Success || !particleReactiveFrag.Bytecode.IsValid()) return fail("Particle reactive fragment compilation failed: "+particleReactiveFrag.ErrorMessage,slang?"MG_SLANG_FRAGMENT":"MG_DXC_FRAGMENT","ShaderCompile:ParticleReactive");
        description.EntryPoint="PSParticleNormalMain";
        auto particleNormalFrag=compile();
        description.Macros.clear();
        if(!particleNormalFrag.Success || !particleNormalFrag.Bytecode.IsValid()) return fail("Particle normal fragment compilation failed: "+particleNormalFrag.ErrorMessage,slang?"MG_SLANG_NORMAL":"MG_DXC_NORMAL","ShaderCompile:ParticleNormal");
        candidate.Vertex=std::move(vertex.Bytecode); candidate.SkinnedVertex=std::move(skinnedVertex.Bytecode);
        candidate.ParticleBillboardVertex=std::move(particleBillboardVS.Bytecode);
        candidate.ParticleRibbonVertex=std::move(particleRibbonVS.Bytecode);
        candidate.ParticleMeshVertex=std::move(particleMeshVS.Bytecode);
        candidate.Fragment=std::move(fragment.Bytecode); candidate.NormalFragment=std::move(normal.Bytecode);
        candidate.ReceiverPrepFragment=std::move(receiverPrepFrag.Bytecode);
        if (isCutoutGraph) {
            candidate.DepthOnlyFragment=std::move(depthOnlyFrag.Bytecode);
        }
        candidate.ReflectionFragment=std::move(reflectionFrag.Bytecode);
        candidate.SSSFragment=std::move(sssFrag.Bytecode);
        candidate.ReflectionSSSFragment=std::move(reflectionSSSFrag.Bytecode);
        candidate.ParticleFragment=std::move(particleFrag.Bytecode);
        candidate.ParticleReactiveFragment=std::move(particleReactiveFrag.Bytecode);
        candidate.ParticleNormalFragment=std::move(particleNormalFrag.Bytecode);
        candidate.Reflection=RHI::RHIShaderReflection::Merge({vertex.Reflection,fragment.Reflection});
        candidate.SkinnedReflection=RHI::RHIShaderReflection::Merge({skinnedVertex.Reflection,fragment.Reflection});
        candidate.ReceiverPrepReflection=RHI::RHIShaderReflection::Merge({vertex.Reflection,receiverPrepFrag.Reflection});
        candidate.SkinnedReceiverPrepReflection=RHI::RHIShaderReflection::Merge({skinnedVertex.Reflection,receiverPrepFrag.Reflection});
        if (isCutoutGraph) {
            candidate.DepthOnlyReflection=RHI::RHIShaderReflection::Merge({vertex.Reflection,depthOnlyFrag.Reflection});
            candidate.SkinnedDepthOnlyReflection=RHI::RHIShaderReflection::Merge({skinnedVertex.Reflection,depthOnlyFrag.Reflection});
        }
        candidate.ParticleBillboardReflection=RHI::RHIShaderReflection::Merge({particleBillboardVS.Reflection,particleFrag.Reflection});
        candidate.ParticleRibbonReflection=RHI::RHIShaderReflection::Merge({particleRibbonVS.Reflection,particleFrag.Reflection});
        candidate.ParticleMeshReflection=RHI::RHIShaderReflection::Merge({particleMeshVS.Reflection,particleFrag.Reflection});
        if (candidate.BindlessEligibility.Eligible && !candidate.BindlessHLSL.empty()) {
            RHI::RHIShaderCompileDesc bindlessVsDesc;
            bindlessVsDesc.Source = candidate.BindlessHLSL;
            bindlessVsDesc.SourcePath = "mg_generated_bindless_material.hlsl";
            bindlessVsDesc.Format = candidate.BindlessVertex.Format;
            bindlessVsDesc.Stage = RHI::RHIShaderStage::Vertex;
            bindlessVsDesc.EntryPoint = "VSMain";
            bindlessVsDesc.Macros = { { "KITE_MATERIAL_GRAPH_BINDLESS_SPACE9", "1" } };
            auto bindlessVS = compiler.Compile(bindlessVsDesc);

            RHI::RHIShaderCompileDesc bindlessDesc;
            bindlessDesc.Source = candidate.BindlessHLSL;
            bindlessDesc.SourcePath = "mg_generated_bindless_material.hlsl";
            bindlessDesc.Format = candidate.BindlessFragment.Format;
            bindlessDesc.Stage = RHI::RHIShaderStage::Fragment;
            bindlessDesc.EntryPoint = "PSMain";
            bindlessDesc.Macros = { { "KITE_MATERIAL_GRAPH_BINDLESS_SPACE9", "1" } };
            auto bindlessFrag = compiler.Compile(bindlessDesc);
            if (bindlessVS.Success && bindlessVS.Bytecode.IsValid() &&
                bindlessFrag.Success && bindlessFrag.Bytecode.IsValid()) {
                candidate.BindlessVertex = std::move(bindlessVS.Bytecode);
                RHI::RHIShaderCompileDesc bindlessIndirectVsDesc = bindlessVsDesc;
                bindlessIndirectVsDesc.Macros.push_back({ "KITE_MATERIAL_GRAPH_BINDLESS_INDIRECT_INSTANCE_STREAM", "1" });
                auto bindlessIndirectVS = compiler.Compile(bindlessIndirectVsDesc);
                if (bindlessIndirectVS.Success && bindlessIndirectVS.Bytecode.IsValid()) {
                    candidate.BindlessIndirectVertex = std::move(bindlessIndirectVS.Bytecode);
                }
                candidate.BindlessFragment = std::move(bindlessFrag.Bytecode);
                candidate.BindlessReflection = RHI::RHIShaderReflection::Merge({ bindlessVS.Reflection, bindlessFrag.Reflection });

                RHI::RHIShaderCompileDesc bindlessNormalDesc = bindlessDesc;
                bindlessNormalDesc.EntryPoint = "PSNormalMain";
                bindlessNormalDesc.Macros = { { "KITE_MATERIAL_GRAPH_BINDLESS_SPACE9", "1" }, { "KITE_NORMAL_PASS", "1" } };
                auto bindlessNormalFrag = compiler.Compile(bindlessNormalDesc);
                if (bindlessNormalFrag.Success && bindlessNormalFrag.Bytecode.IsValid()) {
                    candidate.BindlessNormalFragment = std::move(bindlessNormalFrag.Bytecode);
                }

                RHI::RHIShaderCompileDesc bindlessReflDesc = bindlessDesc;
                bindlessReflDesc.EntryPoint = "PSReflectionMain";
                auto bindlessReflFrag = compiler.Compile(bindlessReflDesc);
                if (bindlessReflFrag.Success && bindlessReflFrag.Bytecode.IsValid()) {
                    candidate.BindlessReflectionFragment = std::move(bindlessReflFrag.Bytecode);
                }

                RHI::RHIShaderCompileDesc bindlessSSSDesc = bindlessDesc;
                bindlessSSSDesc.EntryPoint = "PSSSSMain";
                auto bindlessSSSFrag = compiler.Compile(bindlessSSSDesc);
                if (bindlessSSSFrag.Success && bindlessSSSFrag.Bytecode.IsValid()) {
                    candidate.BindlessSSSFragment = std::move(bindlessSSSFrag.Bytecode);
                }

                RHI::RHIShaderCompileDesc bindlessReflSSSDesc = bindlessDesc;
                bindlessReflSSSDesc.EntryPoint = "PSReflectionSSSMain";
                auto bindlessReflSSSFrag = compiler.Compile(bindlessReflSSSDesc);
                if (bindlessReflSSSFrag.Success && bindlessReflSSSFrag.Bytecode.IsValid()) {
                    candidate.BindlessReflectionSSSFragment = std::move(bindlessReflSSSFrag.Bytecode);
                }

                RHI::RHIShaderCompileDesc bindlessPrepDesc = bindlessDesc;
                bindlessPrepDesc.EntryPoint = "PSReceiverPrepMain";
                bindlessPrepDesc.Macros = { { "KITE_MATERIAL_GRAPH_BINDLESS_SPACE9", "1" }, { "KITE_STAGE1_RECEIVER_PREP", "1" } };
                auto bindlessPrepFrag = compiler.Compile(bindlessPrepDesc);
                if (bindlessPrepFrag.Success && bindlessPrepFrag.Bytecode.IsValid()) {
                    candidate.BindlessReceiverPrepFragment = std::move(bindlessPrepFrag.Bytecode);
                    candidate.BindlessReceiverPrepReflection = RHI::RHIShaderReflection::Merge({ bindlessVS.Reflection, bindlessPrepFrag.Reflection });
                }
                if (isCutoutGraph) {
                    RHI::RHIShaderCompileDesc bindlessDepthDesc = bindlessDesc;
                    bindlessDepthDesc.EntryPoint = "PSDepthOnlyMain";
                    bindlessDepthDesc.Macros = { { "KITE_MATERIAL_GRAPH_BINDLESS_SPACE9", "1" }, { "KITE_DEPTH_ONLY_PREPASS", "1" } };
                    auto bindlessDepthFrag = compiler.Compile(bindlessDepthDesc);
                    if (bindlessDepthFrag.Success && bindlessDepthFrag.Bytecode.IsValid()) {
                        candidate.BindlessDepthOnlyFragment = std::move(bindlessDepthFrag.Bytecode);
                        candidate.BindlessDepthOnlyReflection = RHI::RHIShaderReflection::Merge({ bindlessVS.Reflection, bindlessDepthFrag.Reflection });
                    }
                }
            } else {
                candidate.BindlessEligibility.Eligible = false;
                candidate.BindlessEligibility.Reason = "MG_BINDLESS_SHADER: " +
                    (!bindlessVS.Success ? bindlessVS.ErrorMessage : bindlessFrag.ErrorMessage);
            }
        }
        if (candidate.VisMaterialEvalEligibility.Eligible && !candidate.VisMaterialEvalHLSL.empty()) {
            RHI::RHIShaderCompileDesc visEvalDesc;
            visEvalDesc.Source = candidate.VisMaterialEvalHLSL;
            visEvalDesc.SourcePath = "VisMaterialGraphEvaluate_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
            visEvalDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
            visEvalDesc.Format = candidate.VisMaterialEvalCS.Format;
            visEvalDesc.Stage = RHI::RHIShaderStage::Compute;
            visEvalDesc.EntryPoint = "CSMain";
            visEvalDesc.ShaderModel = "6_0";
            visEvalDesc.HLSLVersion = "2021";
            auto visEvalComp = compiler.Compile(visEvalDesc);
            if (visEvalComp.Success && visEvalComp.Bytecode.IsValid()) {
                candidate.VisMaterialEvalCS = std::move(visEvalComp.Bytecode);
                candidate.VisMaterialEvalReflection = std::move(visEvalComp.Reflection);
                const bool isCutoutSurface = (candidate.SurfaceType == "Cutout" || candidate.SurfaceType == "AlphaCutout");
                if (candidate.HasVisWPO && !candidate.VisWPORasterHLSL.empty() && !candidate.VisWPOMeshHLSL.empty()) {
                    RHI::RHIShaderCompileDesc wpoVsDesc;
                    wpoVsDesc.Source = candidate.VisWPORasterHLSL;
                    wpoVsDesc.SourcePath = "VisBufferRasterWPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                    wpoVsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                    wpoVsDesc.Format = candidate.VisWPORasterVS.Format;
                    wpoVsDesc.Stage = RHI::RHIShaderStage::Vertex;
                    wpoVsDesc.EntryPoint = "VSIndirectMain";
                    wpoVsDesc.ShaderModel = "6_0";
                    wpoVsDesc.HLSLVersion = "2021";
                    if (isCutoutSurface) wpoVsDesc.Macros = { { "KITE_VIS_CUTOUT", "1" } };
                    auto wpoVsComp = compiler.Compile(wpoVsDesc);
                    if (wpoVsComp.Success && wpoVsComp.Bytecode.IsValid()) {
                        candidate.VisWPORasterVS = std::move(wpoVsComp.Bytecode);
                    } else {
                        candidate.HasVisWPO = false;
                        candidate.VisMaterialEvalEligibility.Eligible = false;
                        candidate.VisMaterialEvalEligibility.Reason = "MG_VIS_WPO_VS_SHADER: " + wpoVsComp.ErrorMessage;
                    }

                    if (candidate.HasVisWPO) {
                        RHI::RHIShaderCompileDesc wpoMsDesc;
                        wpoMsDesc.Source = candidate.VisWPOMeshHLSL;
                        wpoMsDesc.SourcePath = "VisBufferMeshShaderWPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                        wpoMsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                        wpoMsDesc.Format = candidate.VisWPOMeshMS.Format;
                        wpoMsDesc.Stage = RHI::RHIShaderStage::Mesh;
                        wpoMsDesc.EntryPoint = "MSMain";
                        wpoMsDesc.ShaderModel = "6_5";
                        wpoMsDesc.HLSLVersion = "2021";
                        if (isCutoutSurface) wpoMsDesc.Macros = { { "KITE_VIS_CUTOUT", "1" } };
                        auto wpoMsComp = compiler.Compile(wpoMsDesc);
                        if (wpoMsComp.Success && wpoMsComp.Bytecode.IsValid()) {
                            candidate.VisWPOMeshMS = std::move(wpoMsComp.Bytecode);
                        }

                        if (!candidate.VisStage1ExtractWPOHLSL.empty()) {
                            RHI::RHIShaderCompileDesc wpoS1Desc;
                            wpoS1Desc.Source = candidate.VisStage1ExtractWPOHLSL;
                            wpoS1Desc.SourcePath = "VisBufferStage1ExtractWPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                            wpoS1Desc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                            wpoS1Desc.Format = candidate.VisStage1ExtractWPOCS.Format;
                            wpoS1Desc.Stage = RHI::RHIShaderStage::Compute;
                            wpoS1Desc.EntryPoint = "CSMain";
                            wpoS1Desc.ShaderModel = "6_0";
                            wpoS1Desc.HLSLVersion = "2021";
                            auto wpoS1Comp = compiler.Compile(wpoS1Desc);
                            if (wpoS1Comp.Success && wpoS1Comp.Bytecode.IsValid()) {
                                candidate.VisStage1ExtractWPOCS = std::move(wpoS1Comp.Bytecode);
                            }
                        }

                        if (!candidate.VSMWPORasterHLSL.empty()) {
                            RHI::RHIShaderCompileDesc vsmVsDesc;
                            vsmVsDesc.Source = candidate.VSMWPORasterHLSL;
                            vsmVsDesc.SourcePath = "VSMClusterRasterHW_WPO_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                            vsmVsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                            vsmVsDesc.Format = candidate.VSMWPORasterVS.Format;
                            vsmVsDesc.Stage = RHI::RHIShaderStage::Vertex;
                            vsmVsDesc.EntryPoint = "VSFallbackMain";
                            vsmVsDesc.ShaderModel = "6_0";
                            vsmVsDesc.HLSLVersion = "2021";
                            vsmVsDesc.Macros = {
                                { "KITE_VSM_HW_VERTEX_FALLBACK", "1" },
                                { "KITE_VSM_HW_USE_SPACE9", "1" },
                                { "KITE_VSM_GRAPH_WPO", "1" }
                            };
                            auto vsmVsComp = compiler.Compile(vsmVsDesc);
                            if (vsmVsComp.Success && vsmVsComp.Bytecode.IsValid()) {
                                candidate.VSMWPORasterVS = std::move(vsmVsComp.Bytecode);
                            }

                            RHI::RHIShaderCompileDesc vsmMsDesc;
                            vsmMsDesc.Source = candidate.VSMWPORasterHLSL;
                            vsmMsDesc.SourcePath = "VSMClusterRasterHW_WPOMesh_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                            vsmMsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                            vsmMsDesc.Format = candidate.VSMWPOMeshMS.Format;
                            vsmMsDesc.Stage = RHI::RHIShaderStage::Mesh;
                            vsmMsDesc.EntryPoint = "MSMain";
                            vsmMsDesc.ShaderModel = "6_5";
                            vsmMsDesc.HLSLVersion = "2021";
                            vsmMsDesc.Macros = {
                                { "KITE_VSM_HW_MESH_SHADER", "1" },
                                { "KITE_VSM_HW_USE_SPACE9", "1" },
                                { "KITE_VSM_GRAPH_WPO", "1" }
                            };
                            auto vsmMsComp = compiler.Compile(vsmMsDesc);
                            if (vsmMsComp.Success && vsmMsComp.Bytecode.IsValid()) {
                                candidate.VSMWPOMeshMS = std::move(vsmMsComp.Bytecode);
                            }
                        }
                    }
                }
                if (candidate.HasVisCutout && !candidate.VisCutoutGraphHLSL.empty()) {
                    RHI::RHIShaderCompileDesc cutPsDesc;
                    cutPsDesc.Source = candidate.VisCutoutGraphHLSL;
                    cutPsDesc.SourcePath = "VisBufferRasterCutoutGraph_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                    cutPsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                    cutPsDesc.Format = candidate.VisCutoutGraphPS.Format;
                    cutPsDesc.Stage = RHI::RHIShaderStage::Fragment;
                    cutPsDesc.EntryPoint = "PSMain";
                    cutPsDesc.ShaderModel = "6_0";
                    cutPsDesc.HLSLVersion = "2021";
                    auto cutPsComp = compiler.Compile(cutPsDesc);
                    if (cutPsComp.Success && cutPsComp.Bytecode.IsValid()) {
                        candidate.VisCutoutGraphPS = std::move(cutPsComp.Bytecode);
                    } else {
                        candidate.HasVisCutout = false;
                        candidate.VisMaterialEvalEligibility.Eligible = false;
                        candidate.VisMaterialEvalEligibility.Reason = "MG_VIS_CUTOUT_PS_SHADER: " + cutPsComp.ErrorMessage;
                    }

                    if (candidate.HasVisCutout) {
                        RHI::RHIShaderCompileDesc cutMsPsDesc;
                        cutMsPsDesc.Source = candidate.VisCutoutGraphHLSL;
                        cutMsPsDesc.SourcePath = "VisBufferMeshCutoutGraph_" + candidate.VisMaterialEvalLayoutHashHex + ".hlsl";
                        cutMsPsDesc.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
                        cutMsPsDesc.Format = candidate.VisCutoutMeshGraphPS.Format;
                        cutMsPsDesc.Stage = RHI::RHIShaderStage::Fragment;
                        cutMsPsDesc.EntryPoint = "PSMeshMain";
                        cutMsPsDesc.ShaderModel = "6_5";
                        cutMsPsDesc.HLSLVersion = "2021";
                        cutMsPsDesc.Macros = { { "KITE_VIS_MESH_SHADER", "1" } };
                        auto cutMsPsComp = compiler.Compile(cutMsPsDesc);
                        if (cutMsPsComp.Success && cutMsPsComp.Bytecode.IsValid()) {
                            candidate.VisCutoutMeshGraphPS = std::move(cutMsPsComp.Bytecode);
                        }
                    }
                }
            } else {
                candidate.VisMaterialEvalEligibility.Eligible = false;
                candidate.VisMaterialEvalEligibility.Reason = "MG_VIS_EVAL_SHADER: " + visEvalComp.ErrorMessage;
            }
        }
        return true;
    }

    bool MaterialGraphProgram::Finalize(CompiledMaterialGraphProgram& candidate, MaterialGraphDiagnostic* error) {
        // Native descriptor range indices must agree when compatible layouts are
        // reused, even if reflection enumeration order changes after recompilation.
        auto sortReflection = [](RHI::RHIShaderReflection& refl) {
            std::sort(refl.Resources.begin(),refl.Resources.end(),[](const auto& a,const auto& b){
                return std::tie(a.Space,a.Type,a.BindPoint,a.Name)<std::tie(b.Space,b.Type,b.BindPoint,b.Name);
            });
            std::sort(refl.ConstantBuffers.begin(),refl.ConstantBuffers.end(),[](const auto& a,const auto& b){
                return std::tie(a.Space,a.BindPoint,a.Name)<std::tie(b.Space,b.BindPoint,b.Name);
            });
        };
        sortReflection(candidate.Reflection);
        sortReflection(candidate.SkinnedReflection);
        sortReflection(candidate.ReceiverPrepReflection);
        sortReflection(candidate.SkinnedReceiverPrepReflection);
        sortReflection(candidate.BindlessReceiverPrepReflection);
        sortReflection(candidate.DepthOnlyReflection);
        sortReflection(candidate.SkinnedDepthOnlyReflection);
        sortReflection(candidate.BindlessDepthOnlyReflection);
        sortReflection(candidate.ParticleBillboardReflection);
        sortReflection(candidate.ParticleRibbonReflection);
        sortReflection(candidate.ParticleMeshReflection);
        auto validateParticleEngine = [&](const RHI::RHIShaderBytecode& vs, const RHI::RHIShaderReflection& refl) -> bool {
            if (!vs.IsValid()) return true;
            std::string diag;
            if (!ValidateMaterialSurfaceEngineBuffers(refl, diag)) {
                if (error) *error = {"MG_LAYOUT", std::move(diag), {}, 0, {}, "Layout"};
                return false;
            }
            return true;
        };
        if (!validateParticleEngine(candidate.ParticleBillboardVertex, candidate.ParticleBillboardReflection) ||
            !validateParticleEngine(candidate.ParticleRibbonVertex, candidate.ParticleRibbonReflection) ||
            !validateParticleEngine(candidate.ParticleMeshVertex, candidate.ParticleMeshReflection)) {
            return false;
        }
        if(!BuildLayout(candidate.Graph,candidate.Reflection,candidate.BindingPlan,candidate.LayoutKey,error)) return false;
        if (candidate.BindlessEligibility.Eligible && candidate.BindlessFragment.IsValid()) {
            sortReflection(candidate.BindlessReflection);
            MaterialGraphDiagnostic bindlessLayoutErr;
            if (!ValidateBindlessLayout(candidate.BindlessGraph, candidate.BindlessReflection, candidate.BindlessLayoutKey, &bindlessLayoutErr)) {
                candidate.BindlessEligibility.Eligible = false;
                candidate.BindlessEligibility.Reason = bindlessLayoutErr.Code + ": " + bindlessLayoutErr.Message;
                candidate.BindlessFragment = {};
                candidate.BindlessLayoutKey.clear();
            }
        }
        if (candidate.VisMaterialEvalEligibility.Eligible && candidate.VisMaterialEvalCS.IsValid()) {
            sortReflection(candidate.VisMaterialEvalReflection);
            MaterialGraphDiagnostic visLayoutErr;
            if (!ValidateVisMaterialEvalLayout(candidate.VisMaterialEvalGraph, candidate.VisMaterialEvalReflection,
                                               candidate.VisMaterialEvalLayoutKey, &visLayoutErr)) {
                candidate.VisMaterialEvalEligibility.Eligible = false;
                candidate.VisMaterialEvalEligibility.Reason = visLayoutErr.Code + ": " + visLayoutErr.Message;
                candidate.VisMaterialEvalCS = {};
                candidate.VisMaterialEvalLayoutKey.clear();
            }
        }
        candidate.DefaultProperties=Defaults(candidate.Graph,candidate.Reflection);
        for(auto& schema:candidate.BindingPlan.PropertySchema)
            for(const auto& property:candidate.DefaultProperties)if(property.Desc.Name==schema.Name) schema=property.Desc;
        return true;
    }

    bool MaterialGraphInstance::Resolve(const CompiledMaterialGraphProgram& program, std::vector<ShaderPropertyInstance>& out,
                                        MaterialGraphDiagnostic* error) const {
        if(error)*error={};
        if(!ValidateOverrides(*this,program.ParameterSchema,error))return false;
        auto properties=program.DefaultProperties;
        for(const auto& parameter:program.Graph.Parameters) {
            const auto found=Overrides.find(parameter.Name);if(found==Overrides.end())continue;
            for(auto& property:properties)if(property.Desc.Name==parameter.Symbol) {
                property.FloatVal=found->second.Components[0];property.Vec4Val=glm::vec4(0);
                for(size_t i=0;i<found->second.Components.size();++i)property.Vec4Val[static_cast<glm::length_t>(i)]=found->second.Components[i];
            }
        }
        out=std::move(properties);return true;
    }

    bool RenameMaterialGraphParameter(MaterialGraphDocument& document, std::string_view oldName, std::string_view newName,
                                     std::span<MaterialGraphInstance> instances, MaterialGraphDiagnostic* error,
                                     const MaterialNodeRegistry& definitions) {
        if(error)*error={};
        MaterialGraphIR ir;
        if(!MaterialGraph::Validate(document,ir,error,definitions))return false;
        const std::string oldKey(oldName),newKey(newName);
        if(newKey.empty() || std::none_of(document.Parameters.begin(),document.Parameters.end(),[&](const auto& p){return p.Name==oldKey;}))
            return Fail(error,"MG_RENAME","Rename requires an existing source and a nonempty destination");
        if(oldKey!=newKey && std::any_of(document.Parameters.begin(),document.Parameters.end(),[&](const auto& p){return p.Name==newKey;}))
            return Fail(error,"MG_RENAME","Rename destination already exists",newKey);
        for(const auto& instance:instances)if(!ValidateOverrides(instance,document.Parameters,error))return false;
        auto candidate=document;
        std::vector<MaterialGraphInstance> migrated(instances.begin(),instances.end());
        for(auto& parameter:candidate.Parameters)if(parameter.Name==oldKey)parameter.Name=newKey;
        for(auto& node:candidate.Nodes) {
            const auto* definition=definitions.Find(node.Type);
            if(!definition->ParameterAttribute)continue;
            for(auto& attribute:node.Attributes)if(attribute.Name==*definition->ParameterAttribute && std::get<std::string>(attribute.Value)==oldKey)
                attribute.Value=newKey;
        }
        for(auto& instance:migrated)if(oldKey!=newKey) {
            auto entry=instance.Overrides.extract(oldKey);
            if(!entry.empty()){entry.key()=newKey;instance.Overrides.insert(std::move(entry));}
        }
        if(!MaterialGraph::Validate(candidate,ir,error,definitions))return false;
        document=std::move(candidate);
        for(size_t i=0;i<migrated.size();++i)instances[i]=std::move(migrated[i]);
        return true;
    }

    namespace {
        DecalExtractedMaterialRecord BuildDecalRecordFromEligibility(
            const DecalMaterialEligibility& eligibility,
            const DecalBindlessTextureResolver& textureResolver,
            uint32_t fallbackWhiteIdx,
            uint32_t fallbackFlatNormalIdx,
            uint32_t fallbackHalfRoughIdx,
            uint32_t fallbackBlackIdx) {
            DecalExtractedMaterialRecord rec{};
            rec.Eligibility = eligibility;
            const DecalMaterialExtractedDesc& d = eligibility.Extracted;

            rec.TexturePaths[0] = d.AlbedoTexturePath;
            rec.TexturePaths[1] = d.NormalTexturePath;
            rec.TexturePaths[2] = d.RoughnessTexturePath;
            rec.TexturePaths[3] = d.MetallicTexturePath;
            rec.TexturePaths[4] = d.AOTexturePath;
            rec.TexturePaths[5] = d.EmissiveTexturePath;
            rec.PackedORM = d.PackedORM;

            uint32_t texFlags = d.IsGraph ? kVisMaterialFlagMaterialGraph : kVisMaterialFlagBuiltInOpaque;
            if (d.TwoSided) {
                texFlags |= kVisMaterialFlagTwoSided;
            }
            if (d.PackedORM && !d.RoughnessTexturePath.empty()) {
                texFlags |= kVisMaterialFlagPackedORM;
            }

            auto resolveSlot = [&](uint32_t slot, uint32_t flagBit, uint32_t fallbackIdx, bool& outHasTex) -> uint32_t {
                const std::string& path = rec.TexturePaths[slot];
                if (path.empty()) {
                    outHasTex = false;
                    return fallbackIdx;
                }
                outHasTex = true;
                texFlags |= flagBit;
                if (textureResolver) {
                    return textureResolver(path, slot, fallbackIdx);
                }
                return fallbackIdx;
            };

            const uint32_t albedoIdx = resolveSlot(0u, kVisMaterialFlagHasAlbedoTex, fallbackWhiteIdx, rec.HasAlbedoTexture);
            const uint32_t normalIdx = resolveSlot(1u, kVisMaterialFlagHasNormalTex, fallbackFlatNormalIdx, rec.HasNormalTexture);
            const uint32_t roughIdx = resolveSlot(2u, kVisMaterialFlagHasRoughTex, fallbackHalfRoughIdx, rec.HasRoughnessTexture);
            const uint32_t metalIdx = resolveSlot(3u, kVisMaterialFlagHasMetalTex, fallbackBlackIdx, rec.HasMetallicTexture);
            const uint32_t aoIdx = resolveSlot(4u, kVisMaterialFlagHasAOTex, fallbackWhiteIdx, rec.HasAOTexture);
            const uint32_t emissiveIdx = resolveSlot(5u, kVisMaterialFlagHasEmissiveTex, fallbackBlackIdx, rec.HasEmissiveTexture);

            RHI::GPUBindlessMaterialRecord& b = rec.BindlessRecord;
            b.BaseColor = d.BaseColor;
            b.SecondaryColor = glm::vec4(d.EmissionColor, d.EmissionIntensity);
            b.PBRParams = glm::vec4(d.Roughness, d.Metallic, d.AO, d.NormalStrength);
            b.UVAndCoat = glm::vec4(d.UVScale.x, d.UVScale.y, d.UVOffset.x, d.UVOffset.y);
            b.ExtraMaterial = glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
            b.SheenAndSSS = glm::vec4(0.0f);
            b.TextureIndices0 = glm::uvec4(albedoIdx, normalIdx, roughIdx, metalIdx);
            const uint8_t shadingMode = d.PackedORM ? 6u : 5u;
            b.TextureIndices1AndMeta = glm::uvec4(
                aoIdx,
                emissiveIdx,
                RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, static_cast<uint16_t>(texFlags)),
                1u);
            return rec;
        }
    }

    bool MaterialGraphProgram::ExtractDecalMaterialRecord(
        const MaterialGraphDocument& document,
        DecalExtractedMaterialRecord& outRecord,
        MaterialGraphDiagnostic* error,
        const DecalBindlessTextureResolver& textureResolver,
        uint32_t fallbackWhiteIdx,
        uint32_t fallbackFlatNormalIdx,
        uint32_t fallbackHalfRoughIdx,
        uint32_t fallbackBlackIdx,
        const std::unordered_map<std::string, MaterialValue>* parameterOverrides,
        const MaterialNodeRegistry& definitions,
        const MaterialHLSLRegistry& lowerings) {
        DecalMaterialEligibility eligibility;
        if (!MaterialGraphHLSL::ValidateDecalMaterialEligibility(document, eligibility, error, definitions, lowerings, parameterOverrides)) {
            outRecord.Eligibility = std::move(eligibility);
            return false;
        }
        outRecord = BuildDecalRecordFromEligibility(
            eligibility, textureResolver, fallbackWhiteIdx, fallbackFlatNormalIdx, fallbackHalfRoughIdx, fallbackBlackIdx);
        return true;
    }

    bool MaterialGraphProgram::ExtractDecalMaterialRecord(
        std::string_view materialAssetSource,
        DecalExtractedMaterialRecord& outRecord,
        MaterialGraphDiagnostic* error,
        const DecalBindlessTextureResolver& textureResolver,
        uint32_t fallbackWhiteIdx,
        uint32_t fallbackFlatNormalIdx,
        uint32_t fallbackHalfRoughIdx,
        uint32_t fallbackBlackIdx,
        const std::unordered_map<std::string, MaterialValue>* parameterOverrides,
        const MaterialNodeRegistry& definitions,
        const MaterialHLSLRegistry& lowerings) {
        DecalMaterialEligibility eligibility;
        if (!MaterialGraphHLSL::ValidateDecalMaterialEligibility(materialAssetSource, eligibility, error, definitions, lowerings, parameterOverrides)) {
            outRecord.Eligibility = std::move(eligibility);
            return false;
        }
        outRecord = BuildDecalRecordFromEligibility(
            eligibility, textureResolver, fallbackWhiteIdx, fallbackFlatNormalIdx, fallbackHalfRoughIdx, fallbackBlackIdx);
        return true;
    }
}
