#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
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

const char* CurrentBuildConfig() noexcept {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

template <class ModuleTraits>
bool LoadMockStaticPlugin(Kite::PluginServiceSession& session,
                          Kite::PluginRuntime::RegistrationRegistry& registry,
                          Kite::PluginRuntime::NativePlugin& outPlugin) {
    Kite::PluginRuntime::StaticModule mod{};
    mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* {
        static const Kite::PluginRuntime::PluginDescriptor desc{
            sizeof(Kite::PluginRuntime::PluginDescriptor),
            Kite::PluginRuntime::kPluginAbiVersion,
            ModuleTraits::kPluginId,
            ModuleTraits::kModuleId,
            CurrentBuildConfig(),
            KiteRuntimeHost_SdkFingerprint(),
            KiteRuntimeHost_ToolchainFingerprint()
        };
        return &desc;
    };
    mod.Start = &ModuleTraits::StartPlugin;
    mod.Stop = &ModuleTraits::StopPlugin;

    Kite::PluginRuntime::LoadRequest req{};
    req.Expected.PluginId = ModuleTraits::kPluginId;
    req.Expected.ModuleName = ModuleTraits::kModuleId;
    req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
    req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
    req.Expected.Configuration = CurrentBuildConfig();
    req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
    req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
    session.Attach(req);

    std::string diagnostic;
    if (!outPlugin.LoadStatic(req, mod, registry, diagnostic)) {
        std::cerr << "[FAIL] LoadStatic(" << ModuleTraits::kPluginId << "): " << diagnostic << "\n";
        return false;
    }
    return true;
}

struct MockGpuPluginModule {
    static constexpr const char* kPluginId = "kite.test.worldgpu";
    static constexpr const char* kModuleId = "TestWorldGPURuntime";
    inline static std::uint64_t s_Owner = 0u;
    inline static const Kite::SDK::ProceduralGeometryService* s_ProcGeo = nullptr;

    static bool StartPlugin(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
        s_Owner = host->owner_id;
        s_ProcGeo = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data,
                              Kite::SDK::ProceduralGeometryServiceId,
                              sizeof(Kite::SDK::ProceduralGeometryService)));
        return s_ProcGeo != nullptr;
    }

    static void StopPlugin() noexcept {
        s_Owner = 0u;
        s_ProcGeo = nullptr;
    }
};

bool Test_DXILAndSPIRVTexture2DArrayReflection() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    static const std::string kHLSLSource = R"hlsl(
Texture2DArray gAlbedoArray : register(t0, space1);
Texture2D gSingleTex : register(t1, space1);
SamplerState gSamp : register(s0, space1);

struct PSInput {
    float4 Pos : SV_Position;
    float2 UV  : TEXCOORD0;
};

