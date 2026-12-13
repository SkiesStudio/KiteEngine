#if defined(_WIN32)
#include <Windows.h>
#endif

#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetImportCommon.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainMaterialAssetSync.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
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

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const char* stem) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (std::string("KiteM51Wave2_") + stem + "_" + std::to_string(stamp));
            std::error_code ec;
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        return f.good();
    }

    std::string HexEncode(std::string_view bytes) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2u);
        for (unsigned char b : bytes) {
            out.push_back(kHex[b >> 4u]);
            out.push_back(kHex[b & 0x0Fu]);
        }
        return out;
    }

    std::string MakePluginSectionName(std::string_view typeId) {
        return std::string("KitePlugin_") + HexEncode(typeId);
    }

    std::vector<std::string> MakePluginSectionLines(std::uint32_t schema,
                                                    bool required,
                                                    bool containsEntityRefs,
                                                    const std::string& payload) {
        return {
            "      Schema: " + std::to_string(schema),
            std::string("      Required: ") + (required ? "true" : "false"),
            std::string("      EntityReferences: ") + (containsEntityRefs ? "true" : "false"),
            "      Payload: " + HexEncode(payload)
        };
    }

    struct LoadedTerrainDll {
#if defined(_WIN32)
        HMODULE Handle = nullptr;
        PluginRuntime::NativePlugin Plugin;
        std::uint64_t Owner = 0ull;

        using FnDescriptor = const PluginRuntime::PluginDescriptor* (*)() noexcept;
        using FnStart = bool (*)(const PluginRuntime::PluginHostApi*) noexcept;
        using FnStop = void (*)() noexcept;

        static inline FnDescriptor s_Desc = nullptr;
        static inline FnStart s_Start = nullptr;
        static inline FnStop s_Stop = nullptr;

        static const char* CurrentBuildConfig() noexcept {
#if defined(_DEBUG)
            return "Debug";
#else
            return "Release";
#endif
        }

        bool Load(const char* utf8Path,
                  const char* sdkFp,
                  PluginServiceSession& session,
                  PluginRuntime::RegistrationRegistry& reg) {
            const int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
            if (wLen <= 0) return false;
            std::wstring wPath(static_cast<std::size_t>(wLen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, wPath.data(), wLen);
            Handle = LoadLibraryExW(wPath.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!Handle) return false;
            s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
            s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
            s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
            if (!s_Desc || !s_Start || !s_Stop) return false;

            PluginRuntime::StaticModule mod{};
            mod.Descriptor = []() noexcept -> const PluginRuntime::PluginDescriptor* { return s_Desc(); };
            mod.Start = [](const PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
            mod.Stop = []() noexcept { s_Stop(); };

            PluginRuntime::LoadRequest req{};
            req.Expected.PluginId = "kite.terrain";
            req.Expected.ModuleName = "TerrainRuntime";
            req.Expected.Kind = Plugin::ModuleKind::Runtime;
            req.Expected.Product = Plugin::ProductKind::Runtime;
            req.Expected.Configuration = CurrentBuildConfig();
            req.Expected.SdkFingerprint = sdkFp;
            req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
            session.Attach(req);

            std::string diag;
            if (!Plugin.LoadStatic(req, mod, reg, diag)) {
                std::cerr << "[FAIL] Load TerrainRuntime static plugin failed: " << diag << "\n";
                return false;
            }
            Owner = Plugin.GetHostApi()->owner_id;
            return true;
        }

        template <typename Fn>
        Fn Resolve(const char* name) const {
            return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
        }

        void Unload() {
            if (Owner != 0ull) {
                Plugin.Stop();
                Owner = 0ull;
            }
            if (Handle) {
                FreeLibrary(Handle);
                Handle = nullptr;
            }
        }

        ~LoadedTerrainDll() { Unload(); }
#endif
    };

    MaterialGraphDocument BuildTerrainVirtualSplatDispDoc(float dispMag = 0.22f,
                                                         float indirectionSize = 1.0f,
                                                         float atlasRes = 32.0f) {
        MaterialGraphDocument vDoc = MaterialGraph::Create("M51_VirtualTerrainDisp");
        const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        if (surfaceDef && !surfaceDef->Signatures.empty()) {
            vDoc.Nodes.front().Inputs.clear();
            const auto* bestSig = &surfaceDef->Signatures.front();
            for (const auto& sig : surfaceDef->Signatures) {
                bool hasDisp = false;
                for (const auto& inp : sig.Inputs) {
                    if (inp.Name == "Displacement") { hasDisp = true; break; }
                }
                if (hasDisp) { bestSig = &sig; break; }
            }
            for (const auto& pin : bestSig->Inputs) {
                vDoc.Nodes.front().Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
            }
        }
        const uint64_t outId = vDoc.Nodes.front().ID;
        MaterialGraphNode uvN{};
        uvN.ID = 2u; uvN.Type = "InputUV";
        uvN.Outputs.push_back({ "uv", MaterialValueType::Float2 });
        MaterialGraphNode tcN{};
        tcN.ID = 3u; tcN.Type = "Constant";
        tcN.Properties.push_back({ "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } } } });
        tcN.Outputs.push_back({ "value", MaterialValueType::Float2 });
        MaterialGraphNode magN{};
        magN.ID = 4u; magN.Type = "Constant";
        magN.Properties.push_back({ "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float, { dispMag } } } });
        magN.Outputs.push_back({ "value", MaterialValueType::Float });

        const auto* tvDef = MaterialNodeRegistry::Builtins().Find("TerrainVirtualSplatBlend");
        if (tvDef && !tvDef->Signatures.empty()) {
            MaterialGraphNode tvNode{};
            tvNode.ID = 5u; tvNode.Type = "TerrainVirtualSplatBlend";
            for (const auto& inp : tvDef->Signatures[0].Inputs) {
                MaterialGraphPin pin{ inp.Name, *inp.Type, inp.Default, {} };
                if (inp.Name == "indirectionSize" && pin.Default) {
                    pin.Default->Components = { indirectionSize, indirectionSize };
                } else if (inp.Name == "atlasParams" && pin.Default) {
                    pin.Default->Components = { 1.0f, 1.0f, atlasRes, 1.0f };
                } else if (inp.Name == "layerCount" && pin.Default) {
                    pin.Default->Components = { 1.0f };
                } else if (inp.Name == "layerTiling0" && pin.Default) {
                    pin.Default->Components = { 0.5f, 0.5f, 0.5f, 0.5f };
                }
                tvNode.Inputs.push_back(std::move(pin));
            }
            for (const auto& o : tvDef->Signatures[0].Outputs) {
                tvNode.Outputs.push_back(MaterialGraphPin{ o.Name, *o.Type, o.Default, {} });
            }
            vDoc.Nodes.push_back(uvN);
            vDoc.Nodes.push_back(tcN);
            vDoc.Nodes.push_back(magN);
            vDoc.Nodes.push_back(tvNode);
            vDoc.Connections.push_back({ { 2u, "uv" }, { 5u, "uv" }, {} });
            vDoc.Connections.push_back({ { 3u, "value" }, { 5u, "tileCoord" }, {} });
            vDoc.Connections.push_back({ { 5u, "baseColor" }, { outId, "BaseColor" }, {} });
            vDoc.Connections.push_back({ { 5u, "normal" }, { outId, "Normal" }, {} });
            vDoc.Connections.push_back({ { 5u, "roughness" }, { outId, "Roughness" }, {} });
            vDoc.Connections.push_back({ { 5u, "metallic" }, { outId, "Metallic" }, {} });
            vDoc.Connections.push_back({ { 5u, "ao" }, { outId, "AO" }, {} });
            vDoc.Connections.push_back({ { 5u, "height" }, { outId, "Displacement" }, {} });
            vDoc.Connections.push_back({ { 4u, "value" }, { outId, "DisplacementMagnitude" }, {} });
        }
        return vDoc;
    }

    // -------------------------------------------------------------------------
    // CPU Checks (C51-06, C51-07, C51-08)
    // -------------------------------------------------------------------------
    bool TestTerrainSplatDisplacementGraphLowering() {
        bool ok = true;
        auto& shaderLib = RHIShaderLibrary::Get();
        shaderLib.SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        auto& compiler = RHIShaderCompiler::Get();
        ok &= Check(compiler.IsInitialized() || compiler.Init(), "Init RHIShaderCompiler");

        // 1. Built-in M_TerrainSplat includes TerrainSplatBlend::height -> PBRMasterOutput::Displacement
        const MaterialGraphDocument* terrainDoc = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kTerrainSplat);
        ok &= Check(terrainDoc != nullptr, "Find builtin M_TerrainSplat");
        if (terrainDoc) {
            MaterialHLSLSource hlsl{};
            MaterialGraphDiagnostic diag{};
            const bool lowerOk = MaterialGraphHLSL::Lower(*terrainDoc, hlsl, &diag);
            ok &= Check(lowerOk,
                        "MaterialGraphHLSL::Lower(M_TerrainSplat) must succeed: " + diag.Message);
            ok &= Check(hlsl.UsesDisplacement && !hlsl.DisplacementFunction.empty() &&
                        hlsl.DisplacementFunction.find("KiteEvaluateDisplacement") != std::string::npos,
                        "M_TerrainSplat must lower KiteEvaluateDisplacement via TerrainSplatBlend::height");
            ok &= Check(hlsl.DisplacementFunction.find("SampleLevel") != std::string::npos &&
                        hlsl.DisplacementFunction.find("ddx(") == std::string::npos,
                        "M_TerrainSplat Displacement must be gradient-free (.SampleLevel)");

            MaterialHLSLSource unusedCompute{};
            MaterialGraphBindlessEligibility elig{};
            MaterialGraphDiagnostic cDiag{};
            ok &= Check(!MaterialGraphHLSL::LowerBindlessCompute(*terrainDoc, unusedCompute, &elig, &cDiag) && !elig.Eligible,
                        "M_TerrainSplat (Texture2DArray) must cleanly report ForwardOpaquePass path for VisCompute");

            if (lowerOk) {
                for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                    CompiledMaterialGraphProgram prog{};
                    MaterialGraphDiagnostic pDiag{};
                    const bool compOk = MaterialGraphProgram::Compile(*terrainDoc, fmt, prog, &pDiag);
                    ok &= Check(compOk && prog.Fragment.IsValid() && prog.Graph.UsesDisplacement,
                                std::string("Compile M_TerrainSplat+Displacement (") +
                                (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + pDiag.Message);
                }
            }
        }

        // 2. TerrainVirtualSplatBlend with height output wired -> PBRMasterOutput::Displacement
        {
            const MaterialGraphDocument vDoc = BuildTerrainVirtualSplatDispDoc(0.22f);
            const auto* tvDef = MaterialNodeRegistry::Builtins().Find("TerrainVirtualSplatBlend");
            ok &= Check(tvDef != nullptr && tvDef->Signatures.size() >= 2u, "TerrainVirtualSplatBlend has Signatures[0..1]");
            if (tvDef) {
                MaterialHLSLSource vHlsl{}, vCompute{};
                MaterialGraphDiagnostic vDiag{}, vCompDiag{};
                const bool vLowerOk = MaterialGraphHLSL::Lower(vDoc, vHlsl, &vDiag);
                ok &= Check(vLowerOk &&
                            vHlsl.UsesDisplacement &&
                            std::abs(vHlsl.DisplacementMagnitudeHint - 0.22f) < 1e-4f,
                            "TerrainVirtualSplatBlend height -> Displacement must lower: " + vDiag.Message);
                const bool vCompOk = MaterialGraphHLSL::LowerBindlessCompute(vDoc, vCompute, nullptr, &vCompDiag);
                ok &= Check(vCompOk && vCompute.UsesDisplacement &&
                            vCompute.DisplacementFunction.find("SampleLevel") != std::string::npos,
                            "TerrainVirtualSplatBlend compute Displacement must lower: " + vCompDiag.Message);
                for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                    CompiledMaterialGraphProgram vProg{};
                    MaterialGraphDiagnostic vProgDiag{};
                    const bool vProgOk = MaterialGraphProgram::Compile(vDoc, fmt, vProg, &vProgDiag);
                    ok &= Check(vProgOk && vProg.VisMaterialEvalEligibility.Eligible &&
                                vProg.VisMaterialEvalCS.IsValid() && vProg.VisMaterialEvalLayoutHash32 != 0u,
                                std::string("TerrainVirtualSplatBlend VisMaterialEval (") +
                                (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") +
                                ") must be eligible: diag=" + vProgDiag.Message +
                                " reason=" + vProg.VisMaterialEvalEligibility.Reason);
                }
            }
        }

        // 3. VisBufferTessellateDice.hlsl DXIL + SPIR-V compute compile (Image & BufferFallback)
        {
            LoadedShaderSource tessTpl;
            std::string loadErr;
            ok &= Check(shaderLib.LoadShader("VisBufferTessellateDice.hlsl", tessTpl, &loadErr),
                        "Load VisBufferTessellateDice.hlsl: " + loadErr);
            if (ok) {
                for (bool bufFallback : { false, true }) {
                    for (auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                        RHIShaderCompileDesc cd{};
                        cd.Source = tessTpl.Source;
                        cd.SourcePath = "VisBufferTessellateDice.hlsl";
                        cd.IncludeDirs = tessTpl.IncludeDirs;
                        cd.EntryPoint = "CSVisBufferTessellateDice";
                        cd.Stage = RHIShaderStage::Compute;
                        cd.Format = fmt;
                        cd.ShaderModel = "6_6";
                        cd.HLSLVersion = "2021";
                        cd.EnableVulkanDXLayout = true;
                        cd.VulkanTargetEnv = "vulkan1.3";
                        if (bufFallback) cd.Macros.push_back({ "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" });
                        const auto res = compiler.Compile(cd);
                        ok &= Check(res.Success && res.Bytecode.IsValid(),
                                    std::string("Compile VisBufferTessellateDice (") +
                                    (bufFallback ? "Buf," : "Img,") +
                                    (fmt == RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + res.ErrorMessage);
                    }
                }
            }
        }

        compiler.Shutdown();
        return ok;
    }

    bool TestTerrainSerializationAndLiveMaterialSync() {
        bool ok = true;

        // 1. NativeTerrain text round-trip + legacy fallback + KTDC binary round-trip
        {
            KiteTerrain::NativeTerrain t{};
            t.Width = 65u;
            t.Depth = 65u;
            t.ChunkSize = 33u;
            t.Spacing = 2.0f;
            t.EnsureRuntimeStorage(true);
            t.Layers.resize(2u);
            t.Layers[0].Name = "CobbleLinked";
            t.Layers[0].MaterialPath = "materials/Cobble.kiteasset";
            t.Layers[0].SyncFromMaterialAsset = true;
            t.Layers[0].NormalStrength = 1.35f;
            t.Layers[0].HeightScale = 0.07f;
            t.Layers[0].DisplacementMagnitude = 0.16f;
            t.Layers[0].DisplacementCenter = 0.42f;
            t.Layers[0].ReliefMode = 2u;
            t.Layers[0].HeightPath = "textures/cobble_H.png";
            t.Layers[0].DetailNormalPath = "textures/cobble_DN.png";
            t.Layers[1].Name = "OverrideLocal";
            t.Layers[1].SyncFromMaterialAsset = false;

            const std::string serialized = t.Write();
            ok &= Check(serialized.find("m51layer=") != std::string::npos,
                        "NativeTerrain::Write must serialize m51layer= metadata");

            KiteTerrain::NativeTerrain parsed{};
            ok &= Check(parsed.Read(serialized) &&
                        parsed.Layers.size() == 2u &&
                        parsed.Layers[0].MaterialPath == "materials/Cobble.kiteasset" &&
                        parsed.Layers[0].SyncFromMaterialAsset &&
                        std::abs(parsed.Layers[0].DisplacementMagnitude - 0.16f) < 1e-4f &&
                        std::abs(parsed.Layers[0].HeightScale - 0.07f) < 1e-4f &&
                        parsed.Layers[0].ReliefMode == 2u &&
                        parsed.Layers[0].HeightPath == "textures/cobble_H.png" &&
                        parsed.Layers[0].DetailNormalPath == "textures/cobble_DN.png" &&
                        !parsed.Layers[1].SyncFromMaterialAsset,
                        "NativeTerrain::Read must round-trip M51 layer sync & relief metadata");

            std::vector<uint8_t> ktdcBytes;
            ok &= Check(KiteTerrain::TerrainContainer::SerializeToBytes(t, nullptr, 0ull, ktdcBytes) && !ktdcBytes.empty(),
                        "Serialize KTDC v3 with M51L section");
            KiteTerrain::NativeTerrain ktdcParsed{};
            ok &= Check(KiteTerrain::TerrainContainer::DeserializeFromBytes(ktdcBytes.data(), ktdcBytes.size(), nullptr, 0ull, ktdcParsed) &&
                        ktdcParsed.Layers.size() == 2u &&
                        ktdcParsed.Layers[0].MaterialPath == "materials/Cobble.kiteasset" &&
                        std::abs(ktdcParsed.Layers[0].DisplacementMagnitude - 0.16f) < 1e-4f &&
                        ktdcParsed.Layers[0].HeightPath == "textures/cobble_H.png",
                        "KTDC DeserializeFromBytes must preserve M51L linked material & relief fields");
        }

        // 2. SceneExtraction M_TerrainSplat ParameterRef 0 vs ScalarOverride
        {
            Scene testScene;
            Entity e = testScene.CreateEntity("TerrainTestMat");
            e.AddComponent<TransformComponent>();
            e.AddComponent<MeshInstance3D>("builtin://plane", 0, 1.0f, glm::vec4(1.0f), glm::vec4(1.0f));
            auto& mc = e.AddComponent<MaterialComponent>();
            mc.UseMaterialGraph = true;
            mc.AssetPath = BuiltinMasterMaterials::kTerrainSplat;
            const RenderWorld rwDefault = ExtractRenderWorld(testScene);
            ok &= Check(!rwDefault.Meshes.empty() && !rwDefault.GetMaterialRecord(rwDefault.Meshes[0]).UsesDisplacement,
                        "M_TerrainSplat default DisplacementMagnitude=0 must leave UsesDisplacement=false");

            mc.GraphInstance.Overrides["DisplacementMagnitude"] = MaterialValue{ MaterialValueType::Float, { 0.18f } };
            const RenderWorld rwOver = ExtractRenderWorld(testScene);
            ok &= Check(!rwOver.Meshes.empty() &&
                        rwOver.GetMaterialRecord(rwOver.Meshes[0]).UsesDisplacement &&
                        std::abs(rwOver.GetMaterialRecord(rwOver.Meshes[0]).MaxDisplacementExtent - 0.18f) < 1e-4f,
                        "M_TerrainSplat DisplacementMagnitude override > 0 must enable UsesDisplacement");
        }

        // 3. TerrainRuntime Plugin + Live .kiteasset Hot-Reload & SeparateMaps ORM.a Packing
        {
            ScopedTempDir tmp("Sync");
            const std::filesystem::path assetsDir = tmp.Root / "assets";
            std::string imgErr;
            std::vector<uint8_t> green(16u * 16u * 4u), red(16u * 16u * 4u), ao(16u * 16u * 4u), hgt(16u * 16u * 4u);
            for (size_t p = 0u; p < 16u * 16u; ++p) {
                green[p * 4u + 0u] = 40u; green[p * 4u + 1u] = 200u; green[p * 4u + 2u] = 50u; green[p * 4u + 3u] = 255u;
                red[p * 4u + 0u] = 220u; red[p * 4u + 1u] = 75u; red[p * 4u + 2u] = 40u; red[p * 4u + 3u] = 255u;
                ao[p * 4u + 0u] = 210u; ao[p * 4u + 1u] = 210u; ao[p * 4u + 2u] = 210u; ao[p * 4u + 3u] = 255u;
                hgt[p * 4u + 0u] = 160u; hgt[p * 4u + 1u] = 160u; hgt[p * 4u + 2u] = 160u; hgt[p * 4u + 3u] = 255u;
            }
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/alb_green.png", 16u, 16u, green, imgErr) &&
                        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/alb_red.png", 16u, 16u, red, imgErr) &&
                        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/sep_ao.png", 16u, 16u, ao, imgErr) &&
                        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/sep_h.png", 16u, 16u, hgt, imgErr),
                        "Write synthetic PNG textures: " + imgErr);

            const std::string matV1 =
                "Material {\n"
                "  Name: \"M51_Moss\"\n"
                "  TextureMode: \"SeparateMaps\"\n"
                "  AlbedoMap: \"textures/alb_green.png\"\n"
                "  AOMap: \"textures/sep_ao.png\"\n"
                "  HeightMap: \"textures/sep_h.png\"\n"
                "  UseAlbedoMap: true\n"
                "  UseAOMap: true\n"
                "  UseHeightMap: true\n"
                "  Roughness: 0.72\n"
                "  UVTiling: [2.0, 2.0]\n"
                "  HeightScale: 0.06\n"
                "  DisplacementMagnitude: 0.14\n"
                "  DisplacementCenter: 0.35\n"
                "  ReliefMode: \"NaniteTessellation\"\n"
                "}\n";
            ok &= Check(WriteTextFile(assetsDir / "materials/M51_Moss.kiteasset", matV1), "Write M51_Moss.kiteasset");

            const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(assetsDir);

            RegisterCoreEngineSubsystems();
            std::string initErr;
            ok &= Check(EngineSubsystemRegistry::Get().InitAll(&initErr), "EngineSubsystemRegistry::InitAll: " + initErr);
            if (ok) {
                PluginRuntime::RegistrationRegistry reg;
                PluginServiceSession session(reg);
                std::string bindErr;
                ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind: " + bindErr);

                LoadedTerrainDll terrainDll;
                ok &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                            "Load KiteTestTerrainRuntimeDll");

                auto fnSetMatAsset = terrainDll.Resolve<bool (*)(void*, uint32_t, const char*, bool) noexcept>("kite_terrain_set_layer_material_asset");
                auto fnGetMatAsset = terrainDll.Resolve<bool (*)(const void*, uint32_t, char*, uint32_t, bool*) noexcept>("kite_terrain_get_layer_material_asset");
                auto fnSyncLinked = terrainDll.Resolve<bool (*)(void*, bool) noexcept>("kite_terrain_sync_linked_materials");
                auto fnGetLayerMat = terrainDll.Resolve<bool (*)(const void*, uint32_t, char*, uint32_t, char*, uint32_t,
                                                                 char*, uint32_t, char*, uint32_t, char*, uint32_t,
                                                                 float*, float*, float*, float*) noexcept>("kite_terrain_get_layer_material");
                ok &= Check(fnSetMatAsset && fnGetMatAsset && fnSyncLinked && fnGetLayerMat,
                            "Resolve M51 TerrainRuntime CAPI material asset sync symbols");

                const auto* hostApi = terrainDll.Plugin.GetHostApi();
                const auto* assetIO = (hostApi && hostApi->get_service)
                    ? static_cast<const SDK::AssetIOService*>(
                          hostApi->get_service(hostApi->user_data, SDK::AssetIOServiceId, sizeof(SDK::AssetIOService)))
                    : nullptr;
                ok &= Check(assetIO != nullptr, "Resolve AssetIOService from PluginServiceSession");
                if (assetIO) {
                    KiteTerrain::ResolvedTerrainMaterialAsset packedRes{};
                    std::string rErr;
                    ok &= Check(KiteTerrain::ResolveMaterialAssetForTerrainLayer(
                                    assetIO, terrainDll.Owner, "materials/M51_Moss.kiteasset", true, packedRes, rErr),
                                "ResolveMaterialAssetForTerrainLayer(writePackedOrmPng=true) failed: " + rErr);
                    ok &= Check(packedRes.PackedGeneratedOrm && !packedRes.OrmPath.empty() &&
                                std::filesystem::exists(assetsDir / packedRes.OrmPath) &&
                                packedRes.PackOrmHeightInAlpha &&
                                std::abs(packedRes.TilingScale - 0.5f) < 1e-4f &&
                                std::abs(packedRes.DisplacementMagnitude - 0.14f) < 1e-4f,
                                "SeparateMaps material must pack ORM+Height into PNG and populate relief scalars");
                }

                {
                    PhysicsScene phys{};
                    Scene scene;
                    Entity terrEnt = scene.CreateEntity("SyncedTerrain");
                    terrEnt.AddComponent<TransformComponent>();
                    KiteTerrain::NativeTerrain init{};
                    init.Width = 33u; init.Depth = 33u; init.ChunkSize = 33u; init.Spacing = 2.0f;
                    init.EnsureRuntimeStorage(true);
                    ok &= Check(scene.DeserializeExtension(terrEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                           MakePluginSectionLines(2u, true, false, init.Write())),
                                "Attach terrain entity for hot-reload check");
                    scene.OnRuntimeStart(&phys);
                    void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
                        KiteRuntimeHost_GetV1()->User, terrainDll.Owner,
                        { scene.GetInstanceId(), static_cast<uint64_t>(terrEnt.GetUUID()) }, "kite.terrain/Terrain");
                    ok &= Check(tComp != nullptr, "Resolve terrain component pointer");
                    if (tComp && fnSetMatAsset && fnGetLayerMat && fnGetMatAsset && fnSyncLinked) {
                        ok &= Check(fnSetMatAsset(tComp, 0u, "materials/M51_Moss.kiteasset", true),
                                    "Link Layer 0 -> materials/M51_Moss.kiteasset");
                        char alb[256]{}, matPath[256]{};
                        float tile = 0.0f, rgh = 0.0f;
                        bool syncFlag = false;
                        ok &= Check(fnGetLayerMat(tComp, 0u, nullptr, 0u, nullptr, 0u, alb, sizeof(alb), nullptr, 0u, nullptr, 0u, nullptr, &tile, &rgh, nullptr) &&
                                    fnGetMatAsset(tComp, 0u, matPath, sizeof(matPath), &syncFlag),
                                    "Read back synced layer material");
                        ok &= Check(std::string(alb) == "textures/alb_green.png" &&
                                    std::string(matPath) == "materials/M51_Moss.kiteasset" &&
                                    syncFlag && std::abs(tile - 0.5f) < 1e-4f && std::abs(rgh - 0.72f) < 1e-4f,
                                    "Layer 0 initial sync values match M51_Moss.kiteasset");

                        // Mutate .kiteasset and verify hot-reload sync detects & updates immediately
                        const std::string matV2 =
                            "Material {\n"
                            "  Name: \"M51_Moss\"\n"
                            "  TextureMode: \"SeparateMaps\"\n"
                            "  AlbedoMap: \"textures/alb_red.png\"\n"
                            "  AOMap: \"textures/sep_ao.png\"\n"
                            "  HeightMap: \"textures/sep_h.png\"\n"
                            "  UseAlbedoMap: true\n"
                            "  UseAOMap: true\n"
                            "  UseHeightMap: true\n"
                            "  Roughness: 0.35\n"
                            "  UVTiling: [4.0, 4.0]\n"
                            "}\n";
                        ok &= Check(WriteTextFile(assetsDir / "materials/M51_Moss.kiteasset", matV2), "Hot-reload overwrite M51_Moss.kiteasset");
                        ok &= Check(fnSyncLinked(tComp, false), "kite_terrain_sync_linked_materials must detect .kiteasset hash change");
                        ok &= Check(fnGetLayerMat(tComp, 0u, nullptr, 0u, nullptr, 0u, alb, sizeof(alb), nullptr, 0u, nullptr, 0u, nullptr, &tile, &rgh, nullptr) &&
                                    std::string(alb) == "textures/alb_red.png" &&
                                    std::abs(tile - 1.0f) < 1e-4f && std::abs(rgh - 0.35f) < 1e-4f,
                                    "Layer 0 updated automatically to alb_red.png, tiling=1.0, roughness=0.35 after hot-reload");
                    }
                    scene.OnRuntimeStop();
                }

                terrainDll.Unload();
                session.Stop();
            }
            EngineSubsystemRegistry::Get().ShutdownAll();
            FileSystem::SetAssetDirectory(prevAssetDir);
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: M51 Tessellation Graph Lowering & Terrain Material Hot-Reload Sync\n";
        return ok;
    }

} // namespace

bool RunM51TessellationAndTerrainSyncGPUChecks();
bool RunM52TessellationBudgetGPUChecks();

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    bool runM52Budget = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") runGpu = false;
        else if (std::string_view(argv[i]) == "--gpu") runCpu = false;
        else if (std::string_view(argv[i]) == "--m52-budget") {
            runCpu = false;
            runGpu = false;
            runM52Budget = true;
        }
    }

    bool ok = true;
    if (runCpu) {
        ok &= TestTerrainSplatDisplacementGraphLowering();
        ok &= TestTerrainSerializationAndLiveMaterialSync();
    }
    if (runGpu) {
        ok &= RunM51TessellationAndTerrainSyncGPUChecks();
    }
    if (runM52Budget) {
        ok &= RunM52TessellationBudgetGPUChecks();
    }
    std::cout << (ok ? "[PASS]" : "[FAIL]") << " KiteM51TessellationAndTerrainSyncTests\n";
    return ok ? 0 : 1;
}
