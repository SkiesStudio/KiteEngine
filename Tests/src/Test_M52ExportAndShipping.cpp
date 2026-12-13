#include <Kite/AssetLinter.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialLayer.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include "Test_M50Readback.hpp"
#include "Test_MinimalRenderSettings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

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

    std::string LowerAscii(std::string s) {
        std::replace(s.begin(), s.end(), '\\', '/');
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    bool GraphHasReachable(const CookGraph& g, std::string_view expectedLower) {
        for (const auto& r : g.ReachableRuntimeAssets) {
            if (LowerAscii(r) == expectedLower) return true;
        }
        return false;
    }

    bool HasDiag(const AssetLintReport& report, CookGraphDiagnosticSeverity sev, std::string_view code) {
        for (const auto& d : report.Diagnostics) {
            if (d.Severity == sev && d.Code == code) return true;
        }
        return false;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52Export_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteSolidTgaRGBA(const std::filesystem::path& path, uint32_t w, uint32_t h,
                           uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::vector<uint8_t> tga(18u + static_cast<size_t>(w) * h * 4u, 0u);
        tga[2] = 2u;
        tga[12] = static_cast<uint8_t>(w & 0xFFu);
        tga[13] = static_cast<uint8_t>((w >> 8u) & 0xFFu);
        tga[14] = static_cast<uint8_t>(h & 0xFFu);
        tga[15] = static_cast<uint8_t>((h >> 8u) & 0xFFu);
        tga[16] = 32u;
        tga[17] = 8u;
        for (size_t px = 0u; px < static_cast<size_t>(w) * h; ++px) {
            const size_t off = 18u + px * 4u;
            tga[off + 0] = b;
            tga[off + 1] = g;
            tga[off + 2] = r;
            tga[off + 3] = a;
        }
        return FileSystem::WriteBinaryFileAtomically(path, tga.data(), tga.size());
    }

    MaterialGraphDocument BuildHeightMasterGraph() {
        const MaterialGraphDocument* stdPbr = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
        MaterialGraphDocument doc = stdPbr ? *stdPbr : MaterialGraph::Create("M_HeightMaster");
        doc.Identity = 940100ull;
        doc.Name = "M_HeightMaster";
        for (auto& node : doc.Nodes) {
            if (node.Type != "TextureParameter2D" && node.Type != "ParallaxOcclusionMapping") continue;
            std::string paramName;
            for (const auto& p : node.Properties) {
                if (p.Name == "parameterName") {
                    if (const auto* s = std::get_if<std::string>(&p.Value)) paramName = *s;
                }
            }
            std::string mappedTex;
            if (paramName == "AlbedoMap" || paramName == "EmissiveMap") mappedTex = "textures/Height_Albedo.tga";
            else if (paramName == "NormalMap" || paramName == "DetailNormalMap") mappedTex = "textures/Height_Normal.tga";
            else if (paramName == "ORMMap") mappedTex = "textures/Height_ORM.tga";
            else if (paramName == "HeightMap") mappedTex = "textures/Height_H.tga";
            if (!mappedTex.empty()) {
                for (auto& p : node.Properties) {
                    if (p.Name == "texturePath") {
                        p.Value = mappedTex;
                    }
                }
            }
        }
        return doc;
    }

    MaterialGraphDocument BuildMpcSurfaceGraph(const std::string& mpcVfs) {
        MaterialGraphDocument doc = MaterialGraph::Create("M_MpcSurface");
        doc.Identity = 940101ull;
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        MaterialGraphNode mpcNode{};
        mpcNode.ID = 2u;
        mpcNode.Type = "CollectionParameter";
        mpcNode.Properties = {
            { "collectionPath", mpcVfs, {} },
            { "parameterName", std::string("GlobalTint"), {} },
            { "parameterKind", std::string("Vector"), {} },
            { "slotIndex", MakeVal(MaterialValueType::Float, { 0.0f }), {} },
            { "parameterIndex", MakeVal(MaterialValueType::Float, { 0.0f }), {} }
        };
        mpcNode.Outputs = {
            { "value", MaterialValueType::Float, {} },
            { "rgb", MaterialValueType::Float3, {} },
            { "rgba", MaterialValueType::Float4, {} }
        };

        MaterialGraphNode roughConst{};
        roughConst.ID = 3u;
        roughConst.Type = "Constant";
        roughConst.Properties = { { "value", MakeVal(MaterialValueType::Float, { 0.5f }), {} } };
        roughConst.Outputs = { { "value", MaterialValueType::Float, {} } };

        doc.Nodes.push_back(std::move(mpcNode));
        doc.Nodes.push_back(std::move(roughConst));
        doc.Connections = {
            { { 2u, "rgb" }, { 1u, "BaseColor" } },
            { { 3u, "value" }, { 1u, "Roughness" } }
        };
        return doc;
    }

    struct M52FixturePaths {
        std::filesystem::path ProjectPath;
        std::filesystem::path AssetDir;
        std::string SceneVfs = "scenes/Main.kitescene";
        std::string MpcVfs = "collections/MPC_WorldTint.kiteasset";
        std::string HeightMasterVfs = "materials/M_HeightMaster.kiteasset";
        std::string HeightInstanceVfs = "materials/MI_HeightSurface.kiteasset";
        std::string LayerSoilVfs = "layers/ML_CustomSoil.kiteasset";
        std::string LayerMossVfs = "layers/ML_CustomMoss.kiteasset";
        std::string BlendVfs = "blends/MLB_CustomBlend.kiteasset";
        std::string MaskTexVfs = "textures/LayerMask.tga";
        std::string LayeredInstanceVfs = "materials/MI_LayeredSurface.kiteasset";
        std::string MpcGraphVfs = "materials/M_MpcSurface.kiteasset";
        std::string TerrainMatVfs = "materials/M_TerrainSurface.kiteasset";
        std::string HeightAlbTexVfs = "textures/Height_Albedo.tga";
        std::string HeightNrmTexVfs = "textures/Height_Normal.tga";
        std::string HeightOrmTexVfs = "textures/Height_ORM.tga";
        std::string HeightMapTexVfs = "textures/Height_H.tga";
    };

    bool BuildReachableM52Fixture(const std::filesystem::path& projectRoot, M52FixturePaths& out) {
        bool ok = true;
        out.ProjectPath = projectRoot / "M52ExportFixture.kiteproj";
        out.AssetDir = projectRoot / "Content";
        std::filesystem::create_directories(out.AssetDir / "scenes");
        std::filesystem::create_directories(out.AssetDir / "materials");
        std::filesystem::create_directories(out.AssetDir / "layers");
        std::filesystem::create_directories(out.AssetDir / "blends");
        std::filesystem::create_directories(out.AssetDir / "collections");
        std::filesystem::create_directories(out.AssetDir / "textures");

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        struct DirGuard {
            std::filesystem::path Prev;
            ~DirGuard() { FileSystem::SetAssetDirectory(Prev); }
        } dirGuard{ prevAssetDir };
        FileSystem::SetAssetDirectory(out.AssetDir);

        auto proj = std::make_shared<Project>();
        auto& cfg = proj->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "M52ExportFixture";
        cfg.AssetDirectory = "Content";
        cfg.StartScene = out.SceneVfs;
        cfg.DefaultCookProfile = "Shipping";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        for (auto& prof : cfg.CookProfiles) {
            prof.TextureCompressionPolicy = "Uncompressed";
        }
        ok &= Check(ProjectSerializer(proj).Serialize(out.ProjectPath), "Fixture: save project");

        ok &= Check(WriteSolidTgaRGBA(out.AssetDir / out.HeightAlbTexVfs, 8u, 8u, 180u, 150u, 110u, 255u) &&
                    WriteSolidTgaRGBA(out.AssetDir / out.HeightNrmTexVfs, 8u, 8u, 128u, 128u, 255u, 255u) &&
                    WriteSolidTgaRGBA(out.AssetDir / out.HeightOrmTexVfs, 8u, 8u, 255u, 180u, 0u, 255u) &&
                    WriteSolidTgaRGBA(out.AssetDir / out.HeightMapTexVfs, 8u, 8u, 190u, 190u, 190u, 255u) &&
                    WriteSolidTgaRGBA(out.AssetDir / out.MaskTexVfs, 8u, 8u, 200u, 0u, 0u, 255u),
                    "Fixture: write RGBA textures");

        MaterialParameterCollectionDocument mpc = MaterialParameterCollectionCodec::Create("MPC_WorldTint", 0u);
        mpc.Identity = 940050ull;
        mpc.Vectors.push_back({ "GlobalTint", glm::vec4(0.90f, 0.25f, 0.20f, 1.0f) });
        ok &= Check(MaterialParameterCollectionCodec::Save(out.AssetDir / out.MpcVfs, mpc), "Fixture: save MPC");

        const MaterialGraphDocument heightMaster = BuildHeightMasterGraph();
        MaterialGraphDiagnostic mgSaveDiag{};
        ok &= Check(MaterialGraph::Save(out.AssetDir / out.HeightMasterVfs, heightMaster, &mgSaveDiag),
                    "Fixture: save HeightMaster: " + mgSaveDiag.Message);

        MaterialInstanceDocument heightMi = MaterialInstanceCodec::Create(
            "MI_HeightSurface", out.HeightMasterVfs, heightMaster.Identity);
        heightMi.Identity = 940150ull;
        heightMi.StaticSwitchOverrides["UseAlbedoMap"] = true;
        heightMi.StaticSwitchOverrides["UseNormalMap"] = true;
        heightMi.StaticSwitchOverrides["UseORMMap"] = true;
        heightMi.StaticSwitchOverrides["EnableParallaxOcclusion"] = true;
        heightMi.TextureOverrides["AlbedoMap"] = out.HeightAlbTexVfs;
        heightMi.TextureOverrides["NormalMap"] = out.HeightNrmTexVfs;
        heightMi.TextureOverrides["ORMMap"] = out.HeightOrmTexVfs;
        heightMi.TextureOverrides["HeightMap"] = out.HeightMapTexVfs;
        heightMi.ScalarOverrides["DisplacementMagnitude"] = MakeVal(MaterialValueType::Float, { 0.045f });
        ok &= Check(MaterialInstanceCodec::Save(out.AssetDir / out.HeightInstanceVfs, heightMi),
                    "Fixture: save MI_HeightSurface");

        const MaterialLayerDocument* builtinSoil = MaterialLayerRegistry::FindBuiltinLayer("builtin://layers/ML_Soil");
        const MaterialLayerDocument* builtinGrass = MaterialLayerRegistry::FindBuiltinLayer("builtin://layers/ML_Grass");
        const MaterialLayerBlendDocument* builtinBlend = MaterialLayerRegistry::FindBuiltinBlend("builtin://blends/MLB_WeightBlend");
        if (!builtinSoil || !builtinGrass || !builtinBlend) {
            return Check(false, "Fixture: missing builtin layers/blends");
        }
        MaterialLayerDocument layerSoil = *builtinSoil;
        layerSoil.Identity = 940201ull;
        layerSoil.Name = "ML_CustomSoil";
        MaterialLayerDocument layerMoss = *builtinGrass;
        layerMoss.Identity = 940202ull;
        layerMoss.Name = "ML_CustomMoss";
        MaterialLayerBlendDocument customBlend = *builtinBlend;
        customBlend.Identity = 940203ull;
        customBlend.Name = "MLB_CustomBlend";
        std::string ioErr;
        ok &= Check(MaterialLayerCodec::Save(out.AssetDir / out.LayerSoilVfs, layerSoil, &ioErr) &&
                    MaterialLayerCodec::Save(out.AssetDir / out.LayerMossVfs, layerMoss, &ioErr) &&
                    MaterialLayerBlendCodec::Save(out.AssetDir / out.BlendVfs, customBlend, &ioErr),
                    "Fixture: save MaterialLayers & MaterialLayerBlend: " + ioErr);

        MaterialInstanceDocument layeredMi = MaterialInstanceCodec::Create(
            "MI_LayeredSurface", BuiltinMasterMaterials::kStandardPBR, 0ull);
        layeredMi.Identity = 940250ull;
        MaterialLayerStackEntry baseEntry{};
        baseEntry.LayerID = 101ull;
        baseEntry.Label = "SoilBase";
        baseEntry.LayerAssetPath = out.LayerSoilVfs;
        MaterialLayerStackEntry topEntry{};
        topEntry.LayerID = 102ull;
        topEntry.Label = "MossCoat";
        topEntry.LayerAssetPath = out.LayerMossVfs;
        topEntry.BlendAssetPath = out.BlendVfs;
        topEntry.MaskTexturePath = out.MaskTexVfs;
        topEntry.MaskChannel = "R";
        layeredMi.LayerStack = { baseEntry, topEntry };
        ok &= Check(MaterialInstanceCodec::Save(out.AssetDir / out.LayeredInstanceVfs, layeredMi),
                    "Fixture: save MI_LayeredSurface");

        const MaterialGraphDocument mpcGraph = BuildMpcSurfaceGraph(out.MpcVfs);
        ok &= Check(MaterialGraph::Save(out.AssetDir / out.MpcGraphVfs, mpcGraph),
                    "Fixture: save M_MpcSurface");

        Material terrainMat("M_TerrainSurface");
        terrainMat.SetHandle(UUID(940300ull));
        terrainMat.SetAlbedoPath(out.HeightAlbTexVfs);
        terrainMat.SetUseAlbedoMap(true);
        terrainMat.SetNormalPath(out.HeightNrmTexVfs);
        terrainMat.SetUseNormalMap(true);
        terrainMat.SetHeightPath(out.HeightMapTexVfs);
        terrainMat.SetUseHeightMap(true);
        terrainMat.SetReliefMode(MaterialReliefMode::Auto);
        terrainMat.SetDisplacementMagnitude(0.04f);
        ok &= Check(terrainMat.Save(out.AssetDir / out.TerrainMatVfs), "Fixture: save M_TerrainSurface");

        Scene scene;
        {
            Entity sun = scene.CreateEntityWithUUID(UUID(941000ull), "SunLight");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.DirectionMode = SunDirectionMode::AzimuthElevation;
            dl.Azimuth = 25.0f;
            dl.Elevation = 45.0f;
            dl.Color = glm::vec3(1.0f);
            dl.Intensity = 2.0f;
            dl.AmbientIntensity = 0.45f;
            dl.CastShadows = false;
            dl.AtmosphereSunLight = false;
        }
        auto addSurface = [&](uint64_t uuid, const char* name, const glm::vec3& pos,
                              const std::string& matPath, UUID matHandle, bool useGraph) {
            Entity e = scene.CreateEntityWithUUID(UUID(uuid), name);
            auto& tc = e.GetComponent<TransformComponent>();
            tc.Translation = pos;
            tc.Scale = glm::vec3(0.45f);
            auto& mi = e.AddComponent<MeshInstance3D>();
            mi.AssetPath = "builtin://sphere";
            auto& mc = e.AddComponent<MaterialComponent>();
            mc.MaterialHandle = matHandle;
            mc.AssetPath = matPath;
            mc.UseMaterialGraph = useGraph;
        };
        addSurface(941001ull, "HeightSurface", { -1.2f, 0.0f, 0.0f }, out.HeightInstanceVfs, heightMi.Identity, true);
        addSurface(941002ull, "LayeredSurface", { -0.4f, 0.0f, 0.0f }, out.LayeredInstanceVfs, layeredMi.Identity, true);
        addSurface(941003ull, "MpcSurface", { +0.4f, 0.0f, 0.0f }, out.MpcGraphVfs, mpcGraph.Identity, true);
        addSurface(941004ull, "TerrainSurface", { +1.2f, 0.0f, 0.0f }, out.TerrainMatVfs, UUID(940300ull), false);

        ok &= Check(SceneSerializer(&scene).Serialize(out.AssetDir / out.SceneVfs),
                    "Fixture: save Main.kitescene");
        return ok;
    }

    bool RunCPUExportAndNegativeTests() {
        bool ok = true;
        ScopedTempDir tmp("cpu");
        M52FixturePaths fx{};
        ok &= BuildReachableM52Fixture(tmp.Root / "Proj", fx);

        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";

        CookGraphBuildOptions graphOpts{};
        CookSnapshot cookSnap{};
        CookGraph cookGraph{};
        const bool graphOk = CookGraphBuilder::BuildFromProject(fx.ProjectPath, cookSnap, cookGraph, graphOpts);
        ok &= Check(graphOk, "R23 CPU: CookGraphBuilder succeeded");
        ok &= Check(GraphHasReachable(cookGraph, LowerAscii(fx.HeightInstanceVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.HeightMasterVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.HeightMapTexVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.LayeredInstanceVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.LayerSoilVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.LayerMossVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.BlendVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.MaskTexVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.MpcGraphVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.MpcVfs)) &&
                    GraphHasReachable(cookGraph, LowerAscii(fx.TerrainMatVfs)),
                    "R23 CPU: CookGraph reached height, layer, blend, mask, MPC, and terrain assets");

        AssetLintOptions lintOpts{};
        lintOpts.ShaderDirectory = shaderDir;
        lintOpts.ValidateM37ShaderPrewarm = false; // Full Shipping M37/M51 prewarm lint runs inside CookProject preflight below
        const AssetLintReport lintRep = AssetLinter::LintProject(fx.ProjectPath, lintOpts);
        ok &= Check(lintRep.Passed() && lintRep.ErrorCount == 0u,
                    "R23 CPU: AssetLinter passes on reachable M52 fixture");

        CookSettings cookCfg{};
        cookCfg.ProjectPath = fx.ProjectPath;
        cookCfg.AssetDirectory = fx.AssetDir;
        cookCfg.OutputDirectory = tmp.Root / "ExportShipping";
        cookCfg.PackageName = "Data.kitepak";
        cookCfg.Profile = CookProfile::Shipping;
        cookCfg.ShaderDirectory = shaderDir;
        cookCfg.CopyExecutables = false;
        cookCfg.RunAssetLintPreflight = true;
        cookCfg.VerifyStagedPackageIntegrity = true;
        const CookResult cooked = ProjectCooker::CookProject(cookCfg);
        ok &= Check(cooked.Success && cooked.VerifiedPackageIntegrity &&
                    std::filesystem::exists(cooked.PackagePath) && cooked.ShadersPrewarmed > 0u,
                    "R23 CPU: ProjectCooker Shipping cook + shader prewarm + integrity check passed: " +
                    cooked.ErrorMessage);

        Package pkg;
        std::string pkgErr;
        ok &= Check(pkg.Open(cooked.PackagePath, &pkgErr), "R23 CPU: open cooked Data.kitepak: " + pkgErr);
        ok &= Check(pkg.HasEntry(fx.LayeredInstanceVfs) &&
                    pkg.HasEntry(fx.LayerSoilVfs) &&
                    pkg.HasEntry(fx.LayerMossVfs) &&
                    pkg.HasEntry(fx.BlendVfs) &&
                    pkg.HasEntry(fx.MaskTexVfs) &&
                    pkg.HasEntry(fx.HeightInstanceVfs) &&
                    pkg.HasEntry(fx.MpcVfs) &&
                    pkg.HasEntry(fx.TerrainMatVfs),
                    "R23 CPU: Data.kitepak contains layered, height, MPC, and terrain assets");
        pkg.Close();

        // Negative checks: missing MaterialLayer -> M013; missing height texture -> M010
        {
            ScopedTempDir badLayerTmp("bad_layer");
            M52FixturePaths badFx{};
            ok &= BuildReachableM52Fixture(badLayerTmp.Root / "Proj", badFx);
            std::filesystem::remove(badFx.AssetDir / badFx.LayerMossVfs);
            AssetLintOptions quickLint{};
            quickLint.ValidateM37ShaderPrewarm = false;
            const AssetLintReport badRep = AssetLinter::LintProject(badFx.ProjectPath, quickLint);
            ok &= Check(!badRep.Passed() && HasDiag(badRep, CookGraphDiagnosticSeverity::Error, "M013"),
                        "R23 CPU Negative: missing MaterialLayer fails AssetLinter with M013");
        }
        {
            ScopedTempDir badTexTmp("bad_tex");
            M52FixturePaths badFx{};
            ok &= BuildReachableM52Fixture(badTexTmp.Root / "Proj", badFx);
            std::filesystem::remove(badFx.AssetDir / badFx.HeightMapTexVfs);
            AssetLintOptions quickLint{};
            quickLint.ValidateM37ShaderPrewarm = false;
            const AssetLintReport badRep = AssetLinter::LintProject(badFx.ProjectPath, quickLint);
            ok &= Check(!badRep.Passed() && HasDiag(badRep, CookGraphDiagnosticSeverity::Error, "M010"),
                        "R23 CPU Negative: missing HeightMap override fails AssetLinter with M010");
        }
        return ok;
    }

    std::array<int, 3> SamplePatchAvg(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                                      uint32_t cx, uint32_t cy) {
        int r = 0, g = 0, b = 0, cnt = 0;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                const uint32_t x = static_cast<uint32_t>(std::clamp<int>(int(cx) + dx, 0, int(w) - 1));
                const uint32_t y = static_cast<uint32_t>(std::clamp<int>(int(cy) + dy, 0, int(h) - 1));
                const uint32_t v = px[size_t(y) * w + x];
                r += int((v >> 0) & 0xFFu);
                g += int((v >> 8) & 0xFFu);
                b += int((v >> 16) & 0xFFu);
                ++cnt;
            }
        }
        return { r / cnt, g / cnt, b / cnt };
    }

    bool RunBackendShippingGPURender(RHIType backend, const char* tag) {
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        RHIShaderLibrary::Get().SetShaderRootDirectory(shaderDir);

        const uint64_t valErrBefore = GetRHIValidationErrorCount();
        std::atomic<uint32_t> nriErrors{ 0u };
        const uint64_t logHandle = Log::AddCallbackSink(
            [&](LogLevel level, std::string_view, std::string_view msg) {
                if (level == LogLevel::Error && msg.find("NRI Error") != std::string_view::npos) {
                    nriErrors.fetch_add(1u, std::memory_order_relaxed);
                }
            });

        ScopedTempDir tmp(std::string("gpu_") + tag);
        const std::filesystem::path pakOutDir = tmp.Root / "Shipped";
        const std::filesystem::path emptyDetachedDir = tmp.Root / "EmptyDetachedContent";
        std::filesystem::create_directories(emptyDetachedDir);

        M52FixturePaths fx{};
        std::filesystem::path packagePath;
        {
            const std::filesystem::path authoringRoot = tmp.Root / "AuthoringProj";
            if (!BuildReachableM52Fixture(authoringRoot, fx)) {
                Log::RemoveCallbackSink(logHandle);
                return false;
            }
            CookSettings cookCfg{};
            cookCfg.ProjectPath = fx.ProjectPath;
            cookCfg.AssetDirectory = fx.AssetDir;
            cookCfg.OutputDirectory = pakOutDir;
            cookCfg.PackageName = "Data.kitepak";
            cookCfg.Profile = CookProfile::Shipping;
            cookCfg.TargetBackends = (backend == RHIType::Direct3D12) ? "dx12" : "vulkan";
            cookCfg.ShaderDirectory = shaderDir;
            cookCfg.CopyExecutables = false;
            cookCfg.RunAssetLintPreflight = true;
            cookCfg.VerifyStagedPackageIntegrity = true;
            const CookResult cooked = ProjectCooker::CookProject(cookCfg);
            if (!Check(cooked.Success && cooked.VerifiedPackageIntegrity,
                       std::string(tag) + ": CookProject failed: " + cooked.ErrorMessage)) {
                Log::RemoveCallbackSink(logHandle);
                return false;
            }
            packagePath = cooked.PackagePath;

            // Delete authoring project from disk so StrictPackageMode proves zero disk fallback
            std::error_code ec;
            std::filesystem::remove_all(authoringRoot, ec);
        }

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " init unavailable; skipping.\n";
            Log::RemoveCallbackSink(logHandle);
            return true;
        }
        if (!JobSystem::IsInitialized()) JobSystem::Init();

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        struct FullGuard {
            std::filesystem::path PrevAsset;
            uint64_t LogSink;
            ~FullGuard() {
                FileSystem::SetStrictPackageMode(false);
                FileSystem::UnmountPackage();
                FileSystem::SetAssetDirectory(PrevAsset);
                MaterialParameterCollectionRegistry::Get().Clear();
                if (RenderService::Get().IsInitialized()) {
                    if (RHIDevice::Get().IsNativeReady()) RHIDevice::Get().WaitIdle();
                    RenderService::Get().Shutdown();
                }
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().SetCompileEventCallback({});
                    RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) JobSystem::Shutdown();
                Log::RemoveCallbackSink(LogSink);
            }
        } guard{ prevAssetDir, logHandle };

        bool ok = true;
        FileSystem::SetAssetDirectory(emptyDetachedDir);
        ok &= Check(FileSystem::MountPackage(packagePath), std::string(tag) + ": Mount Data.kitepak");
        FileSystem::SetStrictPackageMode(true);
        ok &= Check(FileSystem::IsStrictPackageMode() && FileSystem::HasMountedPackage(),
                    std::string(tag) + ": StrictPackageMode active");

        auto& mpcReg = MaterialParameterCollectionRegistry::Get();
        mpcReg.Clear();
        ok &= Check(mpcReg.RegisterOrLoad(fx.MpcVfs), std::string(tag) + ": Load MPC from Data.kitepak");

        auto scene = std::make_shared<Scene>();
        ok &= Check(SceneSerializer(scene.get()).Deserialize(fx.SceneVfs),
                    std::string(tag) + ": Deserialize Main.kitescene in StrictPackageMode");

        ok &= Check(RenderService::Get().Init(), std::string(tag) + ": RenderService::Init");
        ok &= Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init");
        if (!RHIBindlessRegistry::Get().IsInitialized()) {
            RHIBindlessRegistry::Get().InitWithDesc({});
        }
        for (auto ent : scene->GetRegistry().view<MeshInstance3D>()) {
            auto& mi = scene->GetRegistry().get<MeshInstance3D>(ent);
            if (mi.AssetPath == "builtin://sphere") {
                mi.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
            }
        }

        std::atomic<uint64_t> nonCacheDXCCompiles{ 0ull };
        RHIShaderCompiler::Get().SetCompileEventCallback(
            [&](std::string_view, std::string_view, bool cacheHit) {
                if (!cacheHit) nonCacheDXCCompiles.fetch_add(1ull, std::memory_order_relaxed);
            });

        {
            constexpr uint32_t kW = 192u, kH = 96u;
            RHITexture colorTex, depthTex;
            auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M52ShipCol");
            colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            ok &= Check(colorTex.Init(colDesc) &&
                        depthTex.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M52ShipDep")),
                        std::string(tag) + ": Render target init");

            PerspectiveCamera cam(45.0f, float(kW) / float(kH), 0.1f, 100.0f);
            const glm::vec3 eye{ 0.0f, 0.0f, 3.8f };
            cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

            auto renderPackaged = [&](std::vector<uint32_t>& outPx) -> bool {
                SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
                settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                settings.EnableBindlessMaterials = true;
                settings.EnableClusteredLighting = true;
                settings.EnableShadows = false;
                settings.EnableSkybox = false;

                ViewRequest req{};
                req.Kind = RenderViewKind::Main;
                req.Width = kW;
                req.Height = kH;
                req.Camera = cam;
                req.Settings = settings;
                req.ColorTarget = &colorTex;
                req.DepthTarget = &depthTex;
                req.Name = "M52ShippingView";
                bool lastOk = false;
                for (int f = 0; f < 2; ++f) {
                    req.CameraCut = (f == 0);
                    RenderWorld rw{};
                    RenderService::ExtractViewWorld(*scene, req, rw, true);
                    lastOk = RenderService::Get().RenderView(std::move(rw), req).Success;
                }
                return device.WaitIdle() && lastOk && ReadbackFrameTexture(device, colorTex, outPx);
            };

            auto projX = [&](float xPos) -> std::pair<uint32_t, uint32_t> {
                const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(xPos, 0.0f, 0.0f, 1.0f);
                const float u = (clip.x / std::max(clip.w, 1e-6f)) * 0.5f + 0.5f;
                const float v = 0.5f - (clip.y / std::max(clip.w, 1e-6f)) * 0.5f;
                return {
                    static_cast<uint32_t>(std::clamp(u * float(kW), 4.0f, float(kW - 5u))),
                    static_cast<uint32_t>(std::clamp(v * float(kH), 4.0f, float(kH - 5u)))
                };
            };

            std::vector<uint32_t> pxBefore, pxAfter;
            ok &= Check(renderPackaged(pxBefore), std::string(tag) + ": packaged render pass 1");

            const auto [hx, hy] = projX(-1.2f);
            const auto [lx, ly] = projX(-0.4f);
            const auto [mx, my] = projX(+0.4f);
            const auto [tx, ty] = projX(+1.2f);
            const auto hPatch = SamplePatchAvg(pxBefore, kW, kH, hx, hy);
            const auto lPatch = SamplePatchAvg(pxBefore, kW, kH, lx, ly);
            const auto mPatch1 = SamplePatchAvg(pxBefore, kW, kH, mx, my);
            const auto tPatch = SamplePatchAvg(pxBefore, kW, kH, tx, ty);
            auto anyLit = [](const std::array<int, 3>& p) { return (p[0] + p[1] + p[2]) > 15; };
            ok &= Check(anyLit(hPatch) && anyLit(lPatch) && anyLit(mPatch1) && anyLit(tPatch),
                        std::string(tag) + ": all 4 packaged M52 surfaces rendered non-black pixels");

            nonCacheDXCCompiles.store(0ull, std::memory_order_relaxed);
            ok &= Check(mpcReg.SetVector(fx.MpcVfs, "GlobalTint", glm::vec4(0.15f, 0.95f, 0.25f, 1.0f)),
                        std::string(tag) + ": update MPC GlobalTint");
            ok &= Check(renderPackaged(pxAfter), std::string(tag) + ": packaged render pass 2");
            const auto mPatch2 = SamplePatchAvg(pxAfter, kW, kH, mx, my);
            const int mDelta = std::max({ std::abs(mPatch1[0] - mPatch2[0]),
                                          std::abs(mPatch1[1] - mPatch2[1]),
                                          std::abs(mPatch1[2] - mPatch2[2]) });
            ok &= Check(mDelta >= 25 && mPatch2[1] > mPatch2[0] + 25,
                        std::string(tag) + ": packaged MPC mutation shifted rendered pixels");
            ok &= Check(nonCacheDXCCompiles.load(std::memory_order_relaxed) == 0ull,
                        std::string(tag) + ": zero runtime DXC recompiles in StrictPackageMode");

            colorTex.Shutdown();
            depthTex.Shutdown();
        }

        ok &= Check(GetRHIValidationErrorCount() == valErrBefore && nriErrors.load() == 0u,
                    std::string(tag) + ": zero [NRI Error] / RHI validation errors");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = true;
    bool gpuOnly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--cpu-only") {
            cpuOnly = true;
            gpuOnly = false;
        } else if (arg == "--gpu") {
            cpuOnly = false;
            gpuOnly = true;
        } else if (arg == "--all") {
            cpuOnly = false;
            gpuOnly = false;
        }
    }

    bool ok = true;
    if (!gpuOnly) {
        ok &= RunCPUExportAndNegativeTests();
    }
    if (!cpuOnly || gpuOnly) {
        ok &= RunBackendShippingGPURender(RHIType::Direct3D12, "Direct3D12");
        ok &= RunBackendShippingGPURender(RHIType::Vulkan, "Vulkan");
    }

    if (RHIShaderCompiler::Get().IsInitialized()) {
        RHIShaderCompiler::Get().Shutdown();
    }
    if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
        JobSystem::Shutdown();
    }
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] M52ExportAndShippingTests FAILED\n";
        return 1;
    }
    std::cout << "[PASS] M52ExportAndShippingTests PASSED\n";
    return 0;
}
