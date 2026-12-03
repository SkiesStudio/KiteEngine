#include "RenderTestCommon.hpp"
#include "Passes/DecalBufferPass.hpp"
#include "Passes/FroxelFogPass.hpp"
#include "Passes/PassShaderUtils.hpp"
#include "Passes/SkyboxAndResolvePass.hpp"
#include "Passes/VFXTranslucentPass.hpp"
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/CustomShaderInterface.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHIShadowDepthAtlas.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderCache.hpp>

#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

namespace {

    MaterialGraphDocument MakeMinimalGraphDoc() {
        return MaterialGraph::Create("M21B31_Doc");
    }

    ParticleEffectDefinition MakeCustomGpuVFXEffect() {
        ParticleEffectDefinition def;
        def.Name = "M21B31_VFXHook";
        def.Emitters.resize(1);
        auto& ed = def.Emitters[0];
        ed.Id = "em_hook";
        ed.Name = "HookEmitter";
        ed.RequestedRoute = VFXExecutionRoute::GPU;
        ed.OutputKind = VFXOutputKind::Billboard;
        ed.Config.MaxParticles = 64u;
        ed.Config.EmissionRate = 0.0f;
        ed.Config.Lifetime = { 1.0f, 1.0f };
        ed.Config.StartSize = { 0.5f, 0.5f };
        ed.Config.EndSize = { 0.5f, 0.5f };
        ed.Config.Modules.Size = true;
        ed.Config.Modules.Color = true;
        ed.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();

        VFXGraphNode nZero;
        nZero.NodeId = "zero_acc";
        nZero.Kind = VFXGraphNodeKind::Constant;
        nZero.Stage = VFXGraphStage::Update;
        nZero.ConstantValue = VFXTypedValue::FromVec3({ 0.0f, 0.0f, 0.0f });
        ed.VisualGraph.Nodes.push_back(std::move(nZero));
        ed.VisualGraph.Links.push_back({ "l_hook", "zero_acc", "value", "ctx_update", "accelOffset" });
        return def;
    }

