#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        return false;
    }
    return true;
}

Kite::MaterialGraphDocument BuildTerrainSplatGraph() {
    using namespace Kite;
    MaterialGraphDocument doc = MaterialGraph::Create("TerrainSplatBlendTest");
    uint64_t surfaceId = 0u;
    for (const auto& n : doc.Nodes) {
        if (n.Type == "PBRMasterOutput") {
            surfaceId = n.ID;
            break;
        }
    }

    MaterialGraphParameter sliceParam{};
    sliceParam.Name = "ChunkSliceIndex";
    sliceParam.Default = MaterialValue{MaterialValueType::Float, {0.0f}};
    MaterialGraphParameter countParam{};
    countParam.Name = "LayerCount";
    countParam.Default = MaterialValue{MaterialValueType::Float, {2.0f}};
    doc.Parameters.push_back(sliceParam);
    doc.Parameters.push_back(countParam);

    MaterialGraphNode uvNode{};
    uvNode.ID = 100u;
    uvNode.Type = "InputUV";
    uvNode.Outputs = {{"uv", MaterialValueType::Float2}};

    MaterialGraphNode sliceNode{};
    sliceNode.ID = 101u;
    sliceNode.Type = "ParameterRef";
    sliceNode.Attributes = {{"parameter", MaterialNodePropertyValue{std::string("ChunkSliceIndex")}}};
    sliceNode.Outputs = {{"value", MaterialValueType::Float}};

    MaterialGraphNode countNode{};
    countNode.ID = 102u;
    countNode.Type = "ParameterRef";
    countNode.Attributes = {{"parameter", MaterialNodePropertyValue{std::string("LayerCount")}}};
    countNode.Outputs = {{"value", MaterialValueType::Float}};

    MaterialGraphNode splatNode{};
    splatNode.ID = 103u;
    splatNode.Type = "TerrainSplatBlend";
    auto fVal = [](float v) {
        return std::optional<MaterialValue>{MaterialValue{MaterialValueType::Float, {v}}};
    };
    splatNode.Inputs = {
        {"uv", MaterialValueType::Float2, std::nullopt},
        {"chunkSlice", MaterialValueType::Float, std::nullopt},
        {"layerCount", MaterialValueType::Float, std::nullopt},
        {"tilingScale", MaterialValueType::Float, fVal(0.25f)},
        {"farTilingScale", MaterialValueType::Float, fVal(0.05f)},
        {"farBlendStart", MaterialValueType::Float, fVal(40.0f)},
        {"farBlendEnd", MaterialValueType::Float, fVal(120.0f)},
        {"heightContrast", MaterialValueType::Float, fVal(0.25f)},
        {"triplanarThreshold", MaterialValueType::Float, fVal(0.65f)},
    };
    splatNode.Outputs = {
        {"baseColor", MaterialValueType::Float3},
        {"normal", MaterialValueType::Float3},
        {"roughness", MaterialValueType::Float},
        {"metallic", MaterialValueType::Float},
        {"ao", MaterialValueType::Float},
    };

    doc.Nodes.push_back(uvNode);
    doc.Nodes.push_back(sliceNode);
    doc.Nodes.push_back(countNode);
    doc.Nodes.push_back(splatNode);

    doc.Connections.push_back({{100u, "uv"}, {103u, "uv"}});
    doc.Connections.push_back({{101u, "value"}, {103u, "chunkSlice"}});
    doc.Connections.push_back({{102u, "value"}, {103u, "layerCount"}});
    doc.Connections.push_back({{103u, "baseColor"}, {surfaceId, "BaseColor"}});
    doc.Connections.push_back({{103u, "normal"}, {surfaceId, "Normal"}});
    doc.Connections.push_back({{103u, "roughness"}, {surfaceId, "Roughness"}});
    doc.Connections.push_back({{103u, "metallic"}, {surfaceId, "Metallic"}});
    doc.Connections.push_back({{103u, "ao"}, {surfaceId, "AO"}});
    return doc;
}

