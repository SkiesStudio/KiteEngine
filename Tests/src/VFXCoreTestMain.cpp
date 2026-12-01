#include <Kite/AssetSerializer.hpp>
#include <Kite/CurlNoise.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/ParticleCollision.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleForceField.hpp>
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/ParticlePool.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXBlackboard.hpp>
#include <Kite/VFXEditorDocument.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VFXInstancePool.hpp>
#include <Kite/VFXParameterDistribution.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXResourceCache.hpp>
#include <Kite/VFXRibbonBuilder.hpp>
#include <Kite/VFXRoutePolicy.hpp>
#include <Kite/VFXScalability.hpp>
#include <Kite/VFXStudioDocument.hpp>
#include <Kite/VFXTransportController.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>

#define VFX_CORE_CHECK(cond, msg)                                                                  \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "KiteVFXCoreTests FAIL: " << (msg) << " (" << #cond << ")\n";             \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

namespace {

    bool TestParticlePoolLifecycle() {
        Kite::ParticlePool pool(4);
        Kite::ParticleSpawnData s;
        s.Lifetime = 2.0f;
        s.StartSize = 1.0f;
        s.EndSize = 2.0f;

        for (uint32_t i = 0; i < 4; ++i) {
            s.Position = glm::vec3(static_cast<float>(i), 0.0f, 0.0f);
            VFX_CORE_CHECK(pool.Spawn(s) == i, "Spawn returns dense index");
        }
        VFX_CORE_CHECK(pool.IsFull(), "Pool reports full at capacity");
        VFX_CORE_CHECK(pool.Spawn(s) == Kite::ParticlePool::INVALID_INDEX, "Overflow spawn returns INVALID_INDEX");

        pool.Kill(1);
        VFX_CORE_CHECK(pool.GetActiveCount() == 3, "Kill decrements active count");
        VFX_CORE_CHECK(pool.GetPositions()[1].x == 3.0f, "Kill swap-deletes last active particle into slot 1");

        pool.Reset();
        VFX_CORE_CHECK(pool.IsEmpty(), "Reset clears active particles");
        return true;
    }

    bool TestParticleSystemDeterminismAndSpace() {
        Kite::ParticleEmitterConfig cfg = Kite::ParticleEmitterConfig::CreateNeutral();
        cfg.EmissionRate = 30.0f;
        cfg.Lifetime = {1.5f, 2.5f};
        cfg.InitialSpeed = {1.0f, 3.0f};
        cfg.SimulationSpace = Kite::ParticleSimulationSpace::World;

        Kite::ParticleSystem sysA(cfg);
        Kite::ParticleSystem sysB(cfg);
        sysA.SetSeed(424242u);
        sysB.SetSeed(424242u);

        const glm::vec3 origin(2.0f, 1.0f, -3.0f);
        const glm::quat ident(1.0f, 0.0f, 0.0f, 0.0f);
        for (int tick = 0; tick < 30; ++tick) {
            sysA.Update(1.0f / 60.0f, origin, ident);
            sysB.Update(1.0f / 60.0f, origin, ident);
        }
        sysA.EmitBurst(5, origin, ident);
        sysB.EmitBurst(5, origin, ident);

        VFX_CORE_CHECK(sysA.GetActiveParticleCount() == sysB.GetActiveParticleCount() && sysA.GetActiveParticleCount() > 0,
                       "Seeded ParticleSystems produce identical active count");
        const uint32_t count = sysA.GetActiveParticleCount();
        for (uint32_t i = 0; i < count; ++i) {
            VFX_CORE_CHECK(sysA.GetPool().GetPositions()[i] == sysB.GetPool().GetPositions()[i],
                           "Seeded ParticleSystems produce bit-identical positions");
        }
        return true;
    }

