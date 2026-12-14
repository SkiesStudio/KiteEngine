#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/CustomShaderInterface.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <algorithm>
#include <set>

namespace Kite {
namespace {
    void Field(std::string& key, std::string_view field) {
        key += std::to_string(field.size()) + ':'; key += field;
    }
    template<class T> void Number(std::string& key, T number) { Field(key,std::to_string(static_cast<uint64_t>(number))); }
}

bool MaterialGraphProgram::BuildLayout(const MaterialHLSLSource& graph, const RHI::RHIShaderReflection& reflection,
                                     MaterialBindingPlan& outPlan, std::string& outKey, MaterialGraphDiagnostic* error) {
    using namespace RHI;
    if(error)*error={};
    auto fail=[&](std::string message) {if(error)*error={"MG_LAYOUT",std::move(message),{},0,{},"Layout"};return false;};
    std::string engineLayoutDiagnostic;
    if (!ValidateMaterialSurfaceEngineBuffers(reflection, engineLayoutDiagnostic)) return fail(engineLayoutDiagnostic);
    const auto stages=RHIShaderCompiler::StageToNRI(reflection.Stage)|reflection.AdditionalStages;
    if((reflection.Format!=RHIShaderFormat::DXIL && reflection.Format!=RHIShaderFormat::SPIRV) ||
       stages!=(nri::StageBits::VERTEX_SHADER|nri::StageBits::FRAGMENT_SHADER))return fail("Graph layout requires merged vertex/fragment reflection");
    const auto validation=CustomShaderInterface::Validate(reflection);
    std::string collision;
    if(!validation.IsValid || validation.Type!=CustomInterfaceType::Canonical || CustomShaderInterface::HasVulkanBindingCollision(reflection,collision))
        return fail(validation.IsValid?collision:validation.Diagnostic);
    auto normalized=reflection;
    std::sort(normalized.Resources.begin(),normalized.Resources.end(),[](const auto& a,const auto& b){
        return std::tie(a.Space,a.Type,a.BindPoint,a.Name)<std::tie(b.Space,b.Type,b.BindPoint,b.Name);
    });
    std::sort(normalized.ConstantBuffers.begin(),normalized.ConstantBuffers.end(),[](const auto& a,const auto& b){
        return std::tie(a.Space,a.BindPoint,a.Name)<std::tie(b.Space,b.BindPoint,b.Name);
    });
    std::set<std::string> names;
    std::vector<std::string> records;
    for(const auto& resource:reflection.Resources) {
        const auto visibility=RHIShaderCompiler::StageToNRI(resource.Stage)|resource.AdditionalStages;
        if(!names.insert(resource.Name).second || resource.BindCount!=1 ||
           (static_cast<uint64_t>(visibility)&~static_cast<uint64_t>(stages))!=0 ||
           (resource.Stage!=RHIShaderStage::Vertex && resource.Stage!=RHIShaderStage::Fragment))
            return fail("Duplicate, array or unsupported-stage descriptor: "+resource.Name);
        bool expected=false;
        if(resource.Type==RHIResourceType::ConstantBuffer) {
            expected=(resource.Space==0 && ((resource.Name=="EngineObject"&&resource.BindPoint==0)||
                (resource.Name=="EngineScene"&&resource.BindPoint==1)||(resource.Name=="MaterialParameters"&&resource.BindPoint==2))) ||
                IsMaterialSurfaceEngineResource(resource);
            if(!reflection.FindConstantBuffer(resource.Name))return fail("Missing reflected cbuffer storage: "+resource.Name);
        } else {
            for(const auto& texture:graph.Textures) {
                const uint32_t expectedDim = texture.IsTextureArray ? kRHITextureDimension2DArray : kRHITextureDimension2D;
                if(resource.Type==RHIResourceType::Texture && resource.Name==texture.TextureSymbol)
                    expected=resource.Space==1 && resource.BindPoint==texture.Binding && resource.TextureDimension==expectedDim;
                if(resource.Type==RHIResourceType::Sampler && resource.Name==texture.SamplerSymbol)
                    expected=resource.Space==1 && resource.BindPoint==texture.Binding;
            }
            expected = expected || IsMaterialSurfaceEngineResource(resource);
        }
        if(!expected)return fail("Descriptor differs from the graph interface: "+resource.Name);
        std::string record="resource";Field(record,resource.Name);Number(record,resource.Type);Number(record,resource.Space);
        Number(record,resource.BindPoint);Number(record,resource.BindCount);Number(record,resource.TextureDimension);
        // Merge represents one stage in Stage and remaining stages in AdditionalStages.
        Number(record,RHIShaderCompiler::StageToNRI(resource.Stage)|resource.AdditionalStages);
        records.push_back(std::move(record));
    }
    std::set<std::string> bufferNames;
    for(auto& buffer:normalized.ConstantBuffers) {
        if(!bufferNames.insert(buffer.Name).second)return fail("Duplicate cbuffer storage: "+buffer.Name);
        const auto* resource=reflection.FindResource(buffer.Name);
        if(!resource || resource->Type!=RHIResourceType::ConstantBuffer || resource->BindPoint!=buffer.BindPoint || resource->Space!=buffer.Space)
            return fail("Cbuffer storage and descriptor disagree: "+buffer.Name);
        std::string record="buffer";Field(record,buffer.Name);Number(record,buffer.Space);Number(record,buffer.BindPoint);Number(record,buffer.Size);
        records.push_back(std::move(record));
        std::sort(buffer.Variables.begin(),buffer.Variables.end(),[](const auto& a,const auto& b){return a.Offset<b.Offset;});
        if (IsMaterialSurfaceEngineBuffer(buffer)) {
            // Renderer-owned structs, uint vectors and matrix arrays are not
            // editable graph parameters. Their physical layout still keys PSOs.
            for (const auto& variable : buffer.Variables) {
                record="engine-variable";Field(record,buffer.Name);Field(record,variable.Name);Number(record,variable.Offset);
                Number(record,variable.Size);Number(record,variable.ScalarType);Number(record,variable.Rows);
                Number(record,variable.Columns);Number(record,variable.Elements);Number(record,variable.RowMajor);
                records.push_back(std::move(record));
            }
            continue;
        }
        if((buffer.Name=="EngineObject"&&buffer.Variables.size()!=1)||
           (buffer.Name=="EngineScene"&&buffer.Variables.size()!=9))return fail("Incomplete engine cbuffer storage: "+buffer.Name);
        std::set<std::string> variables;
        for(const auto& variable:buffer.Variables) {
            if(!variables.insert(variable.Name).second || variable.ScalarType!=RHIShaderScalarType::Float || variable.Elements || variable.RowMajor)
                return fail("Unsupported or duplicate reflected variable: "+variable.Name);
            uint32_t rows=1, columns=0, offset=variable.Offset;
            if(buffer.Name=="EngineObject" && variable.Name=="u_Model") {rows=columns=4;offset=0;}
            else if(buffer.Name=="EngineScene") {
                if(variable.Name=="u_ViewProjection") {rows=columns=4;offset=0;}
                else if(variable.Name=="u_CameraPosition") {columns=4;offset=64;}
                else if(variable.Name=="u_SunDirection") {columns=4;offset=80;}
                else if(variable.Name=="u_SunColor") {columns=4;offset=96;}
                else if(variable.Name=="u_Projection") {rows=columns=4;offset=112;}
                else if(variable.Name=="u_SubsurfaceObjectKey") {columns=1;offset=176;}
                else if(variable.Name=="u_Time") {columns=1;offset=180;}
                else if(variable.Name=="u_PrevTime") {columns=1;offset=184;}
                else if(variable.Name=="u_DeltaTime") {columns=1;offset=188;}
            } else if(buffer.Name=="MaterialParameters") {
                for(const auto& parameter:graph.Parameters) if(parameter.Symbol==variable.Name)columns=static_cast<uint32_t>(parameter.Default.Type)+1;
                if(variable.Offset%4 || variable.Offset%16+variable.Size>16)return fail("Parameter crosses a DX cbuffer register: "+variable.Name);
            }
            if(!columns || variable.Rows!=rows || variable.Columns!=columns || variable.Size!=rows*columns*4 || variable.Offset!=offset)
                return fail("Reflected type/offset differs from the graph declaration: "+variable.Name);
            record="variable";Field(record,buffer.Name);Field(record,variable.Name);Number(record,variable.Offset);Number(record,variable.Size);
            Number(record,variable.ScalarType);Number(record,variable.Rows);Number(record,variable.Columns);
            records.push_back(std::move(record));
        }
    }
    // Reserved engine lighting descriptors are bound by the renderer and must
    // never become editable graph properties or packed graph constant buffers.
    auto planningReflection = normalized;
    StripMaterialSurfaceEngineBindings(planningReflection);

    std::vector<ShaderPropertyDesc> properties;
    for(const auto& texture:graph.Textures) {
        ShaderPropertyDesc desc;desc.Name=texture.TextureSymbol;
        desc.Type=texture.IsTextureArray?ShaderPropertyType::Texture2DArray:ShaderPropertyType::Texture2D;
        desc.TextureColorSpace=texture.ColorSpace=="sRGB"?ShaderTextureColorSpace::SRGB:ShaderTextureColorSpace::Linear;
        desc.SamplerName=texture.SamplerSymbol;
        if(!ParseShaderSamplerPolicy(texture.Sampler,desc.SamplerPolicy))return fail("Unsupported graph sampler: "+texture.Sampler);
        properties.push_back(std::move(desc));
    }
    ValidatedShaderInterface interface;interface.AllowLegacyTemplate=false;
    auto plan=BuildMaterialBindingPlan(planningReflection,interface,properties);
    if(const auto* issue=std::get_if<MaterialBindingError>(&plan))return fail(issue->Code+": "+issue->Message);
    // Physical Vulkan vertex locations are backend-specific; semantic storage is portable.
    for(const auto& vertex:reflection.VertexInputs) {
        std::string record="vertex";Field(record,vertex.SemanticName);Number(record,vertex.SemanticIndex);Number(record,vertex.ComponentCount);
        records.push_back(std::move(record));
    }
    std::sort(records.begin(),records.end());
    std::string key="MaterialGraphLayout:1";
    for(const auto& record:records)Field(key,record);
    outPlan=std::get<MaterialBindingPlan>(std::move(plan));
    outPlan.SupportedFeatures = static_cast<uint32_t>(SurfaceFeature::Clearcoat) |
                                static_cast<uint32_t>(SurfaceFeature::Anisotropy) |
                                static_cast<uint32_t>(SurfaceFeature::Sheen) |
                                static_cast<uint32_t>(SurfaceFeature::Subsurface) |
                                static_cast<uint32_t>(SurfaceFeature::DetailNormal) |
                                static_cast<uint32_t>(SurfaceFeature::NormalStrength) |
                                static_cast<uint32_t>(SurfaceFeature::SpecularPolicy) |
                                static_cast<uint32_t>(SurfaceFeature::ReflectionPolicy) |
                                static_cast<uint32_t>(SurfaceFeature::NonBaseTextures) |
                                static_cast<uint32_t>(SurfaceFeature::Emission);
    if (graph.SurfaceType == "Cutout" || graph.SurfaceType == "AlphaCutout") {
        outPlan.SupportedFeatures |= static_cast<uint32_t>(SurfaceFeature::Cutout);
    } else if (graph.SurfaceType == "Transparent") {
        outPlan.SupportedFeatures |= static_cast<uint32_t>(SurfaceFeature::Refraction) |
                                     static_cast<uint32_t>(SurfaceFeature::Absorption) |
                                     static_cast<uint32_t>(SurfaceFeature::Dispersion);
    }
    uint32_t maxSpace = 0u;
    for (const auto& r : reflection.Resources) maxSpace = std::max(maxSpace, r.Space + 1u);
    const auto autoLayout = reflection.BuildPipelineLayoutDesc(maxSpace);
    const uint32_t rootDwords = ComputeAutoPipelineLayoutRootDwords(autoLayout);
    if (rootDwords >= 64u) {
        return fail("MaterialGraph Root Signature exceeds 64 DWORD D3D12 limit (" + std::to_string(rootDwords) + ")");
    }
    if (autoLayout.DescriptorSets.size() > 7u) {
        return fail("MaterialGraph descriptor set count exceeds limit (" + std::to_string(autoLayout.DescriptorSets.size()) + ")");
    }
    outKey=std::move(key);return true;
}

bool MaterialGraphProgram::ValidateBindlessLayout(const MaterialHLSLSource& graph, const RHI::RHIShaderReflection& reflection,
                                                  std::string& outKey, MaterialGraphDiagnostic* error) {
    using namespace RHI;
    if (error) *error = {};
    auto fail = [&](std::string message) {
        if (error) *error = {"MG_BINDLESS_LAYOUT", std::move(message), {}, 0, {}, "Layout"};
        return false;
    };
    if (!graph.UsesBindlessSpace9) {
        return fail("Bindless layout requires UsesBindlessSpace9 HLSL source");
    }
    std::string engineDiag;
    if (!ValidateMaterialSurfaceEngineBuffers(reflection, engineDiag)) {
        return fail(engineDiag);
    }
    const auto stages = RHIShaderCompiler::StageToNRI(reflection.Stage) | reflection.AdditionalStages;
    if ((reflection.Format != RHIShaderFormat::DXIL && reflection.Format != RHIShaderFormat::SPIRV) ||
        stages != (nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER)) {
        return fail("Bindless graph layout requires merged vertex/fragment reflection");
    }
    const auto validation = CustomShaderInterface::Validate(reflection);
    std::string collision;
    if (!validation.IsValid || validation.Type != CustomInterfaceType::Canonical ||
        CustomShaderInterface::HasVulkanBindingCollision(reflection, collision)) {
        return fail(validation.IsValid ? collision : validation.Diagnostic);
    }

    std::set<std::string> names;
    std::vector<std::string> records;
    for (const auto& resource : reflection.Resources) {
        if (resource.Space == 1u) {
            return fail("Bindless MaterialGraph shader must not reference fixed-slot space1 descriptor: " + resource.Name);
        }
        const auto visibility = RHIShaderCompiler::StageToNRI(resource.Stage) | resource.AdditionalStages;
        if (!names.insert(resource.Name).second ||
            (static_cast<uint64_t>(visibility) & ~static_cast<uint64_t>(stages)) != 0 ||
            (resource.Stage != RHIShaderStage::Vertex && resource.Stage != RHIShaderStage::Fragment)) {
            return fail("Duplicate or unsupported-stage descriptor in bindless graph: " + resource.Name);
        }
        bool expected = false;
        if (resource.Space != 9u && resource.BindCount != 1u) {
            return fail("Non-space9 descriptor array unsupported in bindless graph: " + resource.Name);
        }
        if (resource.Type == RHIResourceType::ConstantBuffer) {
            expected = (resource.Space == 10u && resource.Name == "BindlessGraphPushConstants" && resource.BindPoint == 0u) ||
                (resource.Space == 0u && ((resource.Name == "EngineObject" && resource.BindPoint == 0u) ||
                    (resource.Name == "EngineScene" && resource.BindPoint == 1u) ||
                    (resource.Name == "MaterialParameters" && resource.BindPoint == 2u) ||
                    (resource.Name == "MaterialBindlessIndices" && resource.BindPoint == 3u)));
            expected = expected || IsMaterialSurfaceEngineResource(resource);
        } else {
            expected = IsMaterialSurfaceEngineResource(resource);
        }
        if (!expected) {
            return fail("Unexpected descriptor in bindless MaterialGraph layout: " + resource.Name);
        }
        std::string record = "resource";
        Field(record, resource.Name);
        Number(record, resource.Type);
        Number(record, resource.Space);
        Number(record, resource.BindPoint);
        Number(record, visibility);
        records.push_back(std::move(record));
    }

    uint32_t maxNonPushSpace = 0u;
    bool hasBindlessPush = false;
    for (const auto& r : reflection.Resources) {
        if (r.Type == RHIResourceType::ConstantBuffer && r.Name == "BindlessGraphPushConstants") {
            hasBindlessPush = true;
            continue;
        }
        maxNonPushSpace = std::max(maxNonPushSpace, r.Space + 1u);
    }
    const uint32_t rootSpace = hasBindlessPush ? std::max(10u, maxNonPushSpace) : maxNonPushSpace;
    const auto autoLayout = reflection.BuildPipelineLayoutDesc(rootSpace);
    const uint32_t rootDwords = ComputeAutoPipelineLayoutRootDwords(autoLayout);
    if (rootDwords > 64u) {
        return fail("Bindless MaterialGraph Root Signature exceeds 64 DWORD D3D12 limit (" + std::to_string(rootDwords) + ")");
    }
    if (autoLayout.DescriptorSets.size() > 7u) {
        return fail("Bindless MaterialGraph descriptor set count exceeds limit (" + std::to_string(autoLayout.DescriptorSets.size()) + ")");
    }

    std::sort(records.begin(), records.end());
    std::string key = "MaterialGraphBindlessLayout:3";
    for (const auto& record : records) Field(key, record);
    outKey = std::move(key);
    return true;
}

bool MaterialGraphProgram::ValidateVisMaterialEvalLayout(const MaterialHLSLSource& graph, const RHI::RHIShaderReflection& reflection,
                                                         std::string& outKey, MaterialGraphDiagnostic* error) {
    using namespace RHI;
    if (error) *error = {};
    auto fail = [&](std::string message) {
        if (error) *error = {"MG_VIS_EVAL_LAYOUT", std::move(message), {}, 0, {}, "Layout"};
        return false;
    };
    if (!graph.UsesBindlessCompute || !graph.UsesBindlessSpace9) {
        return fail("VisMaterialEvaluate layout requires UsesBindlessCompute HLSL source");
    }
    if ((reflection.Format != RHIShaderFormat::DXIL && reflection.Format != RHIShaderFormat::SPIRV) ||
        reflection.Stage != RHIShaderStage::Compute) {
        return fail("VisMaterialEvaluate layout requires a compute shader reflection");
    }

    std::vector<std::string> records;
    for (const auto& resource : reflection.Resources) {
        if (resource.Space == 1u) {
            return fail("VisMaterialEvaluate compute shader must not reference fixed-slot space1 descriptor: " + resource.Name);
        }
        bool allowed = false;
        if (resource.Space == 0u) {
            allowed = (resource.Type == RHIResourceType::ConstantBuffer &&
                       (resource.BindPoint == 0u || resource.BindPoint == 1u || resource.BindPoint == 9u || resource.BindPoint == 12u)) ||
                      (resource.Type == RHIResourceType::Sampler && resource.BindPoint <= 3u);
        } else if (resource.Space == 2u) {
            allowed = (resource.Type == RHIResourceType::StorageTexture && resource.BindPoint <= 7u) ||
                      (resource.Type == RHIResourceType::StorageBuffer && resource.BindPoint == 10u);
        } else if (resource.Space == 4u) {
            allowed = (resource.Type == RHIResourceType::Texture && resource.BindPoint <= 15u);
        } else if (resource.Space == 8u) {
            allowed = (resource.Type == RHIResourceType::Texture && (resource.BindPoint <= 2u || resource.BindPoint == 8u)) ||
                      (resource.Type == RHIResourceType::StructuredBuffer &&
                       ((resource.BindPoint >= 3u && resource.BindPoint <= 7u) || (resource.BindPoint >= 9u && resource.BindPoint <= 11u)));
        } else if (resource.Space == 9u) {
            allowed = (resource.Type == RHIResourceType::StructuredBuffer && (resource.BindPoint == 0u || resource.BindPoint == 1u || resource.BindPoint == 2u)) ||
                      (resource.Type == RHIResourceType::Texture && (resource.BindPoint == 16u || resource.BindPoint == 2048u)) ||
                      (resource.Type == RHIResourceType::Sampler && resource.BindPoint == 2600u);
        }
        if (!allowed) {
            return fail("Unexpected resource binding in VisMaterialEvaluate compute layout: " + resource.Name);
        }
        std::string record = "res";
        Field(record, resource.Name);
        Number(record, resource.Type);
        Number(record, resource.Space);
        Number(record, resource.BindPoint);
        records.push_back(std::move(record));
    }

    std::sort(records.begin(), records.end());
    std::string key = "MaterialGraphVisEvalLayout:1:" + graph.ComputeLayoutHashHex;
    for (const auto& record : records) Field(key, record);
    outKey = std::move(key);
    return true;
}
}
