#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ProceduralVirtualGeometryRegistry.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/StaticRTFallbackProxy.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualSplatPagePool.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedJobSystemGuard {
        bool ShutdownOnExit = false;
        ~ScopedJobSystemGuard() {
            if (ShutdownOnExit && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    };

    struct ScopedSceneRenderer {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer Ren;
        ~ScopedSceneRenderer() {
            if (Dev && Dev->IsInitialized()) {
                Dev->WaitIdle();
            }
            Ren.Shutdown();
        }
    };

    struct CookedScorecardAsset {
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        VirtualGeometryPageData VPAG;
        StaticRTFallbackProxyData RTProxy;
        std::vector<uint8_t> KitebinBytes;
        std::vector<uint8_t> CBVHBlob;
        std::filesystem::path KitebinPath;
    };

    KiteMeshSource MakeWavyGridSource(uint32_t gridN, float extentM, float waveAmp, const char* name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);
        for (uint32_t j = 0u; j <= gridN; ++j) {
            const float v = static_cast<float>(j) / static_cast<float>(gridN);
            const float pz = (v - 0.5f) * extentM;
            for (uint32_t i = 0u; i <= gridN; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(gridN);
                const float px = (u - 0.5f) * extentM;
                const size_t idx = static_cast<size_t>(j) * stride + i;
                const float wy = waveAmp * std::sin(px * 0.8f) * std::cos(pz * 0.8f);
                const float dYdx = waveAmp * 0.8f * std::cos(px * 0.8f) * std::cos(pz * 0.8f);
                const float dYdz = -waveAmp * 0.8f * std::sin(px * 0.8f) * std::sin(pz * 0.8f);
                src.Vertices[idx] = { px, wy, pz };
                src.Normals[idx] = glm::normalize(glm::vec3(-dYdx, 1.0f, -dYdz));
                src.UVs[idx] = { u * 2.0f, v * 2.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t j = 0u; j < gridN; ++j) {
            for (uint32_t i = 0u; i < gridN; ++i) {
                const uint32_t i00 = j * stride + i;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i01, i10, i10, i01, i11 });
            }
        }
        src.BoundingSize = { extentM, std::max(waveAmp * 2.0f, 0.25f), extentM };
        src.HalfExtent = src.BoundingSize * 0.5f;
        return src;
    }

    bool CookScorecardAsset(KiteMeshSource src,
                            bool generateVPAG,
                            bool generateRTProxy,
                            uint32_t maxProxyTris,
                            const std::filesystem::path& outPath,
                            CookedScorecardAsset& outAsset) {
        outAsset.Source = std::move(src);
        GeometryCookRequest req{};
        req.VPAGProfile.AllowSmallTestPageBudget = true;
        req.VPAGProfile.TargetPageBytes = 16u * 1024u;
        req.VPAGProfile.MaxPageBytes = 32u * 1024u;
        req.VPAGProfile.CompressStreamingPages = true;
        req.GenerateRTFallbackProxy = generateRTProxy;
        req.RTProxyProfile.TargetTriangleRatio = 0.08f;
        req.RTProxyProfile.MaxTriangleCount = maxProxyTris;

        std::string cookErr;
        if (!Check(GeometryCooker::CookStaticMeshBinary(
                       outAsset.Source, SHA256Digest{}, req,
                       true, outAsset.KitebinBytes, cookErr, &outAsset.LODChain,
                       true, &outAsset.Meshlets,
                       true, &outAsset.ClusterDAG,
                       generateVPAG, generateVPAG ? &outAsset.VPAG : nullptr,
                       generateRTProxy ? &outAsset.RTProxy : nullptr),
                   "CookStaticMeshBinary failed for " + outAsset.Source.Name + ": " + cookErr)) {
            return false;
        }
        std::string cbvhErr;
        if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(outAsset.ClusterDAG, outAsset.CBVHBlob, &cbvhErr, true),
                   "PackGPUBVHBlob failed: " + cbvhErr)) {
            return false;
        }
        if (!outPath.empty()) {
            std::filesystem::create_directories(outPath.parent_path());
            std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
            if (!Check(ofs.is_open(), "Failed opening output kitebin path: " + outPath.string())) {
                return false;
            }
            ofs.write(reinterpret_cast<const char*>(outAsset.KitebinBytes.data()),
                      static_cast<std::streamsize>(outAsset.KitebinBytes.size()));
            ofs.flush();
            outAsset.KitebinPath = outPath;
        }
        return true;
    }

    MaterialGraphDocument MakeDisplacementGraph(bool validLODSampler, float magnitude) {
        MaterialGraphDocument doc = MaterialGraph::Create(validLODSampler ? "ValidDispMat" : "InvalidDispMat");
        const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        if (surfaceDef && !surfaceDef->Signatures.empty()) {
            doc.Nodes.front().Inputs.clear();
            for (const auto& pin : surfaceDef->Signatures.back().Inputs) {
                doc.Nodes.front().Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
            }
        }
        const uint64_t outId = doc.Nodes.front().ID;

        MaterialGraphNode uvNode{};
        uvNode.ID = 10u;
        uvNode.Type = "InputUV";
        uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2 });

        MaterialGraphNode texNode{};
        texNode.ID = 11u;
        texNode.Type = validLODSampler ? "SampleTexture2DLOD" : "SampleTexture2D";
        texNode.Properties = {
            { "texturePath", MaterialNodePropertyValue{ std::string("textures/height_test.png") } },
            { "colorSpace", MaterialNodePropertyValue{ std::string("Linear") } },
            { "sampler", MaterialNodePropertyValue{ std::string("LinearRepeat") } },
            { "fallback", MaterialNodePropertyValue{ std::string("White") } }
        };
        texNode.Inputs.push_back(MaterialGraphPin{ "uv", MaterialValueType::Float2, std::nullopt, {} });
        if (validLODSampler) {
            texNode.Inputs.push_back(MaterialGraphPin{ "lod", MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { 0.0f } }, {} });
        }
        texNode.Outputs.push_back({ "rgba", MaterialValueType::Float4 });
        texNode.Outputs.push_back({ "rgb", MaterialValueType::Float3 });
        texNode.Outputs.push_back({ "a", MaterialValueType::Float });

        MaterialGraphNode magNode{};
        magNode.ID = 12u;
        magNode.Type = "Constant";
        magNode.Properties = {
            { "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float, { magnitude } } } }
        };
        magNode.Outputs.push_back({ "value", MaterialValueType::Float });

        MaterialGraphNode centerNode{};
        centerNode.ID = 13u;
        centerNode.Type = "Constant";
        centerNode.Properties = {
            { "value", MaterialNodePropertyValue{ MaterialValue{ MaterialValueType::Float, { 0.5f } } } }
        };
        centerNode.Outputs.push_back({ "value", MaterialValueType::Float });

        doc.Nodes.push_back(uvNode);
        doc.Nodes.push_back(texNode);
        doc.Nodes.push_back(magNode);
        doc.Nodes.push_back(centerNode);

        doc.Connections.push_back({ { 10u, "uv" }, { 11u, "uv" }, {} });
        doc.Connections.push_back({ { 11u, "a" }, { outId, "Displacement" }, {} });
        doc.Connections.push_back({ { 12u, "value" }, { outId, "DisplacementMagnitude" }, {} });
        doc.Connections.push_back({ { 13u, "value" }, { outId, "DisplacementCenter" }, {} });
        return doc;
    }

    // -------------------------------------------------------------------------
    // CPU Checks (C44-10, C44-11)
    // -------------------------------------------------------------------------
    bool TestDisplacementMaterialGraphLowering() {
        bool ok = true;

        const MaterialGraphDocument validDoc = MakeDisplacementGraph(true, 0.35f);
        MaterialHLSLSource validHLSL{};
        MaterialGraphBindlessEligibility validElig{};
        MaterialGraphDiagnostic validDiag{};
        ok &= Check(MaterialGraphHLSL::LowerBindlessCompute(validDoc, validHLSL, &validElig, &validDiag) && validElig.Eligible,
                    "Valid SampleTexture2DLOD Displacement graph must lower: " +
                    (!validElig.Reason.empty() ? validElig.Reason : validDiag.Message));
        ok &= Check(validHLSL.UsesDisplacement && !validHLSL.DisplacementFunction.empty(),
                    "Lowered Displacement graph must populate UsesDisplacement & DisplacementFunction");
        ok &= Check(std::abs(validHLSL.DisplacementMagnitudeHint - 0.35f) < 1e-4f &&
                    std::abs(validHLSL.DisplacementCenterHint - 0.5f) < 1e-4f,
                    "Lowered Displacement hints mismatch (mag=" + std::to_string(validHLSL.DisplacementMagnitudeHint) + ")");

        const MaterialGraphDocument badDoc = MakeDisplacementGraph(false, 0.35f);
        MaterialHLSLSource badHLSL{};
        MaterialGraphBindlessEligibility badElig{};
        MaterialGraphDiagnostic badDiag{};
        const bool badAllowed = MaterialGraphHLSL::LowerBindlessCompute(badDoc, badHLSL, &badElig, &badDiag) && badElig.Eligible;
        ok &= Check(!badAllowed,
                    "SampleTexture2D (implicit derivatives) in Displacement subgraph must be rejected");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: MaterialGraph Displacement pins & compute lowering\n";
        return ok;
    }

    bool TestRTFallbackProxyRoundTripAndFallback() {
        bool ok = true;
        KiteMeshSource src = MakeWavyGridSource(32u, 8.0f, 0.4f, "M44RTProxyGrid"); // 2,048 tris
        CookedScorecardAsset cooked{};
        ok &= CookScorecardAsset(src, true, true, 256u, {}, cooked);
        if (!ok) return false;

        KiteMeshSource decoded{};
        KiteBinaryLoadDiagnostics diag{};
        ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(cooked.KitebinBytes, decoded, &diag),
                    "DeserializeKiteBinaryFromMemory with RTPR must succeed");
        ok &= Check(diag.HasDerivedRTFallbackProxy && !diag.RTProxyFallbackToBase &&
                    diag.DerivedRTFallbackProxyTriangleCount > 0u &&
                    diag.DerivedRTFallbackProxyTriangleCount <= 256u,
                    "RTPR diagnostics mismatch (has=" + std::to_string(diag.HasDerivedRTFallbackProxy ? 1 : 0) +
                    ", tris=" + std::to_string(diag.DerivedRTFallbackProxyTriangleCount) + ")");
        std::string valErr;
        ok &= Check(decoded.DerivedRTFallbackProxy.IsValid() &&
                    StaticRTFallbackProxyBuilder::Validate(decoded.DerivedRTFallbackProxy, &decoded, &valErr),
                    "Decoded RT fallback proxy Validate failed: " + valErr);

        // Corrupt a payload byte inside RTPR and confirm non-fatal fallback to BASE geometry
        SectionedBinaryReader reader;
        ok &= Check(reader.Parse(cooked.KitebinBytes, "MESH"), "SectionedBinaryReader::Parse MESH failed");
        const KTDCSectionEntry* rtSec = reader.FindSection("RTPR");
        ok &= Check(rtSec != nullptr && rtSec->Size64 >= 64ull, "RTPR section missing from KTDC MESH");
        if (rtSec && rtSec->Size64 >= 64ull) {
            std::vector<uint8_t> tampered = cooked.KitebinBytes;
            tampered[static_cast<size_t>(rtSec->Offset64) + 12u] ^= 0xFFu;
            KiteMeshSource fbMesh{};
            KiteBinaryLoadDiagnostics fbDiag{};
            ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(tampered, fbMesh, &fbDiag),
                        "Corrupt RTPR must gracefully fall back without failing BASE load");
            ok &= Check(!fbMesh.Vertices.empty() && !fbDiag.HasDerivedRTFallbackProxy && fbDiag.RTProxyFallbackToBase,
                        "Corrupt RTPR must report RTProxyFallbackToBase while preserving BASE vertices");
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: RT fallback proxy (RTPR) cook round-trip & corrupt fallback (tris="
                  << diag.DerivedRTFallbackProxyTriangleCount << ")\n";
        return ok;
    }

    bool TestAssetLinterG009AndG010(const std::filesystem::path& workDir) {
        bool ok = true;
        const std::filesystem::path projRoot = workDir / "lint_g009_g010";
        const std::filesystem::path assetsDir = projRoot / "assets";
        std::filesystem::remove_all(projRoot);
        std::filesystem::create_directories(assetsDir / "materials");
        std::filesystem::create_directories(assetsDir / "meshes");

        {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "LintM44D";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Shipping";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            ok &= Check(ProjectSerializer(proj).Serialize(projRoot / "LintM44D.kiteproj"),
                        "ProjectSerializer::Serialize failed");
        }

        MaterialGraphDiagnostic saveDiag{};
        ok &= Check(MaterialGraph::Save(assetsDir / "materials/bad_disp.kiteasset", MakeDisplacementGraph(false, 0.4f), &saveDiag),
                    "Save bad_disp.kiteasset failed: " + saveDiag.Message);
        ok &= Check(MaterialGraph::Save(assetsDir / "materials/large_disp.kiteasset", MakeDisplacementGraph(true, 3.5f), &saveDiag),
                    "Save large_disp.kiteasset failed: " + saveDiag.Message);

        CookedScorecardAsset cleanAsset{}, badRtprAsset{};
        ok &= CookScorecardAsset(MakeWavyGridSource(16u, 4.0f, 0.25f, "LintCleanMesh"), true, true, 128u,
                                 assetsDir / "meshes/clean_vpag_rtpr.kitebin", cleanAsset);
        ok &= CookScorecardAsset(MakeWavyGridSource(16u, 4.0f, 0.25f, "LintBadRTPRMesh"), true, true, 128u,
                                 assetsDir / "meshes/bad_rtpr.kitebin", badRtprAsset);
        if (ok) {
            SectionedBinaryReader reader;
            if (reader.Parse(badRtprAsset.KitebinBytes, "MESH")) {
                if (const KTDCSectionEntry* rtSec = reader.FindSection("RTPR"); rtSec && rtSec->Size64 > 16ull) {
                    std::vector<uint8_t> tampered = badRtprAsset.KitebinBytes;
                    tampered[static_cast<size_t>(rtSec->Offset64) + 12u] ^= 0x5Au;
                    ok &= Check(FileSystem::WriteBinaryFileAtomically(
                                    assetsDir / "meshes/bad_rtpr.kitebin", tampered.data(), tampered.size()),
                                "Write tampered bad_rtpr.kitebin failed");
                }
            }
        }

        {
            std::ostringstream scn;
            scn << "Scene: LintM44D\nEntities:\n"
                << "  - Entity: 1001\n    TagComponent:\n      Tag: BadDispAndBadRTPR\n"
                << "    MeshInstance3D:\n      AssetPath: \"meshes/bad_rtpr.kitebin\"\n"
                << "    MaterialComponent:\n      AssetPath: \"materials/bad_disp.kiteasset\"\n"
                << "  - Entity: 1002\n    TagComponent:\n      Tag: LargeDispAndCleanMesh\n"
                << "    MeshInstance3D:\n      AssetPath: \"meshes/clean_vpag_rtpr.kitebin\"\n"
                << "    MaterialComponent:\n      AssetPath: \"materials/large_disp.kiteasset\"\n";
            std::string writeErr;
            ok &= Check(FileSystem::WriteTextFileAtomically(assetsDir / "Start.kitescene", scn.str(), &writeErr),
                        "Write Start.kitescene failed: " + writeErr);
        }

        const AssetLintReport rep = AssetLinter::LintProject(projRoot / "LintM44D.kiteproj");
        bool sawG009Error = false, sawG009Warn = false, sawG010Error = false, sawCleanError = false;
        for (const auto& d : rep.Diagnostics) {
            if (d.Code == "G009" && d.Severity == CookGraphDiagnosticSeverity::Error &&
                d.SourcePath.find("bad_disp.kiteasset") != std::string::npos) {
                sawG009Error = true;
            }
            if (d.Code == "G009" && d.Severity == CookGraphDiagnosticSeverity::Warning &&
                d.SourcePath.find("large_disp.kiteasset") != std::string::npos) {
                sawG009Warn = true;
            }
            if (d.Code == "G010" && d.Severity == CookGraphDiagnosticSeverity::Error &&
                d.SourcePath.find("bad_rtpr.kitebin") != std::string::npos) {
                sawG010Error = true;
            }
            if (d.Code == "G010" && d.Severity == CookGraphDiagnosticSeverity::Error &&
                d.SourcePath.find("clean_vpag_rtpr.kitebin") != std::string::npos) {
                sawCleanError = true;
            }
        }
        ok &= Check(sawG009Error && sawG009Warn && sawG010Error && !sawCleanError,
                    "AssetLinter G009/G010 mismatch (g009Err=" + std::to_string(sawG009Error) +
                    ", g009Warn=" + std::to_string(sawG009Warn) +
                    ", g010Err=" + std::to_string(sawG010Error) +
                    ", cleanErr=" + std::to_string(sawCleanError) + ")\n" + rep.FormatText());

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: AssetLinter G009 (Displacement) & G010 (VPAG + RTPR)\n";
        return ok;
    }

    bool TestProfilerNaniteTelemetryJSONv2(const std::filesystem::path& workDir) {
        bool ok = true;
#if KITE_ENABLE_PROFILER
        auto& prof = ProfilerSession::Get();
        BenchmarkMetadata meta{};
        meta.Backend = "CPUUnitTest";
        meta.QualityPreset = "High";
        prof.BeginBenchmarkCapture(meta);
        prof.BeginFrame(100ull);

        ProfilerNaniteTelemetrySnapshot snap{};
        snap.Valid = true;
        snap.Active = true;
        snap.StreamingActive = true;
        snap.TessellationActive = true;
        snap.ResidentPages = 12u;
        snap.VirtualSplatResidentPages = 6u;
        snap.VirtualSplatCapacityPages = 256u;
        snap.TessellatedInstanceCount = 4u;
        snap.StreamingAsyncCopiesCompleted = 7ull;
        snap.PagePoolUsedBytes = 1572864ull;
        snap.PagePoolBudgetBytes = 268435456ull;
        prof.AttachNaniteTelemetry(100ull, snap);

        prof.EndFrame();
        prof.EndBenchmarkCapture();

        const std::filesystem::path outJson = workDir / "profiler_nanite_v2_test.json";
        ok &= Check(prof.ExportSummaryJson(outJson), "ProfilerSession::ExportSummaryJson failed");
        std::ifstream ifs(outJson);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        const std::string json = ss.str();
        ok &= Check(json.find("\"schemaVersion\": 2") != std::string::npos &&
                    json.find("\"naniteTelemetry\":") != std::string::npos &&
                    json.find("\"residentPages\": 12") != std::string::npos &&
                    json.find("\"virtualSplatResidentPages\": 6") != std::string::npos &&
                    json.find("\"tessellatedInstanceCount\": 4") != std::string::npos &&
                    json.find("\"streamingAsyncCopiesCompleted\": 7") != std::string::npos,
                    "Summary JSON v2 missing expected naniteTelemetry counters");
#endif
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Profiler JSON v2 naniteTelemetry serialization\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // GPU Helpers & Subtests (D3D12 + Vulkan)
    // -------------------------------------------------------------------------
    bool MakeColorDepthTargets(uint32_t w, uint32_t h, const char* namePrefix, RHI::RHITexture& col, RHI::RHITexture& dep) {
        auto cDesc = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, std::string(namePrefix) + "_Col");
        cDesc.Usage = cDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto dDesc = RHI::RHITextureDesc::DepthStencil2D(w, h, RHI::RHITextureFormat::D32_FLOAT, std::string(namePrefix) + "_Dep");
        dDesc.Usage = dDesc.Usage | RHI::RHITextureUsage::ShaderResource;
        return col.Init(cDesc) && dep.Init(dDesc);
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout l) {
        using RHI::RHIResourceLayout;
        switch (l) {
            case nri::Layout::COLOR_ATTACHMENT: return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY: return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE: return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE: return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION: return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT: return RHIResourceLayout::Present;
            default: return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR) : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
        const auto restoreLayout = (curLayout == RHI::RHIResourceLayout::Undefined)
            ? RHI::RHIResourceLayout::ShaderResource : curLayout;
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = static_cast<uint64_t>(rowPitch) * h;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M44ScoreReadback";
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, restoreLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    uint32_t CountNonBlackPixels(const std::vector<uint32_t>& px) {
        uint32_t lit = 0u;
        for (uint32_t c : px) {
            if (((c & 0xFFu) + ((c >> 8u) & 0xFFu) + ((c >> 16u) & 0xFFu)) > 18u) {
                ++lit;
            }
        }
        return lit;
    }

    std::shared_ptr<RHI::RHIMesh> AdmitCookedAsset(RHISceneRenderer& renderer,
                                                   const CookedScorecardAsset& cooked,
                                                   uint64_t assetKey,
                                                   const std::string& debugName,
                                                   bool& outAdmitted) {
        std::vector<RHI::RHIRawMeshLODInput> lodInputs;
        lodInputs.reserve(cooked.LODChain.Levels.size());
        for (const auto& lvl : cooked.LODChain.Levels) {
            RHI::RHIRawMeshLODInput raw{};
            raw.Positions = lvl.Positions;
            raw.Normals = lvl.Normals;
            raw.UVs = lvl.UVs;
            raw.Indices = lvl.Indices;
            raw.RelativeError = lvl.RelativeError;
            raw.ObjectSpaceError = lvl.ObjectSpaceError;
            lodInputs.push_back(std::move(raw));
        }
        auto mesh = RHI::RHIMesh::CreateFromRawWithLODs(lodInputs, glm::vec4(1.0f), debugName, 45.0f);
        if (!mesh || !mesh->IsValid()) {
            outAdmitted = false;
            return nullptr;
        }
        AssetGeometryAdmissionRequest admReq{};
        admReq.AssetKey = assetKey;
        admReq.AssetName = debugName;
        admReq.FallbackMeshView = mesh->CaptureView();
        admReq.OptionalMeshlets = &cooked.Meshlets;
        admReq.OptionalHierarchyData = cooked.CBVHBlob.data();
        admReq.OptionalHierarchyBytes = cooked.CBVHBlob.size();
        AssetAdmissionReport admRep{};
        const ArenaGeometryHandle h = renderer.GetGeometryArena()->AdmitAssetGeneration(admReq, nullptr, &admRep);
        outAdmitted = h.Valid && (admRep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets);
        return mesh;
    }

    bool TestAdaptiveTessellationImageAndBufferFallback(RHI::RHIDevice& device,
                                                        const char* tag,
                                                        const CookedScorecardAsset& tessAsset) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
        auto& renderer = scoped.Ren;

        bool admitted = false;
        auto mesh = AdmitCookedAsset(renderer, tessAsset, 4401001ull, "M44TessGrid16", admitted);
        if (!Check(mesh && admitted, std::string(tag) + ": failed admitting tessellation mesh")) return false;

        RHI::RHIMaterialDesc matDesc{};
        matDesc.Name = "M44DisplacedMat";
        matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        matDesc.BaseColor = { 0.85f, 0.55f, 0.25f, 1.0f };
        matDesc.Roughness = 0.55f;
        auto mat = std::make_shared<RHI::RHIMaterial>(matDesc);

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.4f, 0.9f, 0.35f));
        sun.Intensity = 3.0f;
        sun.AmbientIntensity = 0.30f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        RenderMeshInstance inst{};
        inst.EntityID = 1001u;
        inst.StableUUID = 4401001ull;
        inst.CastsShadows = false;
        inst.MaxDisplacementExtent = 0.25f;
        RenderMeshRecord rec{};
        rec.NativeMesh = mesh;
        rec.NativeView = mesh->CaptureView();
        rec.MeshSourceUUID = 4401001ull;
        RenderMaterialRecord matRec{};
        matRec.RHIMaterialAsset = mat;
        matRec.MaterialUUID = 4401002ull;
        matRec.PatternMode = 3;
        matRec.AlbedoColor = matDesc.BaseColor;
        matRec.Roughness = 0.55f;
        matRec.UsesDisplacement = true;
        matRec.MaxDisplacementExtent = 0.25f;
        matRec.DisplacementCenter = 0.5f;
        world.EmplaceMeshInstance(inst, rec, matRec);

        constexpr uint32_t kW = 320u, kH = 240u;
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M44Tess", col, dep), std::string(tag) + ": tess targets failed")) return false;

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 200.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 2.2f, 4.2f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 2.2f, 4.2f));

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = device.GetCapabilities().SupportsMeshShaderInterface
            ? GeometryVisibilityMode::VisibilityMeshShader : GeometryVisibilityMode::VisibilityIndexed;
        settings.NaniteSWThresholdPx = 4.0f;
        settings.EnableBindlessMaterials = true;
        settings.EnableNaniteTessellation = true;
        settings.NaniteTessellationTargetEdgePx = 4.0f;
        settings.NaniteTessellationMaxSubdiv = 4u;

        // Pass A: 64-bit Image VisBuffer path
        settings.ForceNaniteSWBufferFallback = false;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": Tessellation Image path render failed");
        const auto ntImg = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
        ok &= Check(ntImg.TessellationActive && ntImg.TessellatedInstanceCount >= 1u,
                    std::string(tag) + ": Image path expected TessellationActive=true and inst>=1");
        std::vector<uint32_t> imgPx;
        ok &= Check(ReadbackRGBA8Texture(device, col, imgPx), std::string(tag) + ": Image tess readback failed");
        const uint32_t imgLit = CountNonBlackPixels(imgPx);
        ok &= Check(imgLit > 150u, std::string(tag) + ": Image tess expected >150 lit pixels (got " + std::to_string(imgLit) + ")");

        // Pass B: Buffer-Fallback 64-bit path
        settings.ForceNaniteSWBufferFallback = true;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": Tessellation BufferFallback path render failed");
        const auto ntBuf = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
        ok &= Check(ntBuf.TessellationActive && ntBuf.TessellatedInstanceCount >= 1u,
                    std::string(tag) + ": BufferFallback expected TessellationActive=true and inst>=1");
        std::vector<uint32_t> bufPx;
        ok &= Check(ReadbackRGBA8Texture(device, col, bufPx), std::string(tag) + ": BufferFallback tess readback failed");
        const uint32_t bufLit = CountNonBlackPixels(bufPx);
        ok &= Check(bufLit > 150u, std::string(tag) + ": BufferFallback expected >150 lit pixels (got " + std::to_string(bufLit) + ")");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " " << tag
                  << ": Adaptive GPU Tessellation Image(lit=" << imgLit << ") + BufferFallback(lit=" << bufLit << ")\n";
        return ok;
    }

    bool TestNaniteVisualizers10To12(RHI::RHIDevice& device,
                                    const char* tag,
                                    const CookedScorecardAsset& heroAsset) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
        auto& renderer = scoped.Ren;

        bool admitted = false;
        auto mesh = AdmitCookedAsset(renderer, heroAsset, 4402001ull, "M44VisHero", admitted);
        if (!Check(mesh && admitted, std::string(tag) + ": failed admitting visualizer mesh")) return false;

        RHI::RHIMaterialDesc matDesc{};
        matDesc.Name = "M44VisMat";
        matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        matDesc.BaseColor = { 0.45f, 0.72f, 0.90f, 1.0f };
        matDesc.Roughness = 0.55f;
        auto mat = std::make_shared<RHI::RHIMaterial>(matDesc);

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.4f, 0.85f, 0.4f));
        sun.Intensity = 2.8f;
        sun.AmbientIntensity = 0.30f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        RenderMeshInstance inst{};
        inst.EntityID = 2001u;
        inst.StableUUID = 4402001ull;
        inst.MaxDisplacementExtent = 0.25f;
        RenderMeshRecord rec{};
        rec.NativeMesh = mesh;
        rec.NativeView = mesh->CaptureView();
        rec.MeshSourceUUID = 4402001ull;
        rec.StreamingKitebinPath = heroAsset.KitebinPath.string();
        RenderMaterialRecord matRec{};
        matRec.RHIMaterialAsset = mat;
        matRec.MaterialUUID = 4402002ull;
        matRec.PatternMode = 3;
        matRec.AlbedoColor = matDesc.BaseColor;
        matRec.Roughness = 0.55f;
        matRec.UsesDisplacement = true;
        matRec.MaxDisplacementExtent = 0.25f;
        matRec.DisplacementCenter = 0.5f;
        world.EmplaceMeshInstance(inst, rec, matRec);

        constexpr uint32_t kW = 320u, kH = 240u;
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M44Vis", col, dep), std::string(tag) + ": visualizer targets failed")) return false;

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 200.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 3.2f, 7.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 3.2f, 7.0f));

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = device.GetCapabilities().SupportsMeshShaderInterface
            ? GeometryVisibilityMode::VisibilityMeshShader : GeometryVisibilityMode::VisibilityIndexed;
        settings.NaniteSWThresholdPx = 4.0f;
        settings.EnableBindlessMaterials = true;
        settings.EnableVirtualGeometryStreaming = true;
        settings.VirtualGeometryPoolBudgetMB = 64u;
        settings.EnableNaniteTessellation = true;

        const struct {
            NaniteVisualizeMode Mode;
            const char* ExpectedLabel;
        } kModes[] = {
            { NaniteVisualizeMode::TessellationPatches, "Tessellation Patches" },
            { NaniteVisualizeMode::VirtualSplatPages,   "Virtual Splat Pages" },
            { NaniteVisualizeMode::StreamingResidency,  "Streaming Residency" }
        };

        for (size_t i = 0u; i < 3u; ++i) {
            settings.NaniteVisualize = kModes[i].Mode;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, i == 0u);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": visualizer render failed for " + kModes[i].ExpectedLabel);
            const auto& nt = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
            ok &= Check(nt.VisualizeMode == kModes[i].ExpectedLabel,
                        std::string(tag) + ": VisualizeMode label mismatch (got '" + nt.VisualizeMode + "')");
            std::vector<uint32_t> px;
            ok &= Check(ReadbackRGBA8Texture(device, col, px), std::string(tag) + ": visualizer readback failed");
            const uint32_t lit = CountNonBlackPixels(px);
            ok &= Check(lit > 100u,
                        std::string(tag) + ": visualizer " + kModes[i].ExpectedLabel + " produced blank output");
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " " << tag << ": NaniteVisualizers 10..12 overlays\n";
        return ok;
    }

    bool Test20MTriOpenWorldScorecardLWC100Km(RHI::RHIDevice& device,
                                             const char* tag,
                                             const CookedScorecardAsset& heroVPAG,
                                             const CookedScorecardAsset& leafAsset,
                                             uint32_t timedFrames,
                                             const std::filesystem::path& exportJsonPath) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
        auto& renderer = scoped.Ren;

        bool heroAdm = false, leafAdm = false;
        auto heroMesh = AdmitCookedAsset(renderer, heroVPAG, 4403001ull, "M44ScoreHeroVPAG", heroAdm);
        auto leafMesh = AdmitCookedAsset(renderer, leafAsset, 4403002ull, "M44ScoreLeaf", leafAdm);
        if (!Check(heroMesh && heroAdm && leafMesh && leafAdm, std::string(tag) + ": failed admitting scorecard meshes")) {
            return false;
        }

        auto& splatPool = VirtualSplatPagePool::Get();
        splatPool.Init();
        std::vector<uint8_t> sp0(32u * 32u * 4u, 180u), sp1(32u * 32u * 4u, 40u);
        for (int32_t tz = 0; tz < 2; ++tz) {
            for (int32_t tx = 0; tx < 2; ++tx) {
                splatPool.UpsertPage(tx, tz, 1ull, 32u, sp0, sp1, 1ull);
            }
        }
        splatPool.UploadDirtyToGPU(device.IsInitialized(), device.GetEpoch());

        RHI::RHIMaterialDesc heroMatDesc{};
        heroMatDesc.Name = "M44ScoreHeroMat";
        heroMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        heroMatDesc.BaseColor = { 0.62f, 0.70f, 0.78f, 1.0f };
        heroMatDesc.Roughness = 0.55f;
        auto heroMat = std::make_shared<RHI::RHIMaterial>(heroMatDesc);

        RHI::RHIMaterialDesc leafMatDesc{};
        leafMatDesc.Name = "M44ScoreLeafMat";
        leafMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        leafMatDesc.BaseColor = { 0.25f, 0.65f, 0.28f, 1.0f };
        leafMatDesc.Roughness = 0.65f;
        auto leafMat = std::make_shared<RHI::RHIMaterial>(leafMatDesc);

        RenderWorld world{};
        world.ViewOriginD = glm::dvec3(100000.0, 0.0, -100000.0);
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 0.90f, 0.35f));
        sun.Color = { 1.0f, 0.98f, 0.92f };
        sun.Intensity = 3.0f;
        sun.AmbientIntensity = 0.28f;
        sun.CastsShadows = true;
        sun.MaxShadowDistance = 240.0f;
        world.DirectionalLight = sun;

        // 2,500 VPAG streaming hero instances * 8,192 tris = 20,480,000 virtual source tris
        constexpr uint32_t kHeroInstances = 2500u;
        const uint32_t heroTrisPerInst = static_cast<uint32_t>(heroVPAG.Source.Indices.size() / 3u);
        for (uint32_t i = 0u; i < kHeroInstances; ++i) {
            const uint32_t gx = i % 50u;
            const uint32_t gz = i / 50u;
            const float wx = (static_cast<float>(gx) - 24.5f) * 8.5f;
            const float wz = -8.0f - static_cast<float>(gz) * 8.5f;
            const bool displaceNear = (gz <= 1u && gx >= 20u && gx <= 29u);

            RenderMeshInstance inst{};
            inst.EntityID = 3000u + i;
            inst.StableUUID = 4410000ull + i;
            inst.CastsShadows = (gz < 10u);
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), { wx, 0.0f, wz });
            inst.PrevWorldTransform = inst.WorldTransform;
            inst.MaxDisplacementExtent = displaceNear ? 0.22f : 0.0f;

            RenderMeshRecord rec{};
            rec.NativeMesh = heroMesh;
            rec.NativeView = heroMesh->CaptureView();
            rec.MeshSourceUUID = 4403001ull;
            rec.StreamingKitebinPath = heroVPAG.KitebinPath.string();

            RenderMaterialRecord matRec{};
            matRec.RHIMaterialAsset = heroMat;
            matRec.MaterialUUID = displaceNear ? 4403101ull : 4403100ull;
            matRec.PatternMode = 3;
            matRec.AlbedoColor = displaceNear ? glm::vec4(0.86f, 0.62f, 0.34f, 1.0f) : heroMatDesc.BaseColor;
            matRec.Roughness = 0.55f;
            matRec.UsesDisplacement = displaceNear;
            matRec.MaxDisplacementExtent = displaceNear ? 0.22f : 0.0f;
            matRec.DisplacementCenter = 0.5f;

            world.EmplaceMeshInstance(inst, rec, matRec);
        }

        // Instanced foliage batch: 2,048 instances * 128 tris = 262,144 virtual tris
        constexpr uint32_t kFoliageInstances = 2048u;
        const uint32_t leafTrisPerInst = static_cast<uint32_t>(leafAsset.Source.Indices.size() / 3u);
        auto foliageVec = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
        foliageVec->reserve(kFoliageInstances);
        for (uint32_t i = 0u; i < kFoliageInstances; ++i) {
            const float fx = (static_cast<float>(i % 64u) - 31.5f) * 3.0f;
            const float fz = -10.0f - static_cast<float>(i / 64u) * 3.0f;
            RenderFoliageInstancePOD pod{};
            pod.TransformRow0[0] = 0.8f; pod.TransformRow0[3] = fx;
            pod.TransformRow1[1] = 0.8f; pod.TransformRow1[3] = 0.65f;
            pod.TransformRow2[2] = 0.8f; pod.TransformRow2[3] = fz;
            pod.Seed = i + 1u;
            foliageVec->push_back(pod);
        }
        RenderInstancedBatch foliageBatch{};
        foliageBatch.OwnerId = 44u;
        foliageBatch.BatchId = 4401u;
        foliageBatch.ContentRevision = 1u;
        foliageBatch.Visible = true;
        foliageBatch.BoundsMin = { -110.0f, -1.0f, -120.0f };
        foliageBatch.BoundsMax = { 110.0f, 3.0f, 0.0f };
        foliageBatch.ShadowPolicy = RenderFoliageShadowPolicy::Full;
        foliageBatch.NativeMesh = leafMesh;
        foliageBatch.NativeView = leafMesh->CaptureView();
        foliageBatch.Material.RHIMaterialAsset = leafMat;
        foliageBatch.Material.AlbedoColor = leafMatDesc.BaseColor;
        foliageBatch.Material.Roughness = 0.65f;
        foliageBatch.Instances = foliageVec;
        foliageBatch.VisibilityBitmask.assign((kFoliageInstances + 63u) / 64u, ~0ull);
        world.InstancedBatches.push_back(foliageBatch);

        const uint64_t totalVirtualTris =
            static_cast<uint64_t>(kHeroInstances) * heroTrisPerInst +
            static_cast<uint64_t>(kFoliageInstances) * leafTrisPerInst;
        ok &= Check(totalVirtualTris >= 20'000'000ull,
                    std::string(tag) + ": Scorecard scene must exceed 20M virtual triangles (got " +
                    std::to_string(totalVirtualTris) + ")");