bool VerifySplatDocumentLoweringAndCompile(const Kite::MaterialGraphDocument& doc, const char* label) {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    MaterialGraphBindlessEligibility elig{};
    MaterialGraphDiagnostic diag{};
    ok &= Check(MaterialGraphHLSL::EvaluateBindlessEligibility(doc, elig, &diag) &&
                    elig.Eligible &&
                    elig.TextureCount == 5u,
                "TerrainSplatBlend MaterialGraph must be eligible for graphics space9 bindless with 5 Texture2DArray slots");
    MaterialGraphBindlessEligibility computeElig{};
    ok &= Check(!MaterialGraphHLSL::EvaluateBindlessComputeEligibility(doc, computeElig, &diag) &&
                    !computeElig.Eligible &&
                    computeElig.Reason.find("MG_BINDLESS_TEXTURE2DARRAY") != std::string::npos,
                "TerrainSplatBlend MaterialGraph must opt out of compute VisBuffer with MG_BINDLESS_TEXTURE2DARRAY");

    for (RHIShaderFormat fmt : {RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV}) {
        CompiledMaterialGraphProgram compiled{};
        MaterialGraphDiagnostic cdiag{};
        const bool compiledOk = MaterialGraphProgram::Compile(doc, fmt, compiled, &cdiag);
        ok &= Check(compiledOk && compiled.Fragment.IsValid() && compiled.Vertex.IsValid() &&
                        compiled.BindlessFragment.IsValid() && compiled.BindlessNormalFragment.IsValid() &&
                        compiled.BindlessReflectionFragment.IsValid() && compiled.BindlessVertex.IsValid(),
                    fmt == RHIShaderFormat::DXIL
                        ? "Compile TerrainSplatBlend MaterialGraph (Forward + space9 bindless) to DXIL must succeed"
                        : "Compile TerrainSplatBlend MaterialGraph (Forward + space9 bindless) to SPIR-V must succeed");
        if (!compiledOk) {
            std::cerr << "  [DIAG:" << label << "] " << cdiag.Code << ": " << cdiag.Message << "\n";
            continue;
        }
        bool hasSpace9TexArray = false;
        for (const auto& res : compiled.BindlessReflection.Resources) {
            if (res.Space == 9u && res.Type == RHIResourceType::Texture && res.BindPoint == kBindlessSpace9Tex2DArrayBaseReg) {
                hasSpace9TexArray = true;
            }
        }
        ok &= Check(hasSpace9TexArray,
                    fmt == RHIShaderFormat::DXIL
                        ? "DXIL bindless reflection must declare Texture2DArray table at t512, space9"
                        : "SPIR-V bindless reflection must declare Texture2DArray table at t512, space9");

        int texArrayCount = 0;
        for (const auto& res : compiled.Reflection.Resources) {
            if (res.Type == RHIResourceType::Texture && res.TextureDimension == kRHITextureDimension2DArray) {
                ++texArrayCount;
            }
        }
        ok &= Check(texArrayCount == 5,
                    fmt == RHIShaderFormat::DXIL
                        ? "DXIL reflection must report all 5 Texture2DArray slots"
                        : "SPIR-V reflection must report all 5 Texture2DArray slots");
        ok &= Check(compiled.BindingPlan.Textures.size() == 5u &&
                        compiled.BindingPlan.Samplers.size() == 5u,
                    "MaterialBindingPlan must track all 5 Texture2DArray textures and samplers");
    }
    return ok;
}

bool VerifySplatDocumentRuntimeResolve(const Kite::MaterialGraphDocument& doc,
                                      Kite::RHI::RHIDevice& device,
                                      const std::vector<Kite::RenderProceduralTextureOverride>& overrides,
                                      bool includeTilingOverride) {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;
    MaterialGraphTarget gpuTarget{};
    gpuTarget.Format = RHIShaderFormat::DXIL;
    gpuTarget.Native = true;
    gpuTarget.Backend = device.GetBackend();
    MaterialGraphRuntime runtime(doc.Identity, gpuTarget);
    const bool reloaded = runtime.Reload(doc);
    if (!reloaded) {
        std::cerr << "  [RELOAD_DIAG] " << runtime.Diagnostic().Code
                  << " (" << runtime.Diagnostic().Stage << "): "
                  << runtime.Diagnostic().Message << "\n";
    }
    ok &= Check(reloaded && runtime.Ready() != nullptr && runtime.Ready()->Native != nullptr,
                "MaterialGraphRuntime::Reload(TerrainSplatBlend) must succeed with 1x1x1 fallback SRVs");

    if (runtime.Ready() && runtime.Ready()->Native) {
        ok &= Check(runtime.Ready()->Native->LayoutDescription.DescriptorSets.size() <= 7u,
                    "TerrainSplatBlend pipeline layout must stay <= 7 descriptor sets");
    }

    MaterialGraphInstance inst{};
    inst.Overrides["ChunkSliceIndex"] = MaterialValue{MaterialValueType::Float, {1.0f}};
    inst.Overrides["LayerCount"] = MaterialValue{MaterialValueType::Float, {2.0f}};
    if (includeTilingOverride) {
        inst.Overrides["TilingScale"] = MaterialValue{MaterialValueType::Float, {0.35f}};
    }

    ResolvedSurface baseSurface{};
    if (runtime.Ready()) {
        const ShaderSurfaceResult resolved = MaterialGraphRuntime::ResolveSurface(
            *runtime.Ready(), baseSurface, inst, {}, overrides);
        ok &= Check(std::holds_alternative<ResolvedShaderSurface>(resolved),
                    "MaterialGraphRuntime::ResolveSurface with 5 live Texture2DArray overrides must succeed");
        if (const auto* surf = std::get_if<ResolvedShaderSurface>(&resolved)) {
            ok &= Check(surf->Textures.size() == 5u && runtime.Ready()->Samplers.size() == 5u,
                        "ResolvedShaderSurface must bind all 5 Texture2DArray textures and samplers");
        }
    }

    runtime.Clear();
    return ok;
}

