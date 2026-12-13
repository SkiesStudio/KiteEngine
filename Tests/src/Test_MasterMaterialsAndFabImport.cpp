#include <Kite/AssetImportCommon.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/HeightFromNormalSolver.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialFunction.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialImporter.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

    using namespace Kite;
    using namespace Kite::RHI;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    MaterialValue MakeVal(MaterialValueType t, std::initializer_list<float> vals) {
        MaterialValue v{};
        v.Type = t;
        v.Components.assign(vals.begin(), vals.end());
        return v;
    }

    MaterialGraphPin MakePin(const std::string& name,
                             MaterialValueType type,
                             std::initializer_list<float> defVals = {}) {
        MaterialGraphPin p{};
        p.Name = name;
        p.Type = type;
        if (type == MaterialValueType::MaterialAttributes) {
            p.Default = MaterialValue{ MaterialValueType::MaterialAttributes, {} };
        } else if (defVals.size() > 0u) {
            p.Default = MakeVal(type, defVals);
        }
        return p;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteMasterFab_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets/materials", ec);
            std::filesystem::create_directories(Root / "assets/textures", ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteText(const std::filesystem::path& p, const std::string& text) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        return f.good();
    }

    bool WriteFixtureProject(const std::filesystem::path& projPath) {
        auto proj = std::make_shared<Project>();
        proj->GetConfig().Name = "MasterFabFixture";
        proj->GetConfig().AssetDirectory = "assets";
        ProjectSerializer serializer(proj);
        return serializer.Serialize(projPath);
    }

    void GenerateBumpHeightAndNormals(uint32_t w, uint32_t h, bool invertY,
                                      std::vector<uint8_t>& outHeightRGBA,
                                      std::vector<uint8_t>& outNormalRGBA) {
        outHeightRGBA.resize(static_cast<size_t>(w) * h * 4u);
        outNormalRGBA.resize(static_cast<size_t>(w) * h * 4u);
        std::vector<float> hVal(static_cast<size_t>(w) * h, 0.0f);
        for (uint32_t y = 0u; y < h; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                const float fx = (static_cast<float>(x) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f;
                const float fy = (static_cast<float>(y) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f;
                const float bump = std::exp(-(fx * fx + fy * fy) * 5.0f);
                hVal[static_cast<size_t>(y) * w + x] = bump;
                const uint8_t b = static_cast<uint8_t>(std::clamp<long>(std::lround(bump * 255.0f), 0L, 255L));
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                outHeightRGBA[idx + 0u] = b;
                outHeightRGBA[idx + 1u] = b;
                outHeightRGBA[idx + 2u] = b;
                outHeightRGBA[idx + 3u] = 255u;
            }
        }
        for (uint32_t y = 0u; y < h; ++y) {
            const uint32_t ym = (y > 0u) ? (y - 1u) : 0u;
            const uint32_t yp = (y + 1u < h) ? (y + 1u) : (h - 1u);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint32_t xm = (x > 0u) ? (x - 1u) : 0u;
                const uint32_t xp = (x + 1u < w) ? (x + 1u) : (w - 1u);
                const float dx = (hVal[static_cast<size_t>(y) * w + xp] - hVal[static_cast<size_t>(y) * w + xm]) * 2.0f;
                // dH/dy_img: positive when height rises downward toward center; OpenGL +Y normal points opposite (-(-dH/dy_img))?
                // Wait: on top slope (y < center), dH/dy_img > 0 and dome surface normal points UP (+ny in OpenGL).
                const float dyImg = (hVal[static_cast<size_t>(yp) * w + x] - hVal[static_cast<size_t>(ym) * w + x]) * 2.0f;
                const float nx = -dx;
                const float ny = invertY ? -dyImg : dyImg;
                const float nz = 1.0f;
                const float invLen = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                outNormalRGBA[idx + 0u] = static_cast<uint8_t>(std::clamp<long>(std::lround((nx * invLen * 0.5f + 0.5f) * 255.0f), 0L, 255L));
                outNormalRGBA[idx + 1u] = static_cast<uint8_t>(std::clamp<long>(std::lround((ny * invLen * 0.5f + 0.5f) * 255.0f), 0L, 255L));
                outNormalRGBA[idx + 2u] = static_cast<uint8_t>(std::clamp<long>(std::lround((nz * invLen * 0.5f + 0.5f) * 255.0f), 0L, 255L));
                outNormalRGBA[idx + 3u] = 255u;
            }
        }
    }

    MaterialGraphNode MakeBuiltin(uint64_t id, const std::string& type, std::initializer_list<MaterialValueType> inTypes = {}) {
        MaterialGraphNode out{};
        out.ID = id;
        out.Type = type;
        const auto* def = MaterialNodeRegistry::Builtins().Find(type);
        if (!def || def->Signatures.empty()) return out;
        const MaterialNodeSignature* matched = &def->Signatures.front();
        if (inTypes.size() > 0u) {
            std::vector<MaterialValueType> wanted(inTypes.begin(), inTypes.end());
            for (const auto& sig : def->Signatures) {
                if (sig.Inputs.size() != wanted.size()) continue;
                bool ok = true;
                for (size_t i = 0u; i < wanted.size(); ++i) {
                    if (sig.Inputs[i].Type.value_or(MaterialValueType::Float) != wanted[i]) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    matched = &sig;
                    break;
                }
            }
        }
        for (const auto& p : matched->Inputs) {
            out.Inputs.push_back({ p.Name, p.Type.value_or(MaterialValueType::Float), p.Default, {} });
        }
        for (const auto& p : matched->Outputs) {
            out.Outputs.push_back({ p.Name, p.Type.value_or(MaterialValueType::Float), p.Default, {} });
        }
        return out;
    }

    MaterialGraphDocument BuildLayeredAttributesDoc(bool withWpoAndDisp, float alphaVal = 0.5f) {
        MaterialGraphDocument doc{};
        doc.Identity = withWpoAndDisp ? 807001ull : 807002ull;
        doc.SchemaVersion = 1u;
        doc.Name = "M_AttrLayeredTest";
        doc.ShadingModel = "DefaultLit";
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        MaterialGraphNode out = MakeBuiltin(1u, "PBRMasterOutput", { MaterialValueType::MaterialAttributes });
        MaterialGraphNode layerA = MakeBuiltin(2u, "MakeMaterialAttributes", {
            MaterialValueType::Float3, MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float3,
            MaterialValueType::Float3, MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float3,
            MaterialValueType::Float, MaterialValueType::Float,
            MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float3,
            MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float3,
            MaterialValueType::Float, MaterialValueType::Float3, MaterialValueType::Float, MaterialValueType::Float,
            MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float3, MaterialValueType::Float,
            MaterialValueType::Float, MaterialValueType::Float
        });
        MaterialGraphNode layerB = layerA;
        layerB.ID = 3u;
        // Set LayerA = Red matte (BaseColor=[1,0,0]), LayerB = Green coat (BaseColor=[0,1,0])
        for (auto& pin : layerA.Inputs) {
            if (pin.Name == "BaseColor") pin.Default = MakeVal(MaterialValueType::Float3, { 0.9f, 0.05f, 0.05f });
            if (pin.Name == "Displacement" && withWpoAndDisp) pin.Default = MakeVal(MaterialValueType::Float, { 0.25f });
            if (pin.Name == "DisplacementMagnitude" && withWpoAndDisp) pin.Default = MakeVal(MaterialValueType::Float, { 0.1f });
        }
        for (auto& pin : layerB.Inputs) {
            if (pin.Name == "BaseColor") pin.Default = MakeVal(MaterialValueType::Float3, { 0.05f, 0.9f, 0.05f });
            if (pin.Name == "WorldPositionOffset" && withWpoAndDisp) pin.Default = MakeVal(MaterialValueType::Float3, { 0.0f, 0.15f, 0.0f });
            if (pin.Name == "Displacement" && withWpoAndDisp) pin.Default = MakeVal(MaterialValueType::Float, { 0.75f });
            if (pin.Name == "DisplacementMagnitude" && withWpoAndDisp) pin.Default = MakeVal(MaterialValueType::Float, { 0.2f });
        }

        MaterialGraphNode setRough = MakeBuiltin(4u, "SetMaterialAttributes",
            { MaterialValueType::MaterialAttributes, MaterialValueType::Float });
        setRough.Properties = { { "attribute", std::string("Roughness"), {} } };
        setRough.Inputs[1].Default = MakeVal(MaterialValueType::Float, { 0.35f });

        MaterialGraphNode blend = MakeBuiltin(5u, "BlendMaterialAttributes",
            { MaterialValueType::MaterialAttributes, MaterialValueType::MaterialAttributes,
              MaterialValueType::Float, MaterialValueType::Float, MaterialValueType::Float });
        blend.Properties = { { "blendMode", std::string("HeightLerp"), {} }, { "blendNormalsRNM", false, {} } };
        blend.Inputs[2].Default = MakeVal(MaterialValueType::Float, { alphaVal });
        blend.Inputs[3].Default = MakeVal(MaterialValueType::Float, { 0.5f });
        blend.Inputs[4].Default = MakeVal(MaterialValueType::Float, { 0.2f });

        doc.Nodes = { std::move(out), std::move(layerA), std::move(layerB), std::move(setRough), std::move(blend) };
        doc.Connections = {
            { { 2u, "attributes" }, { 4u, "attributes" } },
            { { 4u, "attributes" }, { 5u, "a" } },
            { { 3u, "attributes" }, { 5u, "b" } },
            { { 5u, "result" }, { 1u, "MaterialAttributes" } }
        };
        return doc;
    }

    bool TestCPUChecks() {
        bool ok = true;
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        const bool compilerInitHere = !RHIShaderCompiler::Get().IsInitialized();
        if (compilerInitHere) {
            ok &= Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        }

        // 1. Master materials + shorthand aliases + 8 builtin MaterialFunctions
        {
            const auto paths = BuiltinMasterMaterials::ListBuiltinPaths();
            ok &= Check(paths.size() == 6u, "Expected 6 public BuiltinMasterMaterials");
            for (const char* alias : {
                    "builtin://M_StandardPBR", "builtin://M_Foliage", "builtin://M_Decal",
                    "builtin://M_Clearcoat", "builtin://M_Subsurface", "builtin://M_GlassRefraction" }) {
                ok &= Check(BuiltinMasterMaterials::IsBuiltinPath(alias) && BuiltinMasterMaterials::FindBuiltin(alias) != nullptr,
                            std::string("Alias lookup failed for ") + alias);
            }

            for (const char* alias : {"builtin://M_StandardPBR", "builtin://M_Clearcoat",
                                      "builtin://M_Subsurface", "builtin://M_Foliage"}) {
                const auto* master = BuiltinMasterMaterials::FindBuiltin(alias);
                if (!master) continue;
                MaterialHLSLSource lowered{};
                MaterialGraphDiagnostic diagnostic{};
                bool valid = MaterialGraphHLSL::Lower(*master, lowered, &diagnostic);
                ok &= Check(valid, std::string(alias) + " lowering: " + diagnostic.Message);
                const auto& shader = lowered.SurfaceFunction;
                if (master->Name == "M_Foliage") {
                    ok &= Check(master->CullMode == "None" && shader.find("FeatureFlags |= 1024u") != std::string::npos,
                                "Foliage must enable two-sided transmission");
                    continue;
                }
                for (const char* field : {"Specular", "MicroShadowStrength", "SpecularAAStrength"}) {
                    bool bound = false;
                    for (const auto& param : lowered.Parameters)
                        if (param.Name == field && shader.find(param.Symbol) != std::string::npos)
                            bound = true;
                    ok &= Check(bound, std::string(alias) + " unbound " + field);
                }
                ok &= Check(shader.find("FeatureFlags |= 256u") != std::string::npos &&
                            shader.find("FeatureFlags |= 512u") != std::string::npos,
                            "Graph overrides must win even at zero");
            }

            // Exercise every public master parameter through two levels of inheritance.
            namespace bounds = MaterialParameterBounds;
            const std::map<std::string, std::pair<float,float>> ranges{
                {"HeightScale",{bounds::MinHeightScale,bounds::MaxHeightScale}},
                {"NormalStrength",{bounds::MinNormalStrength,bounds::MaxNormalStrength}},
                {"DetailNormalStrength",{bounds::MinDetailNormalStrength,bounds::MaxDetailNormalStrength}},
                {"Roughness",{bounds::MinScalarRoughness,bounds::MaxRoughness}},
                {"ClearcoatRoughness",{bounds::MinClearcoatRoughness,bounds::MaxClearcoatRoughness}},
                {"PixelDepthOffsetScale",{bounds::MinPixelDepthOffsetScale,bounds::MaxPixelDepthOffsetScale}},
                {"ParallaxMinSteps",{float(bounds::MinParallaxSteps),float(bounds::MaxParallaxSteps)}},
                {"ParallaxMaxSteps",{float(bounds::MinParallaxSteps),float(bounds::MaxParallaxSteps)}},
                {"DisplacementMagnitude",{bounds::MinDisplacementMagnitude,bounds::MaxDisplacementMagnitude}},
                {"EmissiveIntensity",{bounds::MinEmissionIntensity,bounds::MaxEmissionIntensity}},
                {"SubsurfaceRadius",{bounds::MinSubsurfaceRadius,bounds::MaxSubsurfaceRadius}},
                {"IOR",{bounds::MinRefractionIOR,bounds::MaxRefractionIOR}},
                {"Thickness",{bounds::MinRefractionThickness,bounds::MaxRefractionThickness}},
                {"UVOffset",{-1.f,1.f}}, {"UVTiling",{0.25f,8.f}}, {"DetailNormalTiling",{0.25f,8.f}},
                {"WindFrequency",{0.f,8.f}}
            };
            size_t checkedParameters = 0, checkedSwitches = 0, checkedTextures = 0;
            for (const auto& path : paths) {
                const auto* master = BuiltinMasterMaterials::FindBuiltin(path);
                if (!master) { ok = false; continue; }
                MaterialInstanceDocument parent{}, child{};
                parent.Identity = 900001;
                parent.ParentMaterialPath = path;
                parent.ParentMaterialUUID = master->Identity;
                child.Identity = 900002;
                child.ParentMaterialPath = "materials/parent.kiteasset";
                child.ParentMaterialUUID = parent.Identity;
                auto lookup = [&](std::string_view requested, UUID) {
                    MaterialInstanceLoadedAsset asset{};
                    asset.CanonicalPath = requested;
                    if (requested == child.ParentMaterialPath) {
                        asset.AssetKind = MaterialInstanceLoadedAsset::Kind::Instance;
                        asset.IdentityUUID = parent.Identity;
                        asset.Instance = parent;
                    } else if (requested == path) {
                        asset.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                        asset.IdentityUUID = master->Identity;
                        asset.Graph = *master;
                    }
                    return asset;
                };
                for (const auto& param : master->Parameters) {
                    auto endpoint = [&](float v) {
                        auto value = param.Default;
                        std::fill(value.Components.begin(), value.Components.end(), v);
                        return value;
                    };
                    const auto [minimum, maximum] = ranges.contains(param.Name) ? ranges.at(param.Name) : std::pair{0.f,1.f};
                    parent.ScalarOverrides = {{param.Name, endpoint(maximum)}};
                    child.ScalarOverrides.clear();
                    auto verify = [&](const MaterialValue& expected) {
                        ResolvedMaterialInstance resolved{};
                        MaterialGraphDiagnostic diagnostic{};
                        const bool valid = MaterialInstanceResolver::Resolve(child, "materials/child.kiteasset",
                            lookup, resolved, &diagnostic);
                        const auto& values = resolved.EffectiveScalarOverrides;
                        return Check(valid && values.contains(param.Name) && values.at(param.Name) == expected,
                                     master->Name + "." + param.Name + " inheritance " + diagnostic.Message);
                    };
                    ok &= verify(endpoint(maximum));
                    for (const auto& value : {endpoint(minimum), param.Default, endpoint(maximum)}) {
                        child.ScalarOverrides[param.Name] = value;
                        ok &= verify(value);
                    }
                    ++checkedParameters;
                }
                parent.ScalarOverrides.clear();
                child.ScalarOverrides.clear();
                for (const auto& node : master->Nodes) {
                    for (const auto& prop : node.Properties) {
                        const auto* key = std::get_if<std::string>(&prop.Value);
                        if (!key || key->empty()) continue;
                        if (node.Type == "StaticSwitch" && prop.Name == "name")
                            parent.StaticSwitchOverrides[*key] = true;
                        if (prop.Name == "parameterName" && (node.Type == "TextureParameter2D" ||
                            node.Type == "SampleTexture2DLOD" || node.Type == "ParallaxOcclusionMapping"))
                            parent.TextureOverrides[*key] = "textures/parent.png";
                    }
                }
                for (bool overrideChild : {false,true}) {
                    if (overrideChild) {
                        for (const auto& sw : parent.StaticSwitchOverrides) child.StaticSwitchOverrides[sw.first] = false;
                        for (const auto& tex : parent.TextureOverrides) child.TextureOverrides[tex.first] = "textures/child.png";
                    }
                    ResolvedMaterialInstance resolved{};
                    MaterialGraphDiagnostic diag{};
                    const bool valid = MaterialInstanceResolver::Resolve(child,"materials/child.kiteasset",lookup,resolved,&diag);
                    const auto& expected = overrideChild ? child : parent;
                    ok &= Check(valid && resolved.EffectiveStaticSwitchOverrides == expected.StaticSwitchOverrides &&
                        resolved.EffectiveTextureOverrides == expected.TextureOverrides,
                        master->Name + " texture and switch inheritance " + diag.Message);
                }
                checkedSwitches += parent.StaticSwitchOverrides.size();
                checkedTextures += parent.TextureOverrides.size();
            }
            std::cout << "[inheritance] masters=" << paths.size() << " parameters=" << checkedParameters
                      << " switches=" << checkedSwitches << " textures=" << checkedTextures << "\n";
            const auto* stdDoc = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
            ok &= Check(stdDoc != nullptr, "FindBuiltin M_StandardPBR");
            if (stdDoc) {
                auto connected = [&](MaterialGraphEndpoint from, MaterialGraphEndpoint to) {
                    for (const auto& edge : stdDoc->Connections)
                        if (edge.From == from && edge.To == to) return true;
                    return false;
                };
                ok &= Check(connected({100, "rgb"}, {107, "in"}) && connected({107, "r"}, {102, "true"}),
                            "Standalone displacement must use red, never alpha");
                MaterialHLSLSource defHlsl{}, fullHlsl{};
                MaterialGraphDiagnostic diag{};
                ok &= Check(MaterialGraphHLSL::Lower(*stdDoc, defHlsl, &diag) && defHlsl.Textures.empty() && !defHlsl.WritesPixelDepthOffset && !defHlsl.UsesDisplacement,
                            "M_StandardPBR default switches=false must emit 0 textures and UsesDisplacement=false");

                auto enabledDoc = MaterialGraph::ApplyStaticSwitchOverrides(*stdDoc, {
                    { "UseAlbedoMap", true },
                    { "UseNormalMap", true },
                    { "UseORMMap", true },
                    { "EnableParallaxOcclusion", true },
                    { "EnablePOMPixelDepthOffset", true },
                    { "EnableDisplacement", true },
                    { "FlipNormalY", true }
                });
                ok &= Check(MaterialGraphHLSL::Lower(enabledDoc, fullHlsl, &diag) && fullHlsl.UsesDisplacement && fullHlsl.WritesPixelDepthOffset &&
                            fullHlsl.Textures.size() >= 4u,
                            "M_StandardPBR enabled switches must emit textures + UsesDisplacement: " + diag.Message);
            }

            for (const char* matPath : {
                    BuiltinMasterMaterials::kStandardPBR,
                    BuiltinMasterMaterials::kFoliage,
                    BuiltinMasterMaterials::kDecal }) {
                const auto* mdoc = BuiltinMasterMaterials::FindBuiltin(matPath);
                ok &= Check(mdoc != nullptr, std::string("Missing master: ") + matPath);
                if (!mdoc) continue;
                for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                    CompiledMaterialGraphProgram prog{};
                    MaterialGraphDiagnostic diag{};
                    ok &= Check(MaterialGraphProgram::Compile(*mdoc, fmt, prog, &diag),
                                std::string(matPath) + " compile failed: " + diag.Message);
                }
            }

            const auto funcs = MaterialFunctionRegistry::ListBuiltinPaths();
            ok &= Check(funcs.size() == 8u, "Expected 8 builtin MaterialFunctions");
            for (const char* fnAlias : {
                    "builtin://MF_WorldAlignedTexture", "builtin://MF_MacroVariation",
                    "builtin://MF_DetailTexturing", "builtin://MF_ParallaxOcclusion" }) {
                MaterialFunctionDocument fdoc{};
                MaterialGraphDiagnostic fdiag{};
                ok &= Check(MaterialFunctionRegistry::FindBuiltin(fnAlias) != nullptr,
                            std::string("Missing function alias ") + fnAlias);
            }

            // Expand MF_WorldAlignedTexture, MF_MacroVariation, MF_DetailTexturing, MF_ParallaxOcclusion inside graphs & lower
            {
                MaterialGraphDocument fnHost = MaterialGraph::Create("TestBuiltinFunctionsHost");
                fnHost.Identity = 807010ull;
                MaterialGraphNode uvNode = MakeBuiltin(2u, "InputUV");
                MaterialGraphNode wpNode = MakeBuiltin(3u, "InputWorldPosition");
                MaterialGraphNode wnNode = MakeBuiltin(4u, "WorldNormal");
                MaterialGraphNode waCall{};
                waCall.ID = 5u; waCall.Type = "MaterialFunctionCall";
                waCall.Properties = { { "functionPath", std::string("builtin://functions/MF_WorldAlignedTexture"), {} } };
                waCall.Inputs = { MakePin("worldPos", MaterialValueType::Float3), MakePin("worldNormal", MaterialValueType::Float3) };
                waCall.Outputs = { MakePin("uvXY", MaterialValueType::Float2), MakePin("weights", MaterialValueType::Float3) };

                MaterialGraphNode macroCall{};
                macroCall.ID = 6u; macroCall.Type = "MaterialFunctionCall";
                macroCall.Properties = { { "functionPath", std::string("builtin://functions/MF_MacroVariation"), {} } };
                macroCall.Inputs = { MakePin("uv", MaterialValueType::Float2, { 0.0f, 0.0f }) };
                macroCall.Outputs = { MakePin("color", MaterialValueType::Float3) };

                MaterialGraphNode detailCall{};
                detailCall.ID = 7u; detailCall.Type = "MaterialFunctionCall";
                detailCall.Properties = { { "functionPath", std::string("builtin://functions/MF_DetailTexturing"), {} } };
                detailCall.Inputs = { MakePin("baseColor", MaterialValueType::Float3, { 0.5f, 0.5f, 0.5f }) };
                detailCall.Outputs = { MakePin("baseColor", MaterialValueType::Float3), MakePin("normal", MaterialValueType::Float3) };

                MaterialGraphNode pomCall{};
                pomCall.ID = 8u; pomCall.Type = "MaterialFunctionCall";
                pomCall.Properties = { { "functionPath", std::string("builtin://functions/MF_ParallaxOcclusion"), {} } };
                pomCall.Inputs = { MakePin("uv", MaterialValueType::Float2, { 0.0f, 0.0f }) };
                pomCall.Outputs = { MakePin("offsetUV", MaterialValueType::Float2), MakePin("parallaxDepth", MaterialValueType::Float) };

                fnHost.Nodes.push_back(std::move(uvNode));
                fnHost.Nodes.push_back(std::move(wpNode));
                fnHost.Nodes.push_back(std::move(wnNode));
                fnHost.Nodes.push_back(std::move(waCall));
                fnHost.Nodes.push_back(std::move(macroCall));
                fnHost.Nodes.push_back(std::move(detailCall));
                fnHost.Nodes.push_back(std::move(pomCall));
                fnHost.Connections = {
                    { { 3u, "position" }, { 5u, "worldPos" } },
                    { { 4u, "normal" }, { 5u, "worldNormal" } },
                    { { 5u, "uvXY" }, { 8u, "uv" } },
                    { { 8u, "offsetUV" }, { 6u, "uv" } },
                    { { 6u, "color" }, { 7u, "baseColor" } },
                    { { 7u, "baseColor" }, { 1u, "BaseColor" } },
                    { { 7u, "normal" }, { 1u, "Normal" } },
                    { { 8u, "parallaxDepth" }, { 1u, "Roughness" } }
                };
                MaterialHLSLSource fnHlsl{};
                MaterialGraphDiagnostic fnDiag{};
                const bool fnOk = MaterialGraphHLSL::Lower(fnHost, fnHlsl, &fnDiag);
                ok &= Check(fnOk, "Builtin MaterialFunctions chain expansion & lowering failed: " + fnDiag.Message);
            }
        }

        // 2. MaterialAttributes layer bus lowering + DXIL/SPIR-V compile + BreakMaterialAttributes
        {
            const MaterialGraphDocument layered = BuildLayeredAttributesDoc(true, 0.5f);
            MaterialHLSLSource hlsl{};
            MaterialGraphDiagnostic diag{};
            ok &= Check(MaterialGraphHLSL::Lower(layered, hlsl, &diag),
                        "Layered MaterialAttributes lower failed: " + diag.Message);
            ok &= Check(hlsl.UsesWPO && hlsl.UsesDisplacement &&
                        hlsl.Declarations.find("struct KiteMaterialAttributes") != std::string::npos,
                        "Layered MaterialAttributes must emit KiteMaterialAttributes + active WPO/Displacement");
            for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                CompiledMaterialGraphProgram prog{};
                ok &= Check(MaterialGraphProgram::Compile(layered, fmt, prog, &diag),
                            "Layered MaterialAttributes compile failed: " + diag.Message);
                ok &= Check(prog.Fragment.IsValid() && prog.VisMaterialEvalCS.IsValid(),
                            "Layered MaterialAttributes must produce valid Fragment + VisMaterialEvalCS bytecodes");
            }
        }

        // 3. Megascans cm->m calibration + glTF HeightTexture + Normal-Y detection + 1:1 M_StandardPBR import
        {
            ScopedTempDir tmp("ImporterH1");
            const std::filesystem::path projPath = tmp.Root / "M51H1Fixture.kiteproj";
            ok &= Check(WriteFixtureProject(projPath), "Write fixture project");

            constexpr uint32_t W = 64u, H = 64u;
            std::vector<uint8_t> hRGBA, nGL, nDX;
            GenerateBumpHeightAndNormals(W, H, false, hRGBA, nGL);
            GenerateBumpHeightAndNormals(W, H, true, hRGBA, nDX);
            std::vector<uint8_t> solidAlb(W * H * 4u, 180u);
            std::vector<uint8_t> solidOrm(W * H * 4u, 255u);
            for (size_t i = 0u; i < W * H; ++i) {
                solidOrm[i * 4u + 0u] = 220u;
                solidOrm[i * 4u + 1u] = 160u;
                solidOrm[i * 4u + 2u] = 0u;
            }

            std::string err;
            // 3a. Megascans cm->m calibration
            const std::filesystem::path megaDir = tmp.Root / "MegaGrass";
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(megaDir / "T_pcciV0_2K_B.png", W, H, solidAlb, err), "Write B");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(megaDir / "T_pcciV0_2K_N.png", W, H, nGL, err), "Write N");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(megaDir / "T_pcciV0_2K_ORM.png", W, H, solidOrm, err), "Write ORM");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(megaDir / "T_pcciV0_2K_H.png", W, H, hRGBA, err), "Write H");
            ok &= Check(WriteText(megaDir / "pcciV0.json",
                "{\n"
                "  \"physicalSize\": \"0.85x0.85\",\n"
                "  \"displacementScale\": 3.093897,\n"
                "  \"displacementBias\": 0.506807,\n"
                "  \"semanticTags\": { \"asset_type\": \"surface\" }\n"
                "}\n"), "Write Megascans JSON");

            {
                const auto mixed = megaDir.parent_path() / "UnitsM52";
                std::filesystem::create_directories(mixed);
                HeightSynthesis::MaterialPackDisplacementHints hints{};
                const auto meta = mixed / "units.gltf";
                ok &= Check(!HeightSynthesis::TryExtractMaterialPackHints(mixed, hints), "Missing metadata");
                ok &= Check(WriteText(meta, R"({"extras":{"physicalSize":"85cm x 2m","displacementScale":1,"displacementScaleUnit":"m","vendor":"Quixel"}})") &&
                    HeightSynthesis::TryExtractMaterialPackHints(mixed, hints) &&
                    std::abs(hints.PhysicalSizeMeters - .85f) < 1e-5f && hints.TileHeightMeters == 2 &&
                    hints.DisplacementMagnitudeMeters == 1 && hints.ScaleUnit == "m", "Explicit units override pack convention");
                ok &= Check(WriteText(meta, R"({"extras":{"displacementScale":1}})") &&
                    HeightSynthesis::TryExtractMaterialPackHints(mixed, hints) &&
                    hints.DisplacementMagnitudeMeters == 1 && !hints.Warning.empty(), "Ambiguous scale is not inferred from magnitude");
                ok &= Check(WriteText(meta, R"({"displacementScale":8,"displacementUnit":"mm"})") &&
                    HeightSynthesis::TryExtractMaterialPackHints(mixed, hints) &&
                    std::abs(hints.DisplacementMagnitudeMeters - .008f) < 1e-5f, "Explicit millimeters");
                MaterialImportRequest probe{};
                probe.ProjectPath = projPath;
                probe.SourcePath = megaDir;
                probe.AssetName = "M52Probe";
                probe.AutoRelief = probe.DryRun = true;
                probe.MaxTextureResolution = W / 2;
                const auto planned = MaterialImporter::Import(probe);
                const auto json = planned.FormatJsonV1();
                ok &= Check(planned.Success && !planned.SynthesizedHeightFromNormal &&
                    std::abs(planned.Magnitude - .030939f) < 1e-5f &&
                    std::abs(planned.HeightScale - .036399f) < 1e-5f &&
                    std::abs(planned.Center - .506807f) < 1e-5f &&
                    json.find("\"resized\":true") != std::string::npos &&
                    json.find("\"scaleUnit\":\"cm\"") != std::string::npos &&
                    !planned.MapDetails.empty() && planned.MapDetails.front().SourceHash.size() == 64 &&
                    !std::filesystem::exists(planned.MaterialDestinationPath), "Dry-run map provenance and pcciV0 units");
            }
            {
                bool flipOut = true;
                float corrOut = 0.0f;
                ok &= Check(HeightSynthesis::DetectNormalYConventionFromTextures(
                                megaDir / "T_pcciV0_2K_N.png", megaDir / "T_pcciV0_2K_H.png", {}, flipOut, corrOut) &&
                            !flipOut && corrOut > 0.25f,
                            "OpenGL +Y normal must detect positive correlation & FlipNormalY=false (corr=" + std::to_string(corrOut) + ")");
            }

            {
                MaterialImportRequest req{};
                req.ProjectPath = projPath;
                req.SourcePath = megaDir;
                req.AssetName = "MegaGrass_Calibrated";
                req.RunLint = true;
                const MaterialImportResult res = MaterialImporter::Import(req);
                ok &= Check(res.Success && !res.FlipNormalY && res.LintPassed && res.LintErrorCount == 0u,
                            "Megascans import must succeed with FlipNormalY=false and 0 lint errors: " + res.ErrorMessage);

                const auto prevDir = FileSystem::GetAssetDirectory();
                FileSystem::SetAssetDirectory(tmp.Root / "assets");
                Material mat;
                ok &= Check(mat.Load(res.MaterialDestinationPath, false) &&
                            mat.GetReliefMode() == MaterialReliefMode::Auto &&
                            std::abs(mat.GetDisplacementMagnitude() - 0.03093897f) < 0.002f &&
                            std::abs(mat.GetHeightScale() - 0.0364f) < 0.002f &&
                            std::abs(mat.GetDisplacementCenter() - 0.506807f) < 0.002f,
                            "Megascans cm->m calibration mismatch (dispMag=" + std::to_string(mat.GetDisplacementMagnitude()) +
                                ", heightScale=" + std::to_string(mat.GetHeightScale()) + ")");
                FileSystem::SetAssetDirectory(prevDir);
            }

            // 3b. DirectX (-Y) normal correlation + glTF extras.textureSlot: "HeightTexture" + M_StandardPBR instance
            const std::filesystem::path gltfDir = tmp.Root / "GltfPack";
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(gltfDir / "albedo.png", W, H, solidAlb, err), "Write glTF B");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(gltfDir / "norm.png", W, H, nDX, err), "Write glTF N_DX");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(gltfDir / "orm.png", W, H, solidOrm, err), "Write glTF ORM");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(gltfDir / "nonstandard_relief.png", W, H, hRGBA, err), "Write glTF Height");
            ok &= Check(WriteText(gltfDir / "pack_tier_1.gltf",
                "{\n"
                "  \"asset\": { \"version\": \"2.0\" },\n"
                "  \"images\": [\n"
                "    { \"uri\": \"albedo.png\" },\n"
                "    { \"uri\": \"nonstandard_relief.png\", \"extras\": { \"textureSlot\": \"HeightTexture\", \"compression\": \"displacement\" } }\n"
                "  ]\n"
                "}\n"), "Write glTF manifest");

            {
                bool flipOut = false;
                float corrOut = 0.0f;
                ok &= Check(HeightSynthesis::DetectNormalYConventionFromTextures(
                                gltfDir / "norm.png", gltfDir / "nonstandard_relief.png", {}, flipOut, corrOut) &&
                            flipOut && corrOut < -0.25f,
                            "DirectX -Y normal must detect negative correlation & FlipNormalY=true (corr=" + std::to_string(corrOut) + ")");

                MaterialImportRequest instReq{};
                instReq.ProjectPath = projPath;
                instReq.SourcePath = gltfDir;
                instReq.AssetName = "GltfStandardInst";
                instReq.ParentMaterialPath = "builtin://materials/M_StandardPBR";
                instReq.DisplacementMagnitudeOverride = 0.025f;
                instReq.RunLint = true;
                const MaterialImportResult instRes = MaterialImporter::Import(instReq);
                ok &= Check(instRes.Success && instRes.IsMaterialInstance && instRes.FlipNormalY &&
                            instRes.LintPassed && instRes.LintErrorCount == 0u,
                            "glTF + M_StandardPBR instance import must succeed cleanly: " + instRes.ErrorMessage);

                const auto prevDir = FileSystem::GetAssetDirectory();
                FileSystem::SetAssetDirectory(tmp.Root / "assets");
                ResolvedMaterialInstance resolved{};
                MaterialGraphDiagnostic rdiag{};
                ok &= Check(MaterialInstanceResolver::ResolveFromPath(instRes.MaterialDestinationPath, resolved, &rdiag) &&
                            resolved.Warnings.empty() &&
                            resolved.EffectiveTextureOverrides.contains("AlbedoMap") &&
                            resolved.EffectiveTextureOverrides.contains("NormalMap") &&
                            resolved.EffectiveTextureOverrides.contains("ORMMap") &&
                            resolved.EffectiveTextureOverrides.contains("HeightMap") &&
                            resolved.EffectiveStaticSwitchOverrides.count("FlipNormalY") &&
                            resolved.EffectiveStaticSwitchOverrides.at("FlipNormalY") &&
                            resolved.EffectiveStaticSwitchOverrides.at("EnableParallaxOcclusion"),
                            "M_StandardPBR instance import must map all slots 1:1 with 0 resolver warnings");
                FileSystem::SetAssetDirectory(prevDir);
            }

            // 3c. --auto-relief synthesis without Height map + explicit FlipNormalY override priority
            const std::filesystem::path autoDir = tmp.Root / "AutoReliefDX";
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(autoDir / "T_Rock_B.png", W, H, solidAlb, err), "Write Rock B");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(autoDir / "T_Rock_N_DX.png", W, H, nDX, err), "Write Rock N_DX");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(autoDir / "T_Rock_ORM.png", W, H, solidOrm, err), "Write Rock ORM");

            MaterialImportRequest autoReq{};
            autoReq.ProjectPath = projPath;
            autoReq.SourcePath = autoDir;
            autoReq.AssetName = "Rock_AutoRelief";
            autoReq.AutoRelief = true;
            autoReq.RunLint = true;
            const MaterialImportResult autoRes = MaterialImporter::Import(autoReq);
            ok &= Check(autoRes.Success && autoRes.SynthesizedHeightFromNormal && autoRes.FlipNormalY &&
                        autoRes.LintPassed && autoRes.LintErrorCount == 0u,
                        "--auto-relief must synthesize height and detect _DX FlipNormalY=true: " + autoRes.ErrorMessage);

            MaterialImportRequest overrideReq = autoReq;
            overrideReq.AssetName = "Rock_ExplicitGL";
            overrideReq.FlipNormalYOverride = false;
            overrideReq.RunLint = false;
            const MaterialImportResult ovRes = MaterialImporter::Import(overrideReq);
            ok &= Check(ovRes.Success && !ovRes.FlipNormalY,
                        "Explicit FlipNormalYOverride=false must override _DX filename token");
        }

        if (compilerInitHere && RHIShaderCompiler::Get().IsInitialized()) {
            RHIShaderCompiler::Get().Shutdown();
        }
        return ok;
    }

    bool ReadbackRGBA8(RHIDevice& device, RHITexture& tex, std::vector<uint32_t>& outPixels) {
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const auto& align = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        auto alignUp = [](uint64_t v, uint64_t a) { return a ? ((v + a - 1ull) / a * a) : v; };
        const uint64_t rowPitch = alignUp(uint64_t(w) * 4ull, align.uploadBufferTextureRow);
        const uint64_t slicePitch = alignUp(rowPitch * h, align.uploadBufferTextureSlice);

        RHIBuffer rb;
        RHICommandBuffer cmd;
        RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHIMemoryLocation::HostReadback;
        bd.DebugName = "MasterMatFabReadback";
        if (!rb.Init(bd) || !cmd.Init() || !cmd.Begin()) return false;

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = static_cast<uint32_t>(rowPitch);
        layout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        RHIResourceLayout curLayout = RHIResourceLayout::ShaderResource;
        if (const auto lease = device.GetResources().AcquireNative(tex.GetNative())) {
            if (const auto st = device.GetResources().GetTextureState(lease.GetHandle(), 0u, 0u, nri::PlaneBits::COLOR)) {
                if (st->layout == nri::Layout::COLOR_ATTACHMENT) curLayout = RHIResourceLayout::ColorAttachment;
                else if (st->layout == nri::Layout::COPY_SOURCE) curLayout = RHIResourceLayout::CopySource;
            }
        }
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const uint8_t* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w, mapped + static_cast<size_t>(y) * rowPitch, size_t(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    std::array<uint8_t, 3> SampleCenter(const std::vector<uint32_t>& px, uint32_t w, uint32_t h) {
        uint64_t r = 0, g = 0, b = 0, cnt = 0;
        for (uint32_t y = h / 2u - 3u; y <= h / 2u + 3u; ++y) {
            for (uint32_t x = w / 2u - 3u; x <= w / 2u + 3u; ++x) {
                const uint32_t p = px[static_cast<size_t>(y) * w + x];
                r += (p & 0xFFu);
                g += ((p >> 8u) & 0xFFu);
                b += ((p >> 16u) & 0xFFu);
                ++cnt;
            }
        }
        return { static_cast<uint8_t>(r / cnt), static_cast<uint8_t>(g / cnt), static_cast<uint8_t>(b / cnt) };
    }

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const double dr = double(a[i] & 0xFFu) - double(b[i] & 0xFFu);
            const double dg = double((a[i] >> 8u) & 0xFFu) - double((b[i] >> 8u) & 0xFFu);
            const double db = double((a[i] >> 16u) & 0xFFu) - double((b[i] >> 16u) & 0xFFu);
            mse += dr * dr + dg * dg + db * db;
        }
        mse /= (3.0 * static_cast<double>(a.size()));
        if (mse <= 1e-9) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    bool RunBackendGPU(RHIType backend,
                       std::vector<uint32_t>& outLayeredPx,
                       std::vector<uint32_t>& outInstPx) {
        const char* tag = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        bool ok = true;

        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[FAIL] RHIDevice::Init failed on " << tag << "\n";
            return false;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
            return false;
        }

        const uint64_t valStart = GetRHIValidationErrorCount();
        {
            ScopedTempDir tmp(std::string("GPU_") + tag);
            const std::filesystem::path projPath = tmp.Root / "GPUParity.kiteproj";
            ok &= Check(WriteFixtureProject(projPath), "Write GPU fixture project");

            constexpr uint32_t kTex = 64u;
            std::vector<uint8_t> hRGBA, nGL;
            GenerateBumpHeightAndNormals(kTex, kTex, false, hRGBA, nGL);
            std::vector<uint8_t> albRGBA(kTex * kTex * 4u, 255u);
            std::vector<uint8_t> ormRGBA(kTex * kTex * 4u, 255u);
            for (size_t i = 0u; i < kTex * kTex; ++i) {
                albRGBA[i * 4u + 0u] = 70u;
                albRGBA[i * 4u + 1u] = 180u;
                albRGBA[i * 4u + 2u] = 220u;
                ormRGBA[i * 4u + 0u] = 230u;
                ormRGBA[i * 4u + 1u] = 128u;
                ormRGBA[i * 4u + 2u] = 0u;
            }
            const std::filesystem::path packDir = tmp.Root / "TexPack";
            std::string err;
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Mat_B.png", kTex, kTex, albRGBA, err), "GPU Write B");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Mat_N.png", kTex, kTex, nGL, err), "GPU Write N");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Mat_ORM.png", kTex, kTex, ormRGBA, err), "GPU Write ORM");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Mat_H.png", kTex, kTex, hRGBA, err), "GPU Write H");

            MaterialImportRequest instReq{};
            instReq.ProjectPath = projPath;
            instReq.SourcePath = packDir;
            instReq.AssetName = "Parity_Inst";
            instReq.ParentMaterialPath = "builtin://materials/M_StandardPBR";
            instReq.ReliefModeOverride = "ParallaxOcclusion";
            instReq.HeightScaleOverride = 0.03f;
            instReq.RunLint = false;
            const MaterialImportResult instRes = MaterialImporter::Import(instReq);
            ok &= Check(instRes.Success, std::string(tag) + ": M_StandardPBR instance import failed: " + instRes.ErrorMessage);

            MaterialImportRequest flatReq = instReq;
            flatReq.AssetName = "Parity_Flat";
            flatReq.ParentMaterialPath.clear();
            const MaterialImportResult flatRes = MaterialImporter::Import(flatReq);
            ok &= Check(flatRes.Success, std::string(tag) + ": Flat material import failed: " + flatRes.ErrorMessage);

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");

            RHISceneRenderer renderer;
            ok &= Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed");
            struct RendererGuard {
                RHIDevice* D = nullptr; RHISceneRenderer* R = nullptr;
                ~RendererGuard() { if (D) D->WaitIdle(); if (R) R->Shutdown(); }
            } renGuard{ &device, &renderer };
            renderer.SetAsyncMaterialGraphCompilation(false);

            ok &= Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init failed");
            auto cubeMesh = RHIMeshRegistry::Get().GetCube();
            ok &= Check(cubeMesh != nullptr, std::string(tag) + ": GetCube failed");

            constexpr uint32_t kW = 128u, kH = 128u;
            RHITexture colorTex, depthTex;
            auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "FabGPUColor");
            colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            ok &= Check(colorTex.Init(colDesc) &&
                        depthTex.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "FabGPUDepth")),
                        std::string(tag) + ": RT init failed");

            PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 100.0f);
            const glm::vec3 eye{ 0.0f, 0.0f, 3.0f };
            cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

            SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            settings.EnableBindlessMaterials = true;
            settings.EnableClusteredLighting = true;
            settings.EnableShadows = false;
            settings.EnableSkybox = false;

            auto renderSceneAsset = [&](const std::string& assetVfs, bool useGraph, std::vector<uint32_t>& outPx,
                                        float specular = -1.0f) -> bool {
                Scene scene;
                Entity sunEnt = scene.CreateEntity("Sun");
                auto& dl = sunEnt.AddComponent<DirectionalLightComponent>();
                dl.DirectionMode = SunDirectionMode::AzimuthElevation;
                dl.Azimuth = 20.0f;
                dl.Elevation = 25.0f;
                dl.Color = glm::vec3(1.0f);
                dl.Intensity = 1.4f;
                dl.AmbientIntensity = 0.25f;
                dl.CastShadows = false;
                dl.AtmosphereSunLight = false;

                Entity cubeEnt = scene.CreateEntity("Cube");
                auto& meshInst = cubeEnt.AddComponent<MeshInstance3D>();
                meshInst.AssetPath = "builtin://cube";
                meshInst.RHIMeshAsset = cubeMesh;
                auto& matComp = cubeEnt.AddComponent<MaterialComponent>();
                matComp.AssetPath = assetVfs;
                matComp.UseMaterialGraph = useGraph;
                if (useGraph && specular >= 0)
                    matComp.GraphInstance.Overrides["Specular"] = MaterialValue{MaterialValueType::Float, {specular}};
                if (!useGraph) {
                    auto loadedMat = std::make_shared<Material>();
                    if (!loadedMat->Load(assetVfs, true)) return false;
                    if (specular >= 0) loadedMat->SetSpecular(specular);
                    matComp.MaterialHandle = loadedMat->GetHandle();
                    matComp.MaterialAsset = loadedMat;
                    matComp.SyncFromAsset();
                }

                SceneExtractionOptions exOpts{};
                exOpts.CameraOverride = &cam;
                exOpts.CameraRelativeMode = CameraRelativeOriginMode::Disabled;
                exOpts.ResolveResources = true;

                for (int f = 0; f < 2; ++f) {
                    RenderWorld w{};
                    ExtractRenderWorldInto(scene, w, exOpts);
                    if (!ResolveRenderWorldResources(w)) return false;
                    renderer.RenderWorldView(w, cam, &colorTex, &depthTex, settings, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                return ReadbackRGBA8(device, colorTex, outPx);
            };

            // 1. Render MaterialAttributes layered graph
            {
                const MaterialGraphDocument layeredDoc = BuildLayeredAttributesDoc(false, 0.5f);
                const std::string layeredVfs = "materials/M_AttrLayeredTest.kiteasset";
                MaterialGraphDiagnostic saveDiag{};
                ok &= Check(MaterialGraph::Save(tmp.Root / "assets" / layeredVfs, layeredDoc, &saveDiag),
                            std::string(tag) + ": Save layered MaterialAttributes graph failed: " + saveDiag.Message);
                ok &= Check(renderSceneAsset(layeredVfs, true, outLayeredPx), std::string(tag) + ": Layered render failed");
                const auto c = SampleCenter(outLayeredPx, kW, kH);
                std::cout << "[INFO] " << tag << " MaterialAttributes blended center=("
                          << int(c[0]) << "," << int(c[1]) << "," << int(c[2]) << ")\n";
                ok &= Check(c[0] > 40u && c[1] > 40u && c[2] < c[0],
                            std::string(tag) + ": MaterialAttributes red+green blend must yield warm yellow center");
            }

            // 2. Render M_StandardPBR MaterialInstance vs Flat Material parity
            std::vector<uint32_t> flatPx;
            {
                ok &= Check(renderSceneAsset(instRes.MaterialVfsReference, true, outInstPx),
                            std::string(tag) + ": Inst render failed");
                ok &= Check(renderSceneAsset(flatRes.MaterialVfsReference, false, flatPx),
                            std::string(tag) + ": Flat render failed");

                const double psnrInstVsFlat = ComputePSNR(outInstPx, flatPx);
                const auto ic = SampleCenter(outInstPx, kW, kH);
                const auto fc = SampleCenter(flatPx, kW, kH);
                std::cout << "[INFO] " << tag << " M_StandardPBR Inst=(" << int(ic[0]) << "," << int(ic[1]) << "," << int(ic[2])
                          << ") vs Flat=(" << int(fc[0]) << "," << int(fc[1]) << "," << int(fc[2])
                          << ") PSNR=" << psnrInstVsFlat << " dB\n";
                ok &= Check(psnrInstVsFlat >= 32.0,
                            std::string(tag) + ": M_StandardPBR instance vs flat parity PSNR too low: " + std::to_string(psnrInstVsFlat));
            }

            // Compare endpoints at identical camera poses, independently of backend parity.
            for (float angle : {0.0f, 55.0f, 78.0f}) {
                const float a = glm::radians(angle);
                const glm::vec3 position{3.0f * std::sin(a), 0.0f, 3.0f * std::cos(a)};
                cam.SetViewMatrix(glm::lookAt(position, glm::vec3(0), glm::vec3(0,1,0)), position);
                for (bool graph : {false, true}) {
                    const auto& path = graph ? instRes.MaterialVfsReference : flatRes.MaterialVfsReference;
                    std::vector<uint32_t> low, high;
                    const bool rendered = renderSceneAsset(path, graph, low, 0) && renderSceneAsset(path, graph, high, 1);
                    ok &= Check(rendered && !low.empty(), "Specular sweep render failed");
                    if (rendered) {
                        std::cout << "[sweep] " << tag << " graph=" << graph << " angle=" << angle
                                  << " endpointPSNR=" << ComputePSNR(low, high) << "\n";
                        ok &= Check(low != high, "Specular endpoints produced identical images");
                    }
                }
            }
            FileSystem::SetAssetDirectory(prevDir);
        }

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": Expected 0 [NRI Error], got " + std::to_string(valEnd - valStart));
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") runGpu = false;
        if (std::string_view(argv[i]) == "--gpu") runCpu = false;
    }

    bool ok = true;
    if (runCpu) {
        ok &= TestCPUChecks();
        if (ok) std::cout << "[PASS] Test_MasterMaterialsAndFabImport CPU checks passed.\n";
    }
    if (runGpu) {
        std::vector<uint32_t> d3dLay, d3dInst, vkLay, vkInst;
        ok &= RunBackendGPU(RHIType::Direct3D12, d3dLay, d3dInst);
        ok &= RunBackendGPU(RHIType::Vulkan, vkLay, vkInst);
        const double psnrLay = ComputePSNR(d3dLay, vkLay);
        const double psnrInst = ComputePSNR(d3dInst, vkInst);
        std::cout << "[PARITY] D3D12 <-> Vulkan MasterMaterials & Attributes PSNR: Layered=" << psnrLay
                  << " dB, M_StandardPBR_Inst=" << psnrInst << " dB\n";
        ok &= Check(psnrLay >= 45.0 && psnrInst >= 45.0, "D3D12 <-> Vulkan parity must be >= 45 dB");
        if (ok) std::cout << "[PASS] Test_MasterMaterialsAndFabImport GPU checks passed.\n";
    }
    return ok ? 0 : 1;
}