#ifdef NDEBUG
        constexpr uint32_t kW = 1280u, kH = 720u;
#else
        const uint32_t kW = (timedFrames >= 12u) ? 1280u : 640u;
        const uint32_t kH = (timedFrames >= 12u) ? 720u : 360u;
#endif
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M44Score20M", col, dep), std::string(tag) + ": scorecard targets failed")) {
            return false;
        }

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 1500.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 14.0f, 10.0f), glm::vec3(0.0f, 0.0f, -45.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 14.0f, 10.0f));

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = device.GetCapabilities().SupportsMeshShaderInterface
            ? GeometryVisibilityMode::VisibilityMeshShader : GeometryVisibilityMode::VisibilityIndexed;
        settings.NaniteSWThresholdPx = 4.0f;
        settings.EnableBindlessMaterials = true;
        settings.EnableVirtualGeometryStreaming = true;
        settings.VirtualGeometryPoolBudgetMB = 256u;
        settings.VirtualGeometryMaxPageUploadsPerFrame = 16u;
        settings.EnableShadows = true;
        settings.EnableVirtualShadowMaps = true;
        settings.EnableNaniteTessellation = true;
        settings.NaniteTessellationTargetEdgePx = 4.0f;
        settings.NaniteTessellationMaxSubdiv = 4u;

        // Warmup 4 frames for page request feedback + initial uploads
        for (uint32_t f = 0u; f < 4u; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": warmup RenderWorldView failed at frame " + std::to_string(f));
        }

