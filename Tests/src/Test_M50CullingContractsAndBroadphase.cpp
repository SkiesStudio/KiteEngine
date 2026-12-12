#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ProjectRenderSettingsSync.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/WorldPartitionComponents.hpp>
#include <Kite/WorldPartitionSystem.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/WorldPartitionDocument.hpp>

#include <filesystem>
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/MeshCulling.hpp>
#include <limits>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
    using namespace Kite;

    void Require(bool condition, const char* why) {
        if (!condition) throw std::runtime_error(why);
    }

    std::string Replace(std::string text, const std::string& from, const std::string& to) {
        const auto pos = text.find(from);
        Require(pos != std::string::npos, "Missing test field");
        return text.replace(pos, from.size(), to);
    }

    WorldPartitionDocument MakeWorld() {
        WorldPartitionDocument doc;
        doc.WorldUUID = 18446744073709551557ull;
        doc.Streaming.Enabled = true;
        doc.Streaming.CellSizeMeters = 256.00000000001;
        doc.Streaming.StreamInRadiusMeters = 512.1234567890123;
        doc.Streaming.StreamOutRadiusMeters = 675;
        doc.Streaming.MaxConcurrentLoads = 3;
        doc.Streaming.MaxActivationsPerTick = 2;
        doc.Streaming.RamBudgetBytes = 4294967297ull;
        doc.Streaming.CellDirectory = "maps/forest cells";
        doc.Layers = {
            { 4, "Forest \"Interior\"", false, -10, 0.55, 2, WorldSavePolicy::Persistent },
            { 255, "Canopy" }
        };
        return doc;
    }

    std::shared_ptr<Scene> MakeTwoCells() {
        auto scene = std::make_shared<Scene>();
        Require(MakeWorld().Apply(*scene), "Apply world");
        auto root = scene->CreateEntityWithUUID(UUID(101), "West");
        auto child = scene->CreateEntityWithUUID(UUID(102), "East branch");
        auto east = scene->CreateEntityWithUUID(UUID(103), "East");
        root.GetComponent<TransformComponent>().SetTranslationD({ -1.0, 0.0, 0.0 });
        child.GetComponent<TransformComponent>().SetTranslationD({ 2.0, 0.0, 0.0 });
        child.SetParent(root, false);
        east.GetComponent<TransformComponent>().SetTranslationD({ 32.0, 0.0, 0.0 });
        scene->StorePassiveSection(east, "M50UnknownComponent", { "      Note: retained" });
        scene->UpdateWorldTransforms();
        return scene;
    }

    void CheckTwoCells(SceneData& scene) {
        const auto expected = MakeWorld();
        const auto* doc = WorldPartitionDocument::Get(scene);
        Require(doc && doc->WorldUUID == expected.WorldUUID && doc->Layers == expected.Layers, "World and layer identity");
        const auto& actual = doc->Streaming;
        const auto& config = expected.Streaming;
        Require(actual.Enabled && actual.CellSizeMeters == config.CellSizeMeters &&
                actual.StreamInRadiusMeters == config.StreamInRadiusMeters &&
                actual.StreamOutRadiusMeters == config.StreamOutRadiusMeters &&
                actual.MaxConcurrentLoads == config.MaxConcurrentLoads &&
                actual.MaxActivationsPerTick == config.MaxActivationsPerTick &&
                actual.RamBudgetBytes == config.RamBudgetBytes && actual.CellDirectory == config.CellDirectory,
                "Lossless world settings");
        Require(doc->HasLayer(0) && doc->HasLayer(3) && doc->HasLayer(4) && doc->HasLayer(255) &&
                !doc->HasLayer(8) && !doc->HasLayer(256), "Layer lookup");
        auto root = scene.GetEntityByUUID(UUID(101));
        auto child = scene.GetEntityByUUID(UUID(102));
        auto east = scene.GetEntityByUUID(UUID(103));
        Require(root && child && east && child.GetParent() == root, "Entity and parent identity");
        const auto tile = [&](Entity entity) {
            return WorldTileCoord::FromWorldPosition(
                entity.GetComponent<TransformComponent>().GetWorldTranslationD(), actual.CellSizeMeters);
        };
        // The east-facing child belongs to the west root. Entity 103 owns a separate east group.
        scene.UpdateWorldTransforms();
        Require(tile(root) == WorldTileCoord{-1, 0} && tile(child) == WorldTileCoord{0, 0} &&
                tile(child.GetParent()) == WorldTileCoord{-1, 0} && tile(east) == WorldTileCoord{0, 0},
                "Two-cell fixture ownership");
        Require(scene.HasPassiveSections(east), "Passive component retained");
    }

    void TestWorldRoundTrip() {
        const auto scene = MakeTwoCells();
        auto passive = std::make_shared<SceneData>();
        const auto runtimeText = SceneSerializer(scene.get()).SerializeToString();
        Require(SceneDataDocument::Deserialize(runtimeText, *passive), "Runtime to passive world");
        CheckTwoCells(*passive);
        const auto passiveText = SceneDataDocument::Serialize(*passive);
        Require(passiveText.find("M50UnknownComponent:\n      Note: retained") != std::string::npos, "Plugin payload");
        auto loaded = std::make_shared<Scene>();
        Require(SceneSerializer(loaded.get()).DeserializeFromString(passiveText), "Passive to runtime world");
        CheckTwoCells(*loaded);
        const auto play = Scene::Copy(loaded);
        const auto copy = SceneData::Copy(passive);
        Require(play && copy, "World copies");
        loaded->Clear();
        passive->Clear();
        Require(!WorldPartitionDocument::Get(*loaded) && !WorldPartitionDocument::Get(*passive), "Clear world");
        CheckTwoCells(*play);
        CheckTwoCells(*copy);
        std::cout << "[M50-01] PASS two cells, 64-bit identity, layers, distances, passive payload, copy and clear\n";
    }

    void TestLegacyAndInvalidWorlds() {
        const std::string legacy = "Scene: Legacy\nEntities:\n  - Entity: 7\n";
        Scene scene;
        SceneSerializer codec(&scene);
        SceneData passive;
        Require(codec.DeserializeFromString(legacy) && SceneDataDocument::Deserialize(legacy, passive), "Legacy load");
        Require(!WorldPartitionDocument::Get(scene) && !WorldPartitionDocument::Get(passive) &&
                codec.SerializeToString().find("WorldPartition:") == std::string::npos &&
                SceneDataDocument::Serialize(passive).find("WorldPartition:") == std::string::npos, "Legacy opt-out");
        Require(codec.DeserializeFromString("WorldPartition:\n  Version: 1\n  WorldUUID: 9\nEntities:\n  - Entity: 7\n"),
                "Minimal world");
        const auto* defaults = WorldPartitionDocument::Get(scene);
        Require(defaults && defaults->WorldUUID == 9 && !defaults->Streaming.Enabled &&
                defaults->Streaming.CellSizeMeters == 256 && defaults->Streaming.StreamInRadiusMeters == 512 &&
                defaults->Streaming.StreamOutRadiusMeters == 640 && defaults->Layers.empty(), "Disabled defaults");
        Require(MakeWorld().Apply(scene), "Apply valid world");
        const auto text = codec.SerializeToString();
        const auto id = scene.GetInstanceId();
        for (const auto& bad : {
                Replace(text, "Version: 1", "Version: 2"),
                Replace(text, "WorldUUID: 18446744073709551557", "WorldUUID: 0"),
                Replace(text, "- Id: 255", "- Id: 4"),
                Replace(text, "- Id: 255", "- Id: 256"),
                Replace(text, "- Id: 255", "- Id: 3"),
                Replace(text, "Canopy", "Landmarks"),
                Replace(text, "StreamOutRadiusMeters: 675", "StreamOutRadiusMeters: 100"),
                Replace(text, "StreamOutRadiusMeters: 675", "StreamOutRadiusMeters: nan"),
                Replace(text, "RadiusScale: 1", "RadiusScale: -1"),
                Replace(text, "RadiusScale: 1", "RadiusScale: 1m"),
                Replace(text, "maps/forest cells", "../cells") }) {
            Require(!SceneDataDocument::Deserialize(bad, passive) && passive.GetEntityByUUID(UUID(7)) &&
                    !WorldPartitionDocument::Get(passive), "Reject invalid world before changing passive scene");
            Require(!codec.DeserializeFromString(bad) && scene.GetInstanceId() == id && codec.SerializeToString() == text,
                    "Reject invalid world before changing runtime scene");
        }
        Require(codec.DeserializeFromString(legacy) && !WorldPartitionDocument::Get(scene), "Legacy replaces world");
        std::cout << "[M50-01] PASS legacy and disabled defaults, invalid IDs, radii, paths and atomic header rejection\n";
    }

    void TestMeshAndProxy() {
        constexpr auto legacy = "Scene: Legacy\nEntities:\n  - Entity: 30\n"
                                "    MeshComponent:\n      AssetPath: builtin:cube\n";
        Scene old;
        Require(SceneSerializer(&old).DeserializeFromString(legacy), "Load legacy MeshComponent");
        const auto& defaults = old.GetEntityByUUID(UUID(30)).GetComponent<MeshInstance3D>();
        Require(defaults.MaxDrawDistance == 0 && defaults.MinScreenSizePx == 0 &&
                defaults.WorldPartitionLayer == 0 && defaults.HLODParticipation == HLODParticipationMode::Include,
                "Legacy mesh defaults");

        const auto scene = MakeTwoCells();
        auto root = scene->GetEntityByUUID(UUID(101));
        auto& group = root.AddComponent<WorldPartitionGroupComponent>();
        group.WorldPartitionLayer = 4;
        group.SavePolicy = WorldSavePolicy::Persistent;
        auto& source = root.AddComponent<WorldStreamingSourceComponent>();
        source.FollowMainCamera = false;
        source.Priority = 42;
        source.RadiusScale = 1.75f;
        auto& mesh = scene->GetEntityByUUID(UUID(102)).AddComponent<MeshInstance3D>();
        mesh.AssetPath = "builtin:cube";
        mesh.WorldPartitionLayer = 4;
        mesh.MaxDrawDistance = 123.5f;
        mesh.MinScreenSizePx = -1.0f;
        mesh.HLODParticipation = HLODParticipationMode::Exclude;
        const HLODProxyComponent expected{
            101, {-196, 12}, 2, {-50000.123456789, 0.0, 3072.0000001},
            {-5.0f, -3.0f, -1.0f}, {5.0f, 3.0f, 1.0f}, "proxies/west.shld", 0xfedcba9876543210ull
        };
        auto proxy = scene->CreateEntityWithUUID(UUID(104), "West proxy");
        proxy.AddComponent<HLODProxyComponent>(expected);
        proxy.AddComponent<MeshInstance3D>().HLODParticipation = HLODParticipationMode::ProxyOnly;
        const auto text = SceneSerializer(scene.get()).SerializeToString();
        SceneData passive;
        passive.SetPassiveOnlyDocument(true);
        Require(SceneDataDocument::Deserialize(text, passive), "Read M50 sections in Cooker");
        auto loaded = std::make_shared<Scene>();
        Require(SceneSerializer(loaded.get()).DeserializeFromString(SceneDataDocument::Serialize(passive)), "Read M50 sections in Scene");
        const auto play = Scene::Copy(loaded);
        Require(play != nullptr, "Play copy");
        for (auto* world : {loaded.get(), play.get()}) {
            CheckTwoCells(*world);
            auto owner = world->GetEntityByUUID(UUID(101));
            const auto& policy = owner.GetComponent<WorldPartitionGroupComponent>();
            const auto& anchor = owner.GetComponent<WorldStreamingSourceComponent>();
            Require(policy.WorldPartitionLayer == 4 && policy.SavePolicy == WorldSavePolicy::Persistent &&
                    anchor.Priority == 42 && anchor.RadiusScale == 1.75f && !anchor.FollowMainCamera, "Group and source");
            const auto& detail = world->GetEntityByUUID(UUID(102)).GetComponent<MeshInstance3D>();
            Require(detail.MaxDrawDistance == 123.5f && detail.MinScreenSizePx == -1.0f &&
                    detail.HLODParticipation == HLODParticipationMode::Exclude && detail.WorldPartitionLayer == 4,
                    "Mesh visibility overrides");
            auto generated = world->GetEntityByUUID(UUID(104));
            Require(generated.GetComponent<HLODProxyComponent>() == expected &&
                    generated.GetComponent<MeshInstance3D>().HLODParticipation == HLODParticipationMode::ProxyOnly,
                    "Lossless generated proxy identity and bounds");
        }

        const auto snapshot = ExtractRenderWorld(*play);
        bool found = false;
        for (const auto& instance : snapshot.Meshes) {
            if (uint64_t(instance.StableUUID) != 102) continue;
            Require(!found && instance.MaxDrawDistance == 123.5f && instance.MinScreenSizePx == -1.0f &&
                    instance.HLODParticipation == HLODParticipationMode::Exclude && instance.WorldPartitionLayer == 4,
                    "Policy on extracted mesh");
            found = true;
        }
        Require(found, "Extract the authored mesh");
        for (const auto& bad : {
                Replace(text, "MaxDrawDistance: 123.5", "MaxDrawDistance: -123.5"),
                Replace(text, "MinScreenSizePx: -1.000000", "MinScreenSizePx: nan"),
                Replace(text, "HLODParticipation: Exclude", "HLODParticipation: Invalid"),
                Replace(text, "WorldPartitionLayer: 4", "WorldPartitionLayer: 5"),
                Replace(text, "WorldPartitionLayer: 4", "WorldPartitionLayer: 4294967300"),
                Replace(text, "SourceGroup: 101", "SourceGroup: 0"),
                Replace(text, "RadiusScale: 1.750000", "RadiusScale: 0"),
                Replace(text, "Tier: 2", "Tier: -1") }) {
            Scene invalid;
            Require(!SceneSerializer(&invalid).DeserializeFromString(bad), "Reject invalid mesh, group or proxy");
        }
        mesh.MaxDrawDistance = -1.0f;
        Require(SceneSerializer(scene.get()).SerializeToString().empty(), "Block invalid in-memory mesh on save");
        mesh.MaxDrawDistance = 0.0f;
        source.RadiusScale = 0.0f;
        Require(SceneSerializer(scene.get()).SerializeToString().empty(), "Block invalid source on save");
        std::cout << "[M50-02] PASS legacy mesh, group, source, proxy, passive, Play, extraction and invalid fields\n";
    }

    void TestProjectAndTelemetry() {
        SceneRenderSettings settings;
        for (const auto preset : { RenderQualityPreset::Low, RenderQualityPreset::Medium,
                                   RenderQualityPreset::High, RenderQualityPreset::Ultra }) {
            ApplyRenderQualityPreset(settings, preset);
            Require(!settings.EnableSpatialGridExtraction && !settings.EnableSmallFeatureInstanceCull &&
                    settings.SpatialGridExtractionThreshold == 4096 && settings.DefaultMinScreenSizePx == 1.5f,
                    "Presets preserve opt-out");
        }
        settings.EnableSpatialGridExtraction = true;
        settings.EnableSmallFeatureInstanceCull = true;
        settings.SpatialGridExtractionThreshold = 8192;
        settings.DefaultMinScreenSizePx = 2.25f;
        auto project = std::make_shared<Project>();
        project->GetConfig().Name = "M50";
        project->GetConfig().HasAuthoredRenderSettings = true;
        RenderSettingsSync::SyncFromSceneSettings(settings, project->GetConfig().RenderSettings);
        const auto path = std::filesystem::temp_directory_path() / ("kite_m50_" + std::to_string(uint64_t(UUID())) + ".kiteproj");
        Require(ProjectSerializer(project).Serialize(path), "Save visibility settings");
        auto copy = std::make_shared<Project>();
        const bool read = ProjectSerializer(copy).Deserialize(path);
        std::filesystem::remove(path);
        Require(read, "Read visibility settings");
        SceneRenderSettings restored;
        RenderSettingsSync::ApplyToSceneSettings(copy->GetConfig().RenderSettings, restored);
        Require(restored.EnableSpatialGridExtraction && restored.EnableSmallFeatureInstanceCull &&
                restored.SpatialGridExtractionThreshold == 8192 && restored.DefaultMinScreenSizePx == 2.25f,
                "Project to Scene settings");
        ApplyRenderQualityPreset(restored, RenderQualityPreset::High);
        Require(restored.EnableSpatialGridExtraction && restored.EnableSmallFeatureInstanceCull &&
                restored.SpatialGridExtractionThreshold == 4096 && restored.DefaultMinScreenSizePx == 1.5f,
                "Presets preserve explicit opt-in");

        for (int i = 0; i < 2; ++i) {
            WorldPartitionSystem system;
            system.Configure(MakeWorld().Streaming);
            system.UpdateWithAnchors(nullptr, nullptr, {});
        }
        int cells = 0, proxies = 0;
        for (const auto& domain : MemoryTelemetryRegistry::Get().GetSnapshot().Domains) {
            if (domain.Name != "WorldPartitionCells" && domain.Name != "StaticHLODCache") continue;
            Require(domain.Kind == MemoryDomainKind::LogicalBreakdown && domain.CurrentBytes == 0, "Idle logical gauge");
            if (domain.Name == "WorldPartitionCells") ++cells;
            else ++proxies;
        }
        Require(cells == 1 && proxies == 1, "Unique cell and proxy domains");
        std::cout << "[M50-02] PASS project and preset round trip, single cell gauge and proxy cache domain\n";
    }

    SpatialView BoxView(uint32_t mask, glm::dvec3 center, double halfWidth) {
        auto clip = glm::dmat4(1.0 / halfWidth);
        clip[2][2] *= 0.5;
        clip[3] = { 0.0, 0.0, 0.5, 1.0 };
        return SpatialView::FromClipZO(mask, clip, center);
    }

    void TestCandidateUnion() {
        Scene scene;
        SceneRenderSettings settings;
        settings.EnableSpatialGridExtraction = true;
        constexpr uint32_t all = 63;
        const auto views = std::array{
            BoxView(MeshView::Main, {0,0,0}, 10), BoxView(MeshView::Shadow, {0,0,100}, 10),
            BoxView(MeshView::Probe, {0,0,200}, 10), BoxView(MeshView::Reflection, {0,0,300}, 10),
            BoxView(MeshView::Capture, {0,0,400}, 10), BoxView(MeshView::RayTracing, {0,0,500}, 10)
        };
        SceneExtractionOptions options;
        options.Settings = &settings;
        options.MeshViews = views;
        options.ViewOriginOverrideD = glm::dvec3(0, 0, 1024);
        RenderWorld reference, indexed;
        for (uint32_t n = 1; n <= 4097; ++n) {
            auto entity = scene.CreateEntityWithUUID(UUID(n));
            entity.GetComponent<TransformComponent>().SetTranslationD({0, 0, 100.0 * (n % 8)});
            entity.AddComponent<MeshInstance3D>().AssetPath = n == 7 ? "missing.mesh" : "builtin:cube";
            if (n == 6) options.EditorSelection = static_cast<uint32_t>(entity);
            if (n < 4095) continue;
            options.ForceMeshReferenceScan = true;
            ExtractRenderWorldInto(scene, reference, options);
            options.ForceMeshReferenceScan = false;
            ExtractRenderWorldInto(scene, indexed, options);
            const auto& stats = indexed.MeshExtraction;
            Require(stats.Active == n && stats.UsedGrid == (n > 4096) && stats.AlwaysIncluded == 1, "Active mesh threshold");
            Require(indexed.Meshes.size() == reference.Meshes.size() && indexed.Meshes.size() == stats.Candidates,
                    "Grid and reference count");
            std::vector<uint32_t> actual(n + 1);
            for (size_t i = 0; i < indexed.Meshes.size(); ++i) {
                const auto& item = indexed.Meshes[i];
                const auto id = uint64_t(item.StableUUID);
                Require(id && id <= n && !actual[id] && item.StableUUID == reference.Meshes[i].StableUUID &&
                        item.CandidateViewMask == reference.Meshes[i].CandidateViewMask, "Stable extraction order and masks");
                actual[id] = item.CandidateViewMask;
            }
            for (uint32_t id = 1; id <= n; ++id) {
                const auto expected = id == 6 ? MeshView::Selection : id == 7 ? all :
                    (id % 8 < 6 ? (1u << (id % 8)) : 0u);
                Require(actual[id] == expected, "Independent per-view IDs");
            }
            std::cout << "[M50-03] PASS active=" << n << " grid=" << stats.UsedGrid
                      << " union=" << stats.Candidates << " views=6 unknown=1 selected=1\n";
        }
        options.MeshScratchBudget = 1;
        ExtractRenderWorldInto(scene, indexed, options);
        Require(indexed.MeshExtraction.ScratchFallback && !indexed.MeshExtraction.UsedGrid &&
                indexed.Meshes.size() == reference.Meshes.size(), "Budget fallback");
        for (size_t i = 0; i < indexed.Meshes.size(); ++i)
            Require(indexed.Meshes[i].StableUUID == reference.Meshes[i].StableUUID &&
                    indexed.Meshes[i].CandidateViewMask == reference.Meshes[i].CandidateViewMask, "Fallback masks");
        options.MeshViews = {};
        options.MeshScratchBudget = SIZE_MAX;
        ExtractRenderWorldInto(scene, indexed, options);
        Require(indexed.Meshes.size() == 4097 && !indexed.MeshExtraction.UsedGrid, "No camera preserves all");
        PerspectiveCamera camera;
        options.CameraOverride = &camera;
        options.SharedCameraSnapshot = true;
        ExtractRenderWorldInto(scene, indexed, options);
        Require(indexed.Meshes.size() == 4097 && (indexed.MeshExtraction.RequestedMask & MeshView::Capture),
                "Unbounded camera demand");
        std::cout << "[M50-03] PASS scratch exhaustion, no camera, shared capture\n";
    }

    void TestProjectedBounds() {
        const PerspectiveCamera camera(60.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
        MeshCullView view{glm::dmat4(camera.GetProjectionMatrixZO()), {}, {1920,1080}, 1.5};
        constexpr auto keep = MeshCullReason::Keep;
        constexpr auto tiny = MeshCullReason::ScreenSize;
        constexpr auto farAway = MeshCullReason::Distance;
        const double vertical = view.ClipZO[1][1] * 1080 * 0.09 / 100;
        Require(std::abs(std::abs(vertical) - 1.684) < 0.001 &&
                std::abs(vertical) * 100 / std::hypot(90., 100.) < 1.5, "Off-axis reference setup");
        for (const auto sign : {-1., 1.}) {
            const glm::dvec3 point(sign * 90., 0., -100.);
            const MeshCullBounds sphere{point - 0.09, point + 0.09};
            Require(EvaluateMeshCulling(view, sphere, 0, 0) == keep, "1.684 px off-axis sphere");
            Require(EvaluateMeshCulling(view, sphere, 0, -1) == keep, "Disable inherited threshold");
            Require(EvaluateMeshCulling(view, sphere, 0, 4) == tiny, "Explicit threshold");
        }
        MeshCullBounds small{{-0.01,-0.01,-100.01}, {0.01,0.01,-100}};
        Require(EvaluateMeshCulling(view, small, 0, 0) == tiny, "Tiny inherited threshold");
        Require(EvaluateMeshCulling(view, small, 99, 0) == farAway &&
                EvaluateMeshCulling(view, small, 100, -1) == keep, "Distance priority and closest-point tie");
        view.DistanceScale = 2;
        Require(EvaluateMeshCulling(view, small, 51, -1) == keep, "View distance scaling");
        view.ScreenSizeScale = 0.01;
        Require(EvaluateMeshCulling(view, small, 0, 0) == keep, "Independent pixel scale");
        view.ScreenSizeScale = 1;
        view.DefaultMinScreenSizePx = 0;
        Require(EvaluateMeshCulling(view, small, 0, 0) == keep, "Opt-out defaults");
        const MeshCullBounds line{{-1.,0.,-100.}, {1.,0.,-100.}};
        const double tie = std::abs(view.ClipZO[0][0]) * 1920. / 100.;
        Require(EvaluateMeshCulling(view, line, 0, tie) == keep, "Long horizontal feature and tie");
        view.Viewport /= 2u;
        Require(EvaluateMeshCulling(view, line, 0, tie) == tiny, "Actual viewport");
        Require(EvaluateMeshCulling(view, {{0,0,-0.11},{0,0,-0.09}}, 0, 5000) == keep &&
                EvaluateMeshCulling(view, {{0,0,-1},{0,0,1}}, 0, 5000) == keep, "Near plane and camera crossings");
        view.ClipZO = glm::dmat4(0.0);
        Require(EvaluateMeshCulling(view, small, 0, 2) == keep, "Invalid projection");
        view.Orthographic = true;
        PerspectiveCamera ortho;
        ortho.SetOrthographic(250, 1, 0.1f, 1000);
        view.ClipZO = glm::dmat4(ortho.GetProjectionMatrixZO());
        Require(EvaluateMeshCulling(view, small, 0, 2) == keep &&
                EvaluateMeshCulling(view, small, 20, 2) == farAway, "Orthographic policy");
        view.PreserveContributors = true;
        Require(EvaluateMeshCulling(view, small, 20, 2) == keep, "Capture exemption");
        std::cout << "[M50-04] PASS perspective, orthographic, captures, distance, near plane, ties, viewport, off-axis px="
                  << std::abs(vertical) << '\n';
    }

    void TestConservativeDeformation() {
        RenderWorld world;
        auto& mesh = world.Meshes.emplace_back();
        mesh.WorldTransform = glm::scale(glm::mat4(1), glm::vec3(2, 0.25f, 4));
        mesh.WorldTransform[3].x = 20;
        mesh.MaxWPOExtent = 1;
        std::array<RenderMaterialRecord, 2> materials{};
        materials[1].UsesDisplacement = true;
        materials[1].MaxDisplacementExtent = 3.0f;
        world.SetInstanceSubmeshMaterials(mesh, std::span<const RenderMaterialRecord>(materials));
        MeshCullBounds bounds;
        const glm::vec3 lo(-1), hi(1);
        auto resolve = [&] { return ResolvedMeshBounds(world, 0, lo, hi, bounds); };
        Require(resolve() && bounds.Min.x <= 10 && bounds.Max.z >= 20 && bounds.Min.y <= -4.25,
                "Nonuniform WPO and secondary M51 displacement");
        MeshCullView view;
        Require(EvaluateMeshCulling(view, bounds, 11, 0) == MeshCullReason::Keep, "Expanded distance survivor");
        mesh.PrevWorldTransform = glm::translate(glm::mat4(1), glm::vec3(-20,0,0));
        mesh.HasMotionHistory = true;
        Require(resolve() && bounds.Min.x <= -25 && bounds.Max.x >= 30, "Both motion endpoints");
        mesh.HasMotionHistory = false;
        auto& sweep = world.SplineDeforms.emplace_back();
        sweep.WorldMeshIndex = 0;
        sweep.LateralOffset = 3;
        sweep.VerticalOffset = 2;
        sweep.ScaleToWidth = true;
        Require(!resolve(), "Unresolved spline bypasses rejection");
        auto samples = std::make_shared<std::vector<RenderSplineSampleGPU>>(2);
        samples->at(0).PositionAndArcLength.x = -32;
        samples->at(1).PositionAndArcLength.x = 48;
        samples->at(1).UpAndWidthScale.w = 20;
        samples->at(0).RightAndHeightScale.w = 5;
        sweep.Samples = samples;
        Require(resolve() && bounds.Min.x <= -84 && bounds.Max.x >= 156, "Scaled spline sweep and offsets");
        world.MaterialTable[1].MaxDisplacementExtent = std::numeric_limits<float>::quiet_NaN();
        Require(!resolve(), "Unknown displacement keeps the mesh");

        Scene scene;
        SceneRenderSettings settings;
        settings.EnableSpatialGridExtraction = true;
        settings.SpatialGridExtractionThreshold = 0;
        SceneExtractionOptions options;
        const std::array views{BoxView(MeshView::Main, {0,0,0}, 10)};
        options.Settings = &settings;
        options.MeshViews = views;
        for (uint64_t i = 1; i <= 6; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(i));
            auto& mc = e.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin:cube";
            auto& transform = e.GetComponent<TransformComponent>();
            transform.SetTranslationD({i <= 3 ? 12. : 0., 0., i == 6 ? 4. : -4.});
            if (i == 2) mc.MaxWPOExtent = 2;
            if (i == 3) {
                auto& material = e.AddComponent<MaterialComponent>();
                material.ReliefMode = MaterialReliefMode::NaniteTessellation;
                material.DisplacementMagnitude = 2.0f;
                material.PackORMHeightInAlpha = true;
            }
            if (i == 4) mc.MaxDrawDistance = 1;
            if (i == 5) mc.MinScreenSizePx = 5000;
        }
        ExtractRenderWorldInto(scene, world, options);
        auto stats = BeginMeshCullStats(world);
        Require(world.Meshes.size() == 5 && !stats.UsedReferenceScan && stats.InstancesCulledByBroadphase == 1,
                "Deformed grid survivors");
        view.ClipZO = glm::dmat4(PerspectiveCamera(135, 2).GetProjectionMatrixZO());
        view.Viewport = {1920,1080};
        const std::array frustum{SpatialView::FromClipZO(1, view.ClipZO, {})};
        for (const auto& candidate : world.Meshes) {
            const auto id = uint64_t(candidate.StableUUID);
            Require(id >= 2 && id <= 6, "WPO and M51 candidates");
            if (id == 3) Require(candidate.MaxDisplacementExtent >= 2.0f, "M51 resolved material displacement");
            const auto box = TransformMeshBounds(glm::vec3(-0.5f), glm::vec3(0.5f), candidate.WorldTransform);
            stats.Record(EvaluateMeshCulling(view, box, candidate.MaxDrawDistance, candidate.MinScreenSizePx),
                SceneSpatialGrid::QueryViewMask({glm::vec3(box.Min), glm::vec3(box.Max)}, {}, frustum) != 0);
        }
        Require(stats.Reconciles() && stats.InputInstances == 6 && stats.InstancesCulledByDistance == 1 &&
                stats.InstancesCulledByScreenSize == 1 && stats.InstancesCulledByFrustum == 1 &&
                stats.InstancesRetained == 2, "Mutually exclusive counters");
        std::cout << "[M50-05] PASS WPO, scaled motion, spline, M51 displacement, unique input=6 broad=1 distance=1 size=1 frustum=1 retained=2\n";
    }
}

void RunM50Scale(std::string_view layout);

int main(int argc, char** argv) {
    Kite::RegisterCoreEngineSubsystems();
    std::string error;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&error)) {
        std::cerr << error << '\n';
        return 1;
    }
    int result = 0;
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--scale") {
            RunM50Scale(argv[2]);
        } else {
            Require(argc == 1, "Expected --scale dense, sparse or large");
            TestWorldRoundTrip();
            TestLegacyAndInvalidWorlds();
            TestMeshAndProxy();
            TestProjectAndTelemetry();
            TestCandidateUnion();
            TestProjectedBounds();
            TestConservativeDeformation();
        }
    } catch (const std::exception& e) {
        std::cerr << "[M50] FAIL " << e.what() << '\n';
        result = 1;
    }
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    return result;
}