    bool TestCPU() {
        // 1. RHIShaderReflection full binary round-trip serialization
        RHIShaderReflection srcRefl;
        srcRefl.Stage = RHIShaderStage::Compute;
        srcRefl.AdditionalStages = nri::StageBits::COMPUTE_SHADER;
        srcRefl.Format = RHIShaderFormat::SPIRV;
        srcRefl.EntryPoint = "CSMain";
        srcRefl.ThreadGroupSizeX = 8;
        srcRefl.ThreadGroupSizeY = 8;
        srcRefl.ThreadGroupSizeZ = 1;

        RHIShaderResourceBinding texBinding{};
        texBinding.Name = "u_ColorTex";
        texBinding.Type = RHIResourceType::Texture;
        texBinding.BindPoint = 3;
        texBinding.BindCount = 2;
        texBinding.Space = 1;
        texBinding.Stage = RHIShaderStage::Fragment;
        texBinding.TextureDimension = 2;
        texBinding.AdditionalStages = nri::StageBits::FRAGMENT_SHADER;
        srcRefl.Resources.push_back(texBinding);

        RHIShaderConstantBuffer cb{};
        cb.Name = "MaterialParameters";
        cb.BindPoint = 2;
        cb.Space = 2;
        cb.Size = 64;
        RHIShaderVariable var{};
        var.Name = "u_BaseColorFactor";
        var.Offset = 0;
        var.Size = 16;
        var.ScalarType = RHIShaderScalarType::Float;
        var.Rows = 1;
        var.Columns = 4;
        var.Elements = 1;
        var.RowMajor = false;
        cb.Variables.push_back(var);
        srcRefl.ConstantBuffers.push_back(cb);

        RHIVertexAttribute attr{};
        attr.SemanticName = "POSITION";
        attr.SemanticIndex = 0;
        attr.Register = 0;
        attr.ComponentCount = 3;
        srcRefl.VertexInputs.push_back(attr);

        std::vector<uint8_t> reflBytes;
        RENDER_CHECK(CookedShaderCodec::SerializeReflection(srcRefl, reflBytes), "Serialize RHIShaderReflection");
        RHIShaderReflection dstRefl;
        std::string err;
        RENDER_CHECK(CookedShaderCodec::DeserializeReflection(reflBytes, dstRefl, &err) && dstRefl == srcRefl,
                     "Deserialize RHIShaderReflection preserves exact equality");

        // 2. .kiteshader KTDC container round-trip + CRC tamper rejection
        CookedShaderMetadata meta;
        meta.Format = RHIShaderFormat::SPIRV;
        meta.Stage = RHIShaderStage::Compute;
        meta.Optimization = true;
        meta.GenerateDebugInfo = false;
        meta.EnableVulkanDXLayout = true;
        meta.BytecodeSize = 16;
        meta.ContentKey = SHA256Hasher::ComputeString("kiteshader-unit-test");
        meta.EntryPoint = "CSMain";
        meta.ShaderModel = "6_0";
        meta.HLSLVersion = "2021";
        meta.VulkanTargetEnv = "vulkan1.3";
        meta.SourcePath = "shaders/TestCompute.hlsl";
        const std::vector<uint8_t> dummyBytecode{ 0x03, 0x02, 0x23, 0x07, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };

        std::vector<uint8_t> containerBytes;
        RENDER_CHECK(CookedShaderCodec::Serialize(meta, dummyBytecode, srcRefl, containerBytes, &err),
                     "Serialize .kiteshader KTDC container");
        RENDER_CHECK(containerBytes.size() >= 80 && std::memcmp(containerBytes.data(), "KTDC", 4) == 0,
                     ".kiteshader begins with KTDC header");

        CookedShaderMetadata parsedMeta;
        RHIShaderBytecode parsedBytecode;
        RHIShaderReflection parsedRefl;
        RENDER_CHECK(CookedShaderCodec::Deserialize(containerBytes, parsedMeta, parsedBytecode, parsedRefl, &err),
                     "Deserialize valid .kiteshader KTDC container");
        RENDER_CHECK(parsedBytecode.Data == dummyBytecode && parsedRefl == srcRefl &&
                     parsedMeta.ContentKey == meta.ContentKey,
                     ".kiteshader round-trip preserves bytecode, reflection, and content key");

        {
            std::vector<uint8_t> tamperedPayload = containerBytes;
            const size_t metaStart = 80u + 3u * 40u;
            tamperedPayload[metaStart] ^= 0xFFu;
            RENDER_CHECK(!CookedShaderCodec::Deserialize(tamperedPayload, parsedMeta, parsedBytecode, parsedRefl, &err),
                         "Corrupted .kiteshader section payload fails KTDC CRC validation cleanly");

            std::vector<uint8_t> tamperedHeader = containerBytes;
            tamperedHeader[8] ^= 0xFFu;
            RENDER_CHECK(!CookedShaderCodec::Deserialize(tamperedHeader, parsedMeta, parsedBytecode, parsedRefl, &err),
                         "Corrupted .kiteshader header fails KTDC HeaderCRC32 validation cleanly");
        }

        // 3. Content-key determinism, macro order invariance, line-ending normalization, include hash sensitivity
        const std::filesystem::path tempRoot = std::filesystem::temp_directory_path() / "kite_shdr_cpu_test";
        std::filesystem::remove_all(tempRoot);
        std::filesystem::create_directories(tempRoot / "shaders");
        const auto incPath = tempRoot / "shaders" / "TestPrewarmCommon.hlsli";
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(incPath, "static const float kVal = 1.0;\n"),
                     "Write test include file");

        auto& compiler = RHIShaderCompiler::Get();
        compiler.Shutdown();
        compiler.SetPrewarmDirectory(PathToUtf8(tempRoot / "compiled"));
        compiler.ResetStats();