#if KITE_ENABLE_PROFILER
        auto& prof = ProfilerSession::Get();
        BenchmarkMetadata meta{};
        meta.Backend = tag;
        meta.Resolution = std::to_string(kW) + "x" + std::to_string(kH);
        meta.QualityPreset = "High";
        prof.BeginBenchmarkCapture(meta);
#endif

        std::vector<double> cpuSamplesMs;
        std::vector<double> gpuSamplesMs;
        cpuSamplesMs.reserve(timedFrames);
        gpuSamplesMs.reserve(timedFrames);
        uint64_t memStart = 0ull, memEnd = 0ull;
        RenderNaniteDiagnostic lastNT{};

        for (uint32_t f = 0u; f < timedFrames; ++f) {
            const uint64_t frameIdx = static_cast<uint64_t>(1000u + f);
#if KITE_ENABLE_PROFILER
            prof.BeginFrame(frameIdx);
#endif
            const auto t0 = std::chrono::steady_clock::now();
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            device.WaitIdle();
            const auto t1 = std::chrono::steady_clock::now();
            const double frameMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            cpuSamplesMs.push_back(frameMs);

            ok &= Check(renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": timed RenderWorldView failed at frame " + std::to_string(f));
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            lastNT = diag.NaniteTelemetry;
            if (diag.GPUValidity == DiagnosticValidity::Valid && diag.GPUTimeMilliseconds > 0.0) {
                gpuSamplesMs.push_back(diag.GPUTimeMilliseconds);
            }
            const uint64_t memNow = MemoryTelemetryRegistry::Get().GetSnapshot().TotalPhysicalBytes;
            if (f == 0u) memStart = memNow;
            memEnd = memNow;

#if KITE_ENABLE_PROFILER
            ProfilerNaniteTelemetrySnapshot profNT{};
            profNT.Valid = true;
            profNT.Active = lastNT.Active;
            profNT.StreamingActive = lastNT.StreamingActive;
            profNT.TessellationActive = lastNT.TessellationActive;
            profNT.EligibleVisDrawCount = lastNT.EligibleVisDrawCount;
            profNT.DAGCandidateInstances = lastNT.DAGCandidateInstances;
            profNT.PagePoolUsedBytes = lastNT.PagePoolUsedBytes;
            profNT.PagePoolBudgetBytes = lastNT.PagePoolBudgetBytes;
            profNT.ResidentPages = lastNT.ResidentPages;
            profNT.WaitingDependencyPages = lastNT.WaitingDependencyPages;
            profNT.TotalPagesRequested = lastNT.TotalPagesRequested;
            profNT.TotalPagesUploaded = lastNT.TotalPagesUploaded;
            profNT.TotalPagesEvicted = lastNT.TotalPagesEvicted;
            profNT.RegisteredStreamingAssets = lastNT.RegisteredStreamingAssets;
            profNT.StreamingAsyncCopiesCompleted = lastNT.StreamingAsyncCopiesCompleted;
            profNT.VirtualSplatResidentPages = lastNT.VirtualSplatResidentPages;
            profNT.VirtualSplatCapacityPages = lastNT.VirtualSplatCapacityPages;
            profNT.VirtualSplatBytes = lastNT.VirtualSplatBytes;
            profNT.VirtualSplatEvictions = lastNT.VirtualSplatEvictions;
            profNT.TessellatedInstanceCount = lastNT.TessellatedInstanceCount;
            profNT.TessellationDiceQueueBytes = lastNT.TessellationDiceQueueBytes;
            prof.AttachNaniteTelemetry(frameIdx, profNT);
            prof.EndFrame();
#endif
        }

