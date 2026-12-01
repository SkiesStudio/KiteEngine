#include <Kite/MaterialGraphHLSL.hpp>
#include "MaterialGraphInternal.hpp"
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>

namespace Kite {
namespace {
    [[noreturn]] void Fail(std::string code, std::string message, uint64_t node = 0, std::string field = {}) {
        throw MaterialGraphDiagnostic{std::move(code), std::move(message), {}, node, std::move(field)};
    }

    std::string TypeName(MaterialValueType type) {
        const auto result = MaterialGraphInternal::HLSLTypeName(type);
        if (result.empty()) Fail("MG_HLSL_TYPE", "Unsupported numeric type");
        return result;
    }

    std::string Literal(const MaterialValue& value) {
        const auto result = MaterialGraphInternal::FormatHLSLLiteral(value);
        if (result.empty()) Fail("MG_HLSL_TYPE", "Unsupported numeric type");
        return result;
    }

    std::string StringProperty(const MaterialIRNode& node, const std::string& name) {
        const auto property = std::find_if(node.Properties.begin(), node.Properties.end(), [&](const auto& p){return p.first == name;});
        if (property == node.Properties.end() || !std::holds_alternative<std::string>(property->second))
            Fail("MG_HLSL_RESOURCE", "Lowering requires a declared string resource property", node.ID, name);
        return std::get<std::string>(property->second);
    }

    bool IsParticleOnlyGraphNode(std::string_view type) {
        return type == "ParticleColor" || type == "ParticleAge" || type == "ParticleVelocity" ||
               type == "ParticleRandom" || type == "ParticleCustomData" || type == "FlipbookUV" ||
               type == "SoftParticleFade" || type == "CameraDistanceFade";
    }

    MaterialGraphBindlessEligibility EvaluateBindlessEligibilityFromIR(const MaterialGraphIR& ir, const MaterialHLSLRegistry& lowerings) {
        MaterialGraphBindlessEligibility elig{};
        if (ir.SurfaceType != "Opaque" && ir.SurfaceType != "Cutout" &&
            ir.SurfaceType != "AlphaCutout" && ir.SurfaceType != "Transparent") {
            elig.Reason = "MG_BINDLESS_SURFACE_TYPE: surface type '" + ir.SurfaceType + "' uses fixed-slot path";
            return elig;
        }
        uint32_t texCount = 0u;
        for (const auto& node : ir.Nodes) {
            if (IsParticleOnlyGraphNode(node.Type)) {
                elig.Reason = "MG_BINDLESS_PARTICLE_NODE: particle node '" + node.Type + "' requires vertex-pulling particle path";
                return elig;
            }
            const auto* lowering = lowerings.Find(node.Type);
            if (!lowering || lowering->DefinitionRevision != node.DefinitionRevision) {
                elig.Reason = "MG_BINDLESS_UNSUPPORTED_NODE: node '" + node.Type + "' lacks matching HLSL lowering";
                return elig;
            }
            if (lowering->TexturePathProperty) {
                ++texCount;
            }
        }
        elig.TextureCount = texCount;
        if (texCount > kMaxMaterialGraphBindlessTexturesTier2) {
            elig.Reason = "MG_BINDLESS_TEXTURE_LIMIT: graph samples " + std::to_string(texCount) +
                          " textures (max " + std::to_string(kMaxMaterialGraphBindlessTexturesTier2) + " for space9 bindless)";
            return elig;
        }
        elig.MinRequiredTier = (texCount > kMaxMaterialGraphBindlessTexturesTier1) ? 2u : 1u;
        elig.Eligible = true;
        elig.Reason = "space9_bindless_eligible";
        return elig;
    }

