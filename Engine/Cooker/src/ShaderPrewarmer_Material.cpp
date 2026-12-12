#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <array>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace Kite {
namespace {

struct M51AuditStage {
    const char* EntryPoint = nullptr;
    RHI::RHIShaderStage Stage = RHI::RHIShaderStage::Compute;
    const char* ShaderModel = "6_0";
    std::vector<RHI::RHIShaderMacro> Macros{};
};

struct M51AuditGroup {
    const char* Filename = nullptr;
    std::vector<M51AuditStage> Stages{};
};

struct ScopedM51AuditCompiler {
    bool DidInit = false;
    std::filesystem::path PreviousRoot;
    std::string PreviousPrewarmDir;
    bool PreviousAllowDXC = true;
    bool PreviousWritePrewarm = false;

    explicit ScopedM51AuditCompiler(const std::filesystem::path& shaderDir) {
        auto& library = RHI::RHIShaderLibrary::Get();
        PreviousRoot = library.GetShaderRootDirectory();
        library.SetShaderRootDirectory(shaderDir);

        auto& compiler = RHI::RHIShaderCompiler::Get();
        PreviousAllowDXC = compiler.IsDXCFallbackAllowed();
        PreviousWritePrewarm = compiler.IsWritePrewarmOnCompile();
        PreviousPrewarmDir = compiler.GetPrewarmDirectory();

        compiler.SetAllowDXCFallback(true);
        compiler.SetWritePrewarmOnCompile(false);
        compiler.SetPrewarmDirectory("");
        if (!compiler.IsInitialized()) {
            DidInit = compiler.Init();
        }
    }

    ~ScopedM51AuditCompiler() {
        auto& compiler = RHI::RHIShaderCompiler::Get();
        compiler.SetAllowDXCFallback(PreviousAllowDXC);
        compiler.SetWritePrewarmOnCompile(PreviousWritePrewarm);
        compiler.SetPrewarmDirectory(PreviousPrewarmDir);
        if (DidInit && compiler.IsInitialized()) {
            compiler.Shutdown();
        }
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(PreviousRoot);
    }
};

std::string InjectGraphIntoVisEvalTemplate(std::string templateSrc,
                                           const std::string& declarations,
                                           const std::string& surfaceFunction) {
    auto replaceMarker = [&](std::string& dst, std::string_view marker, const std::string& replacement) {
        const size_t pos = dst.find(marker);
        if (pos != std::string::npos) {
            dst.replace(pos, marker.size(), replacement);
        }
    };
    replaceMarker(templateSrc, "// @KITE_GRAPH_DECLARATIONS@", declarations);
    replaceMarker(templateSrc, "// @KITE_GRAPH_FUNCTION@", surfaceFunction);
    return templateSrc;
}

MaterialGraphDocument BuildCanonicalM51ReliefGraph() {
    using T = MaterialValueType;
    MaterialGraphDocument doc{};
    doc.Identity = 510001ull;
    doc.SchemaVersion = 1u;
    doc.Name = "M51_AuditReliefAndDisplacement";
    doc.ShadingModel = "DefaultLit";
    doc.SurfaceType = "Opaque";
    doc.CullMode = "Back";
    doc.DepthWrite = true;

    const auto makeVal = [](T type, std::vector<float> vals) {
        MaterialValue v{};
        v.Type = type;
        v.Components = std::move(vals);
        return v;
    };

    const auto makeBuiltin = [](uint64_t id, const std::string& type, size_t sigIdx = 0u) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = type;
        if (const auto* def = MaterialNodeRegistry::Builtins().Find(type);
            def && sigIdx < def->Signatures.size()) {
            const auto& sig = def->Signatures[sigIdx];
            for (const auto& pin : sig.Inputs) {
                n.Inputs.push_back({ pin.Name, pin.Type.value_or(T::Float), pin.Default, {} });
            }
            for (const auto& pin : sig.Outputs) {
                n.Outputs.push_back({ pin.Name, pin.Type.value_or(T::Float), pin.Default, {} });
            }
        }
        return n;
    };