#if KITE_ENABLE_PROFILER
        prof.EndBenchmarkCapture();
        if (!exportJsonPath.empty()) {
            ok &= Check(prof.ExportSummaryJson(exportJsonPath),
                        std::string(tag) + ": ExportSummaryJson failed for " + exportJsonPath.string());
        }
#endif

        auto calcStats = [](std::vector<double> v, double& avg, double& p50, double& p95) {
            if (v.empty()) { avg = p50 = p95 = 0.0; return; }
            std::sort(v.begin(), v.end());
            double s = 0.0;
            for (double x : v) s += x;
            avg = s / static_cast<double>(v.size());
            p50 = v[v.size() / 2u];
            p95 = v[std::min(v.size() - 1u, (v.size() * 95u) / 100u)];
        };
        double avgCpu = 0.0, p50Cpu = 0.0, p95Cpu = 0.0;
        double avgGpu = 0.0, p50Gpu = 0.0, p95Gpu = 0.0;
        calcStats(cpuSamplesMs, avgCpu, p50Cpu, p95Cpu);
        calcStats(gpuSamplesMs, avgGpu, p50Gpu, p95Gpu);
        const int64_t steadyDelta = static_cast<int64_t>(memEnd) - static_cast<int64_t>(memStart);

        std::vector<uint32_t> finalPx;
        ok &= Check(ReadbackRGBA8Texture(device, col, finalPx), std::string(tag) + ": scorecard readback failed");
        const uint32_t lit = CountNonBlackPixels(finalPx);
        ok &= Check(lit > 200u, std::string(tag) + ": scorecard rendered <200 lit pixels (got " + std::to_string(lit) + ")");
        ok &= Check(lastNT.StreamingActive && lastNT.ResidentPages > 0u &&
                    lastNT.PagePoolUsedBytes <= lastNT.PagePoolBudgetBytes,
                    std::string(tag) + ": VPAG streaming residency/budget invariant failed");
        ok &= Check(lastNT.TessellationActive && lastNT.TessellatedInstanceCount >= 1u,
                    std::string(tag) + ": scorecard TessellationActive check failed");

        std::cout << std::fixed << std::setprecision(2)
                  << "[SCORECARD] Backend=" << tag
                  << " Res=" << kW << "x" << kH
                  << " VirtualTriangles=" << totalVirtualTris
                  << " Instances=" << (kHeroInstances + kFoliageInstances)
                  << " Frames=" << timedFrames
                  << " AvgFrameMs=" << avgCpu
                  << " P50FrameMs=" << p50Cpu
                  << " P95FrameMs=" << p95Cpu
                  << " AvgGpuMs=" << avgGpu
                  << " P50GpuMs=" << p50Gpu
                  << " P95GpuMs=" << p95Gpu
                  << " PagePoolUsedMB=" << (static_cast<double>(lastNT.PagePoolUsedBytes) / (1024.0 * 1024.0))
                  << " PagePoolBudgetMB=" << (static_cast<double>(lastNT.PagePoolBudgetBytes) / (1024.0 * 1024.0))
                  << " ResidentPages=" << lastNT.ResidentPages
                  << " PagesUploaded=" << lastNT.TotalPagesUploaded
                  << " VirtualSplatPages=" << lastNT.VirtualSplatResidentPages
                  << " TessInst=" << lastNT.TessellatedInstanceCount
                  << " SteadyMemDeltaBytes=" << steadyDelta
                  << " LitPixels=" << lit << "\n";

        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend,
                       bool enableValidation,
                       uint32_t timedFrames,
                       const std::filesystem::path& exportJsonPath,
                       const CookedScorecardAsset& heroVPAG,
                       const CookedScorecardAsset& tessAsset,
                       const CookedScorecardAsset& leafAsset) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders").string());
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = enableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GPU checks.\n";
            return true;
        }
        struct DevGuard {
            ~DevGuard() {
                VirtualSplatPagePool::Get().Shutdown();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        if (!RHI::RHIShaderCompiler::Get().IsInitialized() &&
            !Check(RHI::RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        ok &= TestAdaptiveTessellationImageAndBufferFallback(device, tag, tessAsset);
        ok &= TestNaniteVisualizers10To12(device, tag, heroVPAG);
        ok &= Test20MTriOpenWorldScorecardLWC100Km(device, tag, heroVPAG, leafAsset, timedFrames, exportJsonPath);
        const uint64_t valAfter = RHI::GetRHIValidationErrorCount();
        if (enableValidation) {
            ok &= Check(valAfter == valBefore,
                        std::string(tag) + ": validation errors detected (" + std::to_string(valAfter - valBefore) + ")");
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    bool enableValidation = true;
    bool runD3D12 = true;
    bool runVulkan = true;
    uint32_t timedFrames = 4u;
    std::filesystem::path exportJsonPath;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            runCPU = true;
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
            runGPU = true;
        } else if (arg == "--no-validation") {
            enableValidation = false;
        } else if (arg == "--frames" && i + 1 < argc) {
            timedFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--export-json" && i + 1 < argc) {
            exportJsonPath = argv[++i];
        } else if (arg == "--backend" && i + 1 < argc) {
            const std::string_view b(argv[++i]);
            runD3D12 = (b == "d3d12" || b == "both");
            runVulkan = (b == "vulkan" || b == "both");
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    ScopedJobSystemGuard jobGuard{};
    if (!JobSystem::IsInitialized()) {
        JobSystem::Init(8u);
        jobGuard.ShutdownOnExit = true;
    }

    const std::filesystem::path workDir = std::filesystem::temp_directory_path() / "KiteM44Nanite2Scorecard";
    std::filesystem::create_directories(workDir);

    bool ok = true;
    if (runCPU) {
        ok &= TestDisplacementMaterialGraphLowering();
        ok &= TestRTFallbackProxyRoundTripAndFallback();
        ok &= TestAssetLinterG009AndG010(workDir);
        ok &= TestProfilerNaniteTelemetryJSONv2(workDir);
    }

    if (runGPU) {
        CookedScorecardAsset heroVPAG{}, tessAsset{}, leafAsset{};
        ok &= CookScorecardAsset(MakeWavyGridSource(64u, 7.5f, 0.45f, "M44ScoreHero64"), true, true, 256u,
                                 workDir / "hero_64_vpag.kitebin", heroVPAG);
        ok &= CookScorecardAsset(MakeWavyGridSource(16u, 3.8f, 0.20f, "M44Tess16"), false, false, 128u,
                                 {}, tessAsset);
        ok &= CookScorecardAsset(MakeWavyGridSource(8u, 0.6f, 0.10f, "M44Leaf8"), false, false, 64u,
                                 {}, leafAsset);
        if (ok) {
            auto deriveBackendJson = [&](const char* suffix) -> std::filesystem::path {
                if (exportJsonPath.empty()) return {};
                if (!runD3D12 || !runVulkan) return exportJsonPath;
                return exportJsonPath.parent_path() / (exportJsonPath.stem().string() + suffix + exportJsonPath.extension().string());
            };
            if (runD3D12) {
                ok &= RunGPUBackend(RHI::RHIType::Direct3D12, enableValidation, timedFrames,
                                    deriveBackendJson("_d3d12"), heroVPAG, tessAsset, leafAsset);
            }
            if (runVulkan) {
                ok &= RunGPUBackend(RHI::RHIType::Vulkan, enableValidation, timedFrames,
                                    deriveBackendJson("_vulkan"), heroVPAG, tessAsset, leafAsset);
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "[FAIL] KiteM44Nanite2ScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "[PASS] KiteM44Nanite2ScorecardTests PASSED\n";
    return 0;
}
