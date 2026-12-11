#include <Kite/AnimationImporter.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetImportCommon.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialImporter.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MediaImporter.hpp>
#include <Kite/ModelImporter.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/TextureDescriptor.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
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

    struct ScopedTempDir {
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteModularImport_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets", ec);
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteFixtureProject(const std::filesystem::path& projPath) {
        auto project = std::make_shared<Project>();
        auto& cfg = project->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "ModularImportFixture";
        cfg.StartScene = "Start.kitescene";
        cfg.AssetDirectory = "assets";
        cfg.DefaultCookProfile = "Development";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        for (auto& prof : cfg.CookProfiles) {
            prof.GenerateVirtualGeometryPages = false;
            prof.NanitePagePoolBudgetMB = 256u;
        }
        ProjectSerializer serializer(project);
        return serializer.Serialize(projPath);
    }

    bool WriteSolid4x4TGA(const std::filesystem::path& path, uint8_t r, uint8_t g, uint8_t b) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        const uint8_t header[18] = {
            0, 0, 2, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 4, 0, 4, 0,
            24, 0
        };
        ofs.write(reinterpret_cast<const char*>(header), sizeof(header));
        for (int i = 0; i < 16; ++i) {
            const uint8_t bgr[3] = { b, g, r };
            ofs.write(reinterpret_cast<const char*>(bgr), 3);
        }
        return ofs.good();
    }

    bool WriteTinyPcmWav(const std::filesystem::path& path, uint32_t sampleRate = 44100u, uint16_t channels = 1u) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;

        const uint16_t bitsPerSample = 16u;
        const uint32_t dataBytes = 4u;
        const uint32_t riffSize = 36u + dataBytes;
        const uint32_t byteRate = sampleRate * channels * (bitsPerSample / 8u);
        const uint16_t blockAlign = channels * (bitsPerSample / 8u);
        const uint16_t audioFmt = 1u;
        const uint32_t fmtSize = 16u;

        ofs.write("RIFF", 4);
        ofs.write(reinterpret_cast<const char*>(&riffSize), 4);
        ofs.write("WAVE", 4);
        ofs.write("fmt ", 4);
        ofs.write(reinterpret_cast<const char*>(&fmtSize), 4);
        ofs.write(reinterpret_cast<const char*>(&audioFmt), 2);
        ofs.write(reinterpret_cast<const char*>(&channels), 2);
        ofs.write(reinterpret_cast<const char*>(&sampleRate), 4);
        ofs.write(reinterpret_cast<const char*>(&byteRate), 4);
        ofs.write(reinterpret_cast<const char*>(&blockAlign), 2);
        ofs.write(reinterpret_cast<const char*>(&bitsPerSample), 2);
        ofs.write("data", 4);
        ofs.write(reinterpret_cast<const char*>(&dataBytes), 4);
        const uint8_t silence[4]{};
        ofs.write(reinterpret_cast<const char*>(silence), sizeof(silence));
        return ofs.good();
    }

    bool WriteTinyFGA(const std::filesystem::path& path) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs << "2, 2, 2,\n"
            << "-1.0, -1.0, -1.0,\n"
            << " 1.0,  1.0,  1.0,\n";
        for (int i = 0; i < 8; ++i) {
            ofs << "0.0, 1.0, 0.0" << (i + 1 < 8 ? ",\n" : "\n");
        }
        return ofs.good();
    }

    bool TestMaterialImporterWorkflow() {
        bool ok = true;
        ScopedTempDir tmp("MaterialImporter");
        const std::filesystem::path projPath = tmp.Root / "MaterialFixture.kiteproj";
        ok &= Check(WriteFixtureProject(projPath), "Write MaterialFixture.kiteproj");

        const std::filesystem::path scenePath = tmp.Root / "assets/Start.kitescene";
        {
            std::string ioErr;
            const std::string sceneText =
                "Scene: Start\nEntities:\n"
                "  - Entity: 2001\n"
                "    TagComponent:\n"
                "      Tag: GroundPlane\n"
                "    TransformComponent:\n"
                "      Translation: [ 0 , 0 , 0 ]\n"
                "      Rotation: [ 1 , 0 , 0 , 0 ]\n"
                "      Scale: [ 10 , 1 , 10 ]\n"
                "    MeshInstance3D:\n"
                "      AssetPath: builtin://plane\n";
            ok &= Check(FileSystem::WriteTextFileAtomically(scenePath, sceneText, &ioErr), "Write Start.kitescene");
        }

        // 1. Pure texture-set pack (no mesh) -> SeparateMaps Material + scene assignment
        {
            const std::filesystem::path packDir = tmp.Root / "Grass_PureTex";
            ok &= Check(WriteSolid4x4TGA(packDir / "Grass_4K_BaseColor.tga", 60, 140, 40), "Write Grass BaseColor");
            ok &= Check(WriteSolid4x4TGA(packDir / "Grass_4K_Normal.tga", 128, 128, 255), "Write Grass Normal");
            ok &= Check(WriteSolid4x4TGA(packDir / "Grass_4K_Roughness.tga", 200, 200, 200), "Write Grass Roughness");
            ok &= Check(WriteSolid4x4TGA(packDir / "Grass_4K_AO.tga", 230, 230, 230), "Write Grass AO");
            ok &= Check(WriteSolid4x4TGA(packDir / "Grass_4K_Cavity.tga", 128, 128, 128), "Write Grass Cavity (ignored)");
            ok &= Check(WriteSolid4x4TGA(packDir / "thumbnail.tga", 10, 10, 10), "Write thumbnail (ignored)");

            MaterialImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = packDir;
            req.AssetName = "Grass_Wild";
            req.UVTiling = { 4.0f, 4.0f };
            req.ScenePath = "Start.kitescene";
            req.TargetEntityTag = "GroundPlane";
            const MaterialImportResult res = MaterialImporter::Import(req);

            ok &= Check(res.Success && !res.DryRun &&
                        res.TextureMode == "SeparateMaps" &&
                        res.Textures.size() == 4u &&
                        res.IgnoredTextures.size() == 2u &&
                        res.MaterialUUID != 0ull &&
                        res.AssignedEntityUUID == 2001ull &&
                        std::filesystem::exists(res.MaterialDestinationPath) &&
                        res.LintExecuted && res.LintPassed && res.LintErrorCount == 0u,
                        "SeparateMaps MaterialImporter import + scene assign must succeed: " + res.ErrorMessage);

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            Material loaded;
            ok &= Check(loaded.Load(res.MaterialDestinationPath, false) &&
                        loaded.GetTextureMode() == TextureMode::SeparateMaps &&
                        loaded.UseAlbedoMap() && loaded.UseNormalMap() && loaded.UseRoughnessMap() && loaded.UseAOMap() &&
                        std::abs(loaded.GetRoughness() - 1.0f) < 1e-4f &&
                        std::abs(loaded.GetMetallic() - 0.0f) < 1e-4f &&
                        std::abs(loaded.GetUVTiling().x - 4.0f) < 1e-4f,
                        "Imported SeparateMaps Material must deserialize with ForwardPBR roughness multiplier = 1.0");
            FileSystem::SetAssetDirectory(prevDir);

            // Confirm MaterialComponent is written cleanly onto Start.kitescene GroundPlane
            const std::string sceneContent = FileSystem::ReadTextFile(scenePath);
            ok &= Check(sceneContent.find("AssetPath: materials/Grass_Wild.kiteasset") != std::string::npos,
                        "Scene must reference materials/Grass_Wild.kiteasset on GroundPlane");
        }

        // 2. Fab/Quixel surface naming (_B, _N, _ORM, _T) + downscale via MaxTextureResolution + TextureDescriptors
        {
            const std::filesystem::path fabDir = tmp.Root / "Mossy_Fab";
            ok &= Check(WriteSolid4x4TGA(fabDir / "Textures/T_umilae2n_4K_B.tga", 50, 90, 30), "Write Fab _B");
            ok &= Check(WriteSolid4x4TGA(fabDir / "Textures/T_umilae2n_4K_N.tga", 128, 128, 255), "Write Fab _N");
            ok &= Check(WriteSolid4x4TGA(fabDir / "Textures/T_umilae2n_4K_ORM.tga", 220, 210, 0), "Write Fab _ORM");
            ok &= Check(WriteSolid4x4TGA(fabDir / "Textures/T_umilae2n_4K_T.tga", 100, 100, 100), "Write Fab _T (ignored)");

            MaterialImportRequest dryReq{};
            dryReq.ProjectPath = projPath;
            dryReq.SourcePath = fabDir;
            dryReq.AssetName = "Mossy_Fab";
            dryReq.MaxTextureResolution = 2u; // force 4x4 -> 2x2 PNG downscale
            dryReq.CreateTextureDescriptors = true;
            dryReq.DryRun = true;
            const MaterialImportResult dryRes = MaterialImporter::Import(dryReq);
            ok &= Check(dryRes.Success && dryRes.DryRun &&
                        dryRes.TextureMode == "PackedORM" &&
                        dryRes.Textures.size() == 3u &&
                        dryRes.IgnoredTextures.size() == 1u &&
                        dryRes.Textures[0].DestinationPath.extension() == ".png" &&
                        !std::filesystem::exists(dryRes.MaterialDestinationPath),
                        "Fab PackedORM dry-run must plan 3 slots with .png downscale target: " + dryRes.ErrorMessage);

            MaterialImportRequest req = dryReq;
            req.DryRun = false;
            const MaterialImportResult res = MaterialImporter::Import(req);
            ok &= Check(res.Success &&
                        res.Textures.size() == 3u &&
                        res.TextureDescriptorVfs.size() == 3u &&
                        std::filesystem::exists(res.Textures[0].DestinationPath),
                        "Fab PackedORM downscale import must succeed: " + res.ErrorMessage);

            ImageInfo downscaledInfo{};
            const auto pngBytes = FileSystem::ReadBinaryFile(res.Textures[0].DestinationPath);
            ok &= Check(ProbeImageInfo(pngBytes, downscaledInfo) &&
                        downscaledInfo.Width == 2u && downscaledInfo.Height == 2u,
                        "Downscaled Fab texture must have exact 2x2 PNG dimensions");

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            Material ormMat;
            ok &= Check(ormMat.Load(res.MaterialDestinationPath, false) &&
                        ormMat.GetTextureMode() == TextureMode::PackedORM &&
                        ormMat.UseAlbedoMap() && ormMat.UseNormalMap() && ormMat.UseORMMap() &&
                        std::abs(ormMat.GetRoughness() - 1.0f) < 1e-4f &&
                        std::abs(ormMat.GetMetallic() - 1.0f) < 1e-4f,
                        "PackedORM Material must set Roughness=1.0 and Metallic=1.0 multipliers");

            TextureDescriptor normDesc{};
            const std::filesystem::path normDescPath = res.Textures[1].DestinationPath.parent_path() /
                (res.Textures[1].DestinationPath.stem().string() + ".kiteasset");
            ok &= Check(TextureDescriptor::Load(normDescPath.string(), normDesc) && normDesc.Type == "NormalMap",
                        "Generated normal TextureDescriptor must have Type=NormalMap");
            FileSystem::SetAssetDirectory(prevDir);
        }

        // 3. MaterialInstance creation + path escape rejection
        {
            MaterialImportRequest instReq{};
            instReq.ProjectPath = projPath;
            instReq.AssetName = "Grass_Inst";
            instReq.ParentMaterialPath = "builtin://materials/M_StandardPBR";
            instReq.ExplicitTextures.Albedo = tmp.Root / "assets/textures/Grass_Wild/Grass_4K_BaseColor.tga";
            const MaterialImportResult instRes = MaterialImporter::Import(instReq);
            ok &= Check(instRes.Success && instRes.IsMaterialInstance &&
                        AssetDSL::PeekAssetKindFromFile(instRes.MaterialDestinationPath) == AssetKind::MaterialInstance,
                        "MaterialInstance import must create AssetKind::MaterialInstance: " + instRes.ErrorMessage);

            MaterialImportRequest badReq = instReq;
            badReq.MaterialRelativePath = "../escape.kiteasset";
            const MaterialImportResult badRes = MaterialImporter::Import(badReq);
            ok &= Check(!badRes.Success && badRes.ErrorMessage.find("escapes") != std::string::npos,
                        "MaterialImporter must reject escaping output paths");
        }

        return ok;
    }

    bool TestAnimationImporterWorkflow() {
        bool ok = true;
        const std::filesystem::path soldierGlb = std::filesystem::path(KITE_SOURCE_DIR) / "Samples/AnimationDemo/Source/Soldier_Unified.glb";
        if (!std::filesystem::exists(soldierGlb)) {
            std::cerr << "[SKIP] Soldier.glb sample missing at " << soldierGlb << "\n";
            return true;
        }

        ScopedTempDir tmp("AnimationImporter");
        const std::filesystem::path projPath = tmp.Root / "AnimFixture.kiteproj";
        ok &= Check(WriteFixtureProject(projPath), "Write AnimFixture.kiteproj");

        // Write empty valid start scene so LintProject completes cleanly
        {
            std::string err;
            ok &= Check(FileSystem::WriteTextFileAtomically(tmp.Root / "assets/Start.kitescene", "Scene: Start\nEntities:\n", &err),
                        "Write AnimFixture Start.kitescene");
        }

        // 1. Dry-run auto-detect Character mode
        AnimationImportRequest dryReq{};
        dryReq.ProjectPath = projPath;
        dryReq.SourcePath = soldierGlb;
        dryReq.AssetName = "TestSoldier";
        dryReq.CreateStarterController = true;
        dryReq.DryRun = true;
        const AnimationImportResult dryRes = AnimationImporter::Import(dryReq);
        ok &= Check(dryRes.Success && dryRes.DryRun &&
                    dryRes.ResolvedMode == "character" &&
                    dryRes.BoneCount > 0u &&
                    dryRes.SubmeshCount > 0u &&
                    !std::filesystem::exists(dryRes.OutputDirectory),
                    "AnimationImporter dry-run on Soldier.glb must detect character rig without writing: " + dryRes.ErrorMessage);

        // 2. Full Character import
        AnimationImportRequest charReq = dryReq;
        charReq.DryRun = false;
        const AnimationImportResult charRes = AnimationImporter::Import(charReq);
        ok &= Check(charRes.Success &&
                    std::filesystem::exists(charRes.SkeletonPath) &&
                    std::filesystem::exists(charRes.MeshPath) &&
                    std::filesystem::exists(charRes.GeometryPath) &&
                    std::filesystem::exists(charRes.ControllerPath) &&
                    AssetDSL::PeekAssetKindFromFile(charRes.SkeletonPath) == AssetKind::Skeleton &&
                    AssetDSL::PeekAssetKindFromFile(charRes.MeshPath) == AssetKind::SkeletalMesh &&
                    charRes.LintExecuted && charRes.LintPassed,
                    "AnimationImporter character import must publish Skeleton + SkeletalMesh + .skelgeom + Controller: " + charRes.ErrorMessage);

        // 3. Motion import attached to the imported Skeleton
        AnimationImportRequest motReq{};
        motReq.ProjectPath = projPath;
        motReq.SourcePath = soldierGlb;
        motReq.AssetName = "ExtraMoves";
        motReq.Mode = AnimationImportMode::Motion;
        motReq.TargetSkeletonPath = charRes.SkeletonVfs;
        const AnimationImportResult motRes = AnimationImporter::Import(motReq);
        ok &= Check(motRes.Success &&
                    motRes.ResolvedMode == "motion" &&
                    motRes.AttachedToExistingSkeleton &&
                    motRes.ClipCount > 0u &&
                    !motRes.ClipPaths.empty() &&
                    std::filesystem::exists(motRes.ClipPaths.front()),
                    "AnimationImporter motion mode must attach clips to existing Skeleton: " + motRes.ErrorMessage);

        return ok;
    }

    bool TestMediaImporterWorkflow() {
        bool ok = true;
        ScopedTempDir tmp("MediaImporter");
        const std::filesystem::path projPath = tmp.Root / "MediaFixture.kiteproj";
        ok &= Check(WriteFixtureProject(projPath), "Write MediaFixture.kiteproj");
        {
            std::string err;
            ok &= Check(FileSystem::WriteTextFileAtomically(tmp.Root / "assets/Start.kitescene", "Scene: Start\nEntities:\n", &err),
                        "Write MediaFixture Start.kitescene");
        }

        // 1. Audio import + validation
        {
            const std::filesystem::path wavSrc = tmp.Root / "raw/Impact_Wood.wav";
            ok &= Check(WriteTinyPcmWav(wavSrc, 48000u, 2u), "Write valid PCM WAV");

            MediaImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = wavSrc;
            req.RunLint = false;
            const MediaImportResult res = MediaImporter::Import(req);
            ok &= Check(res.Success && res.ResolvedKind == "audio" &&
                        res.AudioSampleRate == 48000u && res.AudioChannels == 2u &&
                        res.DestinationVfs == "audio/Impact_Wood.wav" &&
                        std::filesystem::exists(res.DestinationPath),
                        "Audio MediaImporter must validate header and copy into audio/: " + res.ErrorMessage);

            const std::filesystem::path badWav = tmp.Root / "raw/Broken.wav";
            {
                std::ofstream ofs(badWav, std::ios::binary);
                ofs << "NOT_A_VALID_WAV_HEADER_AT_ALL";
            }
            MediaImportRequest badReq = req;
            badReq.SourcePath = badWav;
            const MediaImportResult badRes = MediaImporter::Import(badReq);
            ok &= Check(!badRes.Success, "MediaImporter must reject corrupt WAV headers");
        }

        // 2. Standalone Texture + Descriptor + Downscale
        {
            const std::filesystem::path normSrc = tmp.Root / "raw/Brick_Normal.tga";
            ok &= Check(WriteSolid4x4TGA(normSrc, 128, 128, 255), "Write Normal TGA");

            MediaImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = normSrc;
            req.CreateTextureDescriptor = true;
            req.TextureType = "NormalMap";
            req.MaxTextureResolution = 2u;
            req.RunLint = false;
            const MediaImportResult res = MediaImporter::Import(req);
            ok &= Check(res.Success && res.ResolvedKind == "texture" &&
                        std::filesystem::exists(res.DestinationPath) &&
                        std::filesystem::exists(res.DescriptorPath),
                        "Texture MediaImporter must downscale and generate descriptor: " + res.ErrorMessage);
        }

        // 3. VFX VectorField (.fga)
        {
            const std::filesystem::path fgaSrc = tmp.Root / "raw/SwirlWind.fga";
            ok &= Check(WriteTinyFGA(fgaSrc), "Write tiny 2x2x2 .fga");

            MediaImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = fgaSrc;
            req.RunLint = false;
            const MediaImportResult res = MediaImporter::Import(req);
            ok &= Check(res.Success && res.ResolvedKind == "vectorfield" &&
                        res.VectorFieldDim[0] == 2u && res.VectorFieldDim[1] == 2u && res.VectorFieldDim[2] == 2u &&
                        res.DestinationVfs == "vfx/SwirlWind.fga",
                        "VectorField MediaImporter must parse .fga grid and copy into vfx/: " + res.ErrorMessage);
        }

        // 4. PhysicsMaterial generation
        {
            MediaImportRequest req{};
            req.ProjectPath = projPath;
            req.Kind = MediaAssetKind::PhysicsMaterial;
            req.AssetName = "WetMud";
            req.Friction = 0.85f;
            req.Restitution = 0.15f;
            req.Density = 1650.0f;
            req.SurfaceTag = "Mud";
            const MediaImportResult res = MediaImporter::Import(req);
            ok &= Check(res.Success && res.ResolvedKind == "physics-material" &&
                        res.DestinationVfs == "physics/WetMud.kiteasset" &&
                        std::filesystem::exists(res.DestinationPath),
                        "PhysicsMaterial MediaImporter must write physics/WetMud.kiteasset: " + res.ErrorMessage);

            PhysicsMaterial loaded{};
            ok &= Check(PhysicsMaterial::Load(res.DestinationPath, loaded) &&
                        loaded.SurfaceTag == "Mud" &&
                        std::abs(loaded.Friction - 0.85f) < 1e-4f,
                        "PhysicsMaterial::Load must round-trip imported physics properties");
        }

        return ok;
    }

} // namespace

bool RunModularImporterTests() {
    bool ok = true;
    ok &= TestMaterialImporterWorkflow();
    ok &= TestAnimationImporterWorkflow();
    ok &= TestMediaImporterWorkflow();
    return ok;
}
