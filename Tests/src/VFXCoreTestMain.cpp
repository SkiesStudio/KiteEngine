#include <Axle/AssetSerializer.hpp>
#include <Axle/CurlNoise.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Package.hpp>
#include <Axle/ParticleCollision.hpp>
#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleEffectSerializer.hpp>
#include <Axle/ParticleEmitter.hpp>
#include <Axle/ParticleForceField.hpp>
#include <Axle/ParticleMeshSampler.hpp>
#include <Axle/ParticlePool.hpp>
#include <Axle/ParticleSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <Axle/VFXEditorDocument.hpp>
#include <Axle/VFXResourceCache.hpp>
#include <Axle/VFXStudioDocument.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#define VFX_CORE_CHECK(cond, msg)                                                                  \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "AxleVFXCoreTests FAIL: " << (msg) << " (" << #cond << ")\n";             \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

namespace {

    bool TestParticlePoolLifecycle() {
        Axle::ParticlePool pool(4);
        Axle::ParticleSpawnData s;
        s.Lifetime = 2.0f;
        s.StartSize = 1.0f;
        s.EndSize = 2.0f;

        for (uint32_t i = 0; i < 4; ++i) {
            s.Position = glm::vec3(static_cast<float>(i), 0.0f, 0.0f);
            VFX_CORE_CHECK(pool.Spawn(s) == i, "Spawn returns dense index");
        }
        VFX_CORE_CHECK(pool.IsFull(), "Pool reports full at capacity");
        VFX_CORE_CHECK(pool.Spawn(s) == Axle::ParticlePool::INVALID_INDEX, "Overflow spawn returns INVALID_INDEX");

        pool.Kill(1);
        VFX_CORE_CHECK(pool.GetActiveCount() == 3, "Kill decrements active count");
        VFX_CORE_CHECK(pool.GetPositions()[1].x == 3.0f, "Kill swap-deletes last active particle into slot 1");

        pool.Reset();
        VFX_CORE_CHECK(pool.IsEmpty(), "Reset clears active particles");
        return true;
    }