    MaterialHLSLSource LowerValidated(const MaterialGraphIR& ir, const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings, bool emitBindlessSpace9 = false) {
        MaterialHLSLSource source;
        source.UsesBindlessSpace9 = emitBindlessSpace9;
        std::map<std::string, std::string> parameterSymbols;
        std::ostringstream declarations;
        if (!ir.Parameters.empty()) {
            declarations << "cbuffer MaterialParameters : register(b2, space0) {\n";
            for (const auto& parameter : ir.Parameters) {
                const auto symbol = "mg_p" + std::to_string(source.Parameters.size());
                parameterSymbols.emplace(parameter.Name, symbol);
                source.Parameters.push_back({parameter.Name, symbol, parameter.Default});
                declarations << "    " << TypeName(parameter.Default.Type) << ' ' << symbol << ";\n";
            }
            declarations << "};\n";
        }
        bool hasAnyTextureNode = false;
        for (const auto& node : ir.Nodes) {
            const auto* l = lowerings.Find(node.Type);
            if (l && l->TexturePathProperty) {
                hasAnyTextureNode = true;
                break;
            }
        }
        if (emitBindlessSpace9) {
            declarations << "#ifndef KITE_MATERIAL_GRAPH_BINDLESS_SPACE9\n#define KITE_MATERIAL_GRAPH_BINDLESS_SPACE9 1\n#endif\n";
            if (hasAnyTextureNode) {
                declarations << "cbuffer MaterialBindlessIndices : register(b3, space0) {\n"
                             << "    uint4 mg_BindlessTex0;\n"
                             << "    uint4 mg_BindlessTex1;\n"
                             << "    uint4 mg_BindlessSmp0;\n"
                             << "    uint4 mg_BindlessSmp1;\n"
                             << "};\n";
                declarations << "Texture2D g_BindlessTextures2D[] : register(t2048, space9);\n";
                declarations << "SamplerState g_BindlessSamplers[] : register(s2600, space9);\n";
            }
        }
        std::ostringstream function;
        function << "#ifndef KITE_MATERIAL_GRAPH_SURFACE\n#define KITE_MATERIAL_GRAPH_SURFACE 1\n#endif\nMaterialSurface KiteEvaluateMaterial(float2 graphUV) {\n";
        std::map<std::pair<uint64_t, std::string>, std::string> outputs;
        std::ostringstream revisionKey;
        bool surfaceEmitted = false;
        for (const auto& node : ir.Nodes) {
            const auto* definition = definitions.Find(node.Type);
            const auto* lowering = lowerings.Find(node.Type);
            if (!lowering) Fail("MG_HLSL_NODE", "Node has no registered HLSL lowering: " + node.Type, node.ID);
            if (lowering->DefinitionRevision != node.DefinitionRevision)
                Fail("MG_HLSL_REVISION", "Node definition revision does not match HLSL lowering", node.ID);
            revisionKey << node.ID << ':' << lowering->DefinitionRevision << ':' << lowering->LoweringRevision << ';';
            std::map<std::string, std::string> inputs;
            for (const auto& input : node.Inputs) {
                std::string expression;
                if (input.Connection) {
                    const auto found = outputs.find({input.Connection->NodeID, input.Connection->Pin});
                    if (found == outputs.end()) Fail("MG_HLSL_INPUT", "Input is unavailable in topological lowering order", node.ID, input.Name);
                    expression = found->second;
                    if (input.Conversion == MaterialInputConversion::ScalarSplat) {
                        std::string components;
                        for (size_t i=0;i<MaterialGraphInternal::Width(input.Type);++i) {
                            if (i) components += ", ";
                            components += expression;
                        }
                        expression = TypeName(input.Type) + '(' + components + ')';
                    }
                } else expression = Literal(*input.Default);
                inputs.emplace(input.Name, std::move(expression));
            }
            std::optional<MaterialHLSLTexture> texture;
            if (lowering->TexturePathProperty) {
                const auto binding = static_cast<uint32_t>(source.Textures.size());
                texture = MaterialHLSLTexture{node.ID, StringProperty(node, *lowering->TexturePathProperty),
                    StringProperty(node, lowering->ColorSpaceProperty), StringProperty(node, lowering->SamplerProperty),
                    "mg_t" + std::to_string(binding), "mg_s" + std::to_string(binding), binding};
                if (!MaterialGraphInternal::CanonicalAssetPath(texture->Path)) Fail("MG_HLSL_RESOURCE", "Texture lowering requires a canonical root-relative path", node.ID, *lowering->TexturePathProperty);
                if (texture->Sampler != "LinearRepeat" && texture->Sampler != "LinearClamp" && texture->Sampler != "PointRepeat" && texture->Sampler != "PointClamp")
                    Fail("MG_HLSL_SAMPLER", "Unsupported texture sampler", node.ID, lowering->SamplerProperty);
                if (texture->ColorSpace != "sRGB" && texture->ColorSpace != "Linear") Fail("MG_HLSL_RESOURCE", "Unsupported sample color space", node.ID);
                if (lowering->FallbackProperty) texture->Fallback = StringProperty(node,*lowering->FallbackProperty);
                if (texture->Fallback!="Error" && texture->Fallback!="White" && texture->Fallback!="FlatNormal" && texture->Fallback!="Magenta")
                    Fail("MG_HLSL_RESOURCE","Unsupported texture fallback",node.ID);
                if (texture->Fallback=="FlatNormal" && texture->ColorSpace!="Linear")
                    Fail("MG_HLSL_RESOURCE","FlatNormal fallback requires Linear color space",node.ID);
                if (emitBindlessSpace9) {
                    if (binding >= kMaxMaterialGraphBindlessTexturesTier2) {
                        Fail("MG_BINDLESS_TEXTURE_LIMIT", "Bindless graph exceeded max 8 texture slots", node.ID);
                    }
                    declarations << "// [BindlessSlot(" << binding << ")] [TextureColorSpace(" << texture->ColorSpace << ")] [TextureSampler(" << texture->SamplerSymbol << ", " << texture->Sampler << ")]\n";
                } else {
                    declarations << "// [TextureColorSpace(" << texture->ColorSpace << ")] [TextureSampler(" << texture->SamplerSymbol << ", " << texture->Sampler << ")]\n";
                    declarations << "Texture2D " << texture->TextureSymbol << " : register(t" << binding << ", space1);\n";
                    declarations << "SamplerState " << texture->SamplerSymbol << " : register(s" << binding << ", space1);\n";
                }
                source.Textures.push_back(*texture);
            }
            MaterialHLSLNodeContext context{node, *definition, inputs, parameterSymbols,
                texture ? &texture->TextureSymbol : nullptr, texture ? &texture->SamplerSymbol : nullptr,
                "mg_n" + std::to_string(node.ID) + "_temp",
                emitBindlessSpace9, texture ? texture->Binding : 0u};
            MaterialHLSLNodeEmission emission; MaterialGraphDiagnostic error;
            bool emitted=false;
            try { emitted=lowering->Emit(context, emission, error); }
            catch (MaterialGraphDiagnostic diagnostic) { if (!diagnostic.NodeID) diagnostic.NodeID=node.ID; throw diagnostic; }
            catch (const std::exception& failure) { Fail("MG_HLSL_EMIT",failure.what(),node.ID); }
            catch (...) { Fail("MG_HLSL_EMIT","Registered node lowering threw an unknown exception",node.ID); }
            if (!emitted) {
                if (error.Code.empty()) error.Code = "MG_HLSL_EMIT";
                if (error.Message.empty()) error.Message = "Registered node lowering failed";
                if (!error.NodeID) error.NodeID = node.ID;
                throw error;
            }
            const auto virtualSource = "mg_node_" + std::to_string(node.ID);
            source.NodeSources.emplace_back(node.ID, virtualSource);
            function << "#line 1 \"" << virtualSource << "\"\n" << emission.Statements;
            if (!emission.Statements.empty() && emission.Statements.back() != '\n') function << '\n';
            if (emission.Outputs.size() != node.Outputs.size()) Fail("MG_HLSL_OUTPUT", "Lowering output count differs from node signature", node.ID);
            for (const auto& [name, type] : node.Outputs) {
                const auto expression = emission.Outputs.find(name);
                if (expression == emission.Outputs.end() || expression->second.empty()) Fail("MG_HLSL_OUTPUT", "Missing lowering output expression", node.ID, name);
                const auto symbol = "mg_n" + std::to_string(node.ID) + "_o" + std::to_string(outputs.size());
                function << "    " << TypeName(type) << ' ' << symbol << " = " << expression->second << ";\n";
                outputs.emplace(std::pair{node.ID, name}, symbol);
            }
            if (node.ID == ir.OutputNode) {
                const std::vector<std::string> requiredFields{"BaseColor", "Metallic", "Roughness", "Normal", "Emission", "AO"};
                const std::vector<std::string> optionalFields{
                    "Clearcoat", "ClearcoatRoughness", "Anisotropy", "AnisotropyRotation",
                    "SheenColor", "SheenRoughness", "SubsurfaceColor", "SubsurfaceRadius",
                    "AbsorptionColor", "IOR", "Dispersion",
                    "Opacity", "RefractionStrength", "Thickness", "RefractionTint"
                };
                auto isKnownSurfaceField = [&](const std::string& name) {
                    return std::find(requiredFields.begin(), requiredFields.end(), name) != requiredFields.end() ||
                           std::find(optionalFields.begin(), optionalFields.end(), name) != optionalFields.end();
                };
                if (emission.Surface.size() < requiredFields.size()) Fail("MG_HLSL_SURFACE", "Surface lowering requires all six core surface fields", node.ID);
                for (const auto& [name, expr] : emission.Surface) {
                    if (!isKnownSurfaceField(name) || expr.empty()) Fail("MG_HLSL_SURFACE", "Unsupported or empty surface field: " + name, node.ID, name);
                }
                const bool isTransparent = (ir.SurfaceType == "Transparent");
                uint32_t surfaceTypeId = 0u;
                if (ir.SurfaceType == "Cutout" || ir.SurfaceType == "AlphaCutout") surfaceTypeId = 1u;
                else if (isTransparent) surfaceTypeId = 2u;
                else if (ir.SurfaceType == "Additive") surfaceTypeId = 3u;

                function << "    MaterialSurface surface;\n";
                function << "    surface.Opacity = 1.0; surface.RefractionStrength = 0.0; surface.Thickness = 0.1;\n";
                function << "    surface.RefractionTint = float3(1.0, 1.0, 1.0); surface.SurfaceType = " << surfaceTypeId << "u;\n";
                function << "    surface.Clearcoat = 0.0; surface.ClearcoatRoughness = 0.04;\n";
                function << "    surface.Anisotropy = 0.0; surface.AnisotropyRotation = 0.0;\n";
                function << "    surface.SheenColor = float3(0.0, 0.0, 0.0); surface.SheenRoughness = -1.0;\n";
                function << "    surface.SubsurfaceColor = float3(0.0, 0.0, 0.0); surface.SubsurfaceRadius = 0.0;\n";
                function << "    surface.AbsorptionColor = float3(0.0, 0.0, 0.0); surface.IOR = 1.5; surface.Dispersion = 0.0; surface.FeatureFlags = 0u;\n";
                for (const auto& field : requiredFields) {
                    const auto expression = emission.Surface.find(field);
                    if (expression == emission.Surface.end() || expression->second.empty()) Fail("MG_HLSL_SURFACE", "Missing surface field", node.ID, field);
                    function << "    surface." << field << " = " << expression->second << ";\n";
                }
                for (const auto& field : optionalFields) {
                    const auto expression = emission.Surface.find(field);
                    if (expression != emission.Surface.end()) {
                        function << "    surface." << field << " = " << expression->second << ";\n";
                    }
                }
                if (emission.Surface.contains("SheenColor") || emission.Surface.contains("SheenRoughness")) {
                    function << "    if (surface.SheenRoughness >= 0.0 && any(surface.SheenColor > 0.0)) surface.FeatureFlags |= 1u;\n";
                }
                if (emission.Surface.contains("SubsurfaceColor") || emission.Surface.contains("SubsurfaceRadius")) {
                    function << "    if (surface.SubsurfaceRadius > 0.0 && any(surface.SubsurfaceColor > 0.0)) surface.FeatureFlags |= 2u;\n";
                }
                if (emission.Surface.contains("AbsorptionColor") || emission.Surface.contains("Dispersion")) {
                    function << "    if (any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0) surface.FeatureFlags |= 4u;\n";
                }
                if (emission.Surface.contains("Clearcoat") || emission.Surface.contains("ClearcoatRoughness")) {
                    function << "    if (surface.Clearcoat > 0.0) surface.FeatureFlags |= 8u;\n";
                }
                if (emission.Surface.contains("Anisotropy") || emission.Surface.contains("AnisotropyRotation")) {
                    function << "    if (abs(surface.Anisotropy) > 0.0) surface.FeatureFlags |= 16u;\n";
                }
                if (isTransparent && (emission.Surface.contains("RefractionStrength") ||
                    emission.Surface.contains("AbsorptionColor") || emission.Surface.contains("Dispersion") ||
                    emission.Surface.contains("IOR"))) {
                    function << "    if (surface.RefractionStrength > 0.0 || any(surface.AbsorptionColor > 0.0) || surface.Dispersion > 0.0) surface.FeatureFlags |= 32u;\n";
                }
                // Explicit opaque/non-transparent diagnostics when optical transmission/refraction/dispersion pins are authored.
                auto isNonDefaultPin = [&](std::string_view pinName, float expectedScalar = 0.0f) {
                    for (const auto& pin : node.Inputs) {
                        if (pin.Name != pinName) continue;
                        if (pin.Connection.has_value()) return true;
                        if (pin.Default) {
                            for (float v : pin.Default->Components) {
                                if (std::abs(v - expectedScalar) > 1e-6f) return true;
                            }
                        }
                    }
                    return false;
                };
                if (!isTransparent) {
                    if (isNonDefaultPin("AbsorptionColor", 0.0f) || isNonDefaultPin("IOR", 1.5f)) {
                        source.Warnings.push_back({"MG_UNSUPPORTED_OPAQUE_ABSORPTION",
                            "Absorption/IOR requires SurfaceType = Transparent; opaque/non-transparent MaterialSurface does not evaluate Beer-Lambert transmission",
                            {}, node.ID, "AbsorptionColor", "Lowering"});
                    }
                    if (isNonDefaultPin("Dispersion", 0.0f)) {
                        source.Warnings.push_back({"MG_UNSUPPORTED_OPAQUE_DISPERSION",
                            "Cauchy Dispersion requires SurfaceType = Transparent; opaque/non-transparent MaterialSurface does not evaluate chromatic refraction dispersion",
                            {}, node.ID, "Dispersion", "Lowering"});
                    }
                    if (isNonDefaultPin("RefractionStrength", 0.0f)) {
                        source.Warnings.push_back({"MG_UNSUPPORTED_OPAQUE_REFRACTION",
                            "RefractionStrength requires SurfaceType = Transparent; screen refraction is skipped on non-transparent surfaces",
                            {}, node.ID, "RefractionStrength", "Lowering"});
                    }
                }
                source.SurfaceType = ir.SurfaceType;
                source.UsesAbsorptionOrDispersion = isTransparent && (isNonDefaultPin("AbsorptionColor", 0.0f) || isNonDefaultPin("Dispersion", 0.0f));
                source.UsesRefraction = isTransparent && (isNonDefaultPin("RefractionStrength", 0.0f) || source.UsesAbsorptionOrDispersion);
                source.UsesSubsurface = !isTransparent && ir.SurfaceType != "Additive" && isNonDefaultPin("SubsurfaceRadius", 0.0f);
                surfaceEmitted = true;
            } else if (!emission.Surface.empty()) Fail("MG_HLSL_SURFACE", "Only the surface output can emit surface fields", node.ID);
        }
        if (!surfaceEmitted) Fail("MG_HLSL_SURFACE", "No surface was lowered");
        function << "    return surface;\n}\n";
        if (source.UsesRefraction) {
            function << "#ifndef KITE_GRAPH_ALLOW_REFRACTION\n#define KITE_GRAPH_ALLOW_REFRACTION 1\n#endif\n";
        }
        function << "#line 1 \"mg_surface_template\"\n";
        source.Declarations = declarations.str(); source.SurfaceFunction = function.str();
        source.SemanticKey = (emitBindlessSpace9 ? std::string("MaterialHLSLBindlessSpace9:1\n") : std::string("MaterialHLSL:1\n")) + ir.SemanticKey + revisionKey.str();
        source.CompilerKey = revisionKey.str();
        return source;
    }
}

