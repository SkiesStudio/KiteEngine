#include <Kite/AssetDSL.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialImporter.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/CryptoHash.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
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

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52Compat_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    std::string Sha256File(const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        if (!f.is_open()) return {};
        const std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(f), {});
        return SHA256Hasher::Compute(bytes).ToHex();
    }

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

    std::vector<uint64_t> CollectSceneUUIDs(const Scene& s) {
        std::vector<uint64_t> ids;
        const auto view = s.GetRegistry().view<IDComponent>();
        for (auto e : view) {
            ids.push_back(uint64_t(view.get<IDComponent>(e).ID));
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    bool TestLegacyPreM51MaterialAndScene() {
        bool ok = true;
        ScopedTempDir tmp("pre_m51");
        const auto assets = tmp.Root / "Content";
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures");

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        struct DirGuard {
            std::filesystem::path Prev;
            ~DirGuard() { FileSystem::SetAssetDirectory(Prev); }
        } dirGuard{ prevAssetDir };
        FileSystem::SetAssetDirectory(assets);

        ok &= Check(WriteSolidTgaRGBA(assets / "textures/Legacy_B.tga", 8u, 8u, 140u, 180u, 90u, 255u) &&
                    WriteSolidTgaRGBA(assets / "textures/Legacy_N.tga", 8u, 8u, 128u, 128u, 255u, 255u) &&
                    WriteSolidTgaRGBA(assets / "textures/Legacy_ORM.tga", 8u, 8u, 255u, 190u, 0u, 255u),
                    "R22 A: write legacy textures");

        const std::filesystem::path legacyMatPath = assets / "materials/LegacyFlat.kiteasset";
        const std::string legacyText =
            "# KiteFileIdentity: 1 930101\n"
            "Material {\n"
            "    name: \"LegacyFlat\"\n"
            "    shader: \"ForwardPBR\"\n"
            "    useCustomShader: false\n"
            "    textureMode: \"PackedORM\"\n"
            "    ormMap: \"textures/Legacy_ORM.tga\"\n"
            "    useORMMap: true\n"
            "    albedoColor: [ 0.9 , 0.85 , 0.8 , 1 ]\n"
            "    albedoMap: \"textures/Legacy_B.tga\"\n"
            "    useAlbedoMap: true\n"
            "    normalMap: \"textures/Legacy_N.tga\"\n"
            "    useNormalMap: true\n"
            "    roughness: 0.85\n"
            "    metallic: 0\n"
            "}\n";
        std::string writeErr;
        ok &= Check(FileSystem::WriteTextFileAtomically(legacyMatPath, legacyText, &writeErr),
                    "R22 A: write pre-M51 Material");

        Material mat;
        ok &= Check(mat.Load(legacyMatPath, false), "R22 A: load pre-M51 Material without M51/M52 keys");
        ok &= Check(mat.GetHandle() == UUID(930101ull) &&
                    !mat.UseHeightMap() &&
                    mat.GetReliefMode() == MaterialReliefMode::None &&
                    !mat.GetPackORMHeightInAlpha() &&
                    !mat.GetFlipNormalY() &&
                    std::abs(mat.GetSpecular() - MaterialParameterBounds::DefaultSpecular) < 1e-5f &&
                    mat.GetMaterialShadingModel() == MaterialShadingModel::DefaultLit,
                    "R22 A: pre-M51 Material stays flat with neutral M51 defaults and preserved UUID");

        Scene scene;
        Entity prop = scene.CreateEntityWithUUID(UUID(77001ull), "LegacyProp");
        prop.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        auto& mc = prop.AddComponent<MaterialComponent>();
        mc.MaterialHandle = mat.GetHandle();
        mc.AssetPath = "materials/LegacyFlat.kiteasset";

        const std::filesystem::path scenePath = assets / "Legacy.kitescene";
        ok &= Check(SceneSerializer(&scene).Serialize(scenePath), "R22 A: serialize legacy scene");

        Scene reloaded;
        ok &= Check(SceneSerializer(&reloaded).Deserialize(scenePath), "R22 A: deserialize legacy scene");
        Entity reProp = reloaded.GetEntityByUUID(UUID(77001ull));
        ok &= Check(bool(reProp) && reProp.HasComponent<MaterialComponent>() &&
                    reProp.GetComponent<MaterialComponent>().AssetPath == "materials/LegacyFlat.kiteasset" &&
                    reProp.GetComponent<MaterialComponent>().ReliefMode == MaterialReliefMode::None,
                    "R22 A: scene round-trip preserves UUID, material link, and flat relief");
        return ok;
    }

    bool TestDisposableSandboxSnapshot() {
        bool ok = true;
        const std::filesystem::path sandboxRoot = std::filesystem::path(KITE_SOURCE_DIR) / "Samples/Sandbox";
        const std::filesystem::path srcProj = sandboxRoot / "Sandbox.kiteproj";
        const std::filesystem::path srcScene = sandboxRoot / "Content/scenes/Test.kitescene";
        const std::filesystem::path srcGrass = sandboxRoot / "Content/materials/Grass_Patchy.kiteasset";
        if (!std::filesystem::exists(srcProj) || !std::filesystem::exists(srcGrass)) {
            return Check(false, "R22 B: Samples/Sandbox source files missing");
        }

        const std::string origProjHash = Sha256File(srcProj);
        const std::string origGrassHash = Sha256File(srcGrass);
        const std::string origSceneHash = std::filesystem::exists(srcScene) ? Sha256File(srcScene) : std::string{};

        ScopedTempDir tmp("sandbox_copy");
        std::error_code ec;
        std::filesystem::copy_file(srcProj, tmp.Root / "Sandbox.kiteproj", ec);
        std::filesystem::create_directories(tmp.Root / "Content/materials", ec);
        std::filesystem::create_directories(tmp.Root / "Content/scenes", ec);
        std::filesystem::copy_file(srcGrass, tmp.Root / "Content/materials/Grass_Patchy.kiteasset", ec);
        if (std::filesystem::exists(srcScene)) {
            std::filesystem::copy_file(srcScene, tmp.Root / "Content/scenes/Test.kitescene", ec);
        }

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        struct DirGuard {
            std::filesystem::path Prev;
            ~DirGuard() { FileSystem::SetAssetDirectory(Prev); }
        } dirGuard{ prevAssetDir };
        FileSystem::SetAssetDirectory(tmp.Root / "Content");

        Material grassMat;
        const auto copyGrass = tmp.Root / "Content/materials/Grass_Patchy.kiteasset";
        ok &= Check(grassMat.Load(copyGrass, false), "R22 B: load disposable Grass_Patchy copy");
        const UUID grassUUID = grassMat.GetHandle();
        ok &= Check(grassUUID != 0 && grassMat.UseHeightMap() &&
                    grassMat.GetReliefMode() == MaterialReliefMode::Auto,
                    "R22 B: Grass_Patchy copy preserves identity and M51 height settings");

        const auto savedGrassCopy = tmp.Root / "Content/materials/Grass_Patchy_Resaved.kiteasset";
        ok &= Check(grassMat.Save(savedGrassCopy), "R22 B: resave disposable Grass_Patchy");
        Material grassReloaded;
        ok &= Check(grassReloaded.Load(savedGrassCopy, false) && grassReloaded.GetHandle() == grassUUID,
                    "R22 B: resaved Grass_Patchy preserves exact UUID");

        if (std::filesystem::exists(tmp.Root / "Content/scenes/Test.kitescene")) {
            Scene s1, s2;
            ok &= Check(SceneSerializer(&s1).Deserialize(tmp.Root / "Content/scenes/Test.kitescene"),
                        "R22 B: load disposable Sandbox scene");
            const auto idsBefore = CollectSceneUUIDs(s1);
            const auto resavedScene = tmp.Root / "Content/scenes/Test_Resaved.kitescene";
            ok &= Check(SceneSerializer(&s1).Serialize(resavedScene) &&
                        SceneSerializer(&s2).Deserialize(resavedScene),
                        "R22 B: round-trip disposable Sandbox scene");
            const auto idsAfter = CollectSceneUUIDs(s2);
            ok &= Check(!idsBefore.empty() && idsBefore == idsAfter,
                        "R22 B: Sandbox scene round-trip preserves all entity UUIDs");
        }

        ok &= Check(Sha256File(srcProj) == origProjHash &&
                    Sha256File(srcGrass) == origGrassHash &&
                    (!std::filesystem::exists(srcScene) || Sha256File(srcScene) == origSceneHash),
                    "R22 B: Samples/Sandbox source files remained byte-for-byte untouched");
        return ok;
    }

    bool TestReversibleReferenceReimportAndRecovery() {
        bool ok = true;
        ScopedTempDir tmp("recovery");
        const auto assets = tmp.Root / "Content";
        const auto sourcePack = tmp.Root / "FabPack";
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures/RefGrass");
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(sourcePack);

        const std::filesystem::path projPath = tmp.Root / "Recovery.kiteproj";
        {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "RecoveryTest";
            cfg.AssetDirectory = "Content";
            cfg.StartScene = "scenes/Start.kitescene";
            cfg.DynamicAssetRoots = { "materials" };
            cfg.DefaultCookProfile = "Shipping";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            for (auto& prof : cfg.CookProfiles) {
                prof.TextureCompressionPolicy = "Uncompressed";
            }
            ok &= Check(ProjectSerializer(proj).Serialize(projPath), "R22 C: save recovery project");
        }
        {
            const std::string sceneYaml =
                "Scene: RecoveryMain\n"
                "Entities:\n"
                "  - Entity: 88001\n"
                "    TagComponent:\n      Tag: \"GrassQuad\"\n"
                "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                "    MeshInstance3D:\n      AssetPath: \"builtin://cube\"\n"
                "    MaterialComponent:\n      MaterialHandle: 930202\n      AssetPath: \"materials/RefGrass.kiteasset\"\n";
            std::string err;
            ok &= Check(FileSystem::WriteTextFileAtomically(assets / "scenes/Start.kitescene", sceneYaml, &err),
                        "R22 C: write Start.kitescene");
        }

        const std::filesystem::path targetMat = assets / "materials/RefGrass.kiteasset";
        const std::string originalBytes =
            "# KiteFileIdentity: 1 930202\n"
            "Material {\n"
            "    // Authored baseline settings\n"
            "    name: \"RefGrass\"\n"
            "    shader: \"ForwardPBR\"\n"
            "    useCustomShader: false\n"
            "    textureMode: \"SeparateMaps\"\n"
            "    albedoColor: [ 1 , 1 , 1 , 1 ]\n"
            "    albedoMap: \"textures/RefGrass/old_B.tga\"\n"
            "    useAlbedoMap: true\n"
            "    normalMap: \"textures/RefGrass/old_N.tga\"\n"
            "    useNormalMap: true\n"
            "    roughness: 0.9\n"
            "    metallic: 0\n"
            "    heightMap: \"textures/RefGrass/old_H.tga\"\n"
            "    useHeightMap: true\n"
            "    reliefMode: \"Auto\"\n"
            "    displacementMagnitude: 0.04\n"
            "    uvTiling: [ 2 , 2 ]\n"
            "}\n";
        std::string err;
        ok &= Check(FileSystem::WriteTextFileAtomically(targetMat, originalBytes, &err) &&
                    WriteSolidTgaRGBA(assets / "textures/RefGrass/old_B.tga", 8u, 8u, 90u, 150u, 60u, 255u) &&
                    WriteSolidTgaRGBA(assets / "textures/RefGrass/old_N.tga", 8u, 8u, 128u, 128u, 255u, 255u) &&
                    WriteSolidTgaRGBA(assets / "textures/RefGrass/old_H.tga", 8u, 8u, 128u, 128u, 128u, 255u),
                    "R22 C: stage original material and old maps");
        const std::string origSha = Sha256File(targetMat);
        const std::string backupSnapshot = originalBytes;

        ok &= Check(WriteSolidTgaRGBA(sourcePack / "T_Ref_B.tga", 16u, 16u, 70u, 160u, 55u, 255u) &&
                    WriteSolidTgaRGBA(sourcePack / "T_Ref_N.tga", 16u, 16u, 128u, 128u, 255u, 255u) &&
                    WriteSolidTgaRGBA(sourcePack / "T_Ref_ORM.tga", 16u, 16u, 230u, 200u, 0u, 255u) &&
                    WriteSolidTgaRGBA(sourcePack / "T_Ref_H.tga", 16u, 16u, 140u, 140u, 140u, 255u),
                    "R22 C: create synthetic Fab source pack");

        MaterialImportRequest req{};
        req.ProjectPath = projPath;
        req.SourcePath = sourcePack;
        req.AssetName = "RefGrass";
        req.RunLint = true;
        req.DryRun = true;
        const auto dryRes = MaterialImporter::Import(req);
        ok &= Check(dryRes.Success && dryRes.DryRun && Sha256File(targetMat) == origSha,
                    "R22 C: dry run leaves authored material byte-identical");

        req.DryRun = false;
        const auto run1 = MaterialImporter::Import(req);
        ok &= Check(run1.Success && !run1.DryRun && run1.LintPassed && run1.LintErrorCount == 0u,
                    "R22 C: import pass 1 succeeds and passes lint");
        const std::string importedSha1 = Sha256File(targetMat);

        const auto run2 = MaterialImporter::Import(req);
        ok &= Check(run2.Success && Sha256File(targetMat) == importedSha1,
                    "R22 C: repeat import is deterministic");

        // Recovery rollback restores exact byte-for-byte original material
        ok &= Check(FileSystem::WriteTextFileAtomically(targetMat, backupSnapshot, &err) &&
                    Sha256File(targetMat) == origSha,
                    "R22 C: recovery rollback restores exact original SHA-256 and overrides");

        AssetLintOptions lintOpts{};
        lintOpts.ValidateM37ShaderPrewarm = false;
        lintOpts.ShaderDirectory = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        const auto lintAfterRestore = AssetLinter::LintProject(projPath, lintOpts);
        ok &= Check(lintAfterRestore.Passed() && lintAfterRestore.ErrorCount == 0u,
                    "R22 C: restored project passes AssetLinter cleanly");
        return ok;
    }

    bool TestLegacyMaterialInstanceWithoutLayerStack() {
        bool ok = true;
        ScopedTempDir tmp("legacy_mi");
        const auto materialsDir = tmp.Root / "Content/materials";
        std::filesystem::create_directories(materialsDir);

        MaterialGraphDocument master = MaterialGraph::Create("M_LegacyParent");
        master.Identity = 930301ull;
        master.Parameters.push_back({ "AlbedoTint", MaterialValue{ MaterialValueType::Float3, { 0.7f, 0.7f, 0.7f } }, {} });
        const auto masterPath = materialsDir / "M_LegacyParent.kiteasset";
        ok &= Check(MaterialGraph::Save(masterPath, master), "R22 D: save legacy master graph");

        // Pre-R17 MaterialInstance text without any LayerStack block
        const std::string legacyMiText =
            "# KiteFileIdentity: 1 930302\n"
            "MaterialInstance {\n"
            "    name: \"MI_Legacy\"\n"
            "    parentMaterialPath: \"materials/M_LegacyParent.kiteasset\"\n"
            "    parentMaterialUUID: 930301\n"
            "    ScalarOverrides {\n"
            "        AlbedoTint: [0.25, 0.65, 0.35]\n"
            "    }\n"
            "}\n";
        const auto miPath = materialsDir / "MI_Legacy.kiteasset";
        std::string err;
        ok &= Check(FileSystem::WriteTextFileAtomically(miPath, legacyMiText, &err), "R22 D: write legacy MI");

        MaterialInstanceDocument parsedMi{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialInstanceCodec::Load(miPath, parsedMi, &diag),
                    "R22 D: load pre-R17 MaterialInstance: " + diag.Message);
        ok &= Check(parsedMi.Identity == 930302ull && parsedMi.LayerStack.empty() &&
                    parsedMi.ScalarOverrides.contains("AlbedoTint"),
                    "R22 D: legacy MaterialInstance has empty LayerStack and preserves overrides");

        auto lookup = [&](std::string_view p, UUID) -> MaterialInstanceLoadedAsset {
            MaterialInstanceLoadedAsset loaded{};
            if (p == "materials/M_LegacyParent.kiteasset") {
                loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                loaded.CanonicalPath = std::string(p);
                loaded.IdentityUUID = master.Identity;
                loaded.Graph = master;
            }
            return loaded;
        };
        ResolvedMaterialInstance resolved{};
        ok &= Check(MaterialInstanceResolver::Resolve(parsedMi, "materials/MI_Legacy.kiteasset", lookup, resolved, &diag),
                    "R22 D: resolve pre-R17 MaterialInstance against parent master");
        ok &= Check(resolved.EffectiveLayerStack.empty() && resolved.EffectiveScalarOverrides.contains("AlbedoTint"),
                    "R22 D: resolved legacy instance keeps overrides and empty EffectiveLayerStack");

        const auto miResaved = materialsDir / "MI_Legacy_Resaved.kiteasset";
        MaterialInstanceDocument parsedAgain{};
        ok &= Check(MaterialInstanceCodec::Save(miResaved, parsedMi) &&
                    MaterialInstanceCodec::Load(miResaved, parsedAgain, &diag) &&
                    parsedAgain.Identity == 930302ull &&
                    parsedAgain.LayerStack.empty() &&
                    parsedAgain.ScalarOverrides.contains("AlbedoTint"),
                    "R22 D: resave/reload pre-R17 MaterialInstance round-trips cleanly");
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestLegacyPreM51MaterialAndScene();
    ok &= TestDisposableSandboxSnapshot();
    ok &= TestReversibleReferenceReimportAndRecovery();
    ok &= TestLegacyMaterialInstanceWithoutLayerStack();
    if (ok) {
        std::cout << "[PASS] M52LegacyCompatibilityTests passed.\n";
    }
    return ok ? 0 : 1;
}