    bool TestParticleSystemDeterminismAndSpace() {
        Axle::ParticleEmitterConfig cfg = Axle::ParticleEmitterConfig::CreateNeutral();
        cfg.EmissionRate = 30.0f;
        cfg.Lifetime = {1.5f, 2.5f};
        cfg.InitialSpeed = {1.0f, 3.0f};
        cfg.SimulationSpace = Axle::ParticleSimulationSpace::World;

        Axle::ParticleSystem sysA(cfg);
        Axle::ParticleSystem sysB(cfg);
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
        Axle::ParticleEffectDefinition def = Axle::CreateDefaultParticleEffect("PureCpuCoreEffect");
        std::vector<std::string> errors;
        VFX_CORE_CHECK(Axle::ValidateParticleEffectDefinition(def, errors), "Default effect definition validates");
        VFX_CORE_CHECK(Axle::ValidateSubEmitterGraph(def, errors), "Default sub-emitter graph validates");

        const std::string text = Axle::ParticleEffectSerializer::Serialize(def);
        VFX_CORE_CHECK(!text.empty(), "Serialized effect text is non-empty");

        Axle::ParticleEffectDefinition loaded;
        std::vector<Axle::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Axle::ParticleEffectSerializer::Deserialize(text, loaded, &diags),
                       "Effect deserializes cleanly");
        VFX_CORE_CHECK(loaded == def, "Serialized and deserialized definitions match");
        return true;
    }

    bool TestCollisionForceCurlAndMeshSampler() {
        Axle::ParticleCollisionPlane plane(glm::vec3(0.0f, 1.0f, 0.0f), 0.0f, 0.5f, 0.0f, false);
        glm::vec3 pos(0.0f, 0.02f, 0.0f);
        glm::vec3 vel(0.0f, -4.0f, 0.0f);
        VFX_CORE_CHECK(Axle::ParticleCollisionSolver::ResolvePlane(plane, pos, vel, 0.05f, 0.5f, 0.0f, 0.1f),
                       "Plane collision resolves penetration");
        VFX_CORE_CHECK(pos.y >= 0.05f - 1e-4f && vel.y > 0.0f, "Plane collision bounces velocity upward");

        const auto attractor = Axle::ParticleForceField::CreateAttractor(glm::vec3(0.0f), 10.0f, 20.0f);
        const glm::vec3 accel = attractor.Evaluate(glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(0.0f), 0.0f);
        VFX_CORE_CHECK(accel.x < 0.0f, "Attractor pulls particle toward origin");

        const float div = Axle::CurlNoise::ComputeDivergence(glm::vec3(1.25f, -0.75f, 2.5f), 1.0f, 1.0f, 2);
        VFX_CORE_CHECK(std::isfinite(div) && std::abs(div) < 1e-2f, "CurlNoise divergence stays near zero");

        Axle::ParticleMeshSampler sampler;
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
        Axle::VFXEditorDocument doc;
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
            Axle::FileSystem::UnmountPackage();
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

        pushU32(0x424D5341u); // Magic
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

    Axle::ParticleEffectDefinition MakeRichV3Effect() {
        Axle::ParticleEffectDefinition def = Axle::CreateDefaultParticleEffect("V3SchemaRich");
        def.SchemaVersion = 3;
        def.Seed = 7331;
        def.AuthoringMode = Axle::VFXAuthoringMode::VisualGraph;
        def.BoundsPolicy = Axle::VFXBoundsPolicy::AutoFitInStudio;
        def.BoundsMin = {-3.5f, -1.0f, -3.5f};
        def.BoundsMax = {3.5f, 6.0f, 3.5f};
        def.WarmStartSeconds = 1.25f;
        def.Looping = false;
        def.Duration = 7.5f;
        def.SignificancePolicy = Axle::VFXSignificancePolicy::AuthoritativeGameplay;
        def.QualityScaling = {0.25f, 0.55f, 1.0f, 1.4f};

        Axle::VFXExposedParameter rateParam;
        rateParam.ParamId = "intensity";
        rateParam.DisplayName = "Intensity";
        rateParam.Type = Axle::VFXValueType::Float;
        rateParam.DefaultValue = Axle::VFXTypedValue::FromFloat(1.5f);
        rateParam.HasRange = true;
        rateParam.MinRange = 0.0f;
        rateParam.MaxRange = 4.0f;
        rateParam.Tooltip = "Global emission multiplier";
        def.ExposedParameters.push_back(rateParam);

        Axle::VFXExposedParameter colorParam;
        colorParam.ParamId = "tint";
        colorParam.DisplayName = "Tint";
        colorParam.Type = Axle::VFXValueType::Color;
        colorParam.DefaultValue = Axle::VFXTypedValue::FromColor({0.9f, 0.4f, 0.1f, 1.0f});
        def.ExposedParameters.push_back(colorParam);

        def.Emitters[0].Id = "primary";
        def.Emitters[0].Name = "Primary";
        def.Emitters[0].RequestedRoute = Axle::VFXExecutionRoute::GPU;
        def.Emitters[0].OutputKind = Axle::VFXOutputKind::Mesh;
        def.Emitters[0].SortLayer = 2;
        def.Emitters[0].SortOrder = 10;
        def.Emitters[0].MeshRef = "test_vfx_pak/mesh/particle.axlemesh";
        def.Emitters[0].ShapeMeshRef = "test_vfx_pak/mesh/shape.axlebin";
        def.Emitters[0].ChildEffectRef = "test_vfx_pak/vfx/child.axleasset";
        def.Emitters[0].MaterialAssetUUID = 9876543210ULL;
        def.Emitters[0].Resources.UseTexture = true;
        def.Emitters[0].Resources.TexturePath = "test_vfx_pak/tex/diffuse.png";
        def.Emitters[0].Resources.UseNormalMap = true;
        def.Emitters[0].Resources.NormalMapPath = "test_vfx_pak/tex/normal.png";
        def.Emitters[0].Resources.MaterialPath = "test_vfx_pak/mat/fire.axleasset";

        Axle::EmitterDefinition secondary;
        secondary.Id = "sparks";
        secondary.Name = "Sparks";
        secondary.TriggerOnly = true;
        secondary.RequestedRoute = Axle::VFXExecutionRoute::CPU;
        secondary.OutputKind = Axle::VFXOutputKind::Ribbon;
        secondary.Config = Axle::ParticleEmitterConfig::CreateSparks();
        def.Emitters.push_back(secondary);

        Axle::VFXEventLink link;
        link.ChannelId = "link_collision";
        link.SourceEmitterId = "primary";
        link.Trigger = Axle::SubEmitterTrigger::Collision;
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
        const std::string text = Axle::VFXAssetCodec::Serialize(def);
        Axle::ParticleEffectDefinition loaded;
        std::vector<Axle::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Axle::VFXAssetCodec::Deserialize(text, loaded, &diags), "v3 rich DSL deserializes");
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
        Axle::VFXEventLink backEdge;
        backEdge.ChannelId = "cycle_back";
        backEdge.SourceEmitterId = "sparks";
        backEdge.Trigger = Axle::SubEmitterTrigger::Death;
        backEdge.TargetEmitterId = "primary";
        cyclic.EventLinks.push_back(backEdge);
        std::vector<std::string> errors;
        VFX_CORE_CHECK(!Axle::ValidateParticleEffectDefinition(cyclic, errors),
                       "Cyclic EventLinks must fail validation");
        return true;
    }

    bool TestAF01IdentityAndDocumentSaveSaveAs() {
        ScopedTempWorkspace ws("axle_vfx_core_m20_a12_id");
        const auto filePath = ws.Root / "rich.axleasset";
        const auto copyPath = ws.Root / "rich_copy.axleasset";
        const auto def = MakeRichV3Effect();

        uint64_t uuid1 = 0, uuid2 = 0, uuid3 = 0;
        VFX_CORE_CHECK(Axle::VFXAssetCodec::SaveToFile(filePath.string(), def, &uuid1), "Initial v3 save succeeds");
        VFX_CORE_CHECK(uuid1 != 0 && (uuid1 < 0xBA5E0001ULL || uuid1 > 0xBA5E0005ULL), "UUID is valid and non-reserved");

        VFX_CORE_CHECK(Axle::VFXAssetCodec::SaveToFile(filePath.string(), def, &uuid2, nullptr, false),
                       "Overwrite save preserves AF-01 UUID");
        VFX_CORE_CHECK(uuid2 == uuid1, "Save preserves identical UUID");

        const auto saveAsCodecPath = ws.Root / "rich_saveas_codec.axleasset";
        VFX_CORE_CHECK(!Axle::VFXAssetCodec::SaveToFile(filePath.string(), def, &uuid3, nullptr, true),
                       "AF-01 forbids replacing existing file UUID in-place");
        VFX_CORE_CHECK(Axle::VFXAssetCodec::SaveToFile(saveAsCodecPath.string(), def, &uuid3, nullptr, true),
                       "Save As to new path with forceNewUUID succeeds");
        VFX_CORE_CHECK(uuid3 != 0 && uuid3 != uuid1, "forceNewUUID mints fresh UUID");

        Axle::VFXEditorDocument doc;
        std::vector<Axle::VFXDiagnostic> diags;
        VFX_CORE_CHECK(doc.OpenEffect(filePath.string(), diags), "VFXEditorDocument opens v3 file");
        doc.SetEffectName("V3SchemaRichEdited");
        VFX_CORE_CHECK(doc.Save(diags), "VFXEditorDocument::Save succeeds");
        uint64_t afterDocSave = 0;
        VFX_CORE_CHECK(Axle::FileSystem::ReadFileIdentity(filePath, afterDocSave) && afterDocSave == uuid1,
                       "VFXEditorDocument::Save preserves AF-01 UUID");

        VFX_CORE_CHECK(doc.SaveAs(copyPath.string(), diags), "VFXEditorDocument::SaveAs succeeds");
        uint64_t afterDocSaveAs = 0;
        VFX_CORE_CHECK(Axle::FileSystem::ReadFileIdentity(copyPath, afterDocSaveAs) &&
                           afterDocSaveAs != 0 && afterDocSaveAs != uuid1,
                       "VFXEditorDocument::SaveAs mints new AF-01 UUID");

        const std::string rawNoId = Axle::VFXAssetCodec::Serialize(def);
        auto writeRaw = [](const std::filesystem::path& p, const std::string& body) {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(body.data(), static_cast<std::streamsize>(body.size()));
        };
        const auto noIdFile = ws.Root / "no_id.axleasset";
        writeRaw(noIdFile, rawNoId);
        Axle::ParticleEffectDefinition tmp;
        VFX_CORE_CHECK(!Axle::VFXAssetCodec::LoadFromFile(noIdFile.string(), tmp, nullptr, nullptr, true),
                       "LoadFromFile(requireIdentity=true) rejects file without AF-01 header");

        const auto badIdFile = ws.Root / "bad_id.axleasset";
        writeRaw(badIdFile, "# AxleFileIdentity: 1 invalid_uuid\n" + rawNoId);
        VFX_CORE_CHECK(!Axle::VFXAssetCodec::LoadFromFile(badIdFile.string(), tmp, nullptr, nullptr, true),
                       "LoadFromFile rejects malformed AF-01 identity");

        const auto reservedIdFile = ws.Root / "reserved_id.axleasset";
        writeRaw(reservedIdFile, "# AxleFileIdentity: 1 3126722561\n" + rawNoId);
        VFX_CORE_CHECK(!Axle::VFXAssetCodec::LoadFromFile(reservedIdFile.string(), tmp, nullptr, nullptr, true),
                       "LoadFromFile rejects reserved builtin identity");
        return true;
    }

    bool TestVFSAndPackageDependencyClosure() {
        ScopedTempWorkspace ws("axle_vfx_core_m20_a12_pak");
        const auto looseEffectPath = ws.Root / "effect.axleasset";
        const auto looseAxleBinPath = ws.Root / "shape.axlebin";
        const auto pakPath = ws.Root / "vfx_bundle.axlepak";

        const auto def = MakeRichV3Effect();
        uint64_t looseUUID = 0;
        VFX_CORE_CHECK(Axle::VFXAssetCodec::SaveToFile(looseEffectPath.string(), def, &looseUUID), "Save loose effect");

        Axle::AxleMeshSource meshSrc;
        meshSrc.Name = "TriangleEmitter";
        meshSrc.Vertices = {{0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}};
        meshSrc.Normals = {{0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
        meshSrc.UVs = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}};
        meshSrc.Indices = {0, 1, 2};
        VFX_CORE_CHECK(Axle::AssetSerializer::SaveToAxleBinary(looseAxleBinPath, meshSrc), "Save loose .axlebin");

        Axle::ParticleMeshSampler looseSampler;
        VFX_CORE_CHECK(looseSampler.LoadFromVFS(looseAxleBinPath.string()) && looseSampler.IsValid(),
                       "ParticleMeshSampler loads loose .axlebin");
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
            Axle::PackageWriter writer;
            VFX_CORE_CHECK(writer.Begin(pakPath), "Begin .axlepak");
            VFX_CORE_CHECK(writer.AddFile("test_vfx_pak/vfx/packed.axleasset", looseEffectPath, Axle::UUID(looseUUID), 0),
                           "Pack .axleasset");
            VFX_CORE_CHECK(writer.AddFile("test_vfx_pak/mesh/shape.axlebin", looseAxleBinPath, Axle::UUID(0), 0),
                           "Pack .axlebin");
            VFX_CORE_CHECK(writer.AddData("test_vfx_pak/mat/fire.axleasset", matDsl.data(), matDsl.size(), Axle::UUID(0), 0),
                           "Pack material DSL");
            VFX_CORE_CHECK(writer.AddData("test_vfx_pak/mesh/skel.skelgeom", skelBytes.data(), skelBytes.size(), Axle::UUID(0), 0),
                           "Pack .skelgeom v3");
            VFX_CORE_CHECK(writer.Finish(), "Finish .axlepak");
        }

        VFX_CORE_CHECK(Axle::FileSystem::MountPackage(pakPath), "Mount .axlepak");

        Axle::ParticleEffectDefinition pakLoaded;
        uint64_t pakUUID = 0;
        std::vector<Axle::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Axle::VFXAssetCodec::LoadFromFile("test_vfx_pak/vfx/packed.axleasset", pakLoaded, &pakUUID, &diags, true),
                       "Load v3 effect from mounted .axlepak");
        VFX_CORE_CHECK(pakUUID == looseUUID && pakLoaded == def,
                       "Mounted .axlepak load matches loose disk load identically");

        const auto deps = Axle::VFXAssetCodec::EnumerateVFXDependencies(pakLoaded);
        auto hasDep = [&](Axle::VFXDependencyKind k, Axle::VFXDependencyRole r, const char* path) {
            return std::any_of(deps.begin(), deps.end(), [&](const Axle::VFXAssetDependency& d) {
                return d.Kind == k && d.Role == r && d.Path == path;
            });
        };
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::Texture, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/diffuse.png"), "Dep includes diffuse");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::NormalMap, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/normal.png"), "Dep includes normal");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::Material, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/mat/fire.axleasset"), "Dep includes material");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::Texture, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/mat_albedo.png"), "Dep includes material albedo");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::Texture, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/tex/graph_noise.png"), "Dep includes MaterialGraph texture");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::MeshSurfaceGeometry, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/mesh/shape.axlebin"), "Dep includes shape mesh");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::RenderedMesh, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/mesh/particle.axlemesh"), "Dep includes rendered mesh");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::ChildEffect, Axle::VFXDependencyRole::RequiredForRuntime, "test_vfx_pak/vfx/child.axleasset"), "Dep includes child effect");
        VFX_CORE_CHECK(hasDep(Axle::VFXDependencyKind::EditorReference, Axle::VFXDependencyRole::EditorOnly, "test_vfx_pak/ref/guide.png"), "Dep separates EditorOnly reference");

        Axle::ParticleMeshSampler pakBinSampler;
        VFX_CORE_CHECK(pakBinSampler.LoadFromVFS("test_vfx_pak/mesh/shape.axlebin") && pakBinSampler.IsValid(),
                       "ParticleMeshSampler loads .axlebin from .axlepak");
        Axle::ParticleMeshSampler pakSkelSampler;
        VFX_CORE_CHECK(pakSkelSampler.LoadFromVFS("test_vfx_pak/mesh/skel.skelgeom") && pakSkelSampler.IsValid(),
                       "ParticleMeshSampler loads .skelgeom v3 from .axlepak");

        std::mt19937 rng(42u);
        glm::vec3 sp{}, sn{};
        VFX_CORE_CHECK(pakBinSampler.Sample(sp, sn, rng) && std::abs(glm::length(sn) - 1.0f) < 1e-3f,
                       "Sampled .axlebin triangle yields valid normal");
        VFX_CORE_CHECK(pakSkelSampler.Sample(sp, sn, rng) && std::abs(glm::length(sn) - 1.0f) < 1e-3f,
                       "Sampled .skelgeom v3 triangle yields valid normal");
        return true;
    }

    bool TestVFXResourceCacheAndStudioDocument() {
        const auto root = std::filesystem::temp_directory_path() / "axle_vfx_core_cache_test";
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

        const auto assetPath = (root / "cache_test.axleasset").string();
        const auto copyPath = (root / "cache_test_copy.axleasset").string();

        // 1. VFXStudioDocument: author, undo/redo, Save, MakeUnique, SaveAs
        Axle::VFXStudioDocument studioDoc;
        studioDoc.NewEffect("CacheDoc");
        const auto emId = studioDoc.AddEmitter("Spark");
        VFX_CORE_CHECK(!emId.empty(), "VFXStudioDocument adds emitter");
        auto def = studioDoc.GetDefinition();
        def.Emitters[0].Config.EmissionRate = 64.0f;
        studioDoc.ReplaceDefinition(def, "SetRate");
        VFX_CORE_CHECK(studioDoc.GetDefinition().Emitters[0].Config.EmissionRate == 64.0f, "ReplaceDefinition updates rate");
        VFX_CORE_CHECK(studioDoc.Undo() && studioDoc.GetDefinition().Emitters[0].Config.EmissionRate != 64.0f, "StudioDoc Undo reverts rate");
        VFX_CORE_CHECK(studioDoc.Redo() && studioDoc.GetDefinition().Emitters[0].Config.EmissionRate == 64.0f, "StudioDoc Redo restores rate");

        std::vector<Axle::VFXDiagnostic> diags;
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
        Axle::VFXResourceCache cache;
        auto recA = cache.Acquire(Axle::UUID(uuid1), assetPath, &diags);
        auto recB = cache.Acquire(Axle::UUID(uuid1), assetPath, &diags);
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
        VFX_CORE_CHECK(Axle::VFXAssetCodec::SaveToFile(assetPath, v2, &savedUuid2) && savedUuid2 == uuid1, "Overwrite v2 asset on disk");
        diags.clear();
        auto rec2 = cache.Reload(Axle::UUID(uuid1), assetPath, &diags);
        VFX_CORE_CHECK(rec2 != nullptr && rec2->Generation == 2 && rec2->Definition.Emitters[0].Config.EmissionRate == 128.0f,
                       "Valid Reload bumps Generation to 2");

        // Write corrupt syntax -> Reload fails cleanly and retains previous valid Generation 2 record
        {
            std::ofstream badOut(assetPath, std::ios::binary | std::ios::trunc);
            badOut << "NotAValidVFXDocument\n{{{corrupt_syntax\n";
        }
        diags.clear();
        auto recFallback = cache.Reload(Axle::UUID(uuid1), assetPath, &diags);
        VFX_CORE_CHECK(recFallback != nullptr && recFallback.get() == rec2.get() && recFallback->Generation == 2,
                       "Invalid Reload retains previous valid Generation 2 flyweight");
        VFX_CORE_CHECK(cache.GetLoadFailures() >= 1 && !diags.empty(),
                       "Invalid Reload records failure and emits diagnostics");

        // Missing uncached asset -> returns nullptr with zero hidden fallback
        auto missing = cache.Acquire(Axle::UUID(0), (root / "does_not_exist.axleasset").string(), &diags);
        VFX_CORE_CHECK(missing == nullptr, "Uncached missing asset returns nullptr (zero fallback)");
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
    std::cout << "AxleVFXCoreTests: all pure-CPU VFX foundation tests passed.\n";
    return 0;
}