float4 PSMain(PSInput input) : SV_Target {
    float4 c0 = gAlbedoArray.Sample(gSamp, float3(input.UV, 1.0));
    float4 c1 = gSingleTex.Sample(gSamp, input.UV);
    return c0 * c1;
}
)hlsl";

    for (RHIShaderFormat fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
        RHIShaderCompileDesc desc{};
        desc.Source = kHLSLSource;
        desc.EntryPoint = "PSMain";
        desc.Stage = RHIShaderStage::Fragment;
        desc.Format = fmt;
        desc.ShaderModel = "6_0";
        desc.Optimization = true;

        const RHIShaderCompileResult compileRes = RHIShaderCompiler::Get().Compile(desc);
        ok &= Check(compileRes.Success && compileRes.Bytecode.IsValid(),
                    fmt == RHIShaderFormat::DXIL
                        ? "Compile Texture2DArray fragment shader to DXIL must succeed"
                        : "Compile Texture2DArray fragment shader to SPIR-V must succeed");
        if (!compileRes.Success) continue;

        const RHIShaderReflection& refl = compileRes.Reflection;
        auto findRes = [&](std::string_view name) -> const RHIShaderResourceBinding* {
            for (const auto& r : refl.Resources) {
                if (r.Name == name) return &r;
            }
            return nullptr;
        };
        const RHIShaderResourceBinding* arrRes = findRes("gAlbedoArray");
        const RHIShaderResourceBinding* texRes = findRes("gSingleTex");
        ok &= Check(arrRes != nullptr && arrRes->Type == RHIResourceType::Texture &&
                        arrRes->TextureDimension == kRHITextureDimension2DArray,
                    fmt == RHIShaderFormat::DXIL
                        ? "DXIL reflection must report gAlbedoArray as kRHITextureDimension2DArray"
                        : "SPIR-V reflection must report gAlbedoArray as kRHITextureDimension2DArray");
        ok &= Check(texRes != nullptr && texRes->Type == RHIResourceType::Texture &&
                        texRes->TextureDimension == kRHITextureDimension2D,
                    fmt == RHIShaderFormat::DXIL
                        ? "DXIL reflection must report gSingleTex as kRHITextureDimension2D"
                        : "SPIR-V reflection must report gSingleTex as kRHITextureDimension2D");

        const auto props = ShaderPropertyParser::ParseFromHLSL(kHLSLSource, &refl);
        bool sawArrayProp = false;
        bool saw2DProp = false;
        for (const auto& p : props) {
            if (p.Name == "gAlbedoArray" && p.Type == ShaderPropertyType::Texture2DArray) sawArrayProp = true;
            if (p.Name == "gSingleTex" && p.Type == ShaderPropertyType::Texture2D) saw2DProp = true;
        }
        ok &= Check(sawArrayProp && saw2DProp,
                    "ShaderPropertyParser must distinguish Texture2DArray from Texture2D");
    }

    return ok;
}