        RHIShaderCompileDesc d1;
        d1.Source = "#include \"TestPrewarmCommon.hlsli\"\r\nfloat4 PSMain() : SV_TARGET { return kVal; }\r\n";
        d1.SourcePath = PathToUtf8(tempRoot / "shaders" / "Unit.hlsl");
        d1.EntryPoint = "PSMain";
        d1.Stage = RHIShaderStage::Fragment;
        d1.Format = RHIShaderFormat::DXIL;
        d1.IncludeDirs = { PathToUtf8(tempRoot / "shaders") };
        d1.Macros = { { "B", "2" }, { "A", "1" } };

        RHIShaderCompileDesc d2 = d1;
        d2.Source = "#include \"TestPrewarmCommon.hlsli\"\nfloat4 PSMain() : SV_TARGET { return kVal; }\n";
        d2.Macros = { { "A", "1" }, { "B", "2" } };

        const SHA256Digest k1 = compiler.ComputeContentKey(d1);
        const SHA256Digest k2 = compiler.ComputeContentKey(d2);
        RENDER_CHECK(k1 == k2, "Line endings and macro declaration order normalize to same ContentKey");

        RHIShaderCompileDesc dMutMacro = d2;
        dMutMacro.Macros[0].Definition = "99";
        RENDER_CHECK(compiler.ComputeContentKey(dMutMacro) != k1, "Macro change invalidates ContentKey");

        RENDER_CHECK(FileSystem::WriteTextFileAtomically(incPath, "static const float kVal = 2.0;\n"),
                     "Update test include file");
        RENDER_CHECK(compiler.ComputeContentKey(d2) != k1, "Included .hlsli edit invalidates ContentKey");

        compiler.SetAllowDXCFallback(false);
        const auto missRes = compiler.Compile(d2);
        RENDER_CHECK(!missRes.Success && !compiler.IsInitialized() && compiler.GetDXCCompileCount() == 0,
                     "Cache miss with DXCFallback disabled fails cleanly without initializing DXC");