    size_t pbrDispSigIdx = 0u;
    if (const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput")) {
        for (size_t i = 0; i < masterDef->Signatures.size(); ++i) {
            bool hasDisp = false, hasWpo = false, hasCutout = false, hasCoat = false;
            for (const auto& p : masterDef->Signatures[i].Inputs) {
                if (p.Name == "Displacement") hasDisp = true;
                else if (p.Name == "WorldPositionOffset") hasWpo = true;
                else if (p.Name == "Opacity") hasCutout = true;
                else if (p.Name == "Clearcoat") hasCoat = true;
            }
            if (hasDisp && !hasWpo && !hasCutout && !hasCoat) {
                pbrDispSigIdx = i;
                break;
            }
        }
    }

    doc.Parameters.push_back({ "HeightScale", makeVal(T::Float, { 0.04f }) });
    doc.Parameters.push_back({ "ParallaxMinSteps", makeVal(T::Float, { 8.0f }) });
    doc.Parameters.push_back({ "ParallaxMaxSteps", makeVal(T::Float, { 32.0f }) });
    doc.Parameters.push_back({ "ParallaxReferencePlane", makeVal(T::Float, { 0.5f }) });
    doc.Parameters.push_back({ "DisplacementMagnitude", makeVal(T::Float, { 0.12f }) });

    doc.Nodes.push_back(makeBuiltin(1u, "PBRMasterOutput", pbrDispSigIdx));
    doc.Nodes.push_back(makeBuiltin(2u, "InputUV", 0u));

    auto makeParamRef = [&](uint64_t id, const char* name) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "ParameterRef";
        n.Attributes.push_back({ "parameter", std::string(name), {} });
        n.Outputs.push_back({ "value", T::Float, {}, {} });
        return n;
    };
    doc.Nodes.push_back(makeParamRef(3u, "HeightScale"));
    doc.Nodes.push_back(makeParamRef(4u, "ParallaxMinSteps"));
    doc.Nodes.push_back(makeParamRef(5u, "ParallaxMaxSteps"));
    doc.Nodes.push_back(makeParamRef(6u, "ParallaxReferencePlane"));
    doc.Nodes.push_back(makeParamRef(7u, "DisplacementMagnitude"));

    MaterialGraphNode pomNode = makeBuiltin(8u, "ParallaxOcclusionMapping", 0u);
    pomNode.Properties = {
        { "parameterName", std::string("HeightMap") },
        { "texturePath", std::string("textures/default_height.png") },
        { "colorSpace", std::string("Linear") },
        { "sampler", std::string("LinearRepeat") },
        { "fallback", std::string("White") }
    };
    doc.Nodes.push_back(std::move(pomNode));

    MaterialGraphNode heightSampleNode = makeBuiltin(10u, "SampleTexture2DLOD", 0u);
    heightSampleNode.Properties = {
        { "texturePath", std::string("textures/default_height.png") },
        { "colorSpace", std::string("Linear") },
        { "sampler", std::string("LinearRepeat") },
        { "fallback", std::string("White") }
    };
    doc.Nodes.push_back(std::move(heightSampleNode));
    doc.Nodes.push_back(makeBuiltin(11u, "Split", 2u)); // Float4 -> r,g,b,a
    doc.Nodes.push_back(makeBuiltin(9u, "Multiply", 0u));

    doc.Connections.push_back({ { 2u, "uv" }, { 8u, "uv" } });
    doc.Connections.push_back({ { 3u, "value" }, { 8u, "heightScale" } });
    doc.Connections.push_back({ { 4u, "value" }, { 8u, "minSteps" } });
    doc.Connections.push_back({ { 5u, "value" }, { 8u, "maxSteps" } });
    doc.Connections.push_back({ { 6u, "value" }, { 8u, "referencePlane" } });
    doc.Connections.push_back({ { 2u, "uv" }, { 10u, "uv" } });
    doc.Connections.push_back({ { 10u, "rgba" }, { 11u, "in" } });
    doc.Connections.push_back({ { 11u, "r" }, { 9u, "a" } });
    doc.Connections.push_back({ { 7u, "value" }, { 9u, "b" } });
    doc.Connections.push_back({ { 9u, "result" }, { 1u, "Displacement" } });
    doc.Connections.push_back({ { 7u, "value" }, { 1u, "DisplacementMagnitude" } });
    doc.Connections.push_back({ { 8u, "shadowFactor" }, { 1u, "AO" } });
    return doc;
}