    bool MaterialHLSLRegistry::Register(MaterialHLSLNodeLowering lowering, MaterialGraphDiagnostic* error) {
        if (error) *error = {};
        if (lowering.Type.empty() || !lowering.DefinitionRevision || !lowering.LoweringRevision || !lowering.Emit ||
            (lowering.TexturePathProperty && (lowering.TexturePathProperty->empty() || lowering.ColorSpaceProperty.empty() || lowering.SamplerProperty.empty())) ||
            (lowering.FallbackProperty && (lowering.FallbackProperty->empty() || !lowering.TexturePathProperty)) ||
            (!lowering.TexturePathProperty && (!lowering.ColorSpaceProperty.empty() || !lowering.SamplerProperty.empty())) || m_Lowerings.contains(lowering.Type)) {
            if (error) *error = {"MG_HLSL_DEFINITION", "Invalid or duplicate HLSL lowering registration", {}, 0, lowering.Type};
            return false;
        }
        const auto key = lowering.Type; m_Lowerings.emplace(key, std::move(lowering)); return true;
    }

    const MaterialHLSLNodeLowering* MaterialHLSLRegistry::Find(std::string_view type) const {
        const auto found = m_Lowerings.find(type); return found == m_Lowerings.end() ? nullptr : &found->second;
    }

