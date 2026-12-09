#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageImpostorBaker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliageProceduralGrass.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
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

    std::string HexEncode(std::string_view text) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(text.size() * 2u);
        for (unsigned char ch : text) {
            out.push_back(kHex[(ch >> 4u) & 0xFu]);
            out.push_back(kHex[ch & 0xFu]);
        }
        return out;
    }

    bool HasLintCode(const AssetLintReport& rep,
                     CookGraphDiagnosticSeverity sev,
                     std::string_view code) {
        for (const auto& d : rep.Diagnostics) {
            if (d.Severity == sev && d.Code == code) {
                return true;
            }
        }
        return false;
    }

    FoliageImpostorBakeRequest BuildTexturedCanopyBakeRequest(uint32_t tileResolution, bool preferGpuCapture) {
        FoliageImpostorBakeRequest req{};
        req.SpeciesId = "M45OakTree";
        req.TileResolution = tileResolution;
        req.GridSize = 8u;
        req.AlphaCutoff = 0.45f;
        req.PreferGPUCapture = preferGpuCapture;
        req.BaseColorRGB = { 0.24f, 0.62f, 0.20f };

        // 32x32 green circular alpha-cutout leaf card texture + tangent normal map
        constexpr uint32_t kTexDim = 32u;
        req.AlbedoTextureWidth = kTexDim;
        req.AlbedoTextureHeight = kTexDim;
        req.NormalTextureWidth = kTexDim;
        req.NormalTextureHeight = kTexDim;
        req.AlbedoTextureRGBA.resize(static_cast<size_t>(kTexDim) * kTexDim * 4u);
        req.NormalTextureRGBA.resize(static_cast<size_t>(kTexDim) * kTexDim * 4u);
        for (uint32_t y = 0u; y < kTexDim; ++y) {
            const float fy = (static_cast<float>(y) + 0.5f) / static_cast<float>(kTexDim) * 2.0f - 1.0f;
            for (uint32_t x = 0u; x < kTexDim; ++x) {
                const float fx = (static_cast<float>(x) + 0.5f) / static_cast<float>(kTexDim) * 2.0f - 1.0f;
                const float r2 = fx * fx + fy * fy;
                const size_t idx = (static_cast<size_t>(y) * kTexDim + x) * 4u;
                const uint8_t alpha = (r2 <= 0.85f) ? 245u : 15u;
                req.AlbedoTextureRGBA[idx + 0u] = 72u;
                req.AlbedoTextureRGBA[idx + 1u] = 178u;
                req.AlbedoTextureRGBA[idx + 2u] = 58u;
                req.AlbedoTextureRGBA[idx + 3u] = alpha;

                req.NormalTextureRGBA[idx + 0u] = 128u;
                req.NormalTextureRGBA[idx + 1u] = 220u;
                req.NormalTextureRGBA[idx + 2u] = 150u;
                req.NormalTextureRGBA[idx + 3u] = 255u;
            }
        }

        auto appendQuad = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d, glm::vec3 nrm, glm::vec4 col) {
            const uint32_t base = static_cast<uint32_t>(req.VerticesXYZ.size() / 3u);
            const std::array<glm::vec3, 4> pts{ a, b, c, d };
            const std::array<glm::vec2, 4> uvs{ glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1) };
            for (size_t i = 0u; i < 4u; ++i) {
                req.VerticesXYZ.push_back(pts[i].x);
                req.VerticesXYZ.push_back(pts[i].y);
                req.VerticesXYZ.push_back(pts[i].z);
                req.NormalsXYZ.push_back(nrm.x);
                req.NormalsXYZ.push_back(nrm.y);
                req.NormalsXYZ.push_back(nrm.z);
                req.UVs.push_back(uvs[i].x);
                req.UVs.push_back(uvs[i].y);
                req.ColorsRGBA.push_back(col.r);
                req.ColorsRGBA.push_back(col.g);
                req.ColorsRGBA.push_back(col.b);
                req.ColorsRGBA.push_back(col.a);
            }
            req.Indices.insert(req.Indices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u });
        };

        // Crossed vertical trunk + canopy cards + angled horizontal foliage planes spanning 5m height
        appendQuad({ -0.35f, 0.0f, 0.0f }, { 0.35f, 0.0f, 0.0f }, { 0.25f, 2.8f, 0.0f }, { -0.25f, 2.8f, 0.0f },
                   { 0.0f, 0.0f, 1.0f }, { 0.45f, 0.32f, 0.20f, 1.0f });
        appendQuad({ -2.4f, 1.5f, 0.0f }, { 2.4f, 1.5f, 0.0f }, { 2.4f, 5.2f, 0.0f }, { -2.4f, 5.2f, 0.0f },
                   { 0.0f, 0.2f, 0.98f }, { 0.85f, 0.95f, 0.85f, 1.0f });
        appendQuad({ 0.0f, 1.5f, -2.4f }, { 0.0f, 1.5f, 2.4f }, { 0.0f, 5.2f, 2.4f }, { 0.0f, 5.2f, -2.4f },
                   { 0.98f, 0.2f, 0.0f }, { 0.85f, 0.95f, 0.85f, 1.0f });
        appendQuad({ -2.2f, 3.2f, -2.2f }, { 2.2f, 3.2f, -2.2f }, { 2.2f, 3.6f, 2.2f }, { -2.2f, 3.6f, 2.2f },
                   { 0.0f, 1.0f, 0.0f }, { 0.90f, 1.00f, 0.90f, 1.0f });
        return req;
    }

    // -------------------------------------------------------------------------
    // CPU Checks (C45-12, C45-13)
    // -------------------------------------------------------------------------
    bool Test_FoliageImpostorPassShaderDXILAndSPIRV() {
        bool ok = true;
#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders").string());
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif
        const bool didInit = !RHI::RHIShaderCompiler::Get().IsInitialized();
        if (didInit && !RHI::RHIShaderCompiler::Get().Init()) {
            return Check(false, "RHIShaderCompiler::Init failed");
        }

        RHI::LoadedShaderSource src{};
        std::string loadErr;
        ok &= Check(RHI::RHIShaderLibrary::Get().LoadShader("FoliageImpostorPass.hlsl", src, &loadErr),
                    "RHIShaderLibrary::LoadShader FoliageImpostorPass.hlsl failed: " + loadErr);

        if (ok) {
            auto& compiler = RHI::RHIShaderCompiler::Get();
            for (RHI::RHIShaderFormat fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
                const char* fmtName = (fmt == RHI::RHIShaderFormat::DXIL) ? "DXIL" : "SPIRV";
                {
                    RHI::RHIShaderCompileDesc cd{};
                    cd.Source = src.Source;
                    cd.SourcePath = src.VirtualPath;
                    cd.IncludeDirs = src.IncludeDirs;
                    cd.EntryPoint = "VSMain";
                    cd.Stage = RHI::RHIShaderStage::Vertex;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_0";
                    cd.HLSLVersion = "2021";
                    const auto res = compiler.Compile(cd);
                    ok &= Check(res.Success && res.Bytecode.IsValid(),
                                std::string("FoliageImpostorPass VSMain compiles to ") + fmtName + ": " + res.ErrorMessage);
                }
                {
                    RHI::RHIShaderCompileDesc cd{};
                    cd.Source = src.Source;
                    cd.SourcePath = src.VirtualPath;
                    cd.IncludeDirs = src.IncludeDirs;
                    cd.EntryPoint = "PSMain";
                    cd.Stage = RHI::RHIShaderStage::Fragment;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_0";
                    cd.HLSLVersion = "2021";
                    const auto res = compiler.Compile(cd);
                    ok &= Check(res.Success && res.Bytecode.IsValid(),
                                std::string("FoliageImpostorPass PSMain compiles to ") + fmtName + ": " + res.ErrorMessage);
                }
            }
        }

        if (didInit) {
            RHI::RHIShaderCompiler::Get().Shutdown();
        }
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: FoliageImpostorPass.hlsl DXIL & SPIR-V compilation\n";
        return ok;
    }

    bool Test_ImpostorBakerTexturedAlphaCutoutCPU() {
        const FoliageImpostorBakeRequest req = BuildTexturedCanopyBakeRequest(32u, false);
        const FoliageImpostorBakeResult res = FoliageImpostorBaker::BakeToMemory(req);
        bool ok = true;
        ok &= Check(res.Success, "FoliageImpostorBaker::BakeToMemory failed: " + res.ErrorMessage);
        ok &= Check(!res.UsedGPUCapture, "CPU BakeToMemory must report UsedGPUCapture=false");
        ok &= Check(res.AtlasWidth == 256u && res.AtlasHeight == 256u && res.GridSize == 8u,
                    "Impostor atlas dimensions mismatch (expected 256x256, 8x8 grid)");
        ok &= Check(!res.AlbedoKiteTex.empty() && !res.NormalKiteTex.empty() && !res.DepthKiteTex.empty(),
                    "Baked .kitetex payloads must be non-empty");
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: FoliageImpostorBaker textured alpha-cutout 8x8 atlas ("
                  << res.AlbedoKiteTex.size() << "B alb)\n";
        return ok;
    }

    bool Test_AssetLinterF007(const std::filesystem::path& workDir) {
        bool ok = true;
        std::error_code ec;
        const std::filesystem::path tmpRoot = workDir / "lint_f007";
        std::filesystem::remove_all(tmpRoot, ec);
        std::filesystem::create_directories(tmpRoot / "assets/foliage", ec);
        std::filesystem::create_directories(tmpRoot / "assets/meshes", ec);
        std::filesystem::create_directories(tmpRoot / "assets/materials", ec);

        {
            KiteMeshSource mesh{};
            mesh.Name = "OakLod0";
            mesh.Vertices = {
                { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
                { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
                { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f }
            };
            mesh.Normals = mesh.Vertices;
            mesh.UVs.assign(mesh.Vertices.size(), { 0.5f, 0.5f });
            mesh.Indices = { 0, 2, 4, 4, 2, 1, 1, 2, 5, 5, 2, 0, 4, 3, 0, 1, 3, 4, 5, 3, 1, 0, 3, 5 };
            mesh.BoundingSize = { 2.0f, 2.0f, 2.0f };
            mesh.HalfExtent = { 1.0f, 1.0f, 1.0f };
            ok &= Check(AssetSerializer::SaveToKiteText(tmpRoot / "assets/meshes/oak.kiteasset", mesh),
                        "Save test mesh for F007");
        }
        {
            MaterialGraphDocument mat = MaterialGraph::Create("OakMat");
            mat.Identity = 975001ull;
            ok &= Check(MaterialGraph::Save(tmpRoot / "assets/materials/oak.kiteasset", mat),
                        "Save test material for F007");
        }

        const std::filesystem::path projPath = tmpRoot / "LintF007.kiteproj";
        {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "LintF007";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Development";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            ok &= Check(ProjectSerializer(proj).Serialize(projPath), "Serialize F007 .kiteproj");
        }

        {
            const std::string folPayload =
                "Visible=1\nEnableStreaming=0\nStreamInRadius=200.000\nStreamOutRadius=240.000\n"
                "CellSizeMeters=64.000\nTrunkCollisionRadiusMeters=40.000\nDataPath=\n";
            std::ostringstream oss;
            oss << "Scene: LintF007Scene\nEntities:\n"
                << "  - Entity: 3001\n"
                << "    TagComponent:\n      Tag: FoliageVol\n"
                << "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                << "    PluginComponent/kite.foliage/FoliageVolume:\n"
                << "      Schema: 1\n      Required: false\n      EntityReferences: false\n"
                << "      Payload: " << HexEncode(folPayload) << "\n";
            std::string err;
            ok &= Check(FileSystem::WriteTextFileAtomically(tmpRoot / "assets/Start.kitescene", oss.str(), &err),
                        "Write F007 Start.kitescene: " + err);
        }

        // Case A: partial impostor path + missing .kitetex -> F007 Warning
        const std::filesystem::path spPath = tmpRoot / "assets/foliage/oak_impostor.kiteasset";
        FoliageSpeciesAsset sp{};
        sp.SpeciesId = "OakF007";
        sp.Name = "OakF007";
        sp.MaterialPath = "materials/oak.kiteasset";
        sp.LODCount = 3u;
        sp.LODDistances = { 25.0f, 75.0f, 140.0f, 300.0f };
        sp.CullDistance = 300.0f;
        sp.ScaleToZeroStart = 260.0f;
        sp.MeshPaths = { "meshes/oak.kiteasset", "meshes/oak.kiteasset", "meshes/oak.kiteasset", "" };
        sp.ImpostorAlbedoPath = "foliage/oak_alb.kitetex";
        sp.SplatLayerWeights[0] = 1.0f;
        ok &= Check(FoliageSpeciesAsset::Save(spPath, sp), "Save partial-impostor species");

        const AssetLintReport repBad = AssetLinter::LintProject(projPath);
        ok &= Check(HasLintCode(repBad, CookGraphDiagnosticSeverity::Warning, "F007"),
                    "AssetLinter must emit F007 Warning for partial/missing impostor paths");

        // Case B: bake real .kitetex triplet & populate all 3 paths -> F007 clears
        const FoliageImpostorBakeResult baked = FoliageImpostorBaker::BakeToFiles(
            BuildTexturedCanopyBakeRequest(32u, false),
            tmpRoot / "assets/foliage/oak_alb.kitetex",
            tmpRoot / "assets/foliage/oak_nrm.kitetex",
            tmpRoot / "assets/foliage/oak_dep.kitetex");
        ok &= Check(baked.Success, "BakeToFiles for F007 clearance failed");
        sp.ImpostorNormalPath = "foliage/oak_nrm.kitetex";
        sp.ImpostorDepthPath = "foliage/oak_dep.kitetex";
        ok &= Check(FoliageSpeciesAsset::Save(spPath, sp), "Update valid-impostor species");

        const AssetLintReport repGood = AssetLinter::LintProject(projPath);
        ok &= Check(!HasLintCode(repGood, CookGraphDiagnosticSeverity::Warning, "F007") &&
                    !HasLintCode(repGood, CookGraphDiagnosticSeverity::Error, "F007"),
                    "AssetLinter F007 must clear once all 3 impostor .kitetex files exist");

        std::filesystem::remove_all(tmpRoot, ec);
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: AssetLinter F007 impostor consistency check\n";
        return ok;
    }

    bool Test_ZeroDiskProceduralGrass1MScaleCPU() {
        using namespace KiteFoliage;
        bool ok = true;

        NativeFoliageVolume vol{};
        vol.CellSizeMeters = 64.0f;
        FoliageSpeciesRuntimeDesc grass{};
        grass.SpeciesId = "M45ScoreGrass";
        grass.MaterialPath = "materials/grass.kiteasset";
        grass.MeshPaths[0] = "meshes/grass_clump32.kiteasset";
        grass.LODCount = 1u;
        grass.CullDistance = 95.0f;
        grass.ScaleToZeroStart = 65.0f;
        grass.DensityPerSqM = 4.0f;
        grass.MinSpacingMeters = 0.45f;
        grass.SplatLayerWeights = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        grass.IsProceduralOnly = true;
        grass.ProceduralRingRadius = 80.0f;
        grass.SpecHash = FoliageContainer::ComputeSpeciesSpecHash(grass);
        vol.SpeciesPalette = { grass };

        ScatterEnvironmentContext env{};
        env.FallbackFlatIfNoTerrain = true;
        FoliageProceduralGrassStreamer::UpdateRing(vol, nullptr, nullptr, 0ull, env, 0.0, 0.0, false, nullptr);

        size_t totalStreamedClumps = 0u;
        for (const auto& tile : vol.ProceduralGrassTiles) {
            for (const auto& spGrp : tile.Species) {
                totalStreamedClumps += spGrp.Instances.size();
            }
        }
        const size_t totalSimulatedBlades = totalStreamedClumps * 32ull;
        ok &= Check(totalStreamedClumps > 0u, "Zero-disk procedural grass streamer produced active clumps");

        // Copy generated instances into dummy cell and verify KTDC FOLI serialization writes 0 instances
        FoliageSpatialCell dummy{};
        dummy.CellSizeMeters = 64.0f;
        dummy.Resident = true;
        if (!vol.ProceduralGrassTiles.empty() && !vol.ProceduralGrassTiles.front().Species.empty()) {
            dummy.Species.push_back(vol.ProceduralGrassTiles.front().Species.front());
        }
        vol.Cells.push_back(std::move(dummy));

        std::vector<uint8_t> ktdcBytes;
        ok &= Check(FoliageContainer::SerializeVolumeToBytes(
                        vol.Cells, vol.CellSizeMeters, vol.SpeciesPalette, vol.Overrides, nullptr, 0ull, ktdcBytes),
                    "SerializeVolumeToBytes failed for procedural grass volume");
        ParsedFoliageKtdc parsed{};
        std::string parseErr;
        ok &= Check(FoliageCooker::ParseFoliageKtdc(ktdcBytes, parsed, &parseErr),
                    "ParseFoliageKtdc failed: " + parseErr);
        ok &= Check(parsed.TotalInstanceCount == 0ull,
                    "Zero-disk procedural grass must serialize 0 instances to KTDC FOLI");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Zero-disk ProceduralGrass ring (streamedClumps="
                  << totalStreamedClumps << ", equivalentBlades=" << totalSimulatedBlades << ", diskInstances=0)\n";
        return ok;
    }

    KiteMeshSource MakeNaniteCanopyMeshSource(uint32_t quadCount, float radiusM, float cardHalfSize, const char* name) {
        KiteMeshSource src{};
        src.Name = name;
        src.Vertices.reserve(static_cast<size_t>(quadCount) * 4ull);
        src.Normals.reserve(static_cast<size_t>(quadCount) * 4ull);
        src.UVs.reserve(static_cast<size_t>(quadCount) * 4ull);
        src.Indices.reserve(static_cast<size_t>(quadCount) * 6ull);

        const float goldenAngle = 2.3999632297f;
        glm::vec3 bMin(1e9f), bMax(-1e9f);
        for (uint32_t q = 0u; q < quadCount; ++q) {
            const float t = (static_cast<float>(q) + 0.5f) / static_cast<float>(std::max(1u, quadCount));
            const float y = (1.0f - 2.0f * t) * radiusM * 0.55f;
            const float r = std::sqrt(std::max(0.0f, 1.0f - (y / std::max(0.1f, radiusM * 0.6f)) * (y / std::max(0.1f, radiusM * 0.6f)))) * radiusM;
            const float theta = static_cast<float>(q) * goldenAngle;
            const glm::vec3 center(r * std::cos(theta), y, r * std::sin(theta));
            const glm::vec3 tangent = glm::normalize(glm::vec3(-std::sin(theta), 0.35f, std::cos(theta)));
            const glm::vec3 bitangent = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.25f), tangent));
            const glm::vec3 nrm = glm::normalize(glm::cross(tangent, bitangent));

            const uint32_t base = static_cast<uint32_t>(src.Vertices.size());
            const glm::vec3 p0 = center - tangent * cardHalfSize - bitangent * cardHalfSize;
            const glm::vec3 p1 = center + tangent * cardHalfSize - bitangent * cardHalfSize;
            const glm::vec3 p2 = center + tangent * cardHalfSize + bitangent * cardHalfSize;
            const glm::vec3 p3 = center - tangent * cardHalfSize + bitangent * cardHalfSize;
            src.Vertices.push_back(p0); src.Vertices.push_back(p1); src.Vertices.push_back(p2); src.Vertices.push_back(p3);
            for (int k = 0; k < 4; ++k) src.Normals.push_back(nrm);
            src.UVs.push_back({ 0.0f, 0.0f }); src.UVs.push_back({ 1.0f, 0.0f });
            src.UVs.push_back({ 1.0f, 1.0f }); src.UVs.push_back({ 0.0f, 1.0f });
            src.Indices.insert(src.Indices.end(), { base, base + 1u, base + 2u, base, base + 2u, base + 3u });

            bMin = glm::min(bMin, glm::min(glm::min(p0, p1), glm::min(p2, p3)));
            bMax = glm::max(bMax, glm::max(glm::max(p0, p1), glm::max(p2, p3)));
        }
        src.BoundingSize = glm::max(glm::vec3(0.05f), bMax - bMin);
        src.HalfExtent = src.BoundingSize * 0.5f;
        return src;
    }

    bool Test_NaniteFoliageSpeciesAndPreserveAreaCookCPU() {
        bool ok = true;

        FoliageSpeciesAsset def{};
        ok &= Check(def.EnableNanite && def.NanitePreserveArea && std::abs(def.NanitePreserveAreaScale - 1.0f) < 1e-4f,
                    "FoliageSpeciesAsset defaults must enable Nanite + PreserveArea (scale=1.0)");

        FoliageSpeciesAsset sp = def;
        sp.SpeciesId = "M45NaniteFern";
        sp.EnableNanite = false;
        sp.NanitePreserveArea = true;
        sp.NanitePreserveAreaScale = 1.65f;
        const std::string text = FoliageSpeciesAsset::Serialize(sp);
        FoliageSpeciesAsset parsedSp{};
        ok &= Check(FoliageSpeciesAsset::Deserialize(text, parsedSp), "FoliageSpeciesAsset::Deserialize failed");
        ok &= Check(!parsedSp.EnableNanite && parsedSp.NanitePreserveArea &&
                    std::abs(parsedSp.NanitePreserveAreaScale - 1.65f) < 1e-4f,
                    "FoliageSpeciesAsset Nanite fields must round-trip");

        FoliageSpeciesAsset clampSp = sp;
        clampSp.NanitePreserveAreaScale = 9.0f;
        FoliageSpeciesAsset parsedClamp{};
        ok &= Check(FoliageSpeciesAsset::Deserialize(FoliageSpeciesAsset::Serialize(clampSp), parsedClamp),
                    "FoliageSpeciesAsset clamp deserialize failed");
        ok &= Check(parsedClamp.NanitePreserveAreaScale <= 2.0f && parsedClamp.NanitePreserveAreaScale >= 0.5f,
                    "NanitePreserveAreaScale must clamp within [0.5, 2.0]");

        FoliageSpeciesAsset spFlip = sp;
        spFlip.EnableNanite = true;
        ok &= Check(spFlip.ComputeSpecHash() != sp.ComputeSpecHash(),
                    "FoliageSpeciesAsset::ComputeSpecHash must change when EnableNanite changes");
        FoliageSpeciesAsset spScale = sp;
        spScale.NanitePreserveAreaScale = 1.25f;
        ok &= Check(spScale.ComputeSpecHash() != sp.ComputeSpecHash(),
                    "FoliageSpeciesAsset::ComputeSpecHash must change when NanitePreserveAreaScale changes");

        // SPEC v3 ('3EPS') persistence round-trip in KiteFoliage
        KiteFoliage::FoliageSpeciesRuntimeDesc rtA{};
        rtA.SpeciesId = "NaniteGrass";
        rtA.EnableNanite = true;
        rtA.NanitePreserveArea = true;
        rtA.NanitePreserveAreaScale = 1.45f;
        KiteFoliage::FoliageSpeciesRuntimeDesc rtB{};
        rtB.SpeciesId = "NonNaniteCard";
        rtB.EnableNanite = false;
        rtB.NanitePreserveArea = false;
        rtB.NanitePreserveAreaScale = 0.75f;
        rtA.SpecHash = KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(rtA);
        rtB.SpecHash = KiteFoliage::FoliageContainer::ComputeSpeciesSpecHash(rtB);

        std::vector<uint8_t> volBytes;
        ok &= Check(KiteFoliage::FoliageContainer::SerializeVolumeToBytes(
                        {}, 64.0f, { rtA, rtB }, {}, nullptr, 0ull, volBytes),
                    "FoliageContainer::SerializeVolumeToBytes (SPEC v3) failed");
        float outCellSize = 0.0f;
        std::vector<KiteFoliage::FoliageSpatialCell> outCells;
        std::vector<KiteFoliage::FoliageSpeciesRuntimeDesc> outPalette;
        std::vector<KiteFoliage::FoliageCellOverride> outOverrides;
        ok &= Check(KiteFoliage::FoliageContainer::DeserializeVolumeFromBytes(
                        volBytes, nullptr, 0ull, outCellSize, outCells, outPalette, outOverrides),
                    "FoliageContainer::DeserializeVolumeFromBytes (SPEC v3) failed");
        ok &= Check(outPalette.size() == 2u &&
                    outPalette[0].EnableNanite && outPalette[0].NanitePreserveArea &&
                    std::abs(outPalette[0].NanitePreserveAreaScale - 1.45f) < 1e-4f &&
                    !outPalette[1].EnableNanite && !outPalette[1].NanitePreserveArea &&
                    std::abs(outPalette[1].NanitePreserveAreaScale - 0.75f) < 1e-4f,
                    "SPEC v3 must round-trip EnableNanite, NanitePreserveArea, and NanitePreserveAreaScale");

        // GeometryCooker::MakeFoliageClusterDAGProfile + CDAG + VPAG build
        const StaticClusterDAGProfile prof = GeometryCooker::MakeFoliageClusterDAGProfile(true, 1.35f);
        ok &= Check(prof.PreserveArea && std::abs(prof.PreserveAreaScale - 1.35f) < 1e-4f,
                    "MakeFoliageClusterDAGProfile must propagate PreserveArea and PreserveAreaScale");

        GeometryCookRequest cookReq{};
        cookReq.ClusterDAGProfile = prof;
        const KiteMeshSource src = MakeNaniteCanopyMeshSource(36u, 1.2f, 0.35f, "M45CookNaniteCanopy");
        const auto dagRes = GeometryCooker::BuildStaticClusterDAG(src, cookReq);
        ok &= Check(dagRes.Success && !dagRes.Data.Empty() && !dagRes.Data.Nodes.empty(),
                    "BuildStaticClusterDAG for foliage canopy failed: " + dagRes.ErrorMessage);
        ok &= Check((dagRes.Data.Flags & kStaticClusterDAGFlagPreserveArea) != 0u,
                    "Foliage ClusterDAG must record kStaticClusterDAGFlagPreserveArea");
        const auto vpagRes = GeometryCooker::BuildVirtualGeometryPages(dagRes.Data);
        ok &= Check(vpagRes.Success && !vpagRes.Data.Empty(),
                    "BuildVirtualGeometryPages for foliage ClusterDAG failed: " + vpagRes.ErrorMessage);

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Nanite Foliage species/SPEC v3 + PreserveArea CDAG & VPAG cook\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // GPU Helpers & Scorecard Subtests (D3D12 + Vulkan)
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
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            default:                                    return RHIResourceLayout::Undefined;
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
        rbDesc.DebugName = "M45ScoreReadback";
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;

        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }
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
            const uint32_t r = c & 0xFFu;
            const uint32_t g = (c >> 8u) & 0xFFu;
            const uint32_t b = (c >> 16u) & 0xFFu;
            if (r + g + b > 12u) ++lit;
        }
        return lit;
    }

    RenderFoliageInstancePOD MakeFoliageInstance(float x, float y, float z, float scale, uint32_t tintRGBA8, uint32_t seed) {
        RenderFoliageInstancePOD pod{};
        pod.TransformRow0[0] = scale;
        pod.TransformRow0[3] = x;
        pod.TransformRow1[1] = scale;
        pod.TransformRow1[3] = y;
        pod.TransformRow2[2] = scale;
        pod.TransformRow2[3] = z;
        pod.Seed = seed;
        pod.GroundColorTintRGBA8 = tintRGBA8;
        pod.ScaleBias = 1.0f;
        pod.DensityAndMaskFlags = 1u;
        return pod;
    }

    bool ExportGrassClump32Mesh(const std::filesystem::path& outPath) {
        constexpr uint32_t kBlades = 32u;
        std::vector<glm::vec3> verts;
        std::vector<glm::vec3> norms;
        std::vector<glm::vec2> uvs;
        std::vector<uint32_t> indices;
        verts.reserve(kBlades * 3u);
        norms.reserve(kBlades * 3u);
        uvs.reserve(kBlades * 3u);
        indices.reserve(kBlades * 6u);

        for (uint32_t b = 0u; b < kBlades; ++b) {
            const float angle = static_cast<float>(b) * 2.3999632f;
            const float radius = 0.08f + 0.36f * std::sqrt(static_cast<float>(b + 1u) / static_cast<float>(kBlades));
            const float cx = std::cos(angle) * radius;
            const float cz = std::sin(angle) * radius;
            const float hw = 0.055f;
            const float h = 0.45f + 0.30f * static_cast<float>((b * 7u) % 11u) / 10.0f;
            const float rx = -std::sin(angle) * hw;
            const float rz = std::cos(angle) * hw;

            const uint32_t base = static_cast<uint32_t>(verts.size());
            verts.push_back({ cx - rx, 0.0f, cz - rz });
            verts.push_back({ cx + rx, 0.0f, cz + rz });
            verts.push_back({ cx + std::cos(angle) * 0.08f, h, cz + std::sin(angle) * 0.08f });
            const glm::vec3 n = glm::normalize(glm::vec3(std::cos(angle), 0.65f, std::sin(angle)));
            norms.insert(norms.end(), { n, n, { 0.0f, 1.0f, 0.0f } });
            uvs.insert(uvs.end(), { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.5f, 1.0f } });
            indices.insert(indices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 1u });
        }

        return AssetSerializer::ExportMeshToKite(
            outPath, "M45ScoreGrassClump32", verts, indices, 1, 1.0f,
            { 0.18f, 0.72f, 0.22f, 1.0f }, { 0.14f, 0.56f, 0.18f, 1.0f }, norms, uvs);
    }

    bool ExportStylizedTreeMesh(const std::filesystem::path& outPath) {
        std::vector<glm::vec3> verts;
        std::vector<glm::vec3> norms;
        std::vector<glm::vec2> uvs;
        std::vector<uint32_t> indices;

        auto addPrism = [&](float y0, float y1, float r0, float r1, uint32_t sides) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            for (uint32_t i = 0u; i < sides; ++i) {
                const float a0 = (static_cast<float>(i) / static_cast<float>(sides)) * 6.2831853f;
                const float c = std::cos(a0), s = std::sin(a0);
                verts.push_back({ c * r0, y0, s * r0 });
                norms.push_back(glm::normalize(glm::vec3(c, 0.25f, s)));
                uvs.push_back({ static_cast<float>(i) / static_cast<float>(sides), 0.0f });

                verts.push_back({ c * r1, y1, s * r1 });
                norms.push_back(glm::normalize(glm::vec3(c, 0.35f, s)));
                uvs.push_back({ static_cast<float>(i) / static_cast<float>(sides), 1.0f });
            }
            for (uint32_t i = 0u; i < sides; ++i) {
                const uint32_t i0 = base + i * 2u;
                const uint32_t i1 = base + ((i + 1u) % sides) * 2u;
                indices.insert(indices.end(), { i0, i0 + 1u, i1, i1, i0 + 1u, i1 + 1u });
            }
        };

        // 4-sided trunk + two 4-sided foliage tiers (24 triangles total)
        addPrism(0.0f, 2.2f, 0.28f, 0.20f, 4u);
        addPrism(1.6f, 4.2f, 2.10f, 0.70f, 4u);
        addPrism(3.4f, 6.0f, 1.50f, 0.08f, 4u);

        return AssetSerializer::ExportMeshToKite(
            outPath, "M45ScoreOakTree", verts, indices, 1, 1.0f,
            { 0.16f, 0.58f, 0.20f, 1.0f }, { 0.12f, 0.45f, 0.16f, 1.0f }, norms, uvs);
    }

    bool Test_GPUImpostorBakeAndLivePass(RHI::RHIDevice& device,
                                          const char* tag,
                                          const std::filesystem::path& workDir,
                                          std::filesystem::path& outAlbPath,
                                          std::filesystem::path& outNrmPath,
                                          std::filesystem::path& outDepPath) {
        bool ok = true;
        outAlbPath = workDir / (std::string(tag) + "_impostor_alb.kitetex");
        outNrmPath = workDir / (std::string(tag) + "_impostor_nrm.kitetex");
        outDepPath = workDir / (std::string(tag) + "_impostor_dep.kitetex");

        const FoliageImpostorBakeResult bakeRes = FoliageImpostorBaker::BakeToFiles(
            BuildTexturedCanopyBakeRequest(64u, true), outAlbPath, outNrmPath, outDepPath);
        ok &= Check(bakeRes.Success && bakeRes.UsedGPUCapture,
                    std::string(tag) + ": BakeToFiles PreferGPUCapture must succeed via GPU capture");
        ok &= Check(std::filesystem::exists(outAlbPath) &&
                    std::filesystem::exists(outNrmPath) &&
                    std::filesystem::exists(outDepPath),
                    std::string(tag) + ": baked .kitetex triplet files must exist");
        if (!ok) return false;

        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 0.85f, 0.55f));
        sun.Intensity = 3.2f;
        sun.AmbientIntensity = 0.35f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        RenderInstancedBatch batch{};
        batch.OwnerId = 4501ull;
        batch.BatchId = 1ull;
        batch.ContentRevision = 1u;
        batch.Visible = true;
        batch.SpeciesId = "M45OakImpostor";
        batch.LODCount = 3u;
        batch.LODDistances = { 20.0f, 50.0f, 80.0f, 400.0f };
        batch.ScaleToZeroStart = 360.0f;
        batch.CullDistance = 400.0f;
        batch.DitherTransitionWidth = 10.0f;
        batch.ShadowPolicy = RenderFoliageShadowPolicy::None;
        batch.BoundsMin = { -4.0f, 0.0f, -4.0f };
        batch.BoundsMax = { 4.0f, 8.0f, 4.0f };
        batch.ImpostorAlbedoPath = outAlbPath.string();
        batch.ImpostorNormalPath = outNrmPath.string();
        batch.ImpostorDepthPath = outDepPath.string();

        auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
        insts->reserve(16u);
        for (uint32_t i = 0u; i < 16u; ++i) {
            const float x = (static_cast<float>(i % 4u) - 1.5f) * 9.0f;
            const float z = -95.0f - static_cast<float>(i / 4u) * 14.0f;
            insts->push_back(MakeFoliageInstance(x, 0.0f, z, 2.2f, 0xFF44BB55u, 700u + i));
        }
        batch.VisibilityBitmask.assign((insts->size() + 63u) / 64u, ~0ull);
        batch.Instances = std::move(insts);
        world.InstancedBatches.push_back(std::move(batch));

        ok &= Check(ResolveRenderWorldResources(world), std::string(tag) + ": ResolveRenderWorldResources failed");
        const auto& rb = world.InstancedBatches[0];
        ok &= Check(rb.ImpostorAlbedoTexture && rb.ImpostorAlbedoTexture->IsValid() &&
                    rb.ImpostorNormalTexture && rb.ImpostorNormalTexture->IsValid() &&
                    rb.ImpostorDepthTexture && rb.ImpostorDepthTexture->IsValid(),
                    std::string(tag) + ": Impostor textures failed to resolve to valid RHITextures");

        constexpr uint32_t kW = 320u, kH = 240u;
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M45Imp", col, dep), std::string(tag) + ": impostor targets failed")) {
            return false;
        }

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 1500.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 6.0f, 10.0f), glm::vec3(0.0f, 4.0f, -110.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 6.0f, 10.0f));

        SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
        st.GeometryRouteMode = GeometryVisibilityMode::GPUIndirectLOD;
        st.EnableBindlessMaterials = true;
        st.EnableShadows = false;
        st.EnableSkybox = false;

        for (uint32_t f = 0u; f < 2u; ++f) {
            scoped.Ren.RenderWorldView(world, cam, &col, &dep, st, nullptr, {}, f == 0u);
            device.WaitIdle();
            ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": live FoliageImpostorPass render failed");
        }

        std::vector<uint32_t> px;
        ok &= Check(ReadbackRGBA8Texture(device, col, px), std::string(tag) + ": impostor readback failed");
        const uint32_t lit = CountNonBlackPixels(px);
        ok &= Check(lit > 100u, std::string(tag) + ": expected >100 lit impostor pixels (got " + std::to_string(lit) + ")");

        col.Shutdown();
        dep.Shutdown();
        world.InstancedBatches.clear();
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " " << tag << ": GPU BakeToMemoryGPU + FoliageImpostorPass live draw (lit=" << lit << ")\n";
        return ok;
    }

    bool ReadbackR32VisBuffer(RHI::RHIDevice& device,
                              const RHI::RHITexture& tex,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = static_cast<uint64_t>(rowPitch) * h;
        bd.Usage = RHI::RHIBufferUsage::None;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M45VisBufReadback";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
        const auto restoreLayout = (curLayout == RHI::RHIResourceLayout::Undefined)
            ? RHI::RHIResourceLayout::ShaderResource : curLayout;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, restoreLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * sizeof(uint32_t));
        }
        rb.Unmap();
        return true;
    }

    MaterialGraphDocument BuildNaniteFoliageBendGraph(const char* name) {
        const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        const auto* folDef = MaterialNodeRegistry::Builtins().Find("FoliageWindBend");
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.CullMode = "None";

        if (surfaceDef) {
            const auto* chosenSig = &surfaceDef->Signatures.front();
            for (const auto& sig : surfaceDef->Signatures) {
                bool hasWpo = false;
                bool hasSub = false;
                for (const auto& ip : sig.Inputs) {
                    if (ip.Name == "WorldPositionOffset") hasWpo = true;
                    if (ip.Name == "SubsurfaceColor") hasSub = true;
                }
                if (hasWpo && hasSub) {
                    chosenSig = &sig;
                    break;
                }
            }
            doc.Nodes[0].Inputs.clear();
            for (const auto& pin : chosenSig->Inputs) {
                doc.Nodes[0].Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
            }
        }

        MaterialGraphNode folNode;
        folNode.ID = 2u;
        folNode.Type = "FoliageWindBend";
        if (folDef) {
            for (const auto& inPin : folDef->Signatures.front().Inputs) {
                MaterialGraphPin pin{ inPin.Name, *inPin.Type, inPin.Default, {} };
                if (inPin.Name == "grassMode") {
                    pin.Default = MaterialValue{ MaterialValueType::Float, { 1.0f } };
                } else if (inPin.Name == "windStrength") {
                    pin.Default = MaterialValue{ MaterialValueType::Float, { 0.0f } };
                } else if (inPin.Name == "vertexWeights") {
                    pin.Default = MaterialValue{ MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f } };
                } else if (inPin.Name == "baseColor") {
                    pin.Default = MaterialValue{ MaterialValueType::Float3, { 0.25f, 0.85f, 0.30f } };
                }
                folNode.Inputs.push_back(std::move(pin));
            }
            for (const auto& outPin : folDef->Signatures.front().Outputs) {
                folNode.Outputs.push_back({ outPin.Name, *outPin.Type, outPin.Default, {} });
            }
        }
        doc.Nodes.push_back(std::move(folNode));
        doc.Connections.push_back({ { 2u, "worldPositionOffset" }, { 1u, "WorldPositionOffset" }, {} });
        doc.Connections.push_back({ { 2u, "baseColor" }, { 1u, "BaseColor" }, {} });
        doc.Connections.push_back({ { 2u, "subsurfaceColor" }, { 1u, "SubsurfaceColor" }, {} });
        return doc;
    }

    std::shared_ptr<RHI::RHIMesh> CookAndAdmitNaniteCanopyMesh(UnifiedGeometryArena& arena,
                                                                uint64_t assetKey,
                                                                const char* name,
                                                                bool& outAdmitted) {
        const KiteMeshSource src = MakeNaniteCanopyMeshSource(24u, 0.85f, 0.32f, name);
        const StaticClusterDAGProfile prof = GeometryCooker::MakeFoliageClusterDAGProfile(true, 1.35f);
        StaticMeshLODChain lodChain;
        StaticMeshletData meshlets;
        StaticClusterDAGData clusterDAG;
        std::vector<uint8_t> dummy;
        std::vector<uint8_t> cbvhBlob;
        std::string err;
        if (!AssetSerializer::SerializeKiteBinaryWithDerived(
                src, dummy, SHA256Digest{},
                StaticMeshLODProfile{}, true,
                StaticMeshletProfile{}, true,
                {}, &lodChain, &meshlets,
                prof, true, &clusterDAG) ||
            !StaticClusterDAGBuilder::PackGPUBVHBlob(clusterDAG, cbvhBlob, &err, true)) {
            outAdmitted = false;
            return nullptr;
        }
        std::vector<RHI::RHIRawMeshLODInput> lods;
        lods.reserve(lodChain.Levels.size());
        for (const auto& lvl : lodChain.Levels) {
            RHI::RHIRawMeshLODInput r{};
            r.Positions = lvl.Positions;
            r.Normals = lvl.Normals;
            r.UVs = lvl.UVs;
            r.Indices = lvl.Indices;
            r.RelativeError = lvl.RelativeError;
            r.ObjectSpaceError = lvl.ObjectSpaceError;
            lods.push_back(std::move(r));
        }
        auto mesh = RHI::RHIMesh::CreateFromRawWithLODs(lods, glm::vec4(1.0f), name, 45.0f);
        if (!mesh || !mesh->IsValid()) {
            outAdmitted = false;
            return nullptr;
        }
        AssetGeometryAdmissionRequest req{};
        req.AssetKey = assetKey;
        req.AssetName = name;
        req.FallbackMeshView = mesh->CaptureView();
        req.OptionalMeshlets = &meshlets;
        req.OptionalHierarchyData = cbvhBlob.data();
        req.OptionalHierarchyBytes = cbvhBlob.size();
        AssetAdmissionReport rep{};
        const auto h = arena.AdmitAssetGeneration(req, nullptr, &rep);
        outAdmitted = h.Valid && (rep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets);
        return mesh;
    }

    bool Test_NaniteFoliageFullParityGPU(RHI::RHIDevice& device,
                                         const char* tag,
                                         const std::filesystem::path& workDir,
                                         const std::filesystem::path& impAlbPath,
                                         const std::filesystem::path& impNrmPath,
                                         const std::filesystem::path& impDepPath) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": Nanite parity RHISceneRenderer::Init failed")) {
            return false;
        }

        bool canopyAdmitted = false;
        auto canopyMesh = CookAndAdmitNaniteCanopyMesh(
            *scoped.Ren.GetGeometryArena(), 0x45E2101ull, "M45NaniteCanopy48", canopyAdmitted);
        if (!Check(canopyMesh && canopyAdmitted, std::string(tag) + ": CookAndAdmitNaniteCanopyMesh failed")) {
            return false;
        }
        auto canopyView = canopyMesh->CaptureView();

        constexpr uint32_t kW = 256u, kH = 192u;
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M45NanPar", col, dep), std::string(tag) + ": parity targets failed")) {
            return false;
        }
        auto vt = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc vtd{};
        vtd.Width = kW;
        vtd.Height = kH;
        vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        vtd.HistoryCount = 2u;
        vtd.OwnPrimary = false;
        if (!Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": ViewTargets::Configure failed")) {
            return false;
        }

        auto makeWhiteMat = []() {
            RHI::RHIMaterialDesc md{};
            md.Name = "M45NaniteWhiteFoliage";
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.CullMode = CullMode::None;
            md.BaseColor = { 0.55f, 0.55f, 0.55f, 1.0f };
            md.Roughness = 0.6f;
            return std::make_shared<RHI::RHIMaterial>(md);
        };
        auto whiteMat = makeWhiteMat();

        auto countVisBufferPixels = [&]() -> uint32_t {
            std::vector<uint32_t> visPx;
            const auto* visTex = scoped.Ren.GetLastVisBufferTexture();
            if (!visTex || !ReadbackR32VisBuffer(device, *visTex, visPx)) return 0u;
            uint32_t n = 0u;
            for (uint32_t v : visPx) {
                if (v != 0u) ++n;
            }
            return n;
        };

        SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
        st.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        st.EnableBindlessMaterials = true;
        st.EnableShadows = true;
        st.EnableVirtualShadowMaps = true;
        st.VSMDirectionalClipmapCount = 4u;
        st.VSMClipmap0WorldExtent = 20.0f;
        st.VSMPhysicalPoolBudgetMB = 64u;
        st.EnableSkybox = false;

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.35f, 0.90f, 0.45f));
        sun.Intensity = 1.0f;
        sun.AmbientIntensity = 0.25f;
        sun.CastsShadows = true;
        sun.MaxShadowDistance = 80.0f;
        world.DirectionalLight = sun;

        // Check A: VisBuffer ownership, Red vs Green GroundColorTint, NearOnly VSM
        {
            RenderInstancedBatch leftRed{};
            leftRed.OwnerId = 45201ull;
            leftRed.BatchId = 1ull;
            leftRed.ContentRevision = 1u;
            leftRed.Visible = true;
            leftRed.EnableNanite = true;
            leftRed.CullDistance = 200.0f;
            leftRed.ShadowPolicy = RenderFoliageShadowPolicy::NearOnly;
            leftRed.BoundsMin = { -4.5f, -0.5f, -9.0f };
            leftRed.BoundsMax = { -0.5f, 2.5f, -4.0f };
            leftRed.NativeMesh = canopyMesh;
            leftRed.NativeView = canopyView;
            leftRed.Material.RHIMaterialAsset = whiteMat;
            leftRed.Material.AlbedoColor = { 0.55f, 0.55f, 0.55f, 1.0f };
            leftRed.Material.Roughness = 0.6f;
            leftRed.Instances = std::make_shared<std::vector<RenderFoliageInstancePOD>>(
                std::vector<RenderFoliageInstancePOD>{ MakeFoliageInstance(-2.0f, 0.9f, -6.0f, 1.3f, 0xFF0000FFu, 11u) });
            leftRed.VisibilityBitmask = { ~0ull };

            RenderInstancedBatch rightGreen = leftRed;
            rightGreen.OwnerId = 45202ull;
            rightGreen.BatchId = 2ull;
            rightGreen.BoundsMin = { 0.5f, -0.5f, -9.0f };
            rightGreen.BoundsMax = { 4.5f, 2.5f, -4.0f };
            rightGreen.Instances = std::make_shared<std::vector<RenderFoliageInstancePOD>>(
                std::vector<RenderFoliageInstancePOD>{ MakeFoliageInstance(2.0f, 0.9f, -6.0f, 1.3f, 0xFF00FF00u, 22u) });

            world.InstancedBatches = { leftRed, rightGreen };

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 200.0f);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 1.1f, 1.0f), glm::vec3(0.0f, 0.9f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f, 1.1f, 1.0f));

            for (uint32_t f = 0u; f < 2u; ++f) {
                scoped.Ren.RenderWorldView(world, cam, &col, &dep, st, nullptr, vt, f == 0u);
                device.WaitIdle();
                ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": Check A VisBuffer render failed");
            }

            const uint32_t visNonZero = countVisBufferPixels();
            ok &= Check(visNonZero > 200u,
                        std::string(tag) + ": Check A expected >200 VisBuffer pixels for Nanite foliage (got " + std::to_string(visNonZero) + ")");
            const auto vsm = scoped.Ren.GetVSMTelemetryForView(0ull);
            ok &= Check(vsm.Active, std::string(tag) + ": Check A VSM must remain active with NearOnly foliage casters");

            std::vector<uint32_t> px;
            ok &= Check(ReadbackRGBA8Texture(device, col, px), std::string(tag) + ": Check A color readback failed");
            const uint32_t lit = CountNonBlackPixels(px);
            ok &= Check(lit > 200u, std::string(tag) + ": Check A expected >200 lit pixels (got " + std::to_string(lit) + ")");

            double sumLeftR = 0.0, sumLeftG = 0.0, cntLeft = 0.0;
            double sumRightR = 0.0, sumRightG = 0.0, cntRight = 0.0;
            for (uint32_t y = 0u; y < kH; ++y) {
                for (uint32_t x = 0u; x < kW; ++x) {
                    const uint32_t c = px[static_cast<size_t>(y) * kW + x];
                    const uint32_t r = c & 0xFFu;
                    const uint32_t g = (c >> 8u) & 0xFFu;
                    const uint32_t b = (c >> 16u) & 0xFFu;
                    if (r + g + b <= 18u) continue;
                    if (x < kW / 2u) {
                        sumLeftR += static_cast<double>(r);
                        sumLeftG += static_cast<double>(g);
                        cntLeft += 1.0;
                    } else {
                        sumRightR += static_cast<double>(r);
                        sumRightG += static_cast<double>(g);
                        cntRight += 1.0;
                    }
                }
            }
            const double meanLeftR = (cntLeft > 0.0) ? (sumLeftR / cntLeft) : 0.0;
            const double meanLeftG = (cntLeft > 0.0) ? (sumLeftG / cntLeft) : 0.0;
            const double meanRightR = (cntRight > 0.0) ? (sumRightR / cntRight) : 0.0;
            const double meanRightG = (cntRight > 0.0) ? (sumRightG / cntRight) : 0.0;
            ok &= Check(cntLeft > 50.0 && cntRight > 50.0 &&
                        meanLeftR > meanLeftG + 8.0 && meanRightG > meanRightR + 8.0,
                        std::string(tag) + ": Check A GroundColorTint parity mismatch (L R=" +
                        std::to_string(meanLeftR) + " G=" + std::to_string(meanLeftG) +
                        ", R R=" + std::to_string(meanRightR) + " G=" + std::to_string(meanRightG) + ")");
        }

        // Check B: Live PersistentGrassBendMap on Nanite VisBuffer MaterialGraph (FoliageWindBend)
        {
            const std::filesystem::path bendMatPath = workDir / (std::string(tag) + "_m45_nanite_bend.kiteasset");
            const MaterialGraphDocument bendDoc = BuildNaniteFoliageBendGraph("M45NaniteBend");
            MaterialGraphDiagnostic saveDiag{};
            ok &= Check(MaterialGraph::Save(bendMatPath, bendDoc, &saveDiag),
                        std::string(tag) + ": MaterialGraph::Save bend mat failed: " + saveDiag.Message);

            PersistentGrassBendMap bendMap;
            ok &= Check(bendMap.Init({ 128u, 32.0f, 1.0f }), std::string(tag) + ": Check B BendMap Init failed");

            auto stepBend = [&](std::span<const RenderFoliageBendStamp> stamps) -> bool {
                RHI::RHICommandBuffer cmd;
                if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
                if (!bendMap.StepGPU(cmd, { 0.0f, -6.0f }, 0.1f, stamps)) return false;
                return cmd.End() && cmd.Submit() && device.WaitIdle();
            };

            ok &= Check(stepBend({}), std::string(tag) + ": Check B zero-stamp bend step failed");
            world.GrassBendMap.WorldOriginXZ = bendMap.GetWorldOriginXZ();
            world.GrassBendMap.CoverageMeters = bendMap.GetCoverageMeters();
            world.GrassBendMap.Resolution = bendMap.GetResolution();
            world.GrassBendMap.RecoveryRate = bendMap.GetRecoveryRate();
            world.GrassBendMap.Texture = bendMap.GetTexture();
            world.GrassBendMap.ContentRevision = bendMap.GetContentRevision();

            RenderInstancedBatch bendBatch{};
            bendBatch.OwnerId = 45203ull;
            bendBatch.BatchId = 3ull;
            bendBatch.ContentRevision = 1u;
            bendBatch.Visible = true;
            bendBatch.EnableNanite = true;
            bendBatch.CullDistance = 200.0f;
            bendBatch.ShadowPolicy = RenderFoliageShadowPolicy::None;
            bendBatch.BoundsMin = { -3.0f, -0.5f, -9.0f };
            bendBatch.BoundsMax = { 3.0f, 2.5f, -3.0f };
            bendBatch.NativeMesh = canopyMesh;
            bendBatch.NativeView = canopyView;
            bendBatch.MaterialPath = bendMatPath.string();
            bendBatch.Material.MaterialPath = bendMatPath.string();
            bendBatch.Material.UseMaterialGraph = true;
            bendBatch.Instances = std::make_shared<std::vector<RenderFoliageInstancePOD>>(
                std::vector<RenderFoliageInstancePOD>{ MakeFoliageInstance(0.0f, 0.9f, -6.0f, 1.35f, 0xFF40CC40u, 33u) });
            bendBatch.VisibilityBitmask = { ~0ull };
            world.InstancedBatches = { bendBatch };

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 200.0f);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 1.1f, 0.5f), glm::vec3(0.0f, 0.9f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f, 1.1f, 0.5f));

            scoped.Ren.RenderWorldView(world, cam, &col, &dep, st, nullptr, vt, true);
            device.WaitIdle();
            ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": Check B unbent render failed");
            std::vector<uint32_t> pxNoBend;
            ok &= Check(ReadbackRGBA8Texture(device, col, pxNoBend), std::string(tag) + ": Check B unbent readback failed");

            RenderFoliageBendStamp actorStamp{};
            actorStamp.OwnerId = 45203ull;
            actorStamp.StampId = 1ull;
            actorStamp.Position = { 0.0f, 0.5f, -6.0f };
            actorStamp.Radius = 4.0f;
            actorStamp.Velocity = { 5.0f, 0.0f, 0.0f };
            actorStamp.Strength = 1.0f;
            const std::array<RenderFoliageBendStamp, 1> stamps{ actorStamp };
            ok &= Check(stepBend(stamps), std::string(tag) + ": Check B actor-stamp bend step failed");
            world.GrassBendMap.WorldOriginXZ = bendMap.GetWorldOriginXZ();
            world.GrassBendMap.Texture = bendMap.GetTexture();
            world.GrassBendMap.ContentRevision = bendMap.GetContentRevision();

            scoped.Ren.RenderWorldView(world, cam, &col, &dep, st, nullptr, vt, false);
            device.WaitIdle();
            ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": Check B bent render failed");
            const uint32_t visBend = countVisBufferPixels();
            std::vector<uint32_t> pxBent;
            ok &= Check(ReadbackRGBA8Texture(device, col, pxBent), std::string(tag) + ": Check B bent readback failed");

            uint32_t diffPixels = 0u;
            for (size_t i = 0u; i < pxNoBend.size() && i < pxBent.size(); ++i) {
                const int dr = std::abs(static_cast<int>(pxNoBend[i] & 0xFFu) - static_cast<int>(pxBent[i] & 0xFFu));
                const int dg = std::abs(static_cast<int>((pxNoBend[i] >> 8u) & 0xFFu) - static_cast<int>((pxBent[i] >> 8u) & 0xFFu));
                const int db = std::abs(static_cast<int>((pxNoBend[i] >> 16u) & 0xFFu) - static_cast<int>((pxBent[i] >> 16u) & 0xFFu));
                if (dr + dg + db > 10) ++diffPixels;
            }
            ok &= Check(visBend > 100u && diffPixels > 10u,
                        std::string(tag) + ": Check B GrassBendMap must deform Nanite MaterialGraph WPO (vis=" +
                        std::to_string(visBend) + ", diffPx=" + std::to_string(diffPixels) + ")");

            world.GrassBendMap = {};
            bendMap.Shutdown();
        }

        // Check C: NaniteMaxDistance -> Impostor handoff, and full CullDistance discard
        {
            world.DirectionalLight->Intensity = 3.2f;
            world.DirectionalLight->AmbientIntensity = 0.45f;
            RenderInstancedBatch handoff{};
            handoff.OwnerId = 45204ull;
            handoff.BatchId = 4ull;
            handoff.ContentRevision = 1u;
            handoff.Visible = true;
            handoff.EnableNanite = true;
            handoff.LODCount = 2u;
            handoff.LODDistances = { 10.0f, 15.0f, 15.0f, 120.0f };
            handoff.ScaleToZeroStart = 110.0f;
            handoff.CullDistance = 120.0f;
            handoff.DitherTransitionWidth = 2.0f;
            handoff.ShadowPolicy = RenderFoliageShadowPolicy::None;
            handoff.BoundsMin = { -8.0f, 0.0f, -33.0f };
            handoff.BoundsMax = { 8.0f, 8.0f, -17.0f };
            handoff.NativeMesh = canopyMesh;
            handoff.NativeView = canopyView;
            handoff.Material.RHIMaterialAsset = whiteMat;
            handoff.Material.AlbedoColor = { 0.90f, 0.90f, 0.90f, 1.0f };
            handoff.ImpostorAlbedoPath = impAlbPath.string();
            handoff.ImpostorNormalPath = impNrmPath.string();
            handoff.ImpostorDepthPath = impDepPath.string();

            auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
            for (int z = 0; z < 3; ++z) {
                for (int x = -1; x <= 1; ++x) {
                    insts->push_back(MakeFoliageInstance(static_cast<float>(x) * 4.0f, 0.0f, -25.0f - static_cast<float>(z) * 3.0f, 2.5f, 0xFF44CC55u, 400u + static_cast<uint32_t>(z * 3 + x + 1)));
                }
            }
            handoff.VisibilityBitmask = { ~0ull };
            handoff.Instances = insts;
            world.InstancedBatches = { handoff };
            ok &= Check(ResolveRenderWorldResources(world), std::string(tag) + ": Check C ResolveRenderWorldResources failed");

            PerspectiveCamera farCam;
            farCam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 300.0f);
            farCam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 3.0f, 15.0f), glm::vec3(0.0f, 2.5f, -26.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                 glm::vec3(0.0f, 3.0f, 15.0f));

            scoped.Ren.RenderWorldView(world, farCam, &col, &dep, st, nullptr, vt, true);
            device.WaitIdle();
            ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": Check C impostor handoff render failed");
            const uint32_t visBeyondHandoff = countVisBufferPixels();
            std::vector<uint32_t> pxHandoff;
            ok &= Check(ReadbackRGBA8Texture(device, col, pxHandoff), std::string(tag) + ": Check C handoff readback failed");
            const uint32_t litHandoff = CountNonBlackPixels(pxHandoff);
            ok &= Check(visBeyondHandoff == 0u && litHandoff > 30u,
                        std::string(tag) + ": Check C beyond NaniteMaxDistance must cull Nanite (vis=" +
                        std::to_string(visBeyondHandoff) + ") while Impostor draws (lit=" + std::to_string(litHandoff) + ")");

            // Strip impostor & lower CullDistance below camera range (40m > 15m) -> 0 pixels
            world.InstancedBatches[0].ContentRevision = 2u;
            world.InstancedBatches[0].ImpostorAlbedoPath.clear();
            world.InstancedBatches[0].ImpostorNormalPath.clear();
            world.InstancedBatches[0].ImpostorDepthPath.clear();
            world.InstancedBatches[0].ImpostorAlbedoTexture.reset();
            world.InstancedBatches[0].ImpostorNormalTexture.reset();
            world.InstancedBatches[0].ImpostorDepthTexture.reset();
            world.InstancedBatches[0].CullDistance = 15.0f;

            scoped.Ren.RenderWorldView(world, farCam, &col, &dep, st, nullptr, vt, false);
            device.WaitIdle();
            ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": Check C distance-cull render failed");
            const uint32_t visCulled = countVisBufferPixels();
            std::vector<uint32_t> pxCulled;
            ok &= Check(ReadbackRGBA8Texture(device, col, pxCulled), std::string(tag) + ": Check C cull readback failed");
            const uint32_t litCulled = CountNonBlackPixels(pxCulled);
            ok &= Check(visCulled == 0u && litCulled == 0u,
                        std::string(tag) + ": Check C beyond CullDistance without impostor must draw 0 pixels (vis=" +
                        std::to_string(visCulled) + ", lit=" + std::to_string(litCulled) + ")");

            // Check D: EnableNanite = false falls back cleanly to Forward+ with 0 VisBuffer ownership
            world.InstancedBatches[0].ContentRevision = 3u;
            world.InstancedBatches[0].EnableNanite = false;
            world.InstancedBatches[0].CullDistance = 120.0f;
            world.InstancedBatches[0].Instances = std::make_shared<std::vector<RenderFoliageInstancePOD>>(
                std::vector<RenderFoliageInstancePOD>{ MakeFoliageInstance(0.0f, 0.9f, -6.0f, 1.3f, 0xFF3388FFu, 55u) });
            world.InstancedBatches[0].BoundsMin = { -3.0f, -0.5f, -9.0f };
            world.InstancedBatches[0].BoundsMax = { 3.0f, 2.5f, -3.0f };

            PerspectiveCamera nearCam;
            nearCam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 200.0f);
            nearCam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 1.1f, 1.0f), glm::vec3(0.0f, 0.9f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 1.1f, 1.0f));
            scoped.Ren.RenderWorldView(world, nearCam, &col, &dep, st, nullptr, vt, true);
            device.WaitIdle();
            ok &= Check(scoped.Ren.WasLastRenderSuccessful(), std::string(tag) + ": Check D Forward+ fallback render failed");
            const uint32_t visNonNanite = countVisBufferPixels();
            std::vector<uint32_t> pxNonNanite;
            ok &= Check(ReadbackRGBA8Texture(device, col, pxNonNanite), std::string(tag) + ": Check D fallback readback failed");
            const uint32_t litNonNanite = CountNonBlackPixels(pxNonNanite);
            ok &= Check(visNonNanite == 0u && litNonNanite > 200u,
                        std::string(tag) + ": Check D EnableNanite=false must bypass VisBuffer (vis=" +
                        std::to_string(visNonNanite) + ") and render via Forward+ (lit=" + std::to_string(litNonNanite) + ")");
        }

        vt.reset();
        col.Shutdown();
        dep.Shutdown();
        world.InstancedBatches.clear();
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " " << tag
                  << ": GPU Nanite Foliage Full Parity (VisBuffer tint, BendMap WPO, NaniteMaxDistance->Impostor, Non-Nanite fallback)\n";
        return ok;
    }

    bool Test_OpenWorld1MGrassAnd100KTreesScorecard(RHI::RHIDevice& device,
                                                    const char* tag,
                                                    const std::filesystem::path& workDir,
                                                    const std::filesystem::path& impAlbPath,
                                                    const std::filesystem::path& impNrmPath,
                                                    const std::filesystem::path& impDepPath,
                                                    uint32_t width,
                                                    uint32_t height,
                                                    uint32_t timedFrames,
                                                    const std::filesystem::path& exportJsonPath) {
        bool ok = true;
        const std::filesystem::path grassMeshPath = workDir / "m45_grass_clump32.kiteasset";
        const std::filesystem::path treeMeshPath = workDir / "m45_oak_tree.kiteasset";
        if (!std::filesystem::exists(grassMeshPath)) {
            ok &= Check(ExportGrassClump32Mesh(grassMeshPath), std::string(tag) + ": failed exporting grass clump mesh");
        }
        if (!std::filesystem::exists(treeMeshPath)) {
            ok &= Check(ExportStylizedTreeMesh(treeMeshPath), std::string(tag) + ": failed exporting stylized tree mesh");
        }
        if (!ok) return false;

        PersistentGrassBendMap bendMap;
        ok &= Check(bendMap.Init({ 256u, 64.0f, 1.5f }), std::string(tag) + ": PersistentGrassBendMap::Init failed");
        if (!ok) return false;

        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            bendMap.Shutdown();
            return false;
        }
        auto& renderer = scoped.Ren;

        auto dispatchBendStep = [&](uint32_t frameIdx) -> bool {
            std::array<RenderFoliageBendStamp, 4> stamps{};
            for (uint32_t s = 0u; s < 4u; ++s) {
                const float phase = static_cast<float>(frameIdx) * 0.15f + static_cast<float>(s) * 1.57f;
                stamps[s].OwnerId = 4502ull;
                stamps[s].StampId = s + 1u;
                stamps[s].Position = { std::sin(phase) * 12.0f, 0.0f, -25.0f + std::cos(phase) * 12.0f };
                stamps[s].Radius = 2.5f;
                stamps[s].Velocity = { std::cos(phase) * 3.0f, 0.0f, -std::sin(phase) * 3.0f };
                stamps[s].Strength = 1.0f;
            }
            RHI::RHICommandBuffer cmd;
            if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
            if (!bendMap.StepGPU(cmd, { 0.0f, -25.0f }, 0.016f, stamps)) return false;
            return cmd.End() && cmd.Submit() && device.WaitIdle();
        };

        ok &= Check(dispatchBendStep(0u), std::string(tag) + ": initial StepGPU bend dispatch failed");

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 0.85f, 0.55f));
        sun.Intensity = 3.2f;
        sun.AmbientIntensity = 0.30f;
        sun.CastsShadows = true;
        world.DirectionalLight = sun;

        world.GrassBendMap.WorldOriginXZ = bendMap.GetWorldOriginXZ();
        world.GrassBendMap.CoverageMeters = bendMap.GetCoverageMeters();
        world.GrassBendMap.Resolution = bendMap.GetResolution();
        world.GrassBendMap.RecoveryRate = bendMap.GetRecoveryRate();
        world.GrassBendMap.Texture = bendMap.GetTexture();
        world.GrassBendMap.ContentRevision = bendMap.GetContentRevision();

        constexpr uint32_t kGrassClumps = 32768u; // 32768 * 32 blades = 1,048,576 grass blades
        constexpr uint32_t kNearTrees = 4000u;
        constexpr uint32_t kImpostorTrees = 96000u;

        // Batch 0: 32,768 Procedural Grass Clumps = 1,048,576 blades
        {
            RenderInstancedBatch b{};
            b.OwnerId = 4510ull;
            b.BatchId = 100ull;
            b.ContentRevision = 1u;
            b.Visible = true;
            b.SpeciesId = "MeadowGrass1M";
            b.LODCount = 1u;
            b.MeshPaths[0] = grassMeshPath.string();
            b.ScaleToZeroStart = 65.0f;
            b.CullDistance = 95.0f;
            b.DitherTransitionWidth = 10.0f;
            b.ShadowPolicy = RenderFoliageShadowPolicy::None;
            b.BoundsMin = { -46.0f, 0.0f, -86.0f };
            b.BoundsMax = { 46.0f, 1.0f, 1.0f };
            b.Material.AlbedoColor = { 0.18f, 0.72f, 0.22f, 1.0f };
            b.Material.Roughness = 0.65f;

            auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
            insts->reserve(kGrassClumps);
            for (uint32_t i = 0u; i < kGrassClumps; ++i) {
                const uint32_t gx = i % 256u;
                const uint32_t gz = i / 256u;
                const float jx = static_cast<float>((i * 37u) % 100u) * 0.003f;
                const float jz = static_cast<float>((i * 73u) % 100u) * 0.006f;
                const float x = -45.0f + (static_cast<float>(gx) / 255.0f) * 90.0f + jx;
                const float z = -85.0f + (static_cast<float>(gz) / 127.0f) * 85.0f + jz;
                const float sc = 0.85f + static_cast<float>((i * 19u) % 10u) * 0.03f;
                const uint32_t tint = 0xFF288838u + ((i * 13u) & 0x001F1F0Fu);
                insts->push_back(MakeFoliageInstance(x, 0.0f, z, sc, tint, 100000u + i));
            }
            b.VisibilityBitmask.assign((insts->size() + 63u) / 64u, ~0ull);
            b.Instances = std::move(insts);
            world.InstancedBatches.push_back(std::move(b));
        }

        // Batch 1: 4,000 Near 3D Trees
        {
            RenderInstancedBatch b{};
            b.OwnerId = 4511ull;
            b.BatchId = 200ull;
            b.ContentRevision = 1u;
            b.Visible = true;
            b.SpeciesId = "OakTreeNear";
            b.LODCount = 3u;
            b.LODDistances = { 35.0f, 85.0f, 140.0f, 900.0f };
            b.MeshPaths[0] = treeMeshPath.string();
            b.ScaleToZeroStart = 850.0f;
            b.CullDistance = 900.0f;
            b.DitherTransitionWidth = 12.0f;
            b.ShadowPolicy = RenderFoliageShadowPolicy::NearOnly;
            b.BoundsMin = { -4.0f, 0.0f, -4.0f };
            b.BoundsMax = { 4.0f, 8.0f, 4.0f };
            b.ImpostorAlbedoPath = impAlbPath.string();
            b.ImpostorNormalPath = impNrmPath.string();
            b.ImpostorDepthPath = impDepPath.string();
            b.Material.AlbedoColor = { 0.16f, 0.58f, 0.20f, 1.0f };
            b.Material.Roughness = 0.70f;

            auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
            insts->reserve(kNearTrees);
            for (uint32_t i = 0u; i < kNearTrees; ++i) {
                const uint32_t gx = i % 80u;
                const uint32_t gz = i / 80u;
                const float x = -120.0f + (static_cast<float>(gx) / 79.0f) * 240.0f;
                const float z = -155.0f + (static_cast<float>(gz) / 49.0f) * 143.0f;
                const float sc = 0.9f + static_cast<float>(i % 5u) * 0.08f;
                insts->push_back(MakeFoliageInstance(x, 0.0f, z, sc, 0xFF349C3Cu, 200000u + i));
            }
            b.VisibilityBitmask.assign((insts->size() + 63u) / 64u, ~0ull);
            b.Instances = std::move(insts);
            world.InstancedBatches.push_back(std::move(b));
        }

        // Batch 2: 96,000 Distant Octahedral Impostor Trees (total Trees = 100,000)
        {
            RenderInstancedBatch b{};
            b.OwnerId = 4512ull;
            b.BatchId = 300ull;
            b.ContentRevision = 1u;
            b.Visible = true;
            b.SpeciesId = "OakTreeDistant";
            b.LODCount = 3u;
            b.LODDistances = { 35.0f, 85.0f, 140.0f, 900.0f };
            b.ScaleToZeroStart = 860.0f;
            b.CullDistance = 920.0f;
            b.DitherTransitionWidth = 12.0f;
            b.ShadowPolicy = RenderFoliageShadowPolicy::None;
            b.BoundsMin = { -4.0f, 0.0f, -4.0f };
            b.BoundsMax = { 4.0f, 8.0f, 4.0f };
            b.ImpostorAlbedoPath = impAlbPath.string();
            b.ImpostorNormalPath = impNrmPath.string();
            b.ImpostorDepthPath = impDepPath.string();

            auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
            insts->reserve(kImpostorTrees);
            for (uint32_t i = 0u; i < kImpostorTrees; ++i) {
                const uint32_t gx = i % 320u;
                const uint32_t gz = i / 320u;
                const float x = -450.0f + (static_cast<float>(gx) / 319.0f) * 900.0f;
                const float z = -880.0f + (static_cast<float>(gz) / 299.0f) * 735.0f;
                const float sc = 0.95f + static_cast<float>(i % 4u) * 0.12f;
                insts->push_back(MakeFoliageInstance(x, 0.0f, z, sc, 0xFF3EA844u, 300000u + i));
            }
            b.VisibilityBitmask.assign((insts->size() + 63u) / 64u, ~0ull);
            b.Instances = std::move(insts);
            world.InstancedBatches.push_back(std::move(b));
        }

        ok &= Check(ResolveRenderWorldResources(world), std::string(tag) + ": scorecard ResolveRenderWorldResources failed");
        if (!ok) {
            bendMap.Shutdown();
            return false;
        }

        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(width, height, "M45ScoreOpen", col, dep), std::string(tag) + ": open-world targets failed")) {
            bendMap.Shutdown();
            return false;
        }

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(width) / static_cast<float>(height), 0.25f, 1500.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 12.0f, 10.0f), glm::vec3(0.0f, 4.0f, -120.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 12.0f, 10.0f));

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::GPUIndirectLOD;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = true;
        settings.EnableVirtualShadowMaps = true;

        // 4 warmup frames to settle 3-slot rings & shader caches before timing
        for (uint32_t f = 0u; f < 4u; ++f) {
            ok &= Check(dispatchBendStep(f + 1u), std::string(tag) + ": warmup bend step failed");
            world.GrassBendMap.WorldOriginXZ = bendMap.GetWorldOriginXZ();
            world.GrassBendMap.Texture = bendMap.GetTexture();
            world.GrassBendMap.ContentRevision = bendMap.GetContentRevision();
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": warmup RenderWorldView failed at frame " + std::to_string(f));
        }