    bool TestDefinitionAndSerializerRoundTrip() {
        Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("PureCpuCoreEffect");
        std::vector<std::string> errors;
        VFX_CORE_CHECK(Kite::ValidateParticleEffectDefinition(def, errors), "Default effect definition validates");
        VFX_CORE_CHECK(Kite::ValidateSubEmitterGraph(def, errors), "Default sub-emitter graph validates");

        const std::string text = Kite::ParticleEffectSerializer::Serialize(def);
        VFX_CORE_CHECK(!text.empty(), "Serialized effect text is non-empty");

        Kite::ParticleEffectDefinition loaded;
        std::vector<Kite::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Kite::ParticleEffectSerializer::Deserialize(text, loaded, &diags),
                       "Effect deserializes cleanly");
        VFX_CORE_CHECK(loaded == def, "Serialized and deserialized definitions match");
        return true;
    }

    bool TestCollisionForceCurlAndMeshSampler() {
        Kite::ParticleCollisionPlane plane(glm::vec3(0.0f, 1.0f, 0.0f), 0.0f, 0.5f, 0.0f, false);
        glm::vec3 pos(0.0f, 0.02f, 0.0f);
        glm::vec3 vel(0.0f, -4.0f, 0.0f);
        VFX_CORE_CHECK(Kite::ParticleCollisionSolver::ResolvePlane(plane, pos, vel, 0.05f, 0.5f, 0.0f, 0.1f),
                       "Plane collision resolves penetration");
        VFX_CORE_CHECK(pos.y >= 0.05f - 1e-4f && vel.y > 0.0f, "Plane collision bounces velocity upward");

        const auto attractor = Kite::ParticleForceField::CreateAttractor(glm::vec3(0.0f), 10.0f, 20.0f);
        const glm::vec3 accel = attractor.Evaluate(glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(0.0f), 0.0f);
        VFX_CORE_CHECK(accel.x < 0.0f, "Attractor pulls particle toward origin");

        const float div = Kite::CurlNoise::ComputeDivergence(glm::vec3(1.25f, -0.75f, 2.5f), 1.0f, 1.0f, 2);
        VFX_CORE_CHECK(std::isfinite(div) && std::abs(div) < 1e-2f, "CurlNoise divergence stays near zero");

        Kite::ParticleMeshSampler sampler;
        const std::vector<glm::vec3> verts = {{0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}};
        const std::vector<uint32_t> indices = {0, 1, 2};
        VFX_CORE_CHECK(sampler.Build(verts, indices), "MeshSampler builds valid triangle CDF");
        std::mt19937 rng(99u);
        glm::vec3 sp{}, sn{};
        VFX_CORE_CHECK(sampler.Sample(sp, sn, rng), "MeshSampler samples triangle surface");
        VFX_CORE_CHECK(std::abs(glm::length(sn) - 1.0f) < 1e-3f && sp.x >= -1e-4f && sp.z >= -1e-4f,
                       "MeshSampler returns unit normal and in-triangle sample");
        return true;
    }

    bool TestVFXEditorDocumentTransactions() {
        Kite::VFXEditorDocument doc;
        doc.NewEffect("DocTx");
        VFX_CORE_CHECK(!doc.IsDirty(), "New document starts clean");
        const auto emitterId = doc.AddEmitter("SparkLayer");
        VFX_CORE_CHECK(!emitterId.empty() && doc.IsDirty() && doc.CanUndo(), "AddEmitter records undoable change");
        VFX_CORE_CHECK(doc.Undo(), "Undo succeeds");
        VFX_CORE_CHECK(!doc.IsDirty() && doc.CanRedo(), "Undo returns to clean state");
        VFX_CORE_CHECK(doc.Redo(), "Redo succeeds");
        VFX_CORE_CHECK(doc.IsDirty(), "Redo restores dirty state");
        doc.DiscardChanges();
        VFX_CORE_CHECK(!doc.IsDirty(), "DiscardChanges resets dirty flag");
        return true;
    }

    struct ScopedTempWorkspace {
        std::filesystem::path Root;
        explicit ScopedTempWorkspace(const char* folderName) {
            Root = std::filesystem::temp_directory_path() / folderName;
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempWorkspace() {
            Kite::FileSystem::UnmountPackage();
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    std::vector<uint8_t> BuildMinimalSkelGeomV3Bytes() {
        std::vector<uint8_t> out;
        auto pushU32 = [&](uint32_t v) {
            const size_t pos = out.size();
            out.resize(pos + sizeof(v));
            std::memcpy(out.data() + pos, &v, sizeof(v));
        };
        auto pushF32 = [&](float v) {
            const size_t pos = out.size();
            out.resize(pos + sizeof(v));
            std::memcpy(out.data() + pos, &v, sizeof(v));
        };
        auto pushStr = [&](const std::string& s) {
            pushU32(static_cast<uint32_t>(s.size()));
            out.insert(out.end(), s.begin(), s.end());
        };

        pushU32(0x424D534Bu); // Magic
        pushU32(3u);          // Version 3
        pushStr("test-sig");
        pushStr("UnitTriSkel");
        pushU32(3u); // vertices
        pushU32(3u); // indices
        pushU32(1u); // submeshes
        pushU32(0u); // slots
        pushF32(0.0f); pushF32(0.0f); pushF32(0.0f); // lo
        pushF32(2.0f); pushF32(0.0f); pushF32(2.0f); // hi

        const glm::vec3 pos[3] = {{0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}};
        for (int i = 0; i < 3; ++i) {
            pushF32(pos[i].x); pushF32(pos[i].y); pushF32(pos[i].z);
            pushF32(0.0f); pushF32(1.0f); pushF32(0.0f); // normal
            out.resize(out.size() + 72, 0);              // remaining SkeletalVertex stride (96B total)
        }
        pushU32(0u);
        pushU32(1u);
        pushU32(2u);
        return out;
    }

    Kite::ParticleEffectDefinition MakeRichV3Effect() {
        Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("V3SchemaRich");
        def.SchemaVersion = 3;
        def.Seed = 7331;
        def.AuthoringMode = Kite::VFXAuthoringMode::VisualGraph;
        def.BoundsPolicy = Kite::VFXBoundsPolicy::AutoFitInStudio;
        def.BoundsMin = {-3.5f, -1.0f, -3.5f};
        def.BoundsMax = {3.5f, 6.0f, 3.5f};
        def.WarmStartSeconds = 1.25f;
        def.Looping = false;
        def.Duration = 7.5f;
        def.SignificancePolicy = Kite::VFXSignificancePolicy::AuthoritativeGameplay;
        def.QualityScaling = {0.25f, 0.55f, 1.0f, 1.4f};

        Kite::VFXExposedParameter rateParam;
        rateParam.ParamId = "intensity";
        rateParam.DisplayName = "Intensity";
        rateParam.Type = Kite::VFXValueType::Float;
        rateParam.DefaultValue = Kite::VFXTypedValue::FromFloat(1.5f);
        rateParam.HasRange = true;
        rateParam.MinRange = 0.0f;
        rateParam.MaxRange = 4.0f;
        rateParam.Tooltip = "Global emission multiplier";
        def.ExposedParameters.push_back(rateParam);

        Kite::VFXExposedParameter colorParam;
        colorParam.ParamId = "tint";
        colorParam.DisplayName = "Tint";
        colorParam.Type = Kite::VFXValueType::Color;
        colorParam.DefaultValue = Kite::VFXTypedValue::FromColor({0.9f, 0.4f, 0.1f, 1.0f});
        def.ExposedParameters.push_back(colorParam);

        def.Emitters[0].Id = "primary";
        def.Emitters[0].Name = "Primary";
        def.Emitters[0].RequestedRoute = Kite::VFXExecutionRoute::GPU;
        def.Emitters[0].OutputKind = Kite::VFXOutputKind::Mesh;
        def.Emitters[0].SortLayer = 2;
        def.Emitters[0].SortOrder = 10;
        def.Emitters[0].MeshRef = "test_vfx_pak/mesh/particle.kitemesh";
        def.Emitters[0].ShapeMeshRef = "test_vfx_pak/mesh/shape.kitebin";
        def.Emitters[0].ChildEffectRef = "test_vfx_pak/vfx/child.kiteasset";
        def.Emitters[0].MaterialAssetUUID = 9876543210ULL;
        def.Emitters[0].Resources.UseTexture = true;
        def.Emitters[0].Resources.TexturePath = "test_vfx_pak/tex/diffuse.png";
        def.Emitters[0].Resources.UseNormalMap = true;
        def.Emitters[0].Resources.NormalMapPath = "test_vfx_pak/tex/normal.png";
        def.Emitters[0].Resources.MaterialPath = "test_vfx_pak/mat/fire.kiteasset";

        Kite::EmitterDefinition secondary;
        secondary.Id = "sparks";
        secondary.Name = "Sparks";
        secondary.TriggerOnly = true;
        secondary.RequestedRoute = Kite::VFXExecutionRoute::CPU;
        secondary.OutputKind = Kite::VFXOutputKind::Ribbon;
        secondary.Config = Kite::ParticleEmitterConfig::CreateSparks();
        def.Emitters.push_back(secondary);

        Kite::VFXEventLink link;
        link.ChannelId = "link_collision";
        link.SourceEmitterId = "primary";
        link.Trigger = Kite::SubEmitterTrigger::Collision;
        link.TargetEmitterId = "sparks";
        link.SpawnCount = 4;
        link.InheritPosition = true;
        link.InheritVelocity = true;
        link.InheritColor = false;
        link.Probability = 0.75f;
        def.EventLinks.push_back(link);

        def.EditorLayout.Nodes.push_back({"node_spawn", {120.0f, 80.0f}, false});
        def.EditorLayout.CommentFrames.push_back("Main Combustion");
        def.EditorLayout.EditorOnlyRefs.push_back("test_vfx_pak/ref/guide.png");
        return def;
    }

    bool TestV3SchemaRoundTripAndSemanticHash() {
        const auto def = MakeRichV3Effect();
        const std::string text = Kite::VFXAssetCodec::Serialize(def);
        Kite::ParticleEffectDefinition loaded;
        std::vector<Kite::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::Deserialize(text, loaded, &diags), "v3 rich DSL deserializes");
        VFX_CORE_CHECK(loaded == def, "v3 rich round-trip preserves all fields");
        VFX_CORE_CHECK(loaded.ComputeSemanticHash() == def.ComputeSemanticHash(), "Semantic hash matches after round-trip");

        auto layoutOnlyEdited = def;
        layoutOnlyEdited.EditorLayout.Nodes.push_back({"node_color", {420.0f, -60.0f}, true});
        layoutOnlyEdited.EditorLayout.CommentFrames.push_back("Added note");
        layoutOnlyEdited.EditorLayout.EditorOnlyRefs.push_back("test_vfx_pak/ref/extra_guide.png");
        VFX_CORE_CHECK(layoutOnlyEdited.ComputeSemanticHash() == def.ComputeSemanticHash(),
                       "EditorLayout edits must not alter ComputeSemanticHash");

        auto semanticEdited = def;
        semanticEdited.WarmStartSeconds += 0.5f;
        VFX_CORE_CHECK(semanticEdited.ComputeSemanticHash() != def.ComputeSemanticHash(),
                       "Simulation change must alter ComputeSemanticHash");

        auto cyclic = def;
        Kite::VFXEventLink backEdge;
        backEdge.ChannelId = "cycle_back";
        backEdge.SourceEmitterId = "sparks";
        backEdge.Trigger = Kite::SubEmitterTrigger::Death;
        backEdge.TargetEmitterId = "primary";
        cyclic.EventLinks.push_back(backEdge);
        std::vector<std::string> errors;
        VFX_CORE_CHECK(!Kite::ValidateParticleEffectDefinition(cyclic, errors),
                       "Cyclic EventLinks must fail validation");
        return true;
    }

    bool TestAF01IdentityAndDocumentSaveSaveAs() {
        ScopedTempWorkspace ws("kite_vfx_core_m20_a12_id");
        const auto filePath = ws.Root / "rich.kiteasset";
        const auto copyPath = ws.Root / "rich_copy.kiteasset";
        const auto def = MakeRichV3Effect();

        uint64_t uuid1 = 0, uuid2 = 0, uuid3 = 0;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::SaveToFile(filePath.string(), def, &uuid1), "Initial v3 save succeeds");
        VFX_CORE_CHECK(uuid1 != 0 && (uuid1 < 0xBA5E0001ULL || uuid1 > 0xBA5E0005ULL), "UUID is valid and non-reserved");

        VFX_CORE_CHECK(Kite::VFXAssetCodec::SaveToFile(filePath.string(), def, &uuid2, nullptr, false),
                       "Overwrite save preserves AF-01 UUID");
        VFX_CORE_CHECK(uuid2 == uuid1, "Save preserves identical UUID");

        const auto saveAsCodecPath = ws.Root / "rich_saveas_codec.kiteasset";
        VFX_CORE_CHECK(!Kite::VFXAssetCodec::SaveToFile(filePath.string(), def, &uuid3, nullptr, true),
                       "AF-01 forbids replacing existing file UUID in-place");
        VFX_CORE_CHECK(Kite::VFXAssetCodec::SaveToFile(saveAsCodecPath.string(), def, &uuid3, nullptr, true),
                       "Save As to new path with forceNewUUID succeeds");
        VFX_CORE_CHECK(uuid3 != 0 && uuid3 != uuid1, "forceNewUUID mints fresh UUID");

        Kite::VFXEditorDocument doc;
        std::vector<Kite::VFXDiagnostic> diags;
        VFX_CORE_CHECK(doc.OpenEffect(filePath.string(), diags), "VFXEditorDocument opens v3 file");
        doc.SetEffectName("V3SchemaRichEdited");
        VFX_CORE_CHECK(doc.Save(diags), "VFXEditorDocument::Save succeeds");
        uint64_t afterDocSave = 0;
        VFX_CORE_CHECK(Kite::FileSystem::ReadFileIdentity(filePath, afterDocSave) && afterDocSave == uuid1,
                       "VFXEditorDocument::Save preserves AF-01 UUID");

        VFX_CORE_CHECK(doc.SaveAs(copyPath.string(), diags), "VFXEditorDocument::SaveAs succeeds");
        uint64_t afterDocSaveAs = 0;
        VFX_CORE_CHECK(Kite::FileSystem::ReadFileIdentity(copyPath, afterDocSaveAs) &&
                           afterDocSaveAs != 0 && afterDocSaveAs != uuid1,
                       "VFXEditorDocument::SaveAs mints new AF-01 UUID");

        const std::string rawNoId = Kite::VFXAssetCodec::Serialize(def);
        auto writeRaw = [](const std::filesystem::path& p, const std::string& body) {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(body.data(), static_cast<std::streamsize>(body.size()));
        };
        const auto noIdFile = ws.Root / "no_id.kiteasset";
        writeRaw(noIdFile, rawNoId);
        Kite::ParticleEffectDefinition tmp;
        VFX_CORE_CHECK(!Kite::VFXAssetCodec::LoadFromFile(noIdFile.string(), tmp, nullptr, nullptr, true),
                       "LoadFromFile(requireIdentity=true) rejects file without AF-01 header");

        const auto badIdFile = ws.Root / "bad_id.kiteasset";
        writeRaw(badIdFile, "# KiteFileIdentity: 1 invalid_uuid\n" + rawNoId);
        VFX_CORE_CHECK(!Kite::VFXAssetCodec::LoadFromFile(badIdFile.string(), tmp, nullptr, nullptr, true),
                       "LoadFromFile rejects malformed AF-01 identity");

        const auto reservedIdFile = ws.Root / "reserved_id.kiteasset";
        writeRaw(reservedIdFile, "# KiteFileIdentity: 1 3126722561\n" + rawNoId);
        VFX_CORE_CHECK(!Kite::VFXAssetCodec::LoadFromFile(reservedIdFile.string(), tmp, nullptr, nullptr, true),
                       "LoadFromFile rejects reserved builtin identity");
        return true;
    }

    bool TestVFSAndPackageDependencyClosure() {
        ScopedTempWorkspace ws("kite_vfx_core_m20_a12_pak");
        const auto looseEffectPath = ws.Root / "effect.kiteasset";
        const auto looseKiteBinPath = ws.Root / "shape.kitebin";
        const auto pakPath = ws.Root / "vfx_bundle.kitepak";

        const auto def = MakeRichV3Effect();
        uint64_t looseUUID = 0;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::SaveToFile(looseEffectPath.string(), def, &looseUUID), "Save loose effect");

        Kite::KiteMeshSource meshSrc;
        meshSrc.Name = "TriangleEmitter";
        meshSrc.Vertices = {{0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}};
        meshSrc.Normals = {{0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
        meshSrc.UVs = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}};
        meshSrc.Indices = {0, 1, 2};
        VFX_CORE_CHECK(Kite::AssetSerializer::SaveToKiteBinary(looseKiteBinPath, meshSrc), "Save loose .kitebin");

        Kite::ParticleMeshSampler looseSampler;
        VFX_CORE_CHECK(looseSampler.LoadFromVFS(looseKiteBinPath.string()) && looseSampler.IsValid(),
                       "ParticleMeshSampler loads loose .kitebin");
        VFX_CORE_CHECK(!looseSampler.LoadFromVFS("nonexistent/legacy.obj"),
                       "ParticleMeshSampler rejects .obj meshes");

        const std::string matDsl =
            "Material {\n"
            "  albedoPath: \"test_vfx_pak/tex/mat_albedo.png\"\n"
            "  SampleTexture2D {\n"
            "    textureRef: \"test_vfx_pak/tex/graph_noise.png\"\n"
            "  }\n"
            "}\n";
        const auto skelBytes = BuildMinimalSkelGeomV3Bytes();

        {
            Kite::PackageWriter writer;
            VFX_CORE_CHECK(writer.Begin(pakPath), "Begin .kitepak");
            VFX_CORE_CHECK(writer.AddFile("test_vfx_pak/vfx/packed.kiteasset", looseEffectPath, Kite::UUID(looseUUID), 0),
                           "Pack .kiteasset");
            VFX_CORE_CHECK(writer.AddFile("test_vfx_pak/mesh/shape.kitebin", looseKiteBinPath, Kite::UUID(0), 0),
                           "Pack .kitebin");
            VFX_CORE_CHECK(writer.AddData("test_vfx_pak/mat/fire.kiteasset", matDsl.data(), matDsl.size(), Kite::UUID(0), 0),
                           "Pack material DSL");
            VFX_CORE_CHECK(writer.AddData("test_vfx_pak/mesh/skel.skelgeom", skelBytes.data(), skelBytes.size(), Kite::UUID(0), 0),
                           "Pack .skelgeom v3");
            VFX_CORE_CHECK(writer.Finish(), "Finish .kitepak");
        }

        VFX_CORE_CHECK(Kite::FileSystem::MountPackage(pakPath), "Mount .kitepak");

        Kite::ParticleEffectDefinition pakLoaded;
        uint64_t pakUUID = 0;
        std::vector<Kite::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::LoadFromFile("test_vfx_pak/vfx/packed.kiteasset", pakLoaded, &pakUUID, &diags, true),
                       "Load v3 effect from mounted .kitepak");
        VFX_CORE_CHECK(pakUUID == looseUUID && pakLoaded == def,
                       "Mounted .kitepak load matches loose disk load identically");

        const auto deps = Kite::VFXAssetCodec::EnumerateVFXDependencies(pakLoaded);
        auto hasDep = [&](Kite::VFXDependencyKind k, Kite::VFXDependencyRole r, const char* path) {
            return std::any_of(deps.begin(), deps.end(), [&](const Kite::VFXAssetDependency& d) {
                return d.Kind == k && d.Role == r && d.Path == path;
            });
        };
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::Texture, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/diffuse.png"), "Dep includes diffuse");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::NormalMap, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/normal.png"), "Dep includes normal");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::Material, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/mat/fire.kiteasset"), "Dep includes material");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::Texture, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/mat_albedo.png"), "Dep includes material albedo");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::Texture, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/graph_noise.png"), "Dep includes MaterialGraph texture");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::MeshSurfaceGeometry, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/mesh/shape.kitebin"), "Dep includes shape mesh");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::RenderedMesh, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/mesh/particle.kitemesh"), "Dep includes rendered mesh");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::ChildEffect, Kite::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/vfx/child.kiteasset"), "Dep includes child effect");
        VFX_CORE_CHECK(hasDep(Kite::VFXDependencyKind::EditorReference, Kite::VFXDependencyRole::EditorOnly, "test_vfx_pak/ref/guide.png"), "Dep separates EditorOnly reference");

        Kite::ParticleMeshSampler pakBinSampler;
        VFX_CORE_CHECK(pakBinSampler.LoadFromVFS("test_vfx_pak/mesh/shape.kitebin") && pakBinSampler.IsValid(),
                       "ParticleMeshSampler loads .kitebin from .kitepak");
        Kite::ParticleMeshSampler pakSkelSampler;
        VFX_CORE_CHECK(pakSkelSampler.LoadFromVFS("test_vfx_pak/mesh/skel.skelgeom") && pakSkelSampler.IsValid(),
                       "ParticleMeshSampler loads .skelgeom v3 from .kitepak");

        std::mt19937 rng(42u);
        glm::vec3 sp{}, sn{};
        VFX_CORE_CHECK(pakBinSampler.Sample(sp, sn, rng) && std::abs(glm::length(sn) - 1.0f) < 1e-3f,
                       "Sampled .kitebin triangle yields valid normal");
        VFX_CORE_CHECK(pakSkelSampler.Sample(sp, sn, rng) && std::abs(glm::length(sn) - 1.0f) < 1e-3f,
                       "Sampled .skelgeom v3 triangle yields valid normal");
        return true;
    }

    bool TestVFXResourceCacheAndStudioDocument() {
        const auto root = std::filesystem::temp_directory_path() / "kite_vfx_core_cache_test";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root, ec);
        struct Cleanup {
            std::filesystem::path Dir;
            ~Cleanup() {
                std::error_code e;
                std::filesystem::remove_all(Dir, e);
            }
        } cleanup{root};

        const auto assetPath = (root / "cache_test.kiteasset").string();
        const auto copyPath = (root / "cache_test_copy.kiteasset").string();

        // 1. VFXStudioDocument: author, undo/redo, Save, MakeUnique, SaveAs
        Kite::VFXStudioDocument studioDoc;
        studioDoc.NewEffect("CacheDoc");
        const auto emId = studioDoc.AddEmitter("Spark");
        VFX_CORE_CHECK(!emId.empty(), "VFXStudioDocument adds emitter");
        auto def = studioDoc.GetDefinition();
        def.Emitters[0].Config.EmissionRate = 64.0f;
        studioDoc.ReplaceDefinition(def, "SetRate");
        VFX_CORE_CHECK(studioDoc.GetDefinition().Emitters[0].Config.EmissionRate == 64.0f, "ReplaceDefinition updates rate");
        VFX_CORE_CHECK(studioDoc.Undo() && studioDoc.GetDefinition().Emitters[0].Config.EmissionRate != 64.0f, "StudioDoc Undo reverts rate");
        VFX_CORE_CHECK(studioDoc.Redo() && studioDoc.GetDefinition().Emitters[0].Config.EmissionRate == 64.0f, "StudioDoc Redo restores rate");

        std::vector<Kite::VFXDiagnostic> diags;
        VFX_CORE_CHECK(studioDoc.SaveAs(assetPath, diags), "StudioDoc SaveAs writes asset");
        const uint64_t uuid1 = studioDoc.GetIdentityUUID();
        VFX_CORE_CHECK(uuid1 != 0, "StudioDoc SaveAs assigns AF-01 UUID");

        def = studioDoc.GetDefinition();
        def.Emitters[0].Config.EmissionRate = 80.0f;
        studioDoc.ReplaceDefinition(def, "BumpRate");
        VFX_CORE_CHECK(studioDoc.Save(diags) && studioDoc.GetIdentityUUID() == uuid1, "StudioDoc Save preserves AF-01 UUID");

        studioDoc.MakeUnique();
        VFX_CORE_CHECK(studioDoc.GetFilePath().empty() && studioDoc.GetIdentityUUID() == 0 && studioDoc.IsDirty(),
                       "MakeUnique clears path & identity and marks dirty");
        VFX_CORE_CHECK(studioDoc.SaveAs(copyPath, diags) && studioDoc.GetIdentityUUID() != 0 && studioDoc.GetIdentityUUID() != uuid1,
                       "MakeUnique + SaveAs allocates a new AF-01 UUID");

        // 2. VFXResourceCache: flyweight sharing + Reload generation bump + retain previous on invalid reload
        Kite::VFXResourceCache cache;
        auto recA = cache.Acquire(Kite::UUID(uuid1), assetPath, &diags);
        auto recB = cache.Acquire(Kite::UUID(uuid1), assetPath, &diags);
        VFX_CORE_CHECK(recA != nullptr && recA.get() == recB.get(),
                       "Two Acquire calls return identical flyweight VFXAssetRecord pointer");
        VFX_CORE_CHECK(recA->Generation == 1 && cache.GetCacheHits() >= 1,
                       "Initial record is Generation 1 and second acquire hits cache");
        VFX_CORE_CHECK(recA->Definition.Emitters[0].Config.EmissionRate == 80.0f,
                       "Flyweight record holds saved rate");

        // Update file validly -> Reload bumps to Generation 2
        auto v2 = recA->Definition;
        v2.Emitters[0].Config.EmissionRate = 128.0f;
        uint64_t savedUuid2 = 0;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::SaveToFile(assetPath, v2, &savedUuid2) && savedUuid2 == uuid1, "Overwrite v2 asset on disk");
        diags.clear();
        auto rec2 = cache.Reload(Kite::UUID(uuid1), assetPath, &diags);
        VFX_CORE_CHECK(rec2 != nullptr && rec2->Generation == 2 && rec2->Definition.Emitters[0].Config.EmissionRate == 128.0f,
                       "Valid Reload bumps Generation to 2");

        // Write corrupt syntax -> Reload fails cleanly and retains previous valid Generation 2 record
        {
            std::ofstream badOut(assetPath, std::ios::binary | std::ios::trunc);
            badOut << "NotAValidVFXDocument\n{{{corrupt_syntax\n";
        }
        diags.clear();
        auto recFallback = cache.Reload(Kite::UUID(uuid1), assetPath, &diags);
        VFX_CORE_CHECK(recFallback != nullptr && recFallback.get() == rec2.get() && recFallback->Generation == 2,
                       "Invalid Reload retains previous valid Generation 2 flyweight");
        VFX_CORE_CHECK(cache.GetLoadFailures() >= 1 && !diags.empty(),
                       "Invalid Reload records failure and emits diagnostics");

        // Missing uncached asset -> returns nullptr with zero hidden fallback
        auto missing = cache.Acquire(Kite::UUID(0), (root / "does_not_exist.kiteasset").string(), &diags);
        VFX_CORE_CHECK(missing == nullptr, "Uncached missing asset returns nullptr (zero fallback)");
        return true;
    }

    bool TestDeterministicHashPRNGAndInvariance() {
        // 1. Bit-exact stability & statistical uniformity across 10,000 samples
        double sum = 0.0;
        for (uint32_t i = 1; i <= 10000; ++i) {
            const float u = Kite::VFXHashPRNG::Float01(777u, 123u, i, Kite::VFXParamSalt::InitialSpeed, 0u);
            VFX_CORE_CHECK(u >= 0.0f && u < 1.0f, "VFXHashPRNG Float01 stays in [0, 1)");
            const float uRepeat = Kite::VFXHashPRNG::Float01(777u, 123u, i, Kite::VFXParamSalt::InitialSpeed, 0u);
            VFX_CORE_CHECK(u == uRepeat, "VFXHashPRNG Float01 is bit-exact deterministic");
            sum += static_cast<double>(u);
        }
        const double mean = sum / 10000.0;
        VFX_CORE_CHECK(std::abs(mean - 0.5) < 0.02, "VFXHashPRNG mean is near 0.5");

        // 2. Persistent ParticleUID & RandomFractions survival across ParticlePool swap-delete
        Kite::ParticlePool pool(4);
        for (uint32_t i = 1; i <= 4; ++i) {
            Kite::ParticleSpawnData s;
            s.Lifetime = 10.0f;
            s.ParticleUID = i * 10u;
            s.RandomFractions = glm::vec4(static_cast<float>(i) * 0.1f, 0.2f, 0.3f, 0.4f);
            pool.Spawn(s);
        }
        VFX_CORE_CHECK(pool.GetParticleUIDs()[0] == 10u && pool.GetParticleUIDs()[3] == 40u, "Spawn records explicit ParticleUIDs");
        pool.Kill(0);
        VFX_CORE_CHECK(pool.GetActiveCount() == 3 && pool.GetParticleUIDs()[0] == 40u,
                       "Swap-delete preserves surviving ParticleUID");
        VFX_CORE_CHECK(std::abs(pool.GetRandomFractions()[0].x - 0.4f) < 1e-6f,
                       "Swap-delete preserves surviving RandomFractions");

        // 3. Unrelated module invariance (mutating StartRotation & disabling Rotation leaves Position/Velocity/Lifetime/StartSize bit-identical)
        Kite::ParticleEmitterConfig cfgA = Kite::ParticleEmitterConfig::CreateNeutral();
        cfgA.Shape.Type = Kite::ParticleEmitterShapeType::Cone;
        cfgA.Shape.Radius = 0.5f;
        cfgA.EmissionRate = 0.0f;
        cfgA.StartRotation = {0.0f, 3.14f};
        cfgA.AngularVelocity = {-2.0f, 2.0f};
        cfgA.InitialSpeed = {1.0f, 5.0f};
        cfgA.Lifetime = {0.5f, 3.0f};
        cfgA.StartSize = {0.2f, 1.4f};

        Kite::ParticleEmitterConfig cfgB = cfgA;
        cfgB.Modules.Rotation = false;
        cfgB.StartRotation = {1.0f, 1.0f};
        cfgB.AngularVelocity = {0.0f, 0.0f};
        cfgB.CurlNoise.Enabled = true;
        cfgB.CurlNoise.Strength = 5.0f;

        Kite::ParticleSystem sysA(cfgA);
        Kite::ParticleSystem sysB(cfgB);
        sysA.SetDeterministicIdentity(999u, Kite::VFXHashPRNG::HashString32("emitter-main"));
        sysB.SetDeterministicIdentity(999u, Kite::VFXHashPRNG::HashString32("emitter-main"));
        sysA.EmitBurst(16);
        sysB.EmitBurst(16);

        VFX_CORE_CHECK(sysA.GetActiveParticleCount() == 16 && sysB.GetActiveParticleCount() == 16, "Both emit 16 particles");
        for (uint32_t i = 0; i < 16; ++i) {
            VFX_CORE_CHECK(sysA.GetPool().GetParticleUIDs()[i] == sysB.GetPool().GetParticleUIDs()[i], "UIDs identical");
            VFX_CORE_CHECK(sysA.GetPool().GetPositions()[i] == sysB.GetPool().GetPositions()[i], "Positions invariant to unrelated modules");
            VFX_CORE_CHECK(sysA.GetPool().GetVelocities()[i] == sysB.GetPool().GetVelocities()[i], "Velocities invariant to unrelated modules");
            VFX_CORE_CHECK(sysA.GetPool().GetLifetimes()[i] == sysB.GetPool().GetLifetimes()[i], "Lifetimes invariant to unrelated modules");
            VFX_CORE_CHECK(sysA.GetPool().GetStartSizes()[i] == sysB.GetPool().GetStartSizes()[i], "StartSizes invariant to unrelated modules");
        }

        // 4. Emitter reorder invariance ([A, B] vs [B, A] initialized with HashString32(Id))
        Kite::ParticleEmitterConfig cfgSecond = cfgA;
        cfgSecond.Name = "Second";
        cfgSecond.StartSize = {2.0f, 4.0f};
        Kite::ParticleSystem firstOrderA(cfgA);
        Kite::ParticleSystem firstOrderB(cfgSecond);
        Kite::ParticleSystem swappedOrderB(cfgSecond);
        Kite::ParticleSystem swappedOrderA(cfgA);
        firstOrderA.SetDeterministicIdentity(555u, Kite::VFXHashPRNG::HashString32("id-A"));
        firstOrderB.SetDeterministicIdentity(555u, Kite::VFXHashPRNG::HashString32("id-B"));
        swappedOrderB.SetDeterministicIdentity(555u, Kite::VFXHashPRNG::HashString32("id-B"));
        swappedOrderA.SetDeterministicIdentity(555u, Kite::VFXHashPRNG::HashString32("id-A"));
        firstOrderA.EmitBurst(10);
        firstOrderB.EmitBurst(10);
        swappedOrderB.EmitBurst(10);
        swappedOrderA.EmitBurst(10);
        for (uint32_t i = 0; i < 10; ++i) {
            VFX_CORE_CHECK(firstOrderA.GetPool().GetPositions()[i] == swappedOrderA.GetPool().GetPositions()[i] &&
                           firstOrderB.GetPool().GetPositions()[i] == swappedOrderB.GetPool().GetPositions()[i],
                           "Emitter reorder preserves bit-identical particle states");
        }
        return true;
    }

    bool TestDistributionsLinearGradientAndLutPacking() {
        // 1. Step, Linear, CubicHermite curves & invalid domain validation
        Kite::VFXScalarCurve stepCurve;
        stepCurve.Keys = {
            {0.0f, 1.0f, 0.0f, 0.0f, Kite::VFXCurveInterpolation::Step},
            {0.5f, 3.0f, 0.0f, 0.0f, Kite::VFXCurveInterpolation::Step},
            {1.0f, 5.0f, 0.0f, 0.0f, Kite::VFXCurveInterpolation::Step}
        };
        VFX_CORE_CHECK(stepCurve.Evaluate(0.25f) == 1.0f && stepCurve.Evaluate(0.75f) == 3.0f, "Step curve evaluates flat holds");

        Kite::VFXScalarCurve hermite;
        hermite.Keys = {
            {0.0f, 0.0f, 0.0f, 0.0f, Kite::VFXCurveInterpolation::CubicHermite},
            {1.0f, 2.0f, 0.0f, 0.0f, Kite::VFXCurveInterpolation::CubicHermite}
        };
        VFX_CORE_CHECK(std::abs(hermite.Evaluate(0.5f) - 1.0f) < 1e-4f, "Zero-tangent Hermite midpoint is 1.0");

        Kite::VFXScalarCurve badCurve;
        badCurve.Keys = {{0.8f, 1.0f, 0.0f, 0.0f, Kite::VFXCurveInterpolation::Linear},
                         {0.2f, std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, Kite::VFXCurveInterpolation::Linear}};
        std::vector<std::string> errs;
        VFX_CORE_CHECK(!badCurve.Validate(errs, "Bad") && !errs.empty(), "Curve Validate catches out-of-order keys and NaN");

        // 2. RandomBetweenTwoCurves & particle birth fraction
        auto dist = Kite::VFXFloatDistribution::MakeRandomBetweenTwoCurves(
            Kite::VFXScalarCurve::FromLinear(1.0f, 2.0f),
            Kite::VFXScalarCurve::FromLinear(3.0f, 6.0f));
        VFX_CORE_CHECK(std::abs(dist.Evaluate(0.5f, 0.5f) - 3.0f) < 1e-4f, "Dual curve interpolates at t=0.5, frac=0.5");

        // 3. Linear-space ColorAlphaGradient (0 -> 1 midpoint in linear space is 0.5, NOT 0.5^2.2)
        Kite::ColorGradient legacyGrad(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), glm::vec4(1.0f, 1.0f, 1.0f, 0.0f));
        auto linGrad = Kite::VFXColorAlphaGradient::FromColorGradient(legacyGrad, true);
        const glm::vec4 midLin = linGrad.EvaluateLinear(0.5f);
        VFX_CORE_CHECK(std::abs(midLin.r - 0.5f) < 1e-4f && std::abs(midLin.a - 0.5f) < 1e-4f,
                       "VFXColorAlphaGradient interpolates in scene-linear RGB space");

        // 4. 1D RGBA16F LUT packing & readback accuracy
        Kite::VFXLutAtlas atlas(128);
        const uint32_t dualRow = atlas.AddDualCurveRow(dist, nullptr);
        const uint32_t gradRow = atlas.AddLinearGradientRow(linGrad);
        const glm::vec4 sampledDual = atlas.SampleRow(dualRow, 0.5f);
        const glm::vec4 sampledGrad = atlas.SampleRow(gradRow, 0.5f);
        VFX_CORE_CHECK(std::abs(sampledDual.x - 1.5f) < 2e-3f && std::abs(sampledDual.y - 4.5f) < 2e-3f,
                       "RGBA16F DualCurve LUT preserves curve bounds");
        VFX_CORE_CHECK(std::abs(sampledGrad.r - 0.5f) < 5e-3f && std::abs(sampledGrad.a - 0.5f) < 5e-3f,
                       "RGBA16F LinearGradient LUT preserves linear color and alpha");
        VFX_CORE_CHECK(atlas.GetRowCount() == 2 && atlas.GetRGBA16FData().size() == 2u * 128u * 4u,
                       "LUT byte layout matches width * rows * 4 halfs");

        // 5. Disabled distribution settings persist across v3 VFXAssetCodec round-trip
        auto effect = Kite::CreateDefaultParticleEffect("DistRoundTrip");
        auto& cfg = effect.Emitters[0].Config;
        cfg.UseSizeDistribution = false;
        cfg.SizeDistribution = dist;
        cfg.UseLinearColorGradient = false;
        cfg.LinearColorGradient = linGrad;
        const std::string dsl = Kite::VFXAssetCodec::Serialize(effect);
        Kite::ParticleEffectDefinition restored;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::Deserialize(dsl, restored), "Deserialize effect with disabled distributions");
        VFX_CORE_CHECK(!restored.Emitters[0].Config.UseSizeDistribution &&
                       restored.Emitters[0].Config.SizeDistribution == dist &&
                       restored.Emitters[0].Config.LinearColorGradient == linGrad,
                       "Disabled distribution and linear gradient authored state round-trips");
        return true;
    }

    bool TestBlackboardValidationAndAtomicRename() {
        Kite::VFXEditorDocument doc;
        doc.NewEffect("BlackboardDoc");
        const auto emitterId = doc.AddEmitter("Main");

        Kite::VFXExposedParameter rateParam;
        rateParam.ParamId = "intensity";
        rateParam.DisplayName = "Intensity";
        rateParam.Type = Kite::VFXValueType::Float;
        rateParam.DefaultValue = Kite::VFXTypedValue::FromFloat(20.0f);
        rateParam.HasRange = true;
        rateParam.MinRange = 0.0f;
        rateParam.MaxRange = 200.0f;
        VFX_CORE_CHECK(doc.AddExposedParameter(rateParam), "Add Float parameter");

        VFX_CORE_CHECK(doc.AddParameterBinding({"intensity", emitterId, Kite::VFXBindableTarget::EmissionRate}),
                       "Bind Intensity -> EmissionRate");
        VFX_CORE_CHECK(doc.RenameExposedParameter("intensity", "fire_rate"),
                       "RenameExposedParameter atomically renames parameter + bindings");
        VFX_CORE_CHECK(doc.GetDefinition().ExposedParameters[0].ParamId == "fire_rate" &&
                       doc.GetDefinition().ParameterBindings[0].ParamId == "fire_rate",
                       "Param and binding share renamed ID");
        VFX_CORE_CHECK(doc.Undo() && doc.GetDefinition().ExposedParameters[0].ParamId == "intensity" &&
                       doc.GetDefinition().ParameterBindings[0].ParamId == "intensity",
                       "Single Undo restores both parameter and binding IDs");
        VFX_CORE_CHECK(doc.Redo() && doc.GetDefinition().ExposedParameters[0].ParamId == "fire_rate" &&
                       doc.GetDefinition().ParameterBindings[0].ParamId == "fire_rate",
                       "Single Redo re-applies both");

        const std::string dsl = Kite::VFXAssetCodec::Serialize(doc.GetDefinition());
        Kite::ParticleEffectDefinition loaded;
        VFX_CORE_CHECK(Kite::VFXAssetCodec::Deserialize(dsl, loaded) && loaded == doc.GetDefinition(),
                       "ExposedParameters + ParameterBindings round-trip via VFXAssetCodec");

        Kite::VFXParameterOverrides overrides = {
            {"fire_rate", Kite::VFXTypedValue::FromFloat(999.0f)},
            {"removed_param", Kite::VFXTypedValue::FromFloat(1.0f)}
        };
        Kite::VFXResolvedBlackboard resolved;
        std::vector<Kite::VFXDiagnostic> diags;
        Kite::VFXBlackboard::Resolve(loaded, overrides, resolved, &diags);
        Kite::VFXTypedValue val;
        VFX_CORE_CHECK(resolved.GetValue("fire_rate", val) && val.VecVal.x == 200.0f,
                       "Resolve clamps ranged Float override to MaxRange");
        VFX_CORE_CHECK(diags.size() == 1 && diags[0].Code == "OVERRIDE_PARAM_REMOVED",
                       "Resolve reports OVERRIDE_PARAM_REMOVED diagnostic cleanly");
        return true;
    }

    bool TestMotionContinuityAndKinematicModules() {
        // 1. RateOverDistance + TeleportThreshold + NotifyTeleportCut + StartDelay
        {
            Kite::ParticleEmitterConfig cfg = Kite::ParticleEmitterConfig::CreateNeutral();
            cfg.MaxParticles = 512;
            cfg.EmissionRate = 0.0f;
            cfg.RateOverDistance = 10.0f;
            cfg.TeleportThreshold = 5.0f;
            cfg.InitialSpeed = {0.0f, 0.0f};
            cfg.Lifetime = {2.0f, 2.0f};
            cfg.Shape.Type = Kite::ParticleEmitterShapeType::Point;

            Kite::ParticleSystem sys(cfg);
            sys.SetEmitting(true);
            for (int i = 0; i < 5; ++i) {
                sys.Update(1.0f / 60.0f, glm::vec3(0.0f));
            }
            VFX_CORE_CHECK(sys.GetActiveParticleCount() == 0,
                           "Stationary RateOverDistance emitter spawns 0 particles");

            sys.Update(1.0f / 60.0f, glm::vec3(3.0f, 0.0f, 0.0f));
            VFX_CORE_CHECK(sys.GetActiveParticleCount() == 30,
                           "3m move at 10/m spawns 30 sub-segment particles");
            float minX = 1e9f, maxX = -1e9f;
            for (uint32_t i = 0; i < sys.GetActiveParticleCount(); ++i) {
                minX = std::min(minX, sys.GetPool().GetPositions()[i].x);
                maxX = std::max(maxX, sys.GetPool().GetPositions()[i].x);
            }
            VFX_CORE_CHECK(minX > 0.0f && maxX < 3.0f && (maxX - minX) > 2.5f,
                           "RateOverDistance interpolates spawns evenly along [prevPos, currPos]");

            // Teleport > TeleportThreshold (5m): no trail burst across the cut
            sys.Update(1.0f / 60.0f, glm::vec3(20.0f, 0.0f, 0.0f));
            VFX_CORE_CHECK(sys.GetTeleportCutCount() == 1 && sys.GetActiveParticleCount() == 30,
                           "Move exceeding TeleportThreshold triggers teleport cut with 0 trail spawns");

            // Explicit NotifyTeleportCut suppresses short 2m move on next tick
            sys.NotifyTeleportCut();
            sys.Update(1.0f / 60.0f, glm::vec3(22.0f, 0.0f, 0.0f));
            VFX_CORE_CHECK(sys.GetTeleportCutCount() == 2 && sys.GetActiveParticleCount() == 30,
                           "NotifyTeleportCut suppresses RateOverDistance across discontinuity cut");
        }

        // 2. StartDelay + Prewarm (with external callback suppression)
        {
            Kite::ParticleEmitterConfig cfg = Kite::ParticleEmitterConfig::CreateNeutral();
            cfg.Modules.SubEmitters = true;
            cfg.MaxParticles = 512;
            cfg.EmissionRate = 60.0f;
            cfg.StartDelay = 0.25f;
            cfg.PrewarmTime = 1.0f;
            cfg.Lifetime = {2.0f, 2.0f};
            cfg.SubEmitters.push_back({Kite::SubEmitterTrigger::Birth, "Child", 1, 1.0f, true, false, 1.0f});

            Kite::ParticleSystem sys(cfg);
            uint32_t externalCalls = 0;
            sys.SetSubEmitterCallback([&](Kite::SubEmitterTrigger, const std::string&, const glm::vec3&,
                                          const glm::vec3&, const glm::vec4&, uint32_t) { ++externalCalls; });
            sys.SetEmitting(true);
            for (int i = 0; i < 10; ++i) sys.Update(0.02f); // 0.20s < 0.25s StartDelay
            VFX_CORE_CHECK(sys.GetActiveParticleCount() == 0,
                           "No emissions occur before StartDelay elapses");
            for (int i = 0; i < 10; ++i) sys.Update(0.02f); // 0.40s > 0.25s StartDelay
            VFX_CORE_CHECK(sys.GetActiveParticleCount() > 0 && externalCalls > 0,
                           "Emissions start after StartDelay and invoke live callbacks");

            sys.Reset();
            externalCalls = 0;
            sys.Prewarm(cfg.PrewarmTime, 1.0f / 60.0f);
            VFX_CORE_CHECK(sys.GetActiveParticleCount() > 0 && externalCalls == 0,
                           "Prewarm populates pool while suppressing external gameplay callbacks");
        }

        // 3. Per-axis Local/World VelocityOverLifetime, ForceOverLifetime & OrbitalVelocity
        {
            Kite::ParticleEmitterConfig localVelCfg = Kite::ParticleEmitterConfig::CreateNeutral();
            localVelCfg.SimulationSpace = Kite::ParticleSimulationSpace::World;
            localVelCfg.EmissionRate = 0.0f;
            localVelCfg.InitialSpeed = {0.0f, 0.0f};
            localVelCfg.Drag = 0.0f;
            localVelCfg.Lifetime = {5.0f, 5.0f};
            localVelCfg.Shape.Type = Kite::ParticleEmitterShapeType::Point;
            localVelCfg.UseVelocityOverLifetime = true;
            localVelCfg.VelocityOverLifetimeLocalSpace = true;
            localVelCfg.VelocityOverLifetimeZ = Kite::VFXScalarCurve::FromConstant(10.0f);
            localVelCfg.UseForceOverLifetime = true;
            localVelCfg.ForceOverLifetimeLocalSpace = false;
            localVelCfg.ForceOverLifetimeX = Kite::VFXScalarCurve::FromConstant(4.0f);

            const glm::quat rot90Y = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
            Kite::ParticleSystem sys(localVelCfg);
            sys.EmitBurst(1, glm::vec3(0.0f), rot90Y);
            sys.Update(0.5f, glm::vec3(0.0f), rot90Y);
            const glm::vec3 p = sys.GetPool().GetPositions()[0];
            // Local +Z rotated +90deg around Y maps to World +X (~5.0m from vel) + World +X (~1.0m from force*0.5^2)
            VFX_CORE_CHECK(p.x > 5.4f && std::abs(p.z) < 0.01f,
                           "Local VelocityOverLifetime rotates with emitter while World ForceOverLifetime stays world-aligned");

            Kite::ParticleEmitterConfig orbCfg = Kite::ParticleEmitterConfig::CreateNeutral();
            orbCfg.SimulationSpace = Kite::ParticleSimulationSpace::Local;
            orbCfg.EmissionRate = 0.0f;
            orbCfg.InitialSpeed = {0.0f, 0.0f};
            orbCfg.Drag = 0.0f;
            orbCfg.Lifetime = {5.0f, 5.0f};
            orbCfg.Shape.Type = Kite::ParticleEmitterShapeType::Point;
            orbCfg.OrbitalVelocityEnabled = true;
            orbCfg.OrbitalVelocity = glm::vec3(0.0f, 3.0f, 0.0f);
            orbCfg.OrbitalCenterOffset = glm::vec3(-1.0f, 0.0f, 0.0f);
            orbCfg.OrbitalRadialVelocity = 1.0f;
            Kite::ParticleSystem orbSys(orbCfg);
            orbSys.EmitBurst(1);
            orbSys.Update(0.1f);
            const glm::vec3 op = orbSys.GetPool().GetPositions()[0];
            VFX_CORE_CHECK(op.x > 0.05f && op.z < -0.2f,
                           "OrbitalVelocity adds tangential swirl plus radial motion around OrbitalCenterOffset");
        }

        // 4. Separate EmitterVelocityInheritance vs SubEmitterConfig::VelocityInheritance + Codec round-trip
        {
            Kite::ParticleEmitterConfig parentCfg = Kite::ParticleEmitterConfig::CreateNeutral();
            parentCfg.Modules.SubEmitters = true;
            parentCfg.EmissionRate = 0.0f;
            parentCfg.InitialSpeed = {0.0f, 0.0f};
            parentCfg.Drag = 0.0f;
            parentCfg.Lifetime = {2.0f, 2.0f};
            parentCfg.RateOverDistance = 1.0f;
            parentCfg.TeleportThreshold = 100.0f;
            parentCfg.EmitterVelocityInheritance = 0.5f;
            parentCfg.Shape.Type = Kite::ParticleEmitterShapeType::Point;
            parentCfg.SubEmitters.push_back({Kite::SubEmitterTrigger::Birth, "Child", 1, 1.0f, true, true, 0.25f});

            Kite::ParticleEmitterConfig childCfg = Kite::ParticleEmitterConfig::CreateNeutral();
            childCfg.Name = "Child";
            childCfg.EmissionRate = 0.0f;
            childCfg.InitialSpeed = {0.0f, 0.0f};
            childCfg.Drag = 0.0f;
            childCfg.Lifetime = {2.0f, 2.0f};
            childCfg.Shape.Type = Kite::ParticleEmitterShapeType::Point;

            auto childSys = std::make_shared<Kite::ParticleSystem>(childCfg);
            Kite::ParticleSystem parentSys(parentCfg);
            parentSys.AddChildSystem("Child", childSys);
            parentSys.SetEmitting(true);
            parentSys.Update(0.1f, glm::vec3(0.0f));
            parentSys.Update(0.1f, glm::vec3(2.0f, 0.0f, 0.0f)); // emitter vel = 20 m/s
            VFX_CORE_CHECK(parentSys.GetPool().GetActiveCount() == 2 && childSys->GetPool().GetActiveCount() == 2,
                           "RateOverDistance parent and birth sub-emitter both spawn");
            VFX_CORE_CHECK(std::abs(parentSys.GetPool().GetVelocities()[0].x - 10.0f) < 0.05f,
                           "EmitterVelocityInheritance (0.5 * 20 = 10) applied independently");
            VFX_CORE_CHECK(std::abs(childSys->GetPool().GetVelocities()[0].x - 2.5f) < 0.05f,
                           "SubEmitterConfig::VelocityInheritance (0.25 * 10 = 2.5) applied independently");

            // Round-trip & validation check
            Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("MotionSchema");
            parentCfg.UseVelocityOverLifetime = true;
            parentCfg.VelocityOverLifetimeX = Kite::VFXScalarCurve::FromLinear(0.0f, 5.0f);
            parentCfg.UseForceOverLifetime = true;
            parentCfg.ForceOverLifetimeY = Kite::VFXScalarCurve::FromConstant(-2.0f);
            parentCfg.OrbitalVelocityEnabled = true;
            parentCfg.OrbitalVelocity = {0.0f, 1.5f, 0.0f};
            parentCfg.StartDelay = 0.1f;
            parentCfg.PrewarmTime = 0.5f;
            def.Emitters[0].Config = parentCfg;
            Kite::EmitterDefinition childDef;
            childDef.Id = "Child";
            childDef.Name = "Child";
            childDef.TriggerOnly = true;
            childDef.Config = childCfg;
            def.Emitters.push_back(std::move(childDef));
            const std::string dsl = Kite::VFXAssetCodec::Serialize(def);
            Kite::ParticleEffectDefinition reloaded;
            VFX_CORE_CHECK(Kite::VFXAssetCodec::Deserialize(dsl, reloaded) && reloaded == def,
                           "M20-03.1 continuity & kinematic fields round-trip cleanly");

            reloaded.Emitters[0].Config.PrewarmTime = 12.0f;
            std::vector<std::string> errors;
            VFX_CORE_CHECK(!Kite::ValidateParticleEffectDefinition(reloaded, errors) && !errors.empty(),
                           "PrewarmTime > 10s fails validation cleanly");
        }
        return true;
    }

    bool TestSharedTransportAndDeterministicSeek() {
        Kite::ParticleEmitterConfig cfg = Kite::ParticleEmitterConfig::CreateNeutral();
        cfg.Modules.SubEmitters = true;
        cfg.EmissionRate = 30.0f;
        cfg.Duration = 4.0f;
        cfg.Looping = true;
        cfg.PrewarmTime = 0.25f;
        cfg.SubEmitters.push_back({Kite::SubEmitterTrigger::Birth, "Sparks", 1, 1.0f, true, false, 1.0f});

        Kite::ParticleEmitterConfig childCfg = Kite::ParticleEmitterConfig::CreateNeutral();
        childCfg.Name = "Sparks";
        childCfg.EmissionRate = 0.0f;

        auto setupHarness = [&](Kite::ParticleSystem& sys, std::shared_ptr<Kite::ParticleSystem>& child,
                                uint32_t& externalCalls) {
            child = std::make_shared<Kite::ParticleSystem>(childCfg);
            child->SetDeterministicIdentity(42u, 200u);
            sys.SetConfig(cfg);
            sys.SetSeed(42u);
            sys.SetDeterministicIdentity(42u, 100u);
            sys.AddChildSystem("Sparks", child);
            sys.SetSubEmitterCallback([&](Kite::SubEmitterTrigger, const std::string&, const glm::vec3&,
                                          const glm::vec3&, const glm::vec4&, uint32_t) { ++externalCalls; });
            Kite::VFXTransportHooks hooks;
            hooks.StepFixed = [&sys](float dt, bool suppressExternalCallbacks) {
                sys.SetSuppressExternalCallbacks(suppressExternalCallbacks);
                sys.Update(dt);
                sys.SetSuppressExternalCallbacks(false);
            };
            hooks.Reset = [&sys]() { sys.Reset(); };
            hooks.SetEmitting = [&sys](bool emitting) { sys.SetEmitting(emitting); };
            hooks.Prewarm = [&sys]() { sys.Prewarm(sys.GetConfig().PrewarmTime, 1.0f / 60.0f); };
            return hooks;
        };

        uint32_t liveCallbacks = 0;
        std::shared_ptr<Kite::ParticleSystem> liveChild;
        Kite::ParticleSystem liveSys;
        auto liveHooks = setupHarness(liveSys, liveChild, liveCallbacks);
        Kite::VFXTransportController liveTransport({1.0 / 60.0, 60u, 120u, 60.0f});
        liveTransport.Restart(liveHooks);
        VFX_CORE_CHECK(liveCallbacks == 0 && liveSys.GetActiveParticleCount() > 0,
                       "Restart runs Prewarm without firing external callbacks");
        for (int t = 0; t < 60; ++t) {
            liveTransport.StepSingleFixedTick(liveHooks, false);
        }
        VFX_CORE_CHECK(liveCallbacks > 0, "Live stepping fires external callbacks");

        uint32_t seekCallbacks = 0;
        std::shared_ptr<Kite::ParticleSystem> seekChild;
        Kite::ParticleSystem seekSys;
        auto seekHooks = setupHarness(seekSys, seekChild, seekCallbacks);
        Kite::VFXTransportController seekTransport({1.0 / 60.0, 60u, 120u, 60.0f});
        seekTransport.Restart(seekHooks);
        seekTransport.Seek(1.0f, seekHooks);
        VFX_CORE_CHECK(!seekTransport.IsSeekPending() && seekTransport.GetCurrentTick() == 60 && seekCallbacks == 0,
                       "Seek(1.0s) completes immediately within budget with 0 external callbacks");
        VFX_CORE_CHECK(seekSys.GetActiveParticleCount() == liveSys.GetActiveParticleCount() &&
                           seekChild->GetActiveParticleCount() == liveChild->GetActiveParticleCount(),
                       "Seek(1.0s) matches live tick-by-tick active counts");
        for (uint32_t i = 0; i < liveSys.GetActiveParticleCount(); ++i) {
            VFX_CORE_CHECK(liveSys.GetPool().GetParticleUIDs()[i] == seekSys.GetPool().GetParticleUIDs()[i] &&
                               liveSys.GetPool().GetPositions()[i] == seekSys.GetPool().GetPositions()[i],
                           "Seek(1.0s) produces bit-identical UIDs and positions");
        }

        // Multi-frame bounded Seek (from tick 60 to 4.5s = 270 ticks -> 210 remaining; immediate 120 -> tick 180)
        seekTransport.Seek(4.5f, seekHooks);
        VFX_CORE_CHECK(seekTransport.IsSeekPending() && seekTransport.GetCurrentTick() == 180,
                       "Long Seek yields cleanly after MaxImmediateSeekTicks budget");
        seekTransport.Pump(0.0f, seekHooks);
        VFX_CORE_CHECK(seekTransport.IsSeekPending() && seekTransport.GetCurrentTick() == 240,
                       "First Pump advances up to MaxTicksPerPump (60) ticks");
        seekTransport.Pump(0.0f, seekHooks);
        VFX_CORE_CHECK(!seekTransport.IsSeekPending() && seekTransport.GetCurrentTick() == 270 && seekCallbacks == 0,
                       "Second Pump finishes long Seek deterministically without callbacks");

        seekTransport.Seek(1.0f, seekHooks);
        VFX_CORE_CHECK(seekTransport.GetCurrentTick() == 60 &&
                           seekSys.GetActiveParticleCount() == liveSys.GetActiveParticleCount() &&
                           seekCallbacks == 0,
                       "Backward Seek(1.0s) replays identically with 0 external callbacks");

        // StopEmitting drains existing particles without emitting new ones; StopAndClear clears pool
        seekTransport.StopEmitting(seekHooks);
        VFX_CORE_CHECK(seekTransport.GetState() == Kite::VFXPlaybackState::Draining && !seekSys.IsEmitting(),
                       "StopEmitting transitions to Draining with emission disabled");
        seekTransport.Pause();
        VFX_CORE_CHECK(seekTransport.GetState() == Kite::VFXPlaybackState::Paused, "Pause state reflected");
        seekTransport.Resume(seekHooks);
        VFX_CORE_CHECK(seekTransport.GetState() == Kite::VFXPlaybackState::Playing && seekSys.IsEmitting(),
                       "Resume restores Playing & emission");
        seekTransport.StopAndClear(seekHooks);
        VFX_CORE_CHECK(seekTransport.GetState() == Kite::VFXPlaybackState::Stopped &&
                           seekSys.GetActiveParticleCount() == 0 && seekChild->GetActiveParticleCount() == 0,
                       "StopAndClear clears pools and resets tick to 0");
        return true;
    }

    bool TestBoundedCollisionPrimitivesAndEventOrder() {
        // 1. Authored CollisionSphere exterior bounce + interior containment + PrimitivesInLocalSpace + WorldNormal
        {
            Kite::ParticleEmitterConfig worldCfg = Kite::ParticleEmitterConfig::CreateNeutral();
            worldCfg.Modules.SubEmitters = true;
            worldCfg.EmissionRate = 0.0f;
            worldCfg.Drag = 0.0f;
            worldCfg.Lifetime = {5.0f, 5.0f};
            worldCfg.Collision.Enabled = true;
            worldCfg.Collision.CollisionMode = Kite::ParticleCollisionMode::PlanesAndBoxes;
            worldCfg.Collision.PrimitivesInLocalSpace = false;
            worldCfg.Collision.ParticleRadius = 0.1f;
            worldCfg.Collision.Restitution = 1.0f;
            worldCfg.Collision.Friction = 0.0f;
            worldCfg.Collision.Spheres.emplace_back(glm::vec3(0.0f, 0.0f, 0.0f), 1.0f, false, 1.0f, 0.0f, false);
            worldCfg.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Collision, "Sparks", 1u, 1.0f);

            Kite::ParticleSystem worldSys(worldCfg);
            Kite::ParticleSpawnData p;
            p.Position = glm::vec3(0.0f, 0.9f, 0.0f);
            p.Velocity = glm::vec3(0.0f, -5.0f, 0.0f);
            p.Lifetime = 5.0f;
            worldSys.GetPool().Spawn(p);
            worldSys.Update(0.1f);
            VFX_CORE_CHECK(worldSys.GetCollisionCount() == 1 && worldSys.GetPool().GetVelocities()[0].y > 0.0f,
                           "Exterior CollisionSphere reflects particle outward cleanly");
            VFX_CORE_CHECK(worldSys.GetEventQueue().size() == 1 &&
                               worldSys.GetEventQueue()[0].WorldNormal.y > 0.95f &&
                               worldSys.GetEventQueue()[0].SourceParticleUID != 0,
                           "Collision event carries surface WorldNormal and persistent SourceParticleUID");

            // Local-space containment sphere with shifted emitter origin (10, 0, 0)
            Kite::ParticleEmitterConfig localCfg = worldCfg;
            localCfg.SimulationSpace = Kite::ParticleSimulationSpace::World;
            localCfg.Collision.PrimitivesInLocalSpace = true;
            localCfg.Collision.Spheres.clear();
            localCfg.Collision.Spheres.emplace_back(glm::vec3(0.0f), 2.0f, true, 1.0f, 0.0f, false);

            Kite::ParticleSystem localSys(localCfg);
            Kite::ParticleSpawnData lp;
            lp.Position = glm::vec3(11.95f, 0.0f, 0.0f);
            lp.Velocity = glm::vec3(5.0f, 0.0f, 0.0f);
            lp.Lifetime = 5.0f;
            localSys.GetPool().Spawn(lp);
            localSys.Update(0.1f, glm::vec3(10.0f, 0.0f, 0.0f));
            VFX_CORE_CHECK(localSys.GetCollisionCount() == 1 && localSys.GetPool().GetPositions()[0].x <= 12.0f &&
                               localSys.GetPool().GetVelocities()[0].x < 0.0f,
                           "PrimitivesInLocalSpace evaluates CollisionSphere containment relative to emitter origin");
        }

        // 2. Per-emitter & scene-wide MaxQueriesPerTick + DroppedCollisionQueries + DroppedEvents
        {
            Kite::ParticleEmitterConfig qCfg = Kite::ParticleEmitterConfig::CreateNeutral();
            qCfg.Modules.SubEmitters = true;
            qCfg.EmissionRate = 0.0f;
            qCfg.Lifetime = {5.0f, 5.0f};
            qCfg.Collision.Enabled = true;
            qCfg.Collision.CollisionMode = Kite::ParticleCollisionMode::ScenePhysics;
            qCfg.Collision.MaxQueriesPerTick = 3;
            qCfg.Collision.WorldRaycast = [](const glm::vec3& origin, const glm::vec3& dir, float, glm::vec3& hitPt,
                                             glm::vec3& hitNrm) -> bool {
                hitPt = origin + dir * 0.01f;
                hitNrm = glm::vec3(0.0f, 1.0f, 0.0f);
                return true;
            };
            qCfg.SubEmitters.emplace_back(Kite::SubEmitterTrigger::Collision, "Sparks", 1u, 1.0f);

            Kite::ParticleSystem qSys(qCfg);
            qSys.SetMaxQueuedEvents(2);
            for (int k = 0; k < 5; ++k) {
                Kite::ParticleSpawnData sp;
                sp.ParticleUID = static_cast<uint32_t>(k + 1);
                sp.Position = glm::vec3(static_cast<float>(k), 0.1f, 0.0f);
                sp.Velocity = glm::vec3(0.0f, -2.0f, 0.0f);
                sp.Lifetime = 5.0f;
                qSys.GetPool().Spawn(sp);
            }
            qSys.Update(0.1f);
            VFX_CORE_CHECK(qSys.GetCollisionCount() == 3 && qSys.GetDroppedCollisionQueryCount() == 2,
                           "MaxQueriesPerTick caps ScenePhysics queries cleanly and records DroppedCollisionQueries");
            VFX_CORE_CHECK(qSys.GetEventQueue().size() == 2 && qSys.GetDroppedEventCount() == 1,
                           "Bounded event queue caps queued events and records DroppedEvents cleanly");
            VFX_CORE_CHECK(qSys.GetEventQueue()[0].EventSeq < qSys.GetEventQueue()[1].EventSeq &&
                               qSys.GetEventQueue()[0].SourceParticleUID != qSys.GetEventQueue()[1].SourceParticleUID,
                           "ParticleEvents record monotonic EventSeq and stable SourceParticleUID");
        }

        // 3. CollisionSphere & 64-layer settings serialization + negative radius validation rejection
        {
            Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("CollisionSchema");
            auto& col = def.Emitters[0].Config.Collision;
            col.Enabled = true;
            col.CollisionMode = Kite::ParticleCollisionMode::PlanesAndBoxes;
            col.PrimitivesInLocalSpace = true;
            col.CollisionLayerMask = (1ull << 0) | (1ull << 3);
            col.IgnoreTriggers = false;
            col.IgnoreOwnerBody = false;
            col.UseSphereCast = true;
            col.MaxQueriesPerTick = 64;
            col.Spheres.emplace_back(glm::vec3(1.0f, 2.0f, -1.0f), 1.75f, true, 0.4f, 0.25f, true);

            const std::string dsl = Kite::VFXAssetCodec::Serialize(def);
            Kite::ParticleEffectDefinition reloaded;
            VFX_CORE_CHECK(Kite::VFXAssetCodec::Deserialize(dsl, reloaded) && reloaded == def,
                           "M20-04.1 CollisionSphere & query budget schema round-trips losslessly");

            reloaded.Emitters[0].Config.Collision.Spheres[0].Radius = -0.5f;
            std::vector<std::string> errors;
            VFX_CORE_CHECK(!Kite::ValidateParticleEffectDefinition(reloaded, errors) && !errors.empty(),
                           "Negative CollisionSphere radius fails validation cleanly");
        }
        return true;
    }

    bool TestRibbonsFlipbookClampAnd3DTransforms() {
        // 1. VFXRibbonBuilder: continuity keyed by (ParticleUID, InstanceGeneration, ContinuityEpoch)
        //    across pool slot reuse, miter clamping, bounds, Stretch/Wrap UVs, death fade & teleport breaks.
        Kite::ParticleEmitterConfig ribCfg = Kite::ParticleEmitterConfig::CreateNeutral();
        ribCfg.TextureCols = 3;
        ribCfg.TextureRows = 2;
        ribCfg.FlipbookLoopMode = Kite::ParticleFlipbookLoopMode::Clamp;
        ribCfg.SubFrameBlending = true;
        ribCfg.Enable3DOrientation = true;
        ribCfg.StartScale3D = {1.2f, 2.5f, 0.75f};
        ribCfg.StartRotation3DEuler = {0.25f, 0.5f, -0.35f};
        ribCfg.AngularVelocity3D = {0.0f, 3.14159265f, 0.0f};
        ribCfg.CastShadows = true;
        ribCfg.Ribbon.Width = 0.6f;
        ribCfg.Ribbon.MinVertexDistance = 0.05f;
        ribCfg.Ribbon.MaxNodesPerTrail = 32u;
        ribCfg.Ribbon.MaxMiterRatio = 1.5f;
        ribCfg.Ribbon.MaxLifetime = 0.5f;
        ribCfg.Ribbon.UVMode = Kite::VFXRibbonUVMode::Stretch;
        ribCfg.Ribbon.Alignment = Kite::VFXRibbonAlignment::Axial;

        Kite::ParticlePool pool(4);
        Kite::VFXRibbonBuilder builder;

        Kite::ParticleSpawnData p1;
        p1.ParticleUID = 1001u;
        p1.Position = {0.0f, 0.0f, 0.0f};
        p1.Lifetime = 2.0f;
        p1.StartColor = {1.0f, 0.5f, 0.25f, 1.0f};
        const uint32_t slotA = pool.Spawn(p1);
        VFX_CORE_CHECK(slotA == 0u, "First particle occupies pool slot 0");
        builder.Update(pool, ribCfg, 1u, 1.0f / 60.0f);

        pool.GetPositions()[slotA] = {1.0f, 0.0f, 0.0f};
        builder.Update(pool, ribCfg, 1u, 1.0f / 60.0f);
        // Sharp acute turn (> 150 deg bend) tests MaxMiterRatio width clamp
        pool.GetPositions()[slotA] = {0.2f, 0.08f, 0.0f};
        builder.Update(pool, ribCfg, 1u, 1.0f / 60.0f);

        const auto& outStretch = builder.GetOutput();
        VFX_CORE_CHECK(outStretch.Nodes.size() == 3u && outStretch.Indices.size() == 12u,
                       "Three ribbon samples produce 3 nodes and 2 quads (12 indices)");
        VFX_CORE_CHECK(outStretch.HasBounds &&
                       outStretch.BoundsMax.x >= 1.0f && outStretch.BoundsMin.x <= 0.0f,
                       "Ribbon world bounds conservatively cover all trail nodes");
        VFX_CORE_CHECK(std::abs(outStretch.Nodes.front().VCoord - 0.0f) < 1e-4f &&
                       std::abs(outStretch.Nodes.back().VCoord - 1.0f) < 1e-4f,
                       "Stretch UVMode spans V=[0..1]");
        for (const auto& node : outStretch.Nodes) {
            VFX_CORE_CHECK(node.HalfWidth <= 0.3f * ribCfg.Ribbon.MaxMiterRatio + 1e-4f,
                           "Acute miter expansion obeys MaxMiterRatio clamp");
            VFX_CORE_CHECK((node.SegmentFlags & Kite::VFXRibbonSegmentFlag_AxialAlign) != 0u,
                           "Axial ribbon sets AxialAlign flag");
        }

        // Reuse pool slot 0 with a NEW ParticleUID at a far position — must NOT stitch to UID 1001
        pool.Kill(slotA);
        Kite::ParticleSpawnData p2;
        p2.ParticleUID = 2002u;
        p2.Position = {10.0f, 0.0f, 0.0f};
        p2.Lifetime = 2.0f;
        const uint32_t slotB = pool.Spawn(p2);
        VFX_CORE_CHECK(slotB == slotA, "Free slot 0 is reused by new particle");
        builder.Update(pool, ribCfg, 1u, 0.05f);
        pool.GetPositions()[slotB] = {11.0f, 0.0f, 0.0f};
        builder.Update(pool, ribCfg, 1u, 0.05f);
        VFX_CORE_CHECK(builder.GetActiveTrailCount() == 1u && builder.GetOutput().Nodes.size() == 5u,
                       "Dead UID 1001 fades as detached trail while UID 2002 forms distinct live trail");
        const auto& outDisjoint = builder.GetOutput();
        // Verify no triangle index bridges nodes belonging to UID 1001 (x <= 2) with UID 2002 (x >= 9)
        for (size_t i = 0; i + 2 < outDisjoint.Indices.size(); i += 3) {
            const float x0 = outDisjoint.Nodes[outDisjoint.Indices[i] >> 1u].Position.x;
            const float x1 = outDisjoint.Nodes[outDisjoint.Indices[i + 1] >> 1u].Position.x;
            const float x2 = outDisjoint.Nodes[outDisjoint.Indices[i + 2] >> 1u].Position.x;
            VFX_CORE_CHECK(std::max({x0, x1, x2}) - std::min({x0, x1, x2}) < 5.0f,
                           "Pool slot reuse never stitches unrelated UID ribbons");
        }

        // Teleport cut starts a new ContinuityEpoch and separates pre/post segments
        builder.NotifyTeleportCut();
        pool.GetPositions()[slotB] = {25.0f, 0.0f, 0.0f};
        builder.Update(pool, ribCfg, 1u, 0.05f);
        pool.GetPositions()[slotB] = {26.0f, 0.0f, 0.0f};
        builder.Update(pool, ribCfg, 1u, 0.05f);
        for (size_t i = 0; i + 2 < builder.GetOutput().Indices.size(); i += 3) {
            const float x0 = builder.GetOutput().Nodes[builder.GetOutput().Indices[i] >> 1u].Position.x;
            const float x1 = builder.GetOutput().Nodes[builder.GetOutput().Indices[i + 1] >> 1u].Position.x;
            const float x2 = builder.GetOutput().Nodes[builder.GetOutput().Indices[i + 2] >> 1u].Position.x;
            VFX_CORE_CHECK(std::max({x0, x1, x2}) - std::min({x0, x1, x2}) < 5.0f,
                           "NotifyTeleportCut breaks ribbon strip cleanly across discontinuity");
        }

        // Death fade detaches on kill tick and prunes completely once DeathFadeDuration elapses
        pool.Kill(slotB);
        builder.Update(pool, ribCfg, 1u, 0.05f);
        VFX_CORE_CHECK(builder.GetActiveTrailCount() == 0u && !builder.GetOutput().Nodes.empty(),
                       "Death tick detaches ribbon trail cleanly for smooth fade");
        builder.Update(pool, ribCfg, 1u, 0.3f);
        VFX_CORE_CHECK(builder.GetActiveTrailCount() == 0u && builder.GetOutput().Nodes.empty(),
                       "Expired detached ribbon trails prune cleanly");

        // Wrap UVMode + Reset clears all trails
        auto wrapCfg = ribCfg;
        wrapCfg.Ribbon.UVMode = Kite::VFXRibbonUVMode::Wrap;
        wrapCfg.Ribbon.UVTileLength = 0.5f;
        pool.Spawn(p2);
        builder.Update(pool, wrapCfg, 1u, 0.05f);
        pool.GetPositions()[0] = {12.0f, 0.0f, 0.0f};
        builder.Update(pool, wrapCfg, 1u, 0.05f);
        VFX_CORE_CHECK(std::abs(builder.GetOutput().Nodes.back().VCoord - 4.0f) < 1e-3f,
                       "Wrap UVMode scales VCoord linearly by arc length / UVTileLength");
        builder.Reset();
        VFX_CORE_CHECK(builder.GetActiveTrailCount() == 0u, "Reset clears all active ribbon trails");

        // 2. Flipbook Clamp vs Wrap + !SubFrameBlending + 3D transforms in ParticleSystem
        Kite::ParticleEmitterConfig flipCfg = Kite::ParticleEmitterConfig::CreateNeutral();
        flipCfg.EmissionRate = 0.0f;
        flipCfg.Lifetime = {1.0f, 1.0f};
        flipCfg.Modules.TextureSheet = true;
        flipCfg.TextureCols = 3;
        flipCfg.TextureRows = 2;
        flipCfg.TotalFrames = 6;
        flipCfg.AnimationCycles = 2.0f;
        flipCfg.FlipbookLoopMode = Kite::ParticleFlipbookLoopMode::Clamp;
        flipCfg.SubFrameBlending = true;
        flipCfg.Enable3DOrientation = true;
        flipCfg.StartScale3D = {1.5f, 0.5f, 2.0f};
        flipCfg.AngularVelocity3D = {0.0f, 1.5f, 0.0f};
        {
            Kite::ParticleSystem sys(flipCfg);
            sys.EmitBurst(1);
            VFX_CORE_CHECK(sys.GetPool().GetActiveCount() == 1u, "EmitBurst spawns 1 particle");
            sys.Update(0.9f); // t=0.9 * AnimationCycles=2.0 -> 1.8 (> 1.0): Clamp holds final frame 5 (col=2,row=1)
            const auto uv0 = sys.GetPool().GetUVOffsetScales()[0];
            const auto uvSub = sys.GetPool().GetUVSubFrames()[0];
            VFX_CORE_CHECK(sys.GetPool().GetActiveCount() == 1u &&
                           std::abs(uv0.x - (2.0f / 3.0f)) < 1e-4f &&
                           std::abs(uv0.y - 0.5f) < 1e-4f &&
                           std::abs(uvSub.z - 0.0f) < 1e-4f,
                           "Flipbook Clamp holds terminal frame with zero blend");
            VFX_CORE_CHECK(sys.GetPool().GetHas3DTransforms()[0] != 0u &&
                           std::abs(sys.GetPool().GetScale3D()[0].y - 0.5f) < 1e-4f &&
                           std::abs(glm::length(sys.GetPool().GetOrientations3D()[0]) - 1.0f) < 1e-4f,
                           "3D scale & unit quaternion orientation integrate cleanly");
        }
        {
            flipCfg.FlipbookLoopMode = Kite::ParticleFlipbookLoopMode::Wrap;
            flipCfg.SubFrameBlending = false;
            Kite::ParticleSystem sys(flipCfg);
            sys.EmitBurst(1);
            sys.Update(0.75f);
            const auto uv0 = sys.GetPool().GetUVOffsetScales()[0];
            const auto uvSub = sys.GetPool().GetUVSubFrames()[0];
            VFX_CORE_CHECK(std::abs(uvSub.x - uv0.x) < 1e-5f &&
                           std::abs(uvSub.y - uv0.y) < 1e-5f &&
                           uvSub.z == 0.0f,
                           "!SubFrameBlending snaps NextFrame==Frame and zeros SubFrameBlend");
        }

        // 3. VFXAssetCodec round-trip + validation for Ribbon/FlipbookLoopMode/CastShadows/3D transforms
        {
            Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("M20B23Schema");
            def.Emitters[0].OutputKind = Kite::VFXOutputKind::Ribbon;
            def.Emitters[0].Config = ribCfg;
            const std::string text = Kite::VFXAssetCodec::Serialize(def);
            Kite::ParticleEffectDefinition reloaded;
            VFX_CORE_CHECK(Kite::VFXAssetCodec::Deserialize(text, reloaded) && reloaded == def,
                           "M20-B2.3 Ribbon, FlipbookLoopMode, CastShadows and 3D transforms round-trip cleanly");

            reloaded.Emitters[0].Config.Ribbon.MaxMiterRatio = 0.5f;
            std::vector<std::string> errors;
            VFX_CORE_CHECK(!Kite::ValidateParticleEffectDefinition(reloaded, errors) && !errors.empty(),
                           "Ribbon MaxMiterRatio < 1.0 fails validation");
        }
        return true;
    }

    bool TestScalabilityBoundsSignificanceAndPool() {
        // 1. Conservative local/world bounds + padding + invalid rejection
        {
            VFX_CORE_CHECK(!Kite::VFXBounds::ValidateLocalBounds({2.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}),
                           "Inverted local bounds fail validation");
            const float qnan = std::numeric_limits<float>::quiet_NaN();
            VFX_CORE_CHECK(!Kite::VFXBounds::ValidateLocalBounds({qnan, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}),
                           "NaN local bounds fail validation");

            Kite::ParticleEffectDefinition def = Kite::CreateDefaultParticleEffect("BoundsTest");
            def.BoundsMin = {-1.0f, -1.0f, -1.0f};
            def.BoundsMax = {1.0f, 1.0f, 1.0f};
            def.Emitters[0].Config.StartSize = {2.0f, 4.0f};
            def.Emitters[0].Config.EndSize = {4.0f, 6.0f};
            def.Emitters[0].Config.StartScale3D = {1.0f, 2.0f, 1.0f};
            def.Emitters[0].LocalTransform.Translation = {1.0f, 0.0f, 0.0f};

            const auto localB = Kite::VFXBounds::ComputeConservativeLocalBounds(def);
            VFX_CORE_CHECK(localB.Valid &&
                               localB.Min.x <= -7.0f + 1e-4f &&
                               localB.Max.x >= 8.0f - 1e-4f &&
                               localB.Max.y >= 7.0f - 1e-4f,
                           "Conservative local bounds pad for max size/3D scale and emitter offset");

            const auto worldB = Kite::VFXBounds::TransformAABBToWorld(
                {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
                {10.0f, 5.0f, -3.0f},
                glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f)),
                {2.0f, 1.0f, 1.0f});
            VFX_CORE_CHECK(worldB.Valid &&
                               std::abs(worldB.Min.y - 3.0f) < 1e-3f &&
                               std::abs(worldB.Max.y - 7.0f) < 1e-3f &&
                               std::abs(worldB.Min.z - (-3.0f)) < 1e-3f,
                           "TransformAABBToWorld rotates and translates all 8 corners conservatively");
        }

        // 2. Frustum extraction + Cosmetic significance tiers & offscreen policies vs Authoritative invariance
        {
            const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 0.5f, 150.0f);
            const glm::mat4 view = glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f),
                                                 glm::vec3(0.0f, 0.0f, -1.0f),
                                                 glm::vec3(0.0f, 1.0f, 0.0f));
            Kite::VFXSignificanceObserver obs{};
            obs.Valid = true;
            obs.CameraPosition = {0.0f, 0.0f, 0.0f};
            obs.Frustum = Kite::VFXFrustumPlanes::FromViewProjection(proj * view, true);
            obs.HasFrustum = true;

            Kite::VFXSignificanceThresholds th{};
            th.MediumDistance = 20.0f;
            th.LowDistance = 50.0f;
            th.MaxDistance = 100.0f;
            Kite::VFXQualityScaling qs{};

            const auto dHigh = Kite::VFXScalability::EvaluateSignificance(
                Kite::VFXSignificancePolicy::Cosmetic, Kite::VFXOffscreenPolicy::PauseAndHold,
                qs, Kite::VFXQualityLevel::High, th, obs, {-1.0f, -1.0f, -11.0f}, {1.0f, 1.0f, -9.0f}, 0.0f, 10u);
            VFX_CORE_CHECK(dHigh.Tier == Kite::VFXSignificanceTier::High && dHigh.TickDivisor == 1u &&
                               std::abs(dHigh.EffectiveSpawnScale - 1.0f) < 1e-4f &&
                               dHigh.ShouldRender && dHigh.ShouldSimulate && dHigh.ShouldEmit,
                           "Near in-frustum cosmetic effect selects High tier");

            const auto dMedLowQual = Kite::VFXScalability::EvaluateSignificance(
                Kite::VFXSignificancePolicy::Cosmetic, Kite::VFXOffscreenPolicy::PauseAndHold,
                qs, Kite::VFXQualityLevel::Low, th, obs, {-1.0f, -1.0f, -32.0f}, {1.0f, 1.0f, -30.0f}, 0.0f, 10u);
            VFX_CORE_CHECK(dMedLowQual.Tier == Kite::VFXSignificanceTier::Medium && dMedLowQual.TickDivisor == 2u &&
                               std::abs(dMedLowQual.EffectiveSpawnScale - (0.75f * 0.35f)) < 1e-4f,
                           "Medium-distance cosmetic effect applies Medium TickDivisor=2 and QualityScaling");

            const auto dFarDist = Kite::VFXScalability::EvaluateSignificance(
                Kite::VFXSignificancePolicy::Cosmetic, Kite::VFXOffscreenPolicy::PauseAndHold,
                qs, Kite::VFXQualityLevel::Ultra, th, obs, {-1.0f, -1.0f, -115.0f}, {1.0f, 1.0f, -112.0f}, 0.0f, 10u);
            VFX_CORE_CHECK(dFarDist.Tier == Kite::VFXSignificanceTier::CulledOffscreen && dFarDist.DistanceCulled &&
                               !dFarDist.ShouldRender && !dFarDist.ShouldSimulate && !dFarDist.ShouldEmit,
                           "Cosmetic beyond MaxDistance switches to CulledOffscreen (PauseAndHold skips tick)");

            const auto dDrainOffscreen = Kite::VFXScalability::EvaluateSignificance(
                Kite::VFXSignificancePolicy::Cosmetic, Kite::VFXOffscreenPolicy::SleepAfterDrain,
                qs, Kite::VFXQualityLevel::High, th, obs, {200.0f, -1.0f, -10.0f}, {202.0f, 1.0f, -8.0f}, 0.0f, 5u);
            VFX_CORE_CHECK(dDrainOffscreen.Tier == Kite::VFXSignificanceTier::CulledOffscreen &&
                               dDrainOffscreen.FrustumCulled && !dDrainOffscreen.ShouldRender &&
                               !dDrainOffscreen.ShouldEmit && dDrainOffscreen.ShouldSimulate,
                           "Offscreen SleepAfterDrain continues simulating active particles with emission disabled");

            const auto dDrainDone = Kite::VFXScalability::EvaluateSignificance(
                Kite::VFXSignificancePolicy::Cosmetic, Kite::VFXOffscreenPolicy::SleepAfterDrain,
                qs, Kite::VFXQualityLevel::High, th, obs, {200.0f, -1.0f, -10.0f}, {202.0f, 1.0f, -8.0f}, 0.0f, 0u);
            VFX_CORE_CHECK(!dDrainDone.ShouldSimulate, "Offscreen SleepAfterDrain sleeps once alive count reaches 0");

            const auto dAuth = Kite::VFXScalability::EvaluateSignificance(
                Kite::VFXSignificancePolicy::AuthoritativeGameplay, Kite::VFXOffscreenPolicy::PauseAndHold,
                qs, Kite::VFXQualityLevel::Low, th, obs, {300.0f, -1.0f, 50.0f}, {302.0f, 1.0f, 52.0f}, 10.0f, 0u);
            VFX_CORE_CHECK(dAuth.ShouldSimulate && dAuth.ShouldEmit && dAuth.TickDivisor == 1u &&
                               std::abs(dAuth.EffectiveSpawnScale - 1.0f) < 1e-4f && !dAuth.ShouldRender,
                           "AuthoritativeGameplay remains 100% full-rate simulation offscreen & on Low quality");
        }

        // 3. VFXInstancePool recycling, generation invalidation, priority/distance eviction & drop counters
        {
            Kite::VFXInstancePool pool;
            pool.SetMaxActiveInstances(2u);
            pool.SetMaxIdlePerAsset(4u);

            Kite::VFXInstanceHandle hLowFar{}, hMedMid{}, hHighRejected{}, hEvicted{};
            bool reused = false;
            const glm::vec3 camPos{0.0f, 0.0f, 0.0f};
            VFX_CORE_CHECK(pool.Acquire(100u, 1, {0.0f, 0.0f, 50.0f}, camPos, true, hLowFar, reused, &hEvicted),
                           "Acquire first pooled instance");
            VFX_CORE_CHECK(!reused && !hEvicted.IsValid() && pool.IsAlive(hLowFar),
                           "First acquire creates slot 0 without eviction");
            VFX_CORE_CHECK(pool.Acquire(100u, 2, {0.0f, 0.0f, 10.0f}, camPos, true, hMedMid, reused, &hEvicted),
                           "Acquire second pooled instance");
            VFX_CORE_CHECK(pool.GetActiveCount() == 2u, "Pool at capacity 2");

            // Incoming lower priority than worst (priority 0 < 1) must be dropped cleanly
            VFX_CORE_CHECK(!pool.Acquire(100u, 0, {0.0f, 0.0f, 1.0f}, camPos, true, hHighRejected, reused, &hEvicted) &&
                               pool.GetDroppedAdmissions() == 1u && pool.IsAlive(hLowFar) && pool.IsAlive(hMedMid),
                           "Lower-priority saturated request drops cleanly without evicting active slots");

            // Incoming higher priority (5 > 1) evicts worst (hLowFar) and invalidates its stale handle
            Kite::VFXInstanceHandle hUrgent{};
            VFX_CORE_CHECK(pool.Acquire(100u, 5, {0.0f, 0.0f, 80.0f}, camPos, true, hUrgent, reused, &hEvicted),
                           "Higher-priority request admits by evicting lowest-priority instance");
            VFX_CORE_CHECK(hEvicted == hLowFar && !pool.IsAlive(hLowFar) && pool.IsAlive(hUrgent) &&
                               pool.GetEvictedCount() == 1u && reused,
                           "Eviction invalidates victim generation immediately and recycles matching AssetKey slot");

            // Explicit release invalidates handle and subsequent acquire recycles the released slot cleanly
            VFX_CORE_CHECK(pool.Release(hMedMid) && !pool.IsAlive(hMedMid) && !pool.Release(hMedMid),
                           "Release invalidates handle immediately and rejects double release");
            Kite::VFXInstanceHandle hRecycled{};
            VFX_CORE_CHECK(pool.Acquire(100u, 2, {0.0f, 0.0f, 2.0f}, camPos, true, hRecycled, reused) &&
                               reused && hRecycled.Slot == hMedMid.Slot && hRecycled.Generation != hMedMid.Generation &&
                               !pool.IsAlive(hMedMid) && pool.GetRecycleCount() >= 1u,
                           "Acquire reuses idle AssetKey slot with bumped Generation");
        }

        // 4. ParticleSystem scene spawn budget + emission scale + Pool memory accounting
        {
            Kite::ParticleEmitterConfig cfg = Kite::ParticleEmitterConfig::CreateNeutral();
            cfg.MaxParticles = 100u;
            cfg.EmissionRate = 100.0f;
            Kite::ParticleSystem sys(cfg);
            uint32_t sceneSpawnRemaining = 5u;
            uint64_t sceneDroppedSpawns = 0u;
            sys.SetSceneSpawnBudget(&sceneSpawnRemaining, &sceneDroppedSpawns);
            sys.EmitBurst(12u);
            VFX_CORE_CHECK(sys.GetActiveParticleCount() == 5u && sceneSpawnRemaining == 0u &&
                               sceneDroppedSpawns == 7u && sys.GetDroppedSpawnCount() == 7u,
                           "Scene spawn budget caps burst strictly and increments DroppedSpawns accurately");
            VFX_CORE_CHECK(sys.GetPool().GetMemoryUsageBytes() > 0u,
                           "ParticlePool reports non-zero SoA memory footprint");
            sys.SetSceneSpawnBudget(nullptr, nullptr);
            sys.SetEmissionScale(0.5f);
            sys.Reset();
            sys.Update(1.0f);
            VFX_CORE_CHECK(sys.GetActiveParticleCount() == 50u && std::abs(sys.GetEmissionScale() - 0.5f) < 1e-4f,
                           "EmissionScale scales emission count without mutating authored Config.EmissionRate");
        }

        return true;
    }

    bool TestVFXRoutePolicyAndCapacity() {
        Kite::ParticleEffectDefinition effect = Kite::CreateDefaultParticleEffect("RoutePolicyEffect");
        Kite::EmitterDefinition gpuEmitter = effect.Emitters[0];
        gpuEmitter.Id = "GpuSparks";
        gpuEmitter.Name = "GpuSparks";
        gpuEmitter.RequestedRoute = Kite::VFXExecutionRoute::GPU;
        gpuEmitter.OutputKind = Kite::VFXOutputKind::Billboard;
        gpuEmitter.Config.MaxParticles = 128000u;

        const auto gpuRes = Kite::VFXRoutePolicy::ResolveEmitter(gpuEmitter, &effect);
        VFX_CORE_CHECK(gpuRes.ResolvedRoute == Kite::VFXExecutionRoute::GPU &&
                           !gpuRes.FallbackUsed && !gpuRes.CpuSimulationRequired,
                       "Supported Billboard GPU emitter resolves to GPU without fallback");

        Kite::EmitterDefinition autoEmitter = gpuEmitter;
        autoEmitter.RequestedRoute = Kite::VFXExecutionRoute::Auto;
        VFX_CORE_CHECK(Kite::VFXRoutePolicy::ResolveEmitter(autoEmitter, &effect).ResolvedRoute == Kite::VFXExecutionRoute::GPU,
                       "Auto route picks GPU when supported and context allows GPU");

        Kite::VFXRouteContext thresholdCtx{};
        thresholdCtx.AutoGpuMinMaxParticles = 200000u;
        VFX_CORE_CHECK(Kite::VFXRoutePolicy::ResolveEmitter(autoEmitter, &effect, thresholdCtx).ResolvedRoute == Kite::VFXExecutionRoute::CPU,
                       "Auto route honors AutoGpuMinMaxParticles threshold cleanly");

        Kite::EmitterDefinition ribbonGpu = gpuEmitter;
        ribbonGpu.RequestedRoute = Kite::VFXExecutionRoute::GPU;
        ribbonGpu.OutputKind = Kite::VFXOutputKind::Ribbon;
        const auto ribbonRes = Kite::VFXRoutePolicy::ResolveEmitter(ribbonGpu, &effect);
        VFX_CORE_CHECK(ribbonRes.ResolvedRoute == Kite::VFXExecutionRoute::CPU &&
                           ribbonRes.FallbackUsed &&
                           !ribbonRes.DiagnosticReason.empty() &&
                           ribbonRes.DiagnosticCode == "VFX_ROUTE_RIBBON_CPU_ONLY",
                       "Unsupported Ribbon GPU request falls back to CPU with explicit diagnostic");

        Kite::EmitterDefinition physGpu = gpuEmitter;
        physGpu.RequestedRoute = Kite::VFXExecutionRoute::GPU;
        physGpu.Config.Collision.Enabled = true;
        physGpu.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::ScenePhysics;
        const auto physRes = Kite::VFXRoutePolicy::ResolveEmitter(physGpu, &effect);
        VFX_CORE_CHECK(physRes.ResolvedRoute == Kite::VFXExecutionRoute::CPU &&
                           physRes.FallbackUsed &&
                           physRes.DiagnosticCode == "VFX_ROUTE_SCENE_PHYSICS_CPU_ONLY",
                       "Unsupported ScenePhysics GPU request falls back to CPU with explicit diagnostic");

        Kite::EmitterDefinition parentEventSrc = gpuEmitter;
        parentEventSrc.Id = "ParentCollisionSource";
        parentEventSrc.RequestedRoute = Kite::VFXExecutionRoute::GPU;
        parentEventSrc.Config.Modules.SubEmitters = true;
        parentEventSrc.Config.SubEmitters.push_back(
            Kite::SubEmitterConfig(Kite::SubEmitterTrigger::Collision, "GpuChildBurst", 4u));
        const auto evRes = Kite::VFXRoutePolicy::ResolveEmitter(parentEventSrc, &effect);
        VFX_CORE_CHECK(evRes.ResolvedRoute == Kite::VFXExecutionRoute::CPU &&
                           evRes.FallbackUsed &&
                           evRes.DiagnosticCode == "VFX_ROUTE_SUBEMITTER_SOURCE_CPU_ONLY",
                       "SubEmitter source emitter falls back to CPU with explicit diagnostic");

        VFX_CORE_CHECK(Kite::VFXRoutePolicy::ComputeGpuPoolCapacity(0u, 524288u) == 1u &&
                           Kite::VFXRoutePolicy::ComputeGpuPoolCapacity(524288u, 524288u) == 524288u &&
                           Kite::VFXRoutePolicy::ComputeGpuPoolCapacity(1000000u, 524288u) == 524288u,
                       "ComputeGpuPoolCapacity bounds requested counts cleanly within [1, cap]");
        return true;
    }

    bool TestVFXProgramIRAndHlslGenerator() {
        using namespace Kite;

        // 1. Default Stack-equivalent graph lowers cleanly with zero custom shader ops
        ParticleEffectDefinition fx = CreateDefaultParticleEffect("M20C31_ProgramIR");
        fx.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
        fx.Emitters[0].VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();

        VFXCompiledEmitterIR defaultIR;
        std::vector<VFXGraphDiagnostic> diags;
        VFX_CORE_CHECK(VFXEffectCompiler::CompileEmitter(fx, fx.Emitters[0], 1u, defaultIR, diags),
                       "Default stack-equivalent VisualGraph compiles cleanly");
        VFX_CORE_CHECK(!defaultIR.UsesCustomShader && defaultIR.PrewarmKey == "vfx_uber_cs_v1" && diags.empty(),
                       "Default stack-equivalent VisualGraph routes to zero-compile uber shader fast path");

        // 2. Wire math DAG + ExposedParam -> Initialize & Update sinks, test round-trip & layout invariance
        VFXExposedParameter speedParam;
        speedParam.ParamId = "BoostX";
        speedParam.DisplayName = "Boost X";
        speedParam.Type = VFXValueType::Float;
        speedParam.DefaultValue = VFXTypedValue::FromFloat(2.5f);
        fx.ExposedParameters.push_back(speedParam);

        auto& vg = fx.Emitters[0].VisualGraph;
        auto makeNode = [](std::string id, VFXGraphNodeKind kind, VFXGraphStage stage, glm::vec2 pos) {
            VFXGraphNode n;
            n.NodeId = std::move(id);
            n.Kind = kind;
            n.Stage = stage;
            n.Label = n.NodeId;
            n.EditorPosition = pos;
            return n;
        };

        VFXGraphNode nParam = makeNode("p_boost", VFXGraphNodeKind::ExposedParam, VFXGraphStage::Update, {10.0f, 20.0f});
        nParam.ParamId = "BoostX";
        VFXGraphNode nConstScale = makeNode("c_two", VFXGraphNodeKind::Constant, VFXGraphStage::Update, {10.0f, 90.0f});
        nConstScale.ConstantValue = VFXTypedValue::FromFloat(2.0f);
        VFXGraphNode nMul = makeNode("op_mul", VFXGraphNodeKind::Mul, VFXGraphStage::Update, {180.0f, 50.0f});
        VFXGraphNode nZero = makeNode("c_zero", VFXGraphNodeKind::Constant, VFXGraphStage::Update, {180.0f, 120.0f});
        nZero.ConstantValue = VFXTypedValue::FromFloat(0.0f);
        VFXGraphNode nCombine = makeNode("op_vec3", VFXGraphNodeKind::VectorCombine, VFXGraphStage::Update, {350.0f, 70.0f});
        VFXGraphNode nAge = makeNode("in_age", VFXGraphNodeKind::ParticleAge, VFXGraphStage::Update, {180.0f, 200.0f});
        VFXGraphNode nOne = makeNode("c_one", VFXGraphNodeKind::Constant, VFXGraphStage::Update, {180.0f, 260.0f});
        nOne.ConstantValue = VFXTypedValue::FromFloat(1.0f);
        VFXGraphNode nSub = makeNode("op_sub", VFXGraphNodeKind::Sub, VFXGraphStage::Update, {350.0f, 220.0f});
        VFXGraphNode nInitColor = makeNode("c_col", VFXGraphNodeKind::Constant, VFXGraphStage::Initialize, {120.0f, 320.0f});
        nInitColor.ConstantValue = VFXTypedValue::FromColor({0.25f, 0.75f, 0.5f, 1.0f});

        vg.Nodes.push_back(nParam);
        vg.Nodes.push_back(nConstScale);
        vg.Nodes.push_back(nMul);
        vg.Nodes.push_back(nZero);
        vg.Nodes.push_back(nCombine);
        vg.Nodes.push_back(nAge);
        vg.Nodes.push_back(nOne);
        vg.Nodes.push_back(nSub);
        vg.Nodes.push_back(nInitColor);

        vg.Links.push_back({"l1", "p_boost", "value", "op_mul", "a"});
        vg.Links.push_back({"l2", "c_two", "value", "op_mul", "b"});
        vg.Links.push_back({"l3", "op_mul", "out", "op_vec3", "x"});
        vg.Links.push_back({"l4", "c_zero", "value", "op_vec3", "y"});
        vg.Links.push_back({"l5", "c_zero", "value", "op_vec3", "z"});
        vg.Links.push_back({"l6", "op_vec3", "vec3", "ctx_update", "accelOffset"});
        vg.Links.push_back({"l7", "c_one", "value", "op_sub", "a"});
        vg.Links.push_back({"l8", "in_age", "normalized", "op_sub", "b"});
        vg.Links.push_back({"l9", "op_sub", "out", "ctx_update", "sizeScale"});
        vg.Links.push_back({"l10", "c_col", "value", "ctx_init", "colorOverride"});

        // Serializer round-trip of VisualGraph
        const std::string dsl = VFXAssetCodec::Serialize(fx);
        ParticleEffectDefinition fxRt;
        std::vector<VFXDiagnostic> codecDiags;
        VFX_CORE_CHECK(VFXAssetCodec::Deserialize(dsl, fxRt, &codecDiags) && fxRt == fx,
                       "VisualGraph nodes and links round-trip losslessly through VFXAssetCodec");

        // Compile before and after layout-only move/label change
        VFXCompiledEmitterIR irBefore, irAfterLayout;
        VFX_CORE_CHECK(VFXEffectCompiler::CompileEmitter(fx, fx.Emitters[0], 10u, irBefore, diags) &&
                           irBefore.Valid && irBefore.UsesCustomShader,
                       "Custom expression VisualGraph compiles to valid VFXCompiledEmitterIR");

        const uint64_t semBefore = fx.ComputeSemanticHash();
        for (auto& n : fx.Emitters[0].VisualGraph.Nodes) {
            n.EditorPosition += glm::vec2(250.0f, -120.0f);
            n.Label = "Moved_" + n.NodeId;
        }
        const uint64_t semAfter = fx.ComputeSemanticHash();
        VFX_CORE_CHECK(VFXEffectCompiler::CompileEmitter(fx, fx.Emitters[0], 11u, irAfterLayout, diags),
                       "Moved VisualGraph compiles cleanly");
        VFX_CORE_CHECK(semBefore == semAfter &&
                           irBefore.StructuralHash == irAfterLayout.StructuralHash &&
                           irBefore.PrewarmKey == irAfterLayout.PrewarmKey,
                       "EditorPosition and Label edits leave SemanticHash, StructuralHash and PrewarmKey bit-identical");

        // Evaluate CPU IR deterministically
        VFXIrEvalContext evalCtx{};
        evalCtx.Age = 0.25f;
        evalCtx.Lifetime = 1.0f;
        const auto initOut = VFXEffectCompiler::EvaluateInitializeCpu(irBefore, evalCtx);
        const auto updOut = VFXEffectCompiler::EvaluateUpdateCpu(irBefore, evalCtx);
        VFX_CORE_CHECK(initOut.HasColorOverride && std::abs(initOut.ColorOverride.g - 0.75f) < 1e-5f &&
                           updOut.HasAccelOffset && std::abs(updOut.AccelOffset.x - 5.0f) < 1e-5f &&
                           updOut.HasSizeScale && std::abs(updOut.SizeScale - 0.75f) < 1e-5f,
                       "CPU IR evaluation matches exact math DAG outputs");

        // Generate HLSL + Prewarm descriptors
        const auto gen = VFXHlslGenerator::GenerateComputeShader(irBefore);
        VFX_CORE_CHECK(gen.Success &&
                           gen.HlslSource.find("SpawnCS") != std::string::npos &&
                           gen.HlslSource.find("UpdateAndCompactCS") != std::string::npos &&
                           gen.HlslSource.find("#include") == std::string::npos,
                       "VFXHlslGenerator emits self-contained SM 6.0 HLSL with SpawnCS & UpdateAndCompactCS");
        const auto prewarmA = VFXHlslGenerator::ExportPrewarmDescriptors(fxRt);
        const auto prewarmB = VFXHlslGenerator::ExportPrewarmDescriptors(fx);
        VFX_CORE_CHECK(prewarmA.size() == 1u && prewarmB.size() == 1u &&
                           prewarmA[0].PrewarmKey == prewarmB[0].PrewarmKey &&
                           prewarmA[0].StructuralHash == prewarmB[0].StructuralHash &&
                           prewarmA[0].RequiresCustomShader,
                       "ExportPrewarmDescriptors exports deterministic M21-B3 prewarm keys");

        // 3. Static diagnostics: type mismatch, cycle, stage violation, route violation, unknown param
        {
            ParticleEffectDefinition badType = fxRt;
            auto& links = badType.Emitters[0].VisualGraph.Links;
            links.erase(std::remove_if(links.begin(), links.end(), [](const VFXGraphLink& l) {
                return l.ToNodeId == "ctx_update" && l.ToPinId == "sizeScale";
            }), links.end());
            links.push_back({"l_bad_type", "op_vec3", "vec3", "ctx_update", "sizeScale"});
            VFXCompiledEmitterIR badIR;
            VFX_CORE_CHECK(!VFXEffectCompiler::CompileEmitter(badType, badType.Emitters[0], 1u, badIR, diags) &&
                               !diags.empty() && diags[0].Code == "VFX_GRAPH_TYPE_MISMATCH" &&
                               diags[0].NodeId == "ctx_update" && diags[0].PinId == "sizeScale",
                           "Type mismatch reports exact (NodeId, PinId, VFX_GRAPH_TYPE_MISMATCH)");
        }
        {
            ParticleEffectDefinition badCycle = fxRt;
            badCycle.Emitters[0].VisualGraph.Links[1] = {"l2", "op_mul", "out", "op_mul", "b"};
            VFXCompiledEmitterIR badIR;
            VFX_CORE_CHECK(!VFXEffectCompiler::CompileEmitter(badCycle, badCycle.Emitters[0], 1u, badIR, diags) &&
                               !diags.empty() && diags[0].Code == "VFX_GRAPH_CYCLE" &&
                               diags[0].NodeId == "op_mul" && diags[0].PinId == "b",
                           "Cycle detection reports exact (NodeId, PinId, VFX_GRAPH_CYCLE)");
        }
        {
            ParticleEffectDefinition badStage = fxRt;
            badStage.Emitters[0].VisualGraph.Links.push_back({"bad_st", "in_age", "normalized", "ctx_init", "sizeOverride"});
            VFXCompiledEmitterIR badIR;
            VFX_CORE_CHECK(!VFXEffectCompiler::CompileEmitter(badStage, badStage.Emitters[0], 1u, badIR, diags) &&
                               !diags.empty() && diags[0].Code == "VFX_GRAPH_STAGE_VIOLATION" &&
                               diags[0].NodeId == "in_age",
                           "Cross-stage ParticleAge -> Initialize reports VFX_GRAPH_STAGE_VIOLATION");
        }
        {
            ParticleEffectDefinition badRoute = fxRt;
            VFXGraphNode jolt;
            jolt.NodeId = "n_jolt";
            jolt.Kind = VFXGraphNodeKind::JoltRaycast;
            jolt.Stage = VFXGraphStage::Update;
            badRoute.Emitters[0].VisualGraph.Nodes.push_back(jolt);
            VFXCompiledEmitterIR badIR;
            VFX_CORE_CHECK(!VFXEffectCompiler::CompileEmitter(badRoute, badRoute.Emitters[0], 1u, badIR, diags) &&
                               !diags.empty() && diags[0].Code == "VFX_GRAPH_ROUTE_VIOLATION" &&
                               diags[0].NodeId == "n_jolt",
                           "JoltRaycast on GPU-pinned emitter reports VFX_GRAPH_ROUTE_VIOLATION");
        }
        {
            ParticleEffectDefinition badParam = fxRt;
            badParam.ExposedParameters.clear();
            VFXCompiledEmitterIR badIR;
            VFX_CORE_CHECK(!VFXEffectCompiler::CompileEmitter(badParam, badParam.Emitters[0], 1u, badIR, diags) &&
                               !diags.empty() && diags[0].Code == "VFX_GRAPH_UNKNOWN_PARAM" &&
                               diags[0].NodeId == "p_boost",
                           "Missing Blackboard param reports VFX_GRAPH_UNKNOWN_PARAM");
        }

        // 4. VFXEditorDocument single-drag move transaction coalescing & layout isolation (M20-C3.2)
        {
            VFXEditorDocument doc;
            doc.NewEffect("M20C32_LayoutDragUndo");
            const std::string emId = doc.AddEmitter("Primary");
            const auto* em = doc.GetSelectedEmitter();
            VFX_CORE_CHECK(!emId.empty() && em != nullptr && em->Id == emId, "Selected emitter exists on new document");
            VFX_CORE_CHECK(doc.EnsureEmitterGraphInitialized(emId), "Initialize emitter visual graph");
            const uint64_t semRevBeforeMove = doc.GetSemanticRevision();
            const uint64_t semHashBeforeMove = doc.GetSemanticHash();

            doc.BeginTransaction();
            VFX_CORE_CHECK(doc.MoveGraphNodes(emId, { { "ctx_init", glm::vec2(310.0f, 120.0f) } }), "Move step 1");
            VFX_CORE_CHECK(doc.MoveGraphNodes(emId, { { "ctx_init", glm::vec2(340.0f, 150.0f) } }), "Move step 2");
            VFX_CORE_CHECK(doc.MoveGraphNodes(emId, { { "ctx_init", glm::vec2(380.0f, 190.0f) } }), "Move step 3");
            doc.CommitTransaction("Drag Update");

            VFX_CORE_CHECK(doc.GetSemanticRevision() == semRevBeforeMove &&
                               doc.GetSemanticHash() == semHashBeforeMove,
                           "Layout move preserves SemanticRevision and SemanticHash");
            const auto* movedNode = doc.GetSelectedEmitter()->VisualGraph.FindNode("ctx_init");
            VFX_CORE_CHECK(movedNode != nullptr &&
                               std::abs(movedNode->EditorPosition.x - 380.0f) < 1e-4f &&
                               std::abs(movedNode->EditorPosition.y - 190.0f) < 1e-4f,
                           "Final dragged node position committed cleanly");

            VFX_CORE_CHECK(doc.Undo(), "Single Undo reverts entire coalesced drag transaction");
            VFX_CORE_CHECK(doc.GetSemanticRevision() == semRevBeforeMove &&
                               doc.GetSemanticHash() == semHashBeforeMove,
                           "Layout undo does not bump SemanticRevision");
            const auto* revertedNode = doc.GetSelectedEmitter()->VisualGraph.FindNode("ctx_init");
            VFX_CORE_CHECK(revertedNode != nullptr && std::abs(revertedNode->EditorPosition.x - 380.0f) > 1.0f,
                           "Coalesced drag undo restores pre-drag node position in one step");
        }

        return true;
    }

} // namespace