bool Test_ForwardPlusBindlessOptOutForTexture2DArray() {
    using namespace Kite;
    bool ok = true;

    MaterialNodeRegistry defs = MaterialNodeRegistry::Builtins();
    MaterialHLSLRegistry lowerings = MaterialHLSLRegistry::Builtins();

    MaterialNodeDefinition arrNodeDef{};
    arrNodeDef.Type = "TestSampleTexArray";
    arrNodeDef.Revision = 1u;
    arrNodeDef.Role = MaterialNodeRole::Operation;
    arrNodeDef.Signatures = {{
        {{"uv", MaterialValueType::Float2, std::nullopt}},
        {{"rgb", MaterialValueType::Float3, std::nullopt}}
    }};
    arrNodeDef.Properties = {
        {"texturePath", MaterialPropertyKind::String, MaterialValueType::Float, false, true, std::nullopt, {}, true, "MG_RESOURCE_PATH"},
        {"colorSpace", MaterialPropertyKind::String, MaterialValueType::Float, false, true, std::nullopt, {"Linear", "sRGB"}, false, "MG_RESOURCE"},
        {"sampler", MaterialPropertyKind::String, MaterialValueType::Float, false, true, std::nullopt, {"LinearRepeat", "LinearClamp"}, false, "MG_RESOURCE"},
        {"fallback", MaterialPropertyKind::String, MaterialValueType::Float, false, false, MaterialNodePropertyValue{std::string("White")}, {"White", "FlatNormal"}, false, "MG_RESOURCE"}
    };
    MaterialGraphDiagnostic regErr{};
    ok &= Check(defs.Register(std::move(arrNodeDef), &regErr),
                "Register custom TestSampleTexArray MaterialNodeDefinition must succeed");

    MaterialHLSLNodeLowering arrLowering{};
    arrLowering.Type = "TestSampleTexArray";
    arrLowering.DefinitionRevision = 1u;
    arrLowering.LoweringRevision = 1u;
    arrLowering.TexturePathProperty = "texturePath";
    arrLowering.ColorSpaceProperty = "colorSpace";
    arrLowering.SamplerProperty = "sampler";
    arrLowering.FallbackProperty = "fallback";
    arrLowering.UsesTexture2DArray = true;
    arrLowering.Emit = [](const MaterialHLSLNodeContext& ctx, MaterialHLSLNodeEmission& out, MaterialGraphDiagnostic&) -> bool {
        if (!ctx.TextureSymbol || !ctx.SamplerSymbol) return false;
        out.Statements = "    float4 " + ctx.Temporary + " = " + *ctx.TextureSymbol + ".Sample(" +
                         *ctx.SamplerSymbol + ", float3(" + ctx.Inputs.at("uv") + ", 0.0));\n";
        out.Outputs["rgb"] = ctx.Temporary + ".rgb";
        return true;
    };
    ok &= Check(lowerings.Register(std::move(arrLowering), &regErr),
                "Register custom TestSampleTexArray MaterialHLSLNodeLowering must succeed");

    MaterialGraphDocument doc = MaterialGraph::Create("TestTex2DArrayOptOut");
    uint64_t surfaceId = 0u;
    for (const auto& n : doc.Nodes) {
        if (n.Type == "PBRMasterOutput") surfaceId = n.ID;
    }
    ok &= Check(surfaceId != 0u, "Created MaterialGraph must contain PBRMasterOutput node");

    MaterialGraphNode uvNode{};
    uvNode.ID = 100u;
    uvNode.Type = "InputUV";
    uvNode.Outputs = {{"uv", MaterialValueType::Float2}};

    MaterialGraphNode arrNode{};
    arrNode.ID = 101u;
    arrNode.Type = "TestSampleTexArray";
    arrNode.Properties = {
        {"texturePath", MaterialNodePropertyValue{std::string("textures/TestArray.kitetex")}},
        {"colorSpace", MaterialNodePropertyValue{std::string("sRGB")}},
        {"sampler", MaterialNodePropertyValue{std::string("LinearRepeat")}},
        {"fallback", MaterialNodePropertyValue{std::string("White")}}
    };
    arrNode.Inputs = {{"uv", MaterialValueType::Float2, std::nullopt}};
    arrNode.Outputs = {{"rgb", MaterialValueType::Float3}};

    doc.Nodes.push_back(uvNode);
    doc.Nodes.push_back(arrNode);

    doc.Connections.push_back({{100u, "uv"}, {101u, "uv"}});
    doc.Connections.push_back({{101u, "rgb"}, {surfaceId, "BaseColor"}});

    MaterialGraphBindlessEligibility elig{};
    MaterialGraphDiagnostic diag{};
    ok &= Check(MaterialGraphHLSL::EvaluateBindlessEligibility(doc, elig, &diag, defs, lowerings) &&
                    elig.Eligible &&
                    elig.TextureCount == 1u,
                "Texture2DArray MaterialGraph must be eligible for graphics space9 bindless");
    MaterialGraphBindlessEligibility computeElig{};
    ok &= Check(!MaterialGraphHLSL::EvaluateBindlessComputeEligibility(doc, computeElig, &diag, defs, lowerings) &&
                    !computeElig.Eligible &&
                    computeElig.Reason.find("MG_BINDLESS_TEXTURE2DARRAY") != std::string::npos,
                "Texture2DArray MaterialGraph must opt out of compute VisBuffer with MG_BINDLESS_TEXTURE2DARRAY");

    MaterialHLSLSource hlslOut{};
    ok &= Check(MaterialGraphHLSL::Lower(doc, hlslOut, &diag, defs, lowerings) &&
                    hlslOut.Declarations.find("Texture2DArray ") != std::string::npos,
                "Forward+ MaterialGraphHLSL::Lower must declare Texture2DArray symbol");

    return ok;
}