#if KITE_ENABLE_PROFILER
        auto& prof = ProfilerSession::Get();
        BenchmarkMetadata meta{};
        meta.Backend = tag;
        meta.Resolution = std::to_string(width) + "x" + std::to_string(height);
        meta.QualityPreset = "High";
        prof.BeginBenchmarkCapture(meta);
#endif

        std::vector<double> cpuSamplesMs;
        std::vector<double> gpuSamplesMs;
        cpuSamplesMs.reserve(timedFrames);
        gpuSamplesMs.reserve(timedFrames);
        uint64_t memStart = 0ull, memEnd = 0ull;

        for (uint32_t f = 0u; f < timedFrames; ++f) {
            const uint64_t frameIdx = static_cast<uint64_t>(2000u + f);
#if KITE_ENABLE_PROFILER
            prof.BeginFrame(frameIdx);
#endif
            ok &= Check(dispatchBendStep(f + 10u), std::string(tag) + ": timed bend step failed");
            world.GrassBendMap.WorldOriginXZ = bendMap.GetWorldOriginXZ();
            world.GrassBendMap.Texture = bendMap.GetTexture();
            world.GrassBendMap.ContentRevision = bendMap.GetContentRevision();

            const auto t0 = std::chrono::steady_clock::now();
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            device.WaitIdle();
            const auto t1 = std::chrono::steady_clock::now();
            const double frameMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            cpuSamplesMs.push_back(frameMs);

            ok &= Check(renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": timed RenderWorldView failed at frame " + std::to_string(f));
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            if (diag.GPUValidity == DiagnosticValidity::Valid && diag.GPUTimeMilliseconds > 0.0) {
                gpuSamplesMs.push_back(diag.GPUTimeMilliseconds);
            }
            const uint64_t memNow = MemoryTelemetryRegistry::Get().GetSnapshot().TotalPhysicalBytes;
            if (f == 0u) memStart = memNow;
            memEnd = memNow;

#if KITE_ENABLE_PROFILER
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
        ok &= Check(ReadbackRGBA8Texture(device, col, finalPx), std::string(tag) + ": open-world readback failed");
        const uint32_t lit = CountNonBlackPixels(finalPx);
        ok &= Check(lit > 500u, std::string(tag) + ": open-world scorecard rendered <500 lit pixels (got " + std::to_string(lit) + ")");
        ok &= Check(std::abs(steadyDelta) <= 65536,
                    std::string(tag) + ": steady-state memory delta exceeded 64KB (" + std::to_string(steadyDelta) + "B)");

        std::cout << std::fixed << std::setprecision(2)
                  << "[SCORECARD] Backend=" << tag
                  << " Res=" << width << "x" << height
                  << " GrassBlades=" << (kGrassClumps * 32u)
                  << " GrassClumps=" << kGrassClumps
                  << " Trees=" << (kNearTrees + kImpostorTrees)
                  << " NearTrees=" << kNearTrees
                  << " ImpostorTrees=" << kImpostorTrees
                  << " Frames=" << timedFrames
                  << " AvgFrameMs=" << avgCpu
                  << " P50FrameMs=" << p50Cpu
                  << " P95FrameMs=" << p95Cpu
                  << " AvgGpuMs=" << avgGpu
                  << " P50GpuMs=" << p50Gpu
                  << " P95GpuMs=" << p95Gpu
                  << " SteadyMemDeltaBytes=" << steadyDelta
                  << " LitPixels=" << lit
                  << " BendMapGPU=1 ImpostorGPUCapture=1\n";

        col.Shutdown();
        dep.Shutdown();
        world.InstancedBatches.clear();
        world.GrassBendMap.Texture.reset();
        bendMap.Shutdown();
        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend,
                       bool enableValidation,
                       uint32_t width,
                       uint32_t height,
                       uint32_t timedFrames,
                       const std::filesystem::path& exportJsonPath,
                       const std::filesystem::path& workDir) {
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
            bool DidInitCompiler = false;
            bool DidInitBindless = false;
            ~DevGuard() {
                if (DidInitBindless) {
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                }
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (DidInitCompiler && RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard{};

        if (!RHI::RHIShaderCompiler::Get().IsInitialized()) {
            if (!Check(RHI::RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) return false;
            devGuard.DidInitCompiler = true;
        }
        if (!RHI::RHIBindlessRegistry::Get().IsInitialized()) {
            if (!Check(RHI::RHIBindlessRegistry::Get().Init(2048u), "RHIBindlessRegistry::Init failed")) return false;
            devGuard.DidInitBindless = true;
        }

        const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        std::filesystem::path impAlb, impNrm, impDep;
        ok &= Test_GPUImpostorBakeAndLivePass(device, tag, workDir, impAlb, impNrm, impDep);
        if (ok) {
            ok &= Test_NaniteFoliageFullParityGPU(device, tag, workDir, impAlb, impNrm, impDep);
        }
        if (ok) {
            ok &= Test_OpenWorld1MGrassAnd100KTreesScorecard(
                device, tag, workDir, impAlb, impNrm, impDep, width, height, timedFrames, exportJsonPath);
        }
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
    bool runGPU = false;
    bool enableValidation = true;
    bool runD3D12 = true;
    bool runVulkan = true;
    uint32_t width = 640u;
    uint32_t height = 360u;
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
        } else if (arg == "--full") {
            width = 1280u;
            height = 720u;
            timedFrames = 24u;
            enableValidation = false;
        } else if (arg == "--frames" && i + 1 < argc) {
            timedFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--width" && i + 1 < argc) {
            width = static_cast<uint32_t>(std::max(64, std::atoi(argv[++i])));
        } else if (arg == "--height" && i + 1 < argc) {
            height = static_cast<uint32_t>(std::max(64, std::atoi(argv[++i])));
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

    std::error_code ec;
    const std::filesystem::path workDir = std::filesystem::temp_directory_path(ec) / "KiteM45Foliage2Scorecard";
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);

    bool ok = true;
    if (runCPU) {
        ok &= Test_FoliageImpostorPassShaderDXILAndSPIRV();
        ok &= Test_ImpostorBakerTexturedAlphaCutoutCPU();
        ok &= Test_AssetLinterF007(workDir);
        ok &= Test_ZeroDiskProceduralGrass1MScaleCPU();
        ok &= Test_NaniteFoliageSpeciesAndPreserveAreaCookCPU();
    }

    if (runGPU) {
        auto deriveBackendJson = [&](const char* suffix) -> std::filesystem::path {
            if (exportJsonPath.empty()) return {};
            if (!runD3D12 || !runVulkan) return exportJsonPath;
            return exportJsonPath.parent_path() / (exportJsonPath.stem().string() + suffix + exportJsonPath.extension().string());
        };
        if (runD3D12) {
            ok &= RunGPUBackend(RHI::RHIType::Direct3D12, enableValidation, width, height, timedFrames,
                                deriveBackendJson("_d3d12"), workDir);
        }
        if (runVulkan) {
            ok &= RunGPUBackend(RHI::RHIType::Vulkan, enableValidation, width, height, timedFrames,
                                deriveBackendJson("_vulkan"), workDir);
        }
    }

    std::filesystem::remove_all(workDir, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "[FAIL] KiteM45Foliage2ScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "[PASS] KiteM45Foliage2ScorecardTests PASSED\n";
    return 0;
}