MaterialGraphDocument BuildCanonicalPartIIMaterialGraph() {
    using T = MaterialValueType;
    MaterialGraphDocument doc = MaterialGraph::Create("M51_PartII_AttributesAndMPC");
    doc.Identity = 510002ull;
    doc.Nodes.clear();

    auto makeVal = [](T type, std::vector<float> comps) {
        MaterialValue v{};
        v.Type = type;
        v.Components = std::move(comps);
        return v;
    };
    auto makePin = [&](std::string name, T type, std::vector<float> def = {}) {
        MaterialGraphPin p{};
        p.Name = std::move(name);
        p.Type = type;
        if (!def.empty()) p.Default = makeVal(type, std::move(def));
        return p;
    };

    MaterialGraphNode master{};
    master.ID = 1u;
    master.Type = "PBRMasterOutput";
    master.Inputs = { makePin("MaterialAttributes", T::MaterialAttributes) };
    doc.Nodes.push_back(std::move(master));

    MaterialGraphNode makeAttr{};
    makeAttr.ID = 2u;
    makeAttr.Type = "MakeMaterialAttributes";
    makeAttr.Inputs = {
        makePin("BaseColor", T::Float3, { 0.45f, 0.55f, 0.35f }),
        makePin("Metallic", T::Float, { 0.0f }),
        makePin("Roughness", T::Float, { 0.5f }),
        makePin("Normal", T::Float3, { 0.0f, 0.0f, 1.0f }),
        makePin("Emission", T::Float3, { 0.0f, 0.0f, 0.0f }),
        makePin("AO", T::Float, { 1.0f }),
        makePin("Opacity", T::Float, { 1.0f }),
        makePin("WorldPositionOffset", T::Float3, { 0.0f, 0.0f, 0.0f }),
        makePin("Displacement", T::Float, { 0.0f }),
        makePin("PixelDepthOffset", T::Float, { 0.0f })
    };
    makeAttr.Outputs = { makePin("attributes", T::MaterialAttributes) };
    doc.Nodes.push_back(std::move(makeAttr));

    MaterialGraphNode mpcNode{};
    mpcNode.ID = 3u;
    mpcNode.Type = "CollectionParameter";
    mpcNode.Properties = {
        { "collectionPath", std::string("virtual://M51Audit_MPC.kiteasset") },
        { "parameterName", std::string("GlobalWetness") },
        { "parameterKind", std::string("Scalar") },
        { "slotIndex", MaterialValue{ T::Float, { 0.0f } } },
        { "parameterIndex", MaterialValue{ T::Float, { 0.0f } } }
    };
    mpcNode.Outputs = {
        makePin("value", T::Float),
        makePin("rgb", T::Float3),
        makePin("rgba", T::Float4)
    };
    doc.Nodes.push_back(std::move(mpcNode));

    MaterialGraphNode setAttr{};
    setAttr.ID = 4u;
    setAttr.Type = "SetMaterialAttributes";
    setAttr.Properties = { { "attribute", std::string("Roughness") } };
    setAttr.Inputs = {
        makePin("attributes", T::MaterialAttributes),
        makePin("value", T::Float, { 0.25f })
    };
    setAttr.Outputs = { makePin("attributes", T::MaterialAttributes) };
    doc.Nodes.push_back(std::move(setAttr));

    doc.Connections = {
        { { 2u, "attributes" }, { 4u, "attributes" } },
        { { 3u, "value" }, { 4u, "value" } },
        { { 4u, "attributes" }, { 1u, "MaterialAttributes" } }
    };
    return doc;
}

} // namespace