bool Test_HeadlessRHIAndProceduralExtraction() {
    using namespace Kite;
    bool ok = true;

    auto& device = RHI::RHIDevice::Get();
    RHI::RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = RHI::RHIType::Direct3D12;
    devDesc.AllowFallback = true;
    devDesc.Headless = true;
    devDesc.EnableValidation = false;
    if (!device.Init(devDesc)) {
        std::cerr << "[WARN] Headless Direct3D12 init unavailable; skipping live GPU M33-A1.2e checks.\n";
        return true;
    }

    struct DeviceGuard {
        ~DeviceGuard() {
            RHI::RHIBindlessRegistry::Get().Shutdown();
            RHI::RHIPipelineCache::Get().Clear();
            RHI::RHIDevice::Get().Shutdown();
            if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                RHI::RHIShaderCompiler::Get().Shutdown();
            }
            if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                JobSystem::Shutdown();
            }
            MemoryTelemetryRegistry::Get().Shutdown();
            Log::Shutdown();
        }
    } guard;

    // 1. Direct RHI Texture2DArray (layers=1 & 4), R16_UNORM, and 1x1x1 defaults
    {
        RHI::RHITexture texArr1;
        const auto desc1 = RHI::RHITextureDesc::Texture2DArray(4u, 4u, 1u, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "TestArr1");
        ok &= Check(desc1.IsTextureArray && desc1.IsArray2D() && desc1.ArrayLayers == 1u,
                    "RHITextureDesc::Texture2DArray(..., layers=1) must report IsArray2D() == true");
        ok &= Check(texArr1.Init(desc1) && texArr1.IsValid() && texArr1.GetSRV() != nullptr,
                    "1-layer Texture2DArray must initialize valid GPU resource & SRV");

        RHI::RHITexture texArr4;
        const auto desc4 = RHI::RHITextureDesc::Texture2DArray(4u, 4u, 4u, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "TestArr4");
        ok &= Check(texArr4.Init(desc4) && texArr4.IsValid() && texArr4.GetSRV() != nullptr,
                    "4-layer Texture2DArray must initialize valid GPU resource & SRV");
        std::vector<uint8_t> arrBytes(4u * 4u * 4u * 4u, 200u);
        std::array<nri::TextureSubresourceUploadDesc, 4> subs{};
        for (uint32_t l = 0; l < 4u; ++l) {
            subs[l].slices = arrBytes.data() + l * 64u;
            subs[l].sliceNum = 1u;
            subs[l].rowPitch = 16u;
            subs[l].slicePitch = 64u;
        }
        nri::TextureUploadDesc up{};
        up.texture = texArr4.GetNative();
        up.subresources = subs.data();
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        ok &= Check(device.UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS,
                    "4-layer Texture2DArray upload must succeed");

        RHI::RHITexture texR16;
        RHI::RHITextureDesc r16Desc{};
        r16Desc.Width = 16u;
        r16Desc.Height = 16u;
        r16Desc.Format = RHI::RHITextureFormat::R16_UNORM;
        r16Desc.Usage = RHI::RHITextureUsage::ShaderResource;
        r16Desc.DebugName = "TestR16";
        ok &= Check(RHI::ComputeTextureRowPitchBytes(RHI::RHITextureFormat::R16_UNORM, 16u) == 32u &&
                        texR16.Init(r16Desc) && texR16.IsValid() && texR16.GetSRV() != nullptr,
                    "RHITextureFormat::R16_UNORM 16x16 must report 32B pitch and create valid SRV");

        const auto whiteArr = RHI::RHIMaterial::GetDefaultWhiteTexture2DArray();
        const auto normalArr = RHI::RHIMaterial::GetDefaultFlatNormalTexture2DArray();
        ok &= Check(whiteArr && whiteArr->IsValid() && whiteArr->GetSRV() != nullptr &&
                        whiteArr->GetDesc().ArrayLayers == 1u && whiteArr->GetDesc().IsArray2D(),
                    "GetDefaultWhiteTexture2DArray must return valid 1x1x1 Texture2DArray");
        ok &= Check(normalArr && normalArr->IsValid() && normalArr->GetSRV() != nullptr &&
                        normalArr->GetDesc().ArrayLayers == 1u && normalArr->GetDesc().IsArray2D(),
                    "GetDefaultFlatNormalTexture2DArray must return valid 1x1x1 Texture2DArray");
    }

    // 2. PluginServices -> SceneExtraction -> RenderWorld ProceduralMesh + Texture2DArray + Telemetry
    {
        PluginRuntime::RegistrationRegistry registry;
        PluginServiceSession session(registry);
        std::string bindErr;
        ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind in GPU parity suite must succeed");
        if (!ok) return false;

        PluginRuntime::NativePlugin plugin;
        ok &= Check(LoadMockStaticPlugin<MockGpuPluginModule>(session, registry, plugin),
                    "LoadMockStaticPlugin<MockGpuPluginModule> must succeed");
        if (!ok) {
            session.Stop();
            return false;
        }

        Scene scene;
        const uint64_t sceneId = scene.GetInstanceId();
        Entity ent = scene.CreateEntity("TerrainChunkGPU");
        const uint32_t entIdNum = static_cast<uint32_t>(static_cast<entt::entity>(ent));
        const uint64_t entUuid = static_cast<uint64_t>(ent.GetUUID());
        const auto* pg = MockGpuPluginModule::s_ProcGeo;
        const uint64_t owner = MockGpuPluginModule::s_Owner;

        SDK::ProceduralMeshProxyDescPOD proxyDesc{};
        proxyDesc.StructSize = sizeof(proxyDesc);
        proxyDesc.Version = SDK::Version;
        proxyDesc.AttachedEntity = {sceneId, entUuid};
        proxyDesc.RotationWxyz[0] = 1.0f;
        proxyDesc.Scale[0] = proxyDesc.Scale[1] = proxyDesc.Scale[2] = 1.0f;
        proxyDesc.LocalBoundsMin[0] = -4.0f;
        proxyDesc.LocalBoundsMin[2] = -4.0f;
        proxyDesc.LocalBoundsMax[0] = 4.0f;
        proxyDesc.LocalBoundsMax[2] = 4.0f;
        proxyDesc.Visible = 1u;
        proxyDesc.CastsShadows = 1u;

        uint64_t proxyId = 0u;
        ok &= Check(pg->CreateMeshProxy(pg->User, owner, sceneId, &proxyDesc, &proxyId) ==
                        SDK::ProceduralGeometryStatus::Ok,
                    "CreateMeshProxy in GPU extraction test must succeed");

        std::array<SDK::ProceduralVertexPOD, 4> verts{};
        auto fillV = [](float x, float z, float u, float v) {
            SDK::ProceduralVertexPOD p{};
            p.Position[0] = x; p.Position[2] = z;
            p.Normal[1] = 1.0f;
            p.Tangent[0] = 1.0f; p.Tangent[3] = 1.0f;
            p.TexCoord[0] = u; p.TexCoord[1] = v;
            p.Color[0] = p.Color[1] = p.Color[2] = p.Color[3] = 1.0f;
            return p;
        };
        verts[0] = fillV(-4.0f, -4.0f, 0.0f, 0.0f);
        verts[1] = fillV( 4.0f, -4.0f, 1.0f, 0.0f);
        verts[2] = fillV( 4.0f,  4.0f, 1.0f, 1.0f);
        verts[3] = fillV(-4.0f,  4.0f, 0.0f, 1.0f);
        const std::array<uint32_t, 6> inds = {0u, 2u, 1u, 0u, 3u, 2u};

        SDK::ProceduralMeshLODDescPOD lod0{};
        lod0.StructSize = sizeof(lod0);
        lod0.Version = SDK::Version;
        lod0.Vertices = verts.data();
        lod0.VertexCount = static_cast<uint32_t>(verts.size());
        lod0.Indices = inds.data();
        lod0.IndexCount = static_cast<uint32_t>(inds.size());
        lod0.MaxDistance = 150.0f;
        ok &= Check(pg->UpdateMeshProxy(pg->User, owner, sceneId, proxyId, &lod0) ==
                        SDK::ProceduralGeometryStatus::Ok,
                    "UpdateMeshProxy in GPU extraction test must succeed");

        std::vector<uint8_t> splatBytes(4u * 4u * 4u * 4u, 64u);
        SDK::ProceduralTextureDescPOD texDesc{};
        texDesc.StructSize = sizeof(texDesc);
        texDesc.Version = SDK::Version;
        texDesc.Width = 4u;
        texDesc.Height = 4u;
        texDesc.ArrayLayers = 4u;
        texDesc.Format = SDK::ProceduralTextureFormat::RGBA8_UNORM;
        texDesc.IsTextureArray = 1u;
        texDesc.PixelData = splatBytes.data();
        texDesc.ByteSize = splatBytes.size();

        uint64_t splatTexId = 0u;
        ok &= Check(pg->UpsertProceduralTexture(pg->User, owner, sceneId, 0u, &texDesc, &splatTexId) ==
                        SDK::ProceduralGeometryStatus::Ok,
                    "UpsertProceduralTexture 4-layer RGBA8 array must succeed");

        SDK::ProceduralTextureBindingPOD texBind{};
        texBind.StructSize = sizeof(texBind);
        texBind.Version = SDK::Version;
        texBind.SlotName = "SplatWeightArray0";
        texBind.TextureId = splatTexId;
        ok &= Check(pg->SetProxyMaterialAndOverrides(pg->User, owner, sceneId, proxyId, nullptr,
                                                     nullptr, 0u, &texBind, 1u) ==
                        SDK::ProceduralGeometryStatus::Ok,
                    "SetProxyMaterialAndOverrides must bind SplatWeightArray0");

        const RenderWorld world = ExtractRenderWorld(scene);
        bool foundMesh = false;
        bool foundOverride = false;
        for (const auto& inst : world.Meshes) {
            const RenderMeshRecord* meshRec = world.FindMeshRecord(inst);
            if (inst.EntityID == entIdNum && inst.StableUUID == UUID(entUuid) && meshRec && meshRec->NativeMesh) {
                foundMesh = true;
                for (const auto& ov : world.GetMaterialRecord(inst).ProceduralTextureOverrides) {
                    if (ov.SlotName == "SplatWeightArray0" && ov.Texture && ov.Texture->IsValid() &&
                        ov.Texture->GetDesc().IsArray2D() && ov.Texture->GetDesc().ArrayLayers == 4u) {
                        foundOverride = true;
                    }
                }
            }
        }
        ok &= Check(foundMesh, "ExtractRenderWorld in Edit mode must emit RenderMeshInstance with picking IDs");
        ok &= Check(foundOverride, "Extracted procedural instance must carry uploaded 4-layer Texture2DArray override");

        const MemoryTelemetrySnapshot snap = MemoryTelemetryRegistry::Get().GetSnapshot();
        uint64_t procGeomBytes = 0u;
        for (const auto& dom : snap.Domains) {
            if (dom.Name == "ProceduralPluginGeometry") {
                procGeomBytes = dom.CurrentBytes;
            }
        }
        ok &= Check(procGeomBytes > 0u, "M24 ProceduralPluginGeometry telemetry gauge must be > 0");

        plugin.Stop();
        const RenderWorld clearedWorld = ExtractRenderWorld(scene);
        bool stillPresent = false;
        for (const auto& inst : clearedWorld.Meshes) {
            if (inst.StableUUID == UUID(entUuid)) stillPresent = true;
        }
        ok &= Check(!stillPresent, "RenderWorld after plugin Stop() must drop unloaded procedural meshes");

        session.Stop();
    }

    return ok;
}

} // namespace

int main() {
    bool ok = true;
    ok &= Test_DXILAndSPIRVTexture2DArrayReflection();
    ok &= Test_ForwardPlusBindlessOptOutForTexture2DArray();
    ok &= Test_HeadlessRHIAndProceduralExtraction();

    if (!ok) {
        std::cerr << "KiteWorldAuthoringGPUParityTests FAILED\n";
        return 1;
    }
    std::cout << "KiteWorldAuthoringGPUParityTests PASSED\n";
    return 0;
}