int main() {
    if (!TestParticlePoolLifecycle()) return 1;
    if (!TestParticleSystemDeterminismAndSpace()) return 1;
    if (!TestDefinitionAndSerializerRoundTrip()) return 1;
    if (!TestCollisionForceCurlAndMeshSampler()) return 1;
    if (!TestVFXEditorDocumentTransactions()) return 1;
    if (!TestV3SchemaRoundTripAndSemanticHash()) return 1;
    if (!TestAF01IdentityAndDocumentSaveSaveAs()) return 1;
    if (!TestVFSAndPackageDependencyClosure()) return 1;
    if (!TestVFXResourceCacheAndStudioDocument()) return 1;
    if (!TestDeterministicHashPRNGAndInvariance()) return 1;
    if (!TestDistributionsLinearGradientAndLutPacking()) return 1;
    if (!TestBlackboardValidationAndAtomicRename()) return 1;
    if (!TestMotionContinuityAndKinematicModules()) return 1;
    if (!TestSharedTransportAndDeterministicSeek()) return 1;
    if (!TestBoundedCollisionPrimitivesAndEventOrder()) return 1;
    if (!TestRibbonsFlipbookClampAnd3DTransforms()) return 1;
    if (!TestScalabilityBoundsSignificanceAndPool()) return 1;
    if (!TestVFXRoutePolicyAndCapacity()) return 1;
    if (!TestVFXProgramIRAndHlslGenerator()) return 1;
    std::cout << "KiteVFXCoreTests: all pure-CPU VFX foundation tests passed.\n";
    return 0;
}