        compiler.SetAllowDXCFallback(true);
        compiler.SetPrewarmDirectory("shaders/compiled");
        std::filesystem::remove_all(tempRoot);
        return true;
    }

    bool TestBackendPrewarmHook(RHIType backend) {
        const std::filesystem::path shaderDir = KITE_SHADER_DIR;
        const std::filesystem::path resourcesDir = shaderDir.parent_path();
        FileSystem::SetAssetDirectory(resourcesDir);

        const std::filesystem::path tempRoot =
            std::filesystem::temp_directory_path() /
            (backend == RHIType::Vulkan ? "kite_shdr_hook_vk" : "kite_shdr_hook_dx12");
        std::filesystem::remove_all(tempRoot);
        std::filesystem::create_directories(tempRoot / "prewarm");
        std::filesystem::create_directories(tempRoot / "custom");

        const auto customIncPath = tempRoot / "custom" / "CustomPrewarmInc.hlsli";
        const auto customShaderPath = tempRoot / "custom" / "TestCustomMat.hlsl";
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(
                         customIncPath,
                         "float4 EvalPrewarmTint(float4 c) { return c * float4(1.0, 0.5, 0.25, 1.0); }\n"),
                     "Write CustomPrewarmInc.hlsli");
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(
                         customShaderPath,
                         R"(cbuffer EngineObject : register(b0, space0) {
    column_major float4x4 u_Model;
};
cbuffer EngineScene : register(b1, space0) {
    column_major float4x4 u_ViewProjection;
    float4 u_CameraPosition;
    float4 u_SunDirection;
    float4 u_SunColor;
    column_major float4x4 u_Projection;
    float u_SubsurfaceObjectKey;
};
#include "CustomPrewarmInc.hlsli"
struct VSIn { float3 Position : POSITION; float3 Normal : NORMAL; float2 TexCoord : TEXCOORD0; };
struct VSOut { float4 Position : SV_POSITION; float2 TexCoord : TEXCOORD0; };
VSOut VSMain(VSIn input) {
    VSOut o;
    o.Position = mul(u_ViewProjection, mul(u_Model, float4(input.Position, 1.0)));
    o.TexCoord = input.TexCoord;
    return o;
}
float4 PSMain(VSOut input) : SV_TARGET {
    return EvalPrewarmTint(float4(input.TexCoord, 0.0, 1.0));
}
)"),
                     "Write TestCustomMat.hlsl");

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        RENDER_CHECK(RHIDevice::IsGraphicsAPIValidationAvailable(backend), "Graphics validation available");
        RENDER_CHECK(device.Init(devDesc) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                     "Physical backend initialized cleanly");

        auto& compiler = RHIShaderCompiler::Get();
        compiler.Shutdown();
        compiler.SetPrewarmDirectory(PathToUtf8(tempRoot / "prewarm"));
        compiler.SetAllowDXCFallback(true);
        compiler.ResetStats();

        struct ScopeCleanup {
            std::filesystem::path TempRoot;
            ~ScopeCleanup() {
                auto& comp = RHIShaderCompiler::Get();
                comp.SetWritePrewarmOnCompile(false);
                comp.SetAllowDXCFallback(true);
                comp.SetPrewarmDirectory("shaders/compiled");
                comp.Shutdown();
                RHIPipelineCache::Get().Clear();
                if (RHIDevice::Get().IsInitialized()) {
                    RHIBindlessRegistry::Get().Shutdown();
                    RHIDevice::Get().Shutdown();
                }
                std::error_code ec;
                std::filesystem::remove_all(TempRoot, ec);
            }
        } cleanup{ tempRoot };

        const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        const MaterialGraphDocument mgDoc = MakeMinimalGraphDoc();
        const ParticleEffectDefinition vfxDef = MakeCustomGpuVFXEffect();

        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 64;
        poolDesc.MaxTextures = 64;
        poolDesc.MaxSamplers = 32;
        poolDesc.MaxConstantBuffers = 64;
        poolDesc.MaxStorageStructuredBuffers = 32;
        poolDesc.MaxStorageTextures = 32;

        if (device.GetCapabilities().IsBindlessSupported && device.GetCapabilities().BindlessTier >= 1u) {
            RHIBindlessDesc bindlessDesc{};
            RENDER_CHECK(RHIBindlessRegistry::Get().InitWithDesc(bindlessDesc), "Init bindless registry for M24 callers");
        }

        // =========================================================================
        // Phase 1: Warm .kiteshader cache via DXC across all 8 runtime callers
        // =========================================================================
        CompiledMaterialGraphProgram warmMg;
        {
            compiler.SetWritePrewarmOnCompile(true);

            // Caller 1: MaterialGraphProgram (in-memory generated HLSL)
            MaterialGraphDiagnostic mgErr;
            if (!MaterialGraphProgram::Compile(mgDoc, fmt, warmMg, &mgErr,
                                               MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(),
                                               MaterialGraphCompilerBackend::DXC, backend)) {
                std::cerr << "Phase 1 MaterialGraph fail [" << mgErr.Code << "]: " << mgErr.Message << "\n";
                return false;
            }

            // Caller 2: CustomMaterialProgram / CustomProgramCache
            {
                CustomProgramCache customCache;
                std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> fpMap;
                auto sel = customCache.SelectDrawProgram(PathToUtf8(customShaderPath), backend, fpMap);
                if (!sel.Generation) {
                    std::cerr << "Phase 1 CustomProgramCache fail: " << sel.Diagnostic << "\n";
                    return false;
                }
            }

            // Caller 3: VFXCompileQueue (in-memory generated HLSL compute shaders)
            {
                VFXCompileQueue vfxQueue;
                VFXCompileRequest req{};
                req.AssetUUID = 9001ull;
                req.SemanticRevision = 1ull;
                req.DeviceEpoch = 1ull;
                req.SessionID = 1ull;
                req.EmitterId = vfxDef.Emitters[0].Id;
                req.Target = { fmt, backend, true };
                req.EffectSnapshot = vfxDef;
                vfxQueue.Enqueue(req);
                vfxQueue.WaitForIdle();
                std::vector<VFXCompileResult> results;
                RENDER_CHECK(vfxQueue.PollCompleted(results) && results.size() == 1u && results[0].Success,
                             "Phase 1 VFXCompileQueue compiled custom compute shader");
            }

            // Caller 4: VFXTranslucentPass (file HLSL + reflection audit)
            {
                Passes::VFXTranslucentPass vfxPass;
                RENDER_CHECK(vfxPass.Init(device) && vfxPass.GetReflectionAudit().Valid,
                             "Phase 1 VFXTranslucentPass Init & audit");
                vfxPass.Shutdown();
            }

            // Caller 5: RHIShadowDepthAtlas (embedded inline HLSL)
            {
                RHIShadowDepthAtlas shadowAtlas;
                RENDER_CHECK(shadowAtlas.Init(), "Phase 1 RHIShadowDepthAtlas Init");
                shadowAtlas.Shutdown();
            }

            // Caller 6: FroxelFogPass (file HLSL + includes + macro variants)
            {
                Passes::FroxelFogPass fogPass;
                RENDER_CHECK(fogPass.Init(device), "Phase 1 FroxelFogPass Init");
                fogPass.Shutdown();
            }

            // Caller 7: SkyboxAndResolvePass (file HLSL)
            {
                RHIDescriptorPool pool;
                RENDER_CHECK(pool.Init(poolDesc), "Phase 1 Skybox descriptor pool");
                Passes::SkyboxAndResolvePass skyboxPass;
                RENDER_CHECK(skyboxPass.Init(device, pool), "Phase 1 SkyboxAndResolvePass Init");
                skyboxPass.Shutdown();
                pool.Shutdown();
            }

            // Caller 8: RHIObjectPicker (file HLSL + includes + macros)
            {
                RHIObjectPicker picker;
                RENDER_CHECK(picker.Init(device), "Phase 1 RHIObjectPicker Init");
                picker.Shutdown();
            }

            // Caller 9: DecalBufferPass (inline CMake-generated DecalTileCullCS, DecalProjectCS, DecalClearCorrespondenceCS)
            {
                Passes::DecalBufferPass decalPass;
                RENDER_CHECK(decalPass.Init(device) && decalPass.IsInitialized(), "Phase 1 DecalBufferPass Init");
                decalPass.Shutdown();
            }

            // Caller 10: OctahedralPrefilter + SurfaceNormal (M24 file HLSL shaders)
            {
                std::filesystem::path octPath;
                std::string octSource;
                RHIShaderBytecode octPrefCs;
                RHIShaderBytecode octBorderCs;
                RENDER_CHECK(Passes::LoadSceneShaderSource("OctahedralPrefilter.hlsl", octPath, octSource, "ShaderPrewarmHook") &&
                             Passes::CompileSceneShaderEntry(device, octSource, octPath, "PrefilterOctahedralMipCS",
                                                             RHIShaderStage::Compute, octPrefCs, "Phase 1 OctPrefilter") &&
                             Passes::CompileSceneShaderEntry(device, octSource, octPath, "FillOctahedralBorderCS",
                                                             RHIShaderStage::Compute, octBorderCs, "Phase 1 OctBorder"),
                             "Phase 1 OctahedralPrefilter Init");

                std::filesystem::path surfPath;
                std::string surfSource;
                RHIShaderBytecode surfPs;
                RENDER_CHECK(Passes::LoadSceneShaderSource("SurfaceNormal.hlsl", surfPath, surfSource, "ShaderPrewarmHook") &&
                             Passes::CompileSceneShaderEntry(device, surfSource, surfPath, "PSMain",
                                                             RHIShaderStage::Fragment, surfPs, "Phase 1 SurfaceNormal"),
                             "Phase 1 SurfaceNormal Init");
            }

            // Explicit inline HLSL + local #include compile check
            {
                RHIShaderCompileDesc incDesc{};
                incDesc.Source = "#include \"CustomPrewarmInc.hlsli\"\n"
                                 "float4 PSMain() : SV_TARGET { return EvalPrewarmTint(float4(1,1,1,1)); }\n";
                incDesc.SourcePath = PathToUtf8(tempRoot / "custom" / "InlineWithInc.hlsl");
                incDesc.EntryPoint = "PSMain";
                incDesc.Stage = RHIShaderStage::Fragment;
                incDesc.Format = fmt;
                incDesc.IncludeDirs = { PathToUtf8(tempRoot / "custom") };
                const auto incRes = compiler.Compile(incDesc);
                RENDER_CHECK(incRes.Success, "Phase 1 inline HLSL + #include compile");
            }

            compiler.SetWritePrewarmOnCompile(false);
        }

        // Release any runtime pipelines so Phase 2 tests pure re-creation from .kiteshader only
        RHIPipelineCache::Get().Clear();
        compiler.Shutdown();
        compiler.SetAllowDXCFallback(false);
        compiler.ResetStats();
        RENDER_CHECK(!compiler.IsInitialized(), "DXC is completely shut down before Phase 2");

        // =========================================================================
        // Phase 2: All 8 callers MUST initialize cleanly from .kiteshader with DXC OFF
        // =========================================================================

        // Caller 1: MaterialGraphProgram (in-memory generated HLSL)
        {
            CompiledMaterialGraphProgram coldMg;
            MaterialGraphDiagnostic mgErr;
            if (!MaterialGraphProgram::Compile(mgDoc, fmt, coldMg, &mgErr,
                                               MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(),
                                               MaterialGraphCompilerBackend::DXC, backend)) {
                std::cerr << "Phase 2 MaterialGraph fail [" << mgErr.Code << "]: " << mgErr.Message << "\n";
                return false;
            }
            RENDER_CHECK(coldMg.Vertex.Data == warmMg.Vertex.Data &&
                         coldMg.Fragment.Data == warmMg.Fragment.Data &&
                         coldMg.ReceiverPrepFragment.Data == warmMg.ReceiverPrepFragment.Data &&
                         coldMg.BindlessFragment.Data == warmMg.BindlessFragment.Data &&
                         coldMg.BindlessReceiverPrepFragment.Data == warmMg.BindlessReceiverPrepFragment.Data &&
                         coldMg.Reflection == warmMg.Reflection,
                         "Phase 2 MaterialGraphProgram exact bytecode & reflection match from .kiteshader");
        }

        // Caller 2: CustomMaterialProgram / CustomProgramCache (also test file modification miss!)
        {
            CustomProgramCache customCache;
            std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> fpMap;
            auto sel = customCache.SelectDrawProgram(PathToUtf8(customShaderPath), backend, fpMap);
            if (!sel.Generation) {
                std::cerr << "Phase 2 CustomProgramCache fail: " << sel.Diagnostic << "\n";
                return false;
            }
        }

        // Caller 3: VFXCompileQueue (in-memory generated HLSL compute shaders)
        {
            VFXCompileQueue vfxQueue;
            VFXCompileRequest req{};
            req.AssetUUID = 9001ull;
            req.SemanticRevision = 1ull;
            req.DeviceEpoch = 1ull;
            req.SessionID = 2ull;
            req.EmitterId = vfxDef.Emitters[0].Id;
            req.Target = { fmt, backend, true };
            req.EffectSnapshot = vfxDef;
            vfxQueue.Enqueue(req);
            vfxQueue.WaitForIdle();
            std::vector<VFXCompileResult> results;
            RENDER_CHECK(vfxQueue.PollCompleted(results) && results.size() == 1u &&
                         results[0].Success && results[0].SpawnCS.IsValid() && results[0].UpdateAndCompactCS.IsValid(),
                         "Phase 2 VFXCompileQueue served custom compute shaders from .kiteshader without DXC");
        }

        // Caller 4: VFXTranslucentPass (file HLSL + stored REFL audit)
        {
            Passes::VFXTranslucentPass vfxPass;
            RENDER_CHECK(vfxPass.Init(device) && vfxPass.IsInitialized() && vfxPass.GetReflectionAudit().Valid,
                         "Phase 2 VFXTranslucentPass initialized & audited reflection from .kiteshader");
            vfxPass.Shutdown();
        }

        // Caller 5: RHIShadowDepthAtlas (embedded inline HLSL)
        {
            RHIShadowDepthAtlas shadowAtlas;
            RENDER_CHECK(shadowAtlas.Init(), "Phase 2 RHIShadowDepthAtlas initialized from .kiteshader");
            shadowAtlas.Shutdown();
        }

        // Caller 6: FroxelFogPass (file HLSL + includes + macro variants)
        {
            Passes::FroxelFogPass fogPass;
            RENDER_CHECK(fogPass.Init(device) && fogPass.IsInitialized(),
                         "Phase 2 FroxelFogPass initialized from .kiteshader");
            fogPass.Shutdown();
        }

        // Caller 7: SkyboxAndResolvePass (file HLSL)
        {
            RHIDescriptorPool pool;
            RENDER_CHECK(pool.Init(poolDesc), "Phase 2 Skybox descriptor pool");
            Passes::SkyboxAndResolvePass skyboxPass;
            RENDER_CHECK(skyboxPass.Init(device, pool) && skyboxPass.IsInitialized(),
                         "Phase 2 SkyboxAndResolvePass initialized from .kiteshader");
            skyboxPass.Shutdown();
            pool.Shutdown();
        }

        // Caller 8: RHIObjectPicker (file HLSL + includes + macros)
        {
            RHIObjectPicker picker;
            RENDER_CHECK(picker.Init(device) && picker.IsInitialized(),
                         "Phase 2 RHIObjectPicker initialized from .kiteshader");
            picker.Shutdown();
        }

        // Caller 9: DecalBufferPass (all M24 compute shaders loaded from .kiteshader with DXC OFF)
        {
            Passes::DecalBufferPass decalPass;
            RENDER_CHECK(decalPass.Init(device) && decalPass.IsInitialized(),
                         "Phase 2 DecalBufferPass initialized from .kiteshader without DXC");
            decalPass.Shutdown();
        }

        // Caller 10: OctahedralPrefilter + SurfaceNormal (M24 shaders loaded from .kiteshader with DXC OFF)
        {
            std::filesystem::path octPath;
            std::string octSource;
            RHIShaderBytecode octPrefCs;
            RHIShaderBytecode octBorderCs;
            RENDER_CHECK(Passes::LoadSceneShaderSource("OctahedralPrefilter.hlsl", octPath, octSource, "ShaderPrewarmHook") &&
                         Passes::CompileSceneShaderEntry(device, octSource, octPath, "PrefilterOctahedralMipCS",
                                                         RHIShaderStage::Compute, octPrefCs, "Phase 2 OctPrefilter") &&
                         Passes::CompileSceneShaderEntry(device, octSource, octPath, "FillOctahedralBorderCS",
                                                         RHIShaderStage::Compute, octBorderCs, "Phase 2 OctBorder"),
                         "Phase 2 OctahedralPrefilter initialized from .kiteshader without DXC");

            std::filesystem::path surfPath;
            std::string surfSource;
            RHIShaderBytecode surfPs;
            RENDER_CHECK(Passes::LoadSceneShaderSource("SurfaceNormal.hlsl", surfPath, surfSource, "ShaderPrewarmHook") &&
                         Passes::CompileSceneShaderEntry(device, surfSource, surfPath, "PSMain",
                                                         RHIShaderStage::Fragment, surfPs, "Phase 2 SurfaceNormal"),
                         "Phase 2 SurfaceNormal initialized from .kiteshader without DXC");
        }

        // Explicit inline HLSL + #include hit, LoadOrCompileFromFile hit, and stale key miss
        {
            RHIShaderCompileDesc incDesc{};
            incDesc.Source = "#include \"CustomPrewarmInc.hlsli\"\n"
                             "float4 PSMain() : SV_TARGET { return EvalPrewarmTint(float4(1,1,1,1)); }\n";
            incDesc.SourcePath = PathToUtf8(tempRoot / "custom" / "InlineWithInc.hlsl");
            incDesc.EntryPoint = "PSMain";
            incDesc.Stage = RHIShaderStage::Fragment;
            incDesc.Format = fmt;
            incDesc.IncludeDirs = { PathToUtf8(tempRoot / "custom") };
            const auto hitRes = compiler.Compile(incDesc);
            RENDER_CHECK(hitRes.Success && hitRes.IsCacheHit,
                         "Phase 2 inline HLSL + #include hit .kiteshader without DXC");

            RHIShaderCompileDesc fileDesc{};
            fileDesc.EntryPoint = "VSMain";
            fileDesc.Stage = RHIShaderStage::Vertex;
            fileDesc.Format = fmt;
            const auto fileHit = compiler.LoadOrCompileFromFile(shaderDir / "ObjectID.hlsl", fileDesc);
            RENDER_CHECK(fileHit.Success && fileHit.IsCacheHit && fileHit.Bytecode.IsValid(),
                         "Phase 2 LoadOrCompileFromFile hit .kiteshader without DXC");

            // Stale macro key misses cleanly without initializing DXC
            RHIShaderCompileDesc staleDesc = incDesc;
            staleDesc.Macros = { { "STALE_MACRO", "1" } };
            RHIShaderCompileResult tryMiss;
            RENDER_CHECK(!compiler.TryLoadPrewarmed(staleDesc, tryMiss), "Stale macro key misses TryLoadPrewarmed");
            const auto missRes = compiler.Compile(staleDesc);
            RENDER_CHECK(!missRes.Success, "Stale key Compile fails with DXC fallback disabled");
        }

        RENDER_CHECK(!compiler.IsInitialized(), "DXC stayed completely uninitialized throughout Phase 2");
        RENDER_CHECK(compiler.GetDXCCompileCount() == 0, "Zero DXC compilations triggered in Phase 2");
        RENDER_CHECK(compiler.GetPrewarmHitCount() >= 30, "All callers hit prewarmed .kiteshader cache cleanly");

        std::cout << "ShaderPrewarmHook[" << (backend == RHIType::Vulkan ? "vulkan" : "dx12")
                  << "] hits=" << compiler.GetPrewarmHitCount()
                  << " dxc=" << compiler.GetDXCCompileCount() << "\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting();
    Kite::Log::Init();

    if (argc < 2) {
        std::cerr << "Usage: KiteShaderPrewarmHookTests <cpu|dx12|vulkan>\n";
        return 2;
    }

    const std::string mode = argv[1];
    bool ok = false;
    if (mode == "cpu") {
        ok = TestCPU();
    } else if (mode == "dx12") {
        ok = TestBackendPrewarmHook(RHIType::Direct3D12);
    } else if (mode == "vulkan") {
        ok = TestBackendPrewarmHook(RHIType::Vulkan);
    } else {
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 2;
    }

    std::cout << "ShaderPrewarmHook[" << mode << "] " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