bool ShaderPrewarmer::AuditM51MaterialShaders(const std::filesystem::path& shaderDirectory,
                                              std::vector<M37ShaderAuditIssue>& outIssues,
                                              const std::unordered_set<std::string>* prewarmedVirtualPaths) {
    outIssues.clear();
    if (shaderDirectory.empty() || !std::filesystem::is_directory(shaderDirectory)) {
        outIssues.push_back(M37ShaderAuditIssue{
            "Engine/Resources/Shaders",
            "",
            "missing_shader",
            "Shader directory for M51 Material 3.0 audit is missing: " + PathToUtf8(shaderDirectory),
            0u
        });
        return false;
    }

    const std::vector<RHI::RHIShaderMacro> bindless64{ { "KITE_BINDLESS_CUBE_CAPACITY", "64" } };
    const std::vector<RHI::RHIShaderMacro> visWave64{
        { "KITE_BINDLESS_CUBE_CAPACITY", "64" },
        { "KITE_VIS_WAVE_FAST_PATH", "1" }
    };
    auto visDeferredSimple = visWave64;
    visDeferredSimple.push_back({ "KITE_VIS_SIMPLE_PBR_FAST_PATH", "1" });
    auto visDeferredExtended = visWave64;
    visDeferredExtended.push_back({ "KITE_VIS_SIMPLE_PBR_FAST_PATH", "0" });

    const std::vector<M51AuditGroup> auditGroups = {
        {
            "ForwardPBR.hlsl",
            {
                { "VSMain", RHI::RHIShaderStage::Vertex, "6_0", bindless64 },
                { "PSMain", RHI::RHIShaderStage::Fragment, "6_0", bindless64 },
                { "PSMain", RHI::RHIShaderStage::Fragment, "6_0", {
                    { "KITE_ENABLE_POM_PDO", "1" },
                    { "KITE_BINDLESS_CUBE_CAPACITY", "64" }
                } },
                { "PSReflectionMain", RHI::RHIShaderStage::Fragment, "6_0", {
                    { "KITE_ENABLE_POM_PDO", "1" },
                    { "KITE_BINDLESS_CUBE_CAPACITY", "64" }
                } },
                { "PSSSSMain", RHI::RHIShaderStage::Fragment, "6_0", {
                    { "KITE_ENABLE_POM_PDO", "1" },
                    { "KITE_BINDLESS_CUBE_CAPACITY", "64" }
                } },
                { "PSReflectionSSSMain", RHI::RHIShaderStage::Fragment, "6_0", {
                    { "KITE_ENABLE_POM_PDO", "1" },
                    { "KITE_BINDLESS_CUBE_CAPACITY", "64" }
                } }
            }
        },
        {
            "VSMClusterRasterSW.hlsl",
            {
                { "CSRasterSW", RHI::RHIShaderStage::Compute, "6_0", {} }
            }
        },
        {
            "VisMaterialEvaluate.hlsl",
            {
                { "CSMain", RHI::RHIShaderStage::Compute, "6_0", visWave64 }
            }
        },
        {
            "VisDeferredLighting.hlsl",
            {
                { "CSMain", RHI::RHIShaderStage::Compute, "6_0", visWave64 },
                { "CSMainSimplePBR", RHI::RHIShaderStage::Compute, "6_0", visDeferredSimple },
                { "CSMainFullExtended", RHI::RHIShaderStage::Compute, "6_0", visDeferredExtended }
            }
        },
        {
            "VisBufferTessellateDice.hlsl",
            {
                { "CSClearTessStats", RHI::RHIShaderStage::Compute, "6_6", bindless64 },
                { "CSVisBufferTessellateDice", RHI::RHIShaderStage::Compute, "6_6", bindless64 }
            }
        },
        {
            "TerrainHeightfieldVis.hlsl",
            {
                { "VSMain", RHI::RHIShaderStage::Vertex, "6_0", {} },
                { "PSMainVis", RHI::RHIShaderStage::Fragment, "6_0", {} },
                { "PSMainForward", RHI::RHIShaderStage::Fragment, "6_0", {} },
                { "CSTerrainMaterialEval", RHI::RHIShaderStage::Compute, "6_0", {} }
            }
        },
        {
            "RayTracedShadows.hlsl",
            {
                { "CSMain", RHI::RHIShaderStage::Compute, "6_6", bindless64 }
            }
        }
    };

    static std::mutex s_M51AuditMutex;
    std::lock_guard<std::mutex> lock(s_M51AuditMutex);
    ScopedM51AuditCompiler scope(shaderDirectory);

    auto& compiler = RHI::RHIShaderCompiler::Get();
    if (!compiler.IsInitialized()) {
        outIssues.push_back(M37ShaderAuditIssue{
            "RHIShaderCompiler",
            "",
            "prewarm_compile_failed",
            "Failed to initialize DXC RHIShaderCompiler for M51 Material 3.0 audit",
            0u
        });
        return false;
    }

    auto& library = RHI::RHIShaderLibrary::Get();
    constexpr std::array<RHI::RHIShaderFormat, 2> kFormats = {
        RHI::RHIShaderFormat::DXIL,
        RHI::RHIShaderFormat::SPIRV
    };

    auto auditShaderDesc = [&](const char* filename,
                               const char* entryPoint,
                               const std::string& source,
                               const std::vector<std::string>& includeDirs,
                               RHI::RHIShaderStage stage,
                               const char* shaderModel,
                               const std::vector<RHI::RHIShaderMacro>& macros,
                               bool checkPrewarm) {
        for (const RHI::RHIShaderFormat fmt : kFormats) {
            RHI::RHIShaderCompileDesc desc;
            desc.Source = source;
            desc.SourcePath = filename;
            desc.EntryPoint = entryPoint;
            desc.Stage = stage;
            desc.Format = fmt;
            desc.ShaderModel = shaderModel;
            desc.HLSLVersion = "2021";
            desc.Optimization = true;
            desc.EnableVulkanDXLayout = true;
            desc.Macros = macros;
            desc.IncludeDirs = includeDirs;

            const char* backendTag = (fmt == RHI::RHIShaderFormat::SPIRV) ? "vulkan" : "dx12";
            const RHI::RHIShaderCompileResult compRes = compiler.Compile(desc);
            if (!compRes.Success || !compRes.Bytecode.IsValid()) {
                outIssues.push_back(M37ShaderAuditIssue{
                    filename,
                    entryPoint,
                    "prewarm_compile_failed",
                    "Failed to compile M51 Material 3.0 shader " + std::string(filename) + ":" +
                        entryPoint + " (" + backendTag + " SM " + shaderModel + "): " + compRes.ErrorMessage,
                    0u
                });
                continue;
            }

            if (fmt == RHI::RHIShaderFormat::DXIL) {
                const uint32_t dwords = EstimateD3D12RootSignatureDwords(compRes.Reflection);
                if (dwords > 64u) {
                    outIssues.push_back(M37ShaderAuditIssue{
                        filename,
                        entryPoint,
                        "root_signature_overflow",
                        "M51 Material 3.0 shader " + std::string(filename) + ":" + entryPoint +
                            " exceeds 64-DWORD D3D12 root signature ceiling (" +
                            std::to_string(dwords) + " DWORDs)",
                        dwords
                    });
                }
            }

            if (checkPrewarm && prewarmedVirtualPaths != nullptr) {
                const SHA256Digest contentKey = compiler.ComputeContentKey(desc);
                const std::string virtPath = "shaders/compiled/" + contentKey.ToHex() + ".kiteshader";
                if (prewarmedVirtualPaths->find(virtPath) == prewarmedVirtualPaths->end()) {
                    outIssues.push_back(M37ShaderAuditIssue{
                        filename,
                        entryPoint,
                        "prewarm_artifact_missing",
                        "M51 Material 3.0 shader " + std::string(filename) + ":" + entryPoint +
                            " (" + backendTag + ") missing prewarm artifact '" + virtPath + "'",
                        0u
                    });
                }
            }
        }
    };

    for (const auto& group : auditGroups) {
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!library.LoadShader(group.Filename, loaded, &loadErr)) {
            outIssues.push_back(M37ShaderAuditIssue{
                group.Filename,
                "",
                "missing_shader",
                "Missing M51 Material 3.0 shader '" + std::string(group.Filename) + "'" +
                    (loadErr.empty() ? std::string{} : (": " + loadErr)),
                0u
            });
            continue;
        }
        for (const auto& stage : group.Stages) {
            auditShaderDesc(group.Filename, stage.EntryPoint, loaded.Source, loaded.IncludeDirs,
                            stage.Stage, stage.ShaderModel, stage.Macros, true);
        }
    }

    // Also audit lowered M51 ParallaxOcclusionMapping + Displacement MaterialGraph inside VisMaterialGraphEvaluate.hlsl
    RHI::LoadedShaderSource visGraphTmpl;
    std::string visGraphErr;
    if (!library.LoadShader("VisMaterialGraphEvaluate.hlsl", visGraphTmpl, &visGraphErr)) {
        outIssues.push_back(M37ShaderAuditIssue{
            "VisMaterialGraphEvaluate.hlsl",
            "CSMain",
            "missing_shader",
            "Missing M51 shader 'VisMaterialGraphEvaluate.hlsl': " + visGraphErr,
            0u
        });
    } else {
        const MaterialGraphDocument m51Graph = BuildCanonicalM51ReliefGraph();
        MaterialHLSLSource lowered{};
        MaterialGraphDiagnostic diag{};
        if (!MaterialGraphHLSL::LowerBindlessCompute(m51Graph, lowered, nullptr, &diag)) {
            outIssues.push_back(M37ShaderAuditIssue{
                "VisMaterialGraphEvaluate.hlsl",
                "CSMain",
                "graph_lower_failed",
                "Failed lowering canonical M51 Relief+Displacement graph: " + diag.Message,
                0u
            });
        } else {
            const std::string assembled = InjectGraphIntoVisEvalTemplate(
                visGraphTmpl.Source, lowered.Declarations, lowered.SurfaceFunction);
            auditShaderDesc("VisMaterialGraphEvaluate.hlsl", "CSMain", assembled, visGraphTmpl.IncludeDirs,
                            RHI::RHIShaderStage::Compute, "6_0", bindless64, false);
        }
    }

    // Also audit Part II built-in master graphs (M_StandardPBR, M_Foliage, M_Decal) + MaterialAttributes & CollectionParameter (DXIL+SPIR-V <= 64 DWORDs)
    {
        auto auditGraphProgram = [&](const char* graphLabel, const MaterialGraphDocument& graphDoc) {
            for (const RHI::RHIShaderFormat fmt : kFormats) {
                std::vector<RHI::RHIShaderCompileDesc> descs;
                MaterialGraphDiagnostic diag{};
                const char* backendTag = (fmt == RHI::RHIShaderFormat::SPIRV) ? "vulkan" : "dx12";
                if (!MaterialGraphProgram::EnumerateCompileDescs(graphDoc, fmt, descs, &diag)) {
                    outIssues.push_back(M37ShaderAuditIssue{
                        graphLabel,
                        "MaterialGraphProgram::EnumerateCompileDescs",
                        "graph_lower_failed",
                        "Failed enumerating M51 Part II graph '" + std::string(graphLabel) + "' (" + backendTag + "): " + diag.Message,
                        0u
                    });
                    continue;
                }
                bool auditedPS = false;
                bool auditedCS = false;
                for (RHI::RHIShaderCompileDesc d : descs) {
                    const bool wantPS = (!auditedPS && d.Stage == RHI::RHIShaderStage::Fragment && d.EntryPoint == "PSMain");
                    const bool wantCS = (!auditedCS && d.Stage == RHI::RHIShaderStage::Compute && d.EntryPoint == "CSMain");
                    if (!wantPS && !wantCS) continue;
                    if (wantPS) auditedPS = true;
                    if (wantCS) auditedCS = true;

                    const RHI::RHIShaderCompileResult compRes = compiler.Compile(d);
                    if (!compRes.Success || !compRes.Bytecode.IsValid()) {
                        outIssues.push_back(M37ShaderAuditIssue{
                            graphLabel,
                            d.EntryPoint.empty() ? "MaterialGraph" : d.EntryPoint,
                            "prewarm_compile_failed",
                            "Failed compiling M51 Part II graph '" + std::string(graphLabel) + ":" + d.EntryPoint +
                                "' (" + backendTag + "): " + compRes.ErrorMessage,
                            0u
                        });
                        continue;
                    }
                    if (fmt == RHI::RHIShaderFormat::DXIL) {
                        const uint32_t dwords = EstimateD3D12RootSignatureDwords(compRes.Reflection);
                        if (dwords > 64u) {
                            outIssues.push_back(M37ShaderAuditIssue{
                                graphLabel,
                                d.EntryPoint.empty() ? "MaterialGraph" : d.EntryPoint,
                                "root_signature_overflow",
                                "M51 Part II graph '" + std::string(graphLabel) + ":" + d.EntryPoint +
                                    "' exceeds 64-DWORD root signature ceiling (" + std::to_string(dwords) + " DWORDs)",
                                dwords
                            });
                        }
                    }
                }
            }
        };

        for (const char* builtinPath : {
                BuiltinMasterMaterials::kStandardPBR,
                BuiltinMasterMaterials::kFoliage,
                BuiltinMasterMaterials::kDecal }) {
            if (const MaterialGraphDocument* doc = BuiltinMasterMaterials::FindBuiltin(builtinPath)) {
                auditGraphProgram(builtinPath, *doc);
            } else {
                outIssues.push_back(M37ShaderAuditIssue{
                    builtinPath,
                    "",
                    "missing_shader",
                    "Missing built-in M51 master material: " + std::string(builtinPath),
                    0u
                });
            }
        }

        auditGraphProgram("Canonical_MaterialAttributes_MPC", BuildCanonicalPartIIMaterialGraph());
    }

    return outIssues.empty();
}

} // namespace Kite