bool Test_TerrainSplatBlendCompileAndGPUResolve() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const MaterialGraphDocument doc = BuildTerrainSplatGraph();
    ok &= VerifySplatDocumentLoweringAndCompile(doc, "CustomTerrainGraph");

    ok &= Check(BuiltinMasterMaterials::ListBuiltinPaths().size() == 6u,
                "Public BuiltinMasterMaterials catalog must remain 6 paths");
    ok &= Check(BuiltinMasterMaterials::IsBuiltinPath(BuiltinMasterMaterials::kTerrainSplat),
                "BuiltinMasterMaterials::IsBuiltinPath must recognize builtin://terrain/M_TerrainSplat");
    const MaterialGraphDocument* builtinTerrainDoc =
        BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kTerrainSplat);
    ok &= Check(builtinTerrainDoc != nullptr,
                "BuiltinMasterMaterials::FindBuiltin(kTerrainSplat) must return built-in graph");
    if (builtinTerrainDoc) {
        ok &= VerifySplatDocumentLoweringAndCompile(*builtinTerrainDoc, "BuiltinTerrainSplat");
    }

    // Live D3D12 GPU verification: MaterialGraphRuntime::Reload + 5 real Texture2DArray overrides
    auto& device = RHIDevice::Get();
    RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = RHIType::Direct3D12;
    devDesc.AllowFallback = true;
    devDesc.Headless = true;
    devDesc.EnableValidation = false;
    if (!device.Init(devDesc)) {
        std::cerr << "[WARN] Headless Direct3D12 init unavailable; skipping live GPU M33-C2.2 checks.\n";
        return ok;
    }

    struct DeviceGuard {
        ~DeviceGuard() {
            RHIBindlessRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIDevice::Get().Shutdown();
            if (RHIShaderCompiler::Get().IsInitialized()) {
                RHIShaderCompiler::Get().Shutdown();
            }
            if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                JobSystem::Shutdown();
            }
            MemoryTelemetryRegistry::Get().Shutdown();
            Log::Shutdown();
        }
    } guard;

    // Build 5 real 4x4x4 Texture2DArray GPU textures and inject as procedural overrides
    const std::array<const char*, 5> slotNames = {
        "AlbedoArray", "NormalArray", "ORMArray", "SplatWeightArray0", "SplatWeightArray1"
    };
    std::vector<std::shared_ptr<RHITexture>> ownedArrays(5);
    std::vector<RenderProceduralTextureOverride> overrides;
    overrides.reserve(5);
    std::vector<uint8_t> pixels(4u * 4u * 4u * 4u, 180u);
    for (size_t i = 0; i < 5; ++i) {
        auto tex = std::make_shared<RHITexture>();
        auto td = RHITextureDesc::Texture2DArray(4u, 4u, 4u, 1u, RHITextureFormat::RGBA8_UNORM, slotNames[i]);
        ok &= Check(tex->Init(td) && tex->IsValid() && tex->GetSRV() != nullptr,
                    "4x4x4 Texture2DArray override GPU creation must succeed");
        std::array<nri::TextureSubresourceUploadDesc, 4> subs{};
        for (uint32_t l = 0; l < 4u; ++l) {
            subs[l].slices = pixels.data() + l * 64u;
            subs[l].sliceNum = 1u;
            subs[l].rowPitch = 16u;
            subs[l].slicePitch = 64u;
        }
        nri::TextureUploadDesc up{};
        up.texture = tex->GetNative();
        up.subresources = subs.data();
        up.planes = nri::PlaneBits::COLOR;
        up.after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL};
        ok &= Check(device.UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS,
                    "4x4x4 Texture2DArray override GPU upload must succeed");
        ownedArrays[i] = tex;
        overrides.push_back({slotNames[i], tex});
    }

    ok &= VerifySplatDocumentRuntimeResolve(doc, device, overrides, false);
    if (builtinTerrainDoc) {
        ok &= VerifySplatDocumentRuntimeResolve(*builtinTerrainDoc, device, overrides, true);
    }
    return ok;
}

} // namespace

int main() {
    bool ok = true;
    ok &= Test_TerrainSplatBlendCompileAndGPUResolve();
    if (!ok) {
        std::cerr << "KiteTerrainGPUParityTests FAILED\n";
        return 1;
    }
    std::cout << "KiteTerrainGPUParityTests PASSED\n";
    return 0;
}
