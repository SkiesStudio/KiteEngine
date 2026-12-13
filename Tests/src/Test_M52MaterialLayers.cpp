#include <Kite/MaterialLayer.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace Kite;

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    MaterialValue MakeVal(MaterialValueType type, std::initializer_list<float> comps) {
        MaterialValue v{};
        v.Type = type;
        v.Components.assign(comps.begin(), comps.end());
        return v;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52Layers_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool TestCodecsAndAssetFormats() {
        bool ok = true;
        ScopedTempDir tmp("codec");

        MaterialLayerDocument layer = MaterialLayerCodec::Create("CustomMoss", "Nature");
        layer.Version = 3u;
        const auto layerPath = tmp.Root / "ML_CustomMoss.kiteasset";
        std::string ioErr;
        ok &= Check(MaterialLayerCodec::Save(layerPath, layer, &ioErr), "Save MaterialLayer: " + ioErr);

        MaterialLayerDocument loadedLayer{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialLayerCodec::Load(layerPath, loadedLayer, &diag), "Load MaterialLayer: " + diag.Message);
        ok &= Check(MaterialLayerCodec::Serialize(loadedLayer) == MaterialLayerCodec::Serialize(layer),
                    "MaterialLayer roundtrip preserves identity, version, params, nodes, connections");
        ok &= Check(MaterialGraphSession::InspectMaterialAssetFile(layerPath) == MaterialAssetFormat::Layer,
                    "InspectMaterialAssetFile recognizes MaterialLayer");

        MaterialLayerBlendDocument blend = MaterialLayerBlendCodec::Create("CustomHeightBlend", "HeightLerp", true);
        blend.Version = 2u;
        const auto blendPath = tmp.Root / "MLB_CustomHeight.kiteasset";
        ok &= Check(MaterialLayerBlendCodec::Save(blendPath, blend, &ioErr), "Save MaterialLayerBlend: " + ioErr);

        MaterialLayerBlendDocument loadedBlend{};
        ok &= Check(MaterialLayerBlendCodec::Load(blendPath, loadedBlend, &diag), "Load MaterialLayerBlend: " + diag.Message);
        ok &= Check(MaterialLayerBlendCodec::Serialize(loadedBlend) == MaterialLayerBlendCodec::Serialize(blend),
                    "MaterialLayerBlend roundtrip preserves identity, version, mode, RNM, graph");
        ok &= Check(MaterialGraphSession::InspectMaterialAssetFile(blendPath) == MaterialAssetFormat::LayerBlend,
                    "InspectMaterialAssetFile recognizes MaterialLayerBlend");
        return ok;
    }

    bool TestRejectionGuards() {
        bool ok = true;
        MaterialLayerCompileOptions opts{};
        MaterialLayerLowerResult result{};
        MaterialGraphDiagnostic diag{};

        // 1. Empty stack
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({}, opts, result, &diag) && diag.Code == "MG_LAYER_EMPTY",
                    "Empty layer stack rejected with MG_LAYER_EMPTY");

        // 2. Zero / Duplicate LayerID
        MaterialLayerStackEntry invalidId{};
        invalidId.LayerID = 0u;
        invalidId.LayerAssetPath = "builtin://layers/ML_Soil";
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({invalidId}, opts, result, &diag) && diag.Code == "MG_LAYER_INVALID_ID",
                    "Zero LayerID rejected with MG_LAYER_INVALID_ID");

        MaterialLayerStackEntry dupA{};
        dupA.LayerID = 7u;
        dupA.LayerAssetPath = "builtin://layers/ML_Soil";
        MaterialLayerStackEntry dupB = dupA;
        dupB.BlendAssetPath = "builtin://blends/MLB_WeightBlend";
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({dupA, dupB}, opts, result, &diag) && diag.Code == "MG_LAYER_DUPLICATE_ID",
                    "Duplicate LayerID rejected with MG_LAYER_DUPLICATE_ID");

        // 3. Missing layer and missing blend
        MaterialLayerStackEntry missingLayer{};
        missingLayer.LayerID = 1u;
        missingLayer.LayerAssetPath = "builtin://layers/ML_DoesNotExist";
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({missingLayer}, opts, result, &diag) && diag.Code == "MG_LAYER_MISSING",
                    "Missing layer asset rejected with MG_LAYER_MISSING");

        MaterialLayerStackEntry topMissingBlend{};
        topMissingBlend.LayerID = 2u;
        topMissingBlend.LayerAssetPath = "builtin://layers/ML_Grass";
        topMissingBlend.BlendAssetPath = "";
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({dupA, topMissingBlend}, opts, result, &diag) && diag.Code == "MG_LAYER_BLEND_MISSING",
                    "Missing blend asset rejected with MG_LAYER_BLEND_MISSING");

        // 4. Function cycle & layer connection cycle
        MaterialLayerDocument cyclicFuncLayer = *MaterialLayerRegistry::FindBuiltinLayer("builtin://layers/ML_Soil");
        MaterialGraphNode callNode{};
        callNode.ID = 20u;
        callNode.Type = "MaterialFunctionCall";
        callNode.Properties.push_back({ "functionPath", std::string("custom://MF_CycleA"), {} });
        callNode.Outputs.push_back({ "out", MaterialValueType::Float, {} });
        cyclicFuncLayer.Nodes.push_back(callNode);
        cyclicFuncLayer.Connections.push_back({ {20u, "out"}, {7u, "Roughness"}, {} });

        MaterialLayerLookupFn cyclicLookup = [&](std::string_view p, MaterialLayerDocument& outDoc, MaterialGraphDiagnostic*) -> bool {
            if (p == "custom://ML_CyclicFunc") { outDoc = cyclicFuncLayer; return true; }
            return false;
        };
        MaterialFunctionLookupFn funcCycleLookup = [&](std::string_view p, MaterialFunctionDocument& outDoc, MaterialGraphDiagnostic*) -> bool {
            outDoc = MaterialFunctionCodec::Create("MF_CycleA");
            MaterialGraphNode innerCall{};
            innerCall.ID = 1u;
            innerCall.Type = "MaterialFunctionCall";
            innerCall.Properties.push_back({ "functionPath", std::string(p == "custom://MF_CycleA" ? "custom://MF_CycleB" : "custom://MF_CycleA"), {} });
            outDoc.Nodes.push_back(innerCall);
            return true;
        };
        MaterialLayerStackEntry cyclicEntry{};
        cyclicEntry.LayerID = 1u;
        cyclicEntry.LayerAssetPath = "custom://ML_CyclicFunc";
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({cyclicEntry}, opts, result, &diag, cyclicLookup, {}, funcCycleLookup) &&
                        diag.Code == "MG_FUNCTION_CYCLE",
                    "Cyclic function reference in layer rejected with MG_FUNCTION_CYCLE");

        // Internal layer connection cycle
        MaterialLayerDocument selfLoopLayer = *MaterialLayerRegistry::FindBuiltinLayer("builtin://layers/ML_Soil");
        MaterialGraphNode addA{};
        addA.ID = 30u; addA.Type = "Add";
        addA.Inputs = { {"a", MaterialValueType::Float, MakeVal(MaterialValueType::Float, {1.0f}), {}},
                        {"b", MaterialValueType::Float, MakeVal(MaterialValueType::Float, {1.0f}), {}} };
        addA.Outputs = { {"result", MaterialValueType::Float, {}} };
        MaterialGraphNode addB = addA;
        addB.ID = 31u;
        selfLoopLayer.Nodes.push_back(addA);
        selfLoopLayer.Nodes.push_back(addB);
        selfLoopLayer.Connections.push_back({ {30u, "result"}, {31u, "a"}, {} });
        selfLoopLayer.Connections.push_back({ {31u, "result"}, {30u, "a"}, {} });
        MaterialLayerLookupFn selfLoopLookup = [&](std::string_view p, MaterialLayerDocument& outDoc, MaterialGraphDiagnostic*) -> bool {
            if (p == "custom://ML_SelfLoop") { outDoc = selfLoopLayer; return true; }
            return false;
        };
        MaterialLayerStackEntry selfLoopEntry{};
        selfLoopEntry.LayerID = 1u;
        selfLoopEntry.LayerAssetPath = "custom://ML_SelfLoop";
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({selfLoopEntry}, opts, result, &diag, selfLoopLookup) &&
                        diag.Code == "MG_LAYER_CYCLE",
                    "Cyclic node connection in layer rejected with MG_LAYER_CYCLE");

        // 5. Missing function dependency
        MaterialFunctionLookupFn missingFuncLookup = [&](std::string_view, MaterialFunctionDocument&, MaterialGraphDiagnostic*) -> bool {
            return false;
        };
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({cyclicEntry}, opts, result, &diag, cyclicLookup, {}, missingFuncLookup) &&
                        diag.Code == "MG_FUNCTION_MISSING",
                    "Missing function dependency rejected with MG_FUNCTION_MISSING");

        // 6. Platform budget enforcement before generating permutations
        MaterialLayerCompileOptions tightBudget = opts;
        tightBudget.Budget.MaxLayers = 2u;
        MaterialLayerStackEntry e1{1u, "Soil", true, "builtin://layers/ML_Soil", "", "", "R"};
        MaterialLayerStackEntry e2{2u, "Grass", true, "builtin://layers/ML_Grass", "builtin://blends/MLB_HeightLerpRNM", "", "R"};
        MaterialLayerStackEntry e3{3u, "Wet", true, "builtin://layers/ML_Wetness", "builtin://blends/MLB_WeightBlend", "", "R"};
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({e1, e2, e3}, tightBudget, result, &diag) &&
                        diag.Code == "MG_LAYER_BUDGET_EXCEEDED",
                    "Layer stack exceeding platform MaxLayers rejected before compilation");

        MaterialLayerCompileOptions tightTexBudget = opts;
        tightTexBudget.Budget.MaxTextureSlots = 1u;
        MaterialLayerStackEntry maskA{1u, "Soil", true, "builtin://layers/ML_Soil", "", "", "R"};
        MaterialLayerStackEntry maskB{2u, "Grass", true, "builtin://layers/ML_Grass", "builtin://blends/MLB_HeightLerpRNM", "textures/mask_a.png", "R"};
        MaterialLayerStackEntry maskC{3u, "Wet", true, "builtin://layers/ML_Wetness", "builtin://blends/MLB_WeightBlend", "textures/mask_b.png", "G"};
        ok &= Check(!MaterialLayerStackCompiler::LowerStack({maskA, maskB, maskC}, tightTexBudget, result, &diag) &&
                        diag.Code == "MG_LAYER_BUDGET_EXCEEDED",
                    "Layer stack exceeding platform MaxTextureSlots rejected");

        return ok;
    }

    bool TestSingleLayerFastPathEquivalence() {
        bool ok = true;
        MaterialLayerStackEntry single{};
        single.LayerID = 42u;
        single.Label = "OnlySoil";
        single.Enabled = true;
        single.LayerAssetPath = "builtin://layers/ML_Soil";

        MaterialLayerCompileOptions opts{};
        opts.OutputIdentity = 9901ull;
        opts.OutputName = "SingleLayerFast";
        opts.ScopeSingleLayerParameters = false;

        MaterialLayerLowerResult lowered{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialLayerStackCompiler::LowerStack({single}, opts, lowered, &diag),
                    "Single-layer lowering succeeded: " + diag.Message);
        ok &= Check(lowered.SingleLayerFastPath, "SingleLayerFastPath is true for 1 enabled layer");

        const bool hasBlendNode = std::any_of(lowered.Document.Nodes.begin(), lowered.Document.Nodes.end(), [](const MaterialGraphNode& n) {
            return n.Type == "BlendMaterialAttributes" || n.Type == "MaterialLayerBlend";
        });
        ok &= Check(!hasBlendNode, "Single-layer fast path emits zero blend nodes");

        // Build matching hand-authored MakeMaterialAttributes -> PBRMasterOutput graph
        const auto* mlSoil = MaterialLayerRegistry::FindBuiltinLayer("builtin://layers/ML_Soil");
        ok &= Check(mlSoil != nullptr, "ML_Soil builtin exists");
        if (!mlSoil) return false;

        MaterialGraphDocument hand = MaterialGraph::Create(opts.OutputName);
        hand.Identity = opts.OutputIdentity;
        hand.Parameters = mlSoil->Parameters;
        hand.Nodes.clear();
        hand.Connections.clear();

        MaterialGraphNode masterOut{};
        masterOut.ID = 1ull;
        masterOut.Type = "PBRMasterOutput";
        masterOut.Inputs.push_back({ "MaterialAttributes", MaterialValueType::MaterialAttributes, MakeVal(MaterialValueType::MaterialAttributes, {}), {} });
        hand.Nodes.push_back(masterOut);
        uint64_t nid = 2ull;
        std::unordered_map<uint64_t, uint64_t> remap;
        uint64_t outSourceNode = 0;
        std::string outSourcePin;
        for (const auto& n : mlSoil->Nodes) {
            if (n.Type == "FunctionOutput") continue;
            auto copy = n;
            copy.ID = nid++;
            remap[n.ID] = copy.ID;
            hand.Nodes.push_back(std::move(copy));
        }
        for (const auto& c : mlSoil->Connections) {
            if (c.To.NodeID == 8ull) {
                outSourceNode = remap[c.From.NodeID];
                outSourcePin = c.From.Pin;
            } else {
                hand.Connections.push_back({ {remap[c.From.NodeID], c.From.Pin}, {remap[c.To.NodeID], c.To.Pin}, {} });
            }
        }
        hand.Connections.push_back({ {outSourceNode, outSourcePin}, {1ull, "MaterialAttributes"}, {} });

        MaterialHLSLSource hlslFast{};
        MaterialHLSLSource hlslHand{};
        ok &= Check(MaterialGraphHLSL::Lower(lowered.Document, hlslFast, &diag), "Lower single-layer fast path HLSL: " + diag.Message);
        ok &= Check(MaterialGraphHLSL::Lower(hand, hlslHand, &diag), "Lower hand-authored graph HLSL: " + diag.Message);
        ok &= Check(hlslFast.SurfaceFunction == hlslHand.SurfaceFunction,
                    "Single-layer fast path SurfaceFunction HLSL matches hand-authored graph");
        ok &= Check(hlslFast.Parameters.size() == hlslHand.Parameters.size(),
                    "Single-layer fast path parameter count matches hand-authored graph");
        return ok;
    }

    bool TestMultiLayerHeightRNMAndDualBackendCompile() {
        bool ok = true;

        // Repeat ML_Soil twice (LayerID=10 base soil, LayerID=20 dark mud patch) + ML_Grass with HeightLerpRNM
        MaterialLayerStackEntry soilBase{};
        soilBase.LayerID = 10u;
        soilBase.Label = "BaseSoil";
        soilBase.LayerAssetPath = "builtin://layers/ML_Soil";
        soilBase.LayerScalarOverrides["BaseColor"] = MakeVal(MaterialValueType::Float3, { 0.30f, 0.22f, 0.14f });

        MaterialLayerStackEntry grassMid{};
        grassMid.LayerID = 15u;
        grassMid.Label = "Grass";
        grassMid.LayerAssetPath = "builtin://layers/ML_Grass";
        grassMid.BlendAssetPath = "builtin://blends/MLB_HeightLerpRNM";
        grassMid.MaskTexturePath = "textures/test_mask.png";
        grassMid.MaskChannel = "G";
        grassMid.BlendScalarOverrides["BlendAlpha"] = MakeVal(MaterialValueType::Float, { 0.75f });

        MaterialLayerStackEntry soilTop{};
        soilTop.LayerID = 20u;
        soilTop.Label = "TopMudSoil";
        soilTop.LayerAssetPath = "builtin://layers/ML_Soil";
        soilTop.BlendAssetPath = "builtin://blends/MLB_WeightBlend";
        soilTop.LayerScalarOverrides["BaseColor"] = MakeVal(MaterialValueType::Float3, { 0.08f, 0.06f, 0.05f });
        soilTop.LayerScalarOverrides["Roughness"] = MakeVal(MaterialValueType::Float, { 0.12f });

        MaterialLayerCompileOptions opts{};
        opts.OutputIdentity = 9902ull;
        opts.OutputName = "MultiLayerTerrainBlend";

        MaterialLayerLowerResult lowered{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialLayerStackCompiler::LowerStack({soilBase, grassMid, soilTop}, opts, lowered, &diag),
                    "Multi-layer stack lowering succeeded: " + diag.Message);
        ok &= Check(!lowered.SingleLayerFastPath, "Multi-layer lowering does not mark SingleLayerFastPath");
        ok &= Check(lowered.EffectiveScalarOverrides.contains("Layer_10__BaseColor") &&
                    lowered.EffectiveScalarOverrides.contains("Layer_20__BaseColor"),
                    "Repeated ML_Soil references get independent scoped parameters");
        ok &= Check(lowered.EffectiveScalarOverrides.at("Layer_10__BaseColor") !=
                    lowered.EffectiveScalarOverrides.at("Layer_20__BaseColor"),
                    "Independent overrides preserved across repeated layer references");

        MaterialHLSLSource hlsl{};
        ok &= Check(MaterialGraphHLSL::Lower(lowered.Document, hlsl, &diag), "HLSL lowering succeeded: " + diag.Message);
        ok &= Check(hlsl.SurfaceFunction.find("_nt") != std::string::npos &&
                    hlsl.SurfaceFunction.find("_nu") != std::string::npos,
                    "RNM normal blend HLSL code emitted in SurfaceFunction");
        ok &= Check(hlsl.SurfaceFunction.find("lerp(-1.0") != std::string::npos,
                    "HeightLerp blend math emitted in SurfaceFunction");

        auto& compiler = RHI::RHIShaderCompiler::Get();
        ok &= Check(compiler.Init(), "RHIShaderCompiler initialized");

        CompiledMaterialGraphProgram dxilProg{};
        ok &= Check(MaterialGraphProgram::Compile(lowered.Document, RHI::RHIShaderFormat::DXIL, dxilProg, &diag),
                    "Multi-layer DXIL compilation succeeded: " + diag.Message);
        ok &= Check(dxilProg.Fragment.IsValid() && dxilProg.Vertex.IsValid(), "DXIL vertex/fragment bytecode valid");

        CompiledMaterialGraphProgram spirvProg{};
        ok &= Check(MaterialGraphProgram::Compile(lowered.Document, RHI::RHIShaderFormat::SPIRV, spirvProg, &diag),
                    "Multi-layer SPIR-V compilation succeeded: " + diag.Message);
        ok &= Check(spirvProg.Fragment.IsValid() && spirvProg.Vertex.IsValid(), "SPIR-V vertex/fragment bytecode valid");

        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestCodecsAndAssetFormats();
    ok &= TestRejectionGuards();
    ok &= TestSingleLayerFastPathEquivalence();
    ok &= TestMultiLayerHeightRNMAndDualBackendCompile();

    if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
        RHI::RHIShaderCompiler::Get().Shutdown();
    }
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "M52MaterialLayersTests FAILED\n";
        return 1;
    }
    std::cout << "M52MaterialLayersTests PASSED\n";
    return 0;
}