    bool MaterialGraphHLSL::Lower(const MaterialGraphDocument& document, MaterialHLSLSource& outSource, MaterialGraphDiagnostic* error,
                                  const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings) {
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) return false;
        try {
            auto candidate = LowerValidated(ir, definitions, lowerings); outSource = std::move(candidate); return true;
        } catch (const MaterialGraphDiagnostic& diagnostic) {
            if (error) {
                *error = diagnostic;
                if (error->Stage.empty()) error->Stage = "Lowering";
                const auto node = std::find_if(document.Nodes.begin(), document.Nodes.end(), [&](const auto& n){return n.ID == error->NodeID;});
                if (node != document.Nodes.end()) error->Source = node->Source;
            }
            return false;
        } catch (const std::exception& failure) {
            if (error) *error = {"MG_HLSL_EMIT", failure.what(), {}, 0, {}, "Lowering"};
            return false;
        }
    }

    bool MaterialGraphHLSL::EvaluateBindlessEligibility(const MaterialGraphDocument& document,
                                                        MaterialGraphBindlessEligibility& outEligibility,
                                                        MaterialGraphDiagnostic* error,
                                                        const MaterialNodeRegistry& definitions,
                                                        const MaterialHLSLRegistry& lowerings) {
        if (error) *error = {};
        outEligibility = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) {
            outEligibility.Reason = error ? error->Message : "Invalid material graph document";
            return false;
        }
        outEligibility = EvaluateBindlessEligibilityFromIR(ir, lowerings);
        return outEligibility.Eligible;
    }

    bool MaterialGraphHLSL::LowerBindless(const MaterialGraphDocument& document, MaterialHLSLSource& outSource,
                                          MaterialGraphBindlessEligibility* outEligibility,
                                          MaterialGraphDiagnostic* error,
                                          const MaterialNodeRegistry& definitions, const MaterialHLSLRegistry& lowerings) {
        if (error) *error = {};
        MaterialGraphIR ir;
        if (!MaterialGraph::Validate(document, ir, error, definitions)) {
            if (outEligibility) {
                *outEligibility = {};
                outEligibility->Reason = error ? error->Message : "Invalid material graph document";
            }
            return false;
        }
        const auto elig = EvaluateBindlessEligibilityFromIR(ir, lowerings);
        if (outEligibility) *outEligibility = elig;
        if (!elig.Eligible) {
            if (error) *error = {"MG_BINDLESS_INELIGIBLE", elig.Reason, {}, 0, {}, "Lowering"};
            return false;
        }
        try {
            auto candidate = LowerValidated(ir, definitions, lowerings, true);
            outSource = std::move(candidate);
            return true;
        } catch (const MaterialGraphDiagnostic& diagnostic) {
            if (error) {
                *error = diagnostic;
                if (error->Stage.empty()) error->Stage = "Lowering";
                const auto node = std::find_if(document.Nodes.begin(), document.Nodes.end(), [&](const auto& n){return n.ID == error->NodeID;});
                if (node != document.Nodes.end()) error->Source = node->Source;
            }
            return false;
        } catch (const std::exception& failure) {
            if (error) *error = {"MG_HLSL_EMIT", failure.what(), {}, 0, {}, "Lowering"};
            return false;
        }
    }
}
