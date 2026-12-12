#include <Kite/WorldStream.hpp>
#include <Kite/CameraDirector.hpp>
#include "../../Editor/src/Services/WorldRegionSession.hpp"
#include <Kite/ProjectCooker.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/WorldRegionEdit.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/Log.hpp>
#include <Kite/JobSystem.hpp>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace Kite;

namespace {
void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

WorldCellKey Key(int x, uint8_t layer = 0) { return {{x, 0}, layer}; }

WorldManifest Fixture(int count = 2) {
    WorldManifest world;
    world.Revision = 17;
    world.Document.WorldUUID = 88;
    auto& config = world.Document.Streaming;
    config.Enabled = true;
    config.StreamInRadiusMeters = 130;
    config.StreamOutRadiusMeters = 175;
    for (int i = 0; i < count; ++i) {
        WorldCellSpec spec;
        spec.Key = Key(i);
        spec.Min = {256.0 * i, 0, 0};
        spec.Max = spec.Min + glm::dvec3(10);
        spec.Bytes = 100;
        spec.ExpandedBytes = 200;
        spec.Dependencies.push_back({"shared", 50});
        world.Cells.push_back(spec);
    }
    return world;
}

void Planner() {
    auto world = Fixture(2000);
    world.Document.Streaming.RamBudgetBytes = 450;
    world.Cells[2].Key.Layer = 2;
    world.Cells[8].Min.x = 7 * 256;
    WorldPartitionPlanner plan;
    Check(plan.Open(world), "open");
    std::array sources{WorldSource{1, {0,0,0}}, WorldSource{2, {256,0,0}, {}, 1, 9}};
    auto demand = plan.Plan(sources);
    Check(demand.Read == std::vector{Key(1), Key(0)} && demand.Visited < 12, "priority or sparse discovery");
    Check(plan.Bytes() == 450 && plan.ReadingBytes() == 200 && plan.Peak() == 450, "shared reservation");
    Check(!plan.Reconcile(Key(0), 201), "expansion");
    for (auto cell : demand.Read) plan.ReadFinished(cell);
    Check(plan.Pin(Key(0), 9) && plan.Pin(Key(0), 10), "pins");
    plan.Unpin(9);
    Check(!plan.SetLayers({{0,false},{2,false}}) && plan.Layers().at(2).Enabled, "layer transaction");
    sources[1].Position.x = 512;
    for (int i = 0; i < 8; ++i) {
        demand = plan.Plan(sources);
        Check(demand.Read.empty() && demand.Retire == std::vector{Key(1)} && demand.Blocked == 1, "pressure");
    }
    plan.Release(Key(1));
    plan.Release(Key(1));
    Check(plan.Plan(sources).Read == std::vector{Key(2,2)}, "retry after retirement");
    Check(plan.SetLayers({{2,false}}) && plan.Plan({}).Retire == std::vector{Key(2,2)}, "absent camera");
    plan.Release(Key(2,2));
    plan.Unpin(10);
    plan.Release(Key(0));
    Check(!plan.Bytes() && !plan.ReadingBytes(), "drain");
    world.Document.Streaming.RamBudgetBytes = 900;
    Check(plan.Open(world), "reopen");
    sources[0].Position.x = 256 * 7;
    sources[1] = sources[0];
    Check(plan.Plan(sources).Read == std::vector{Key(7),Key(8)}, "overlap stable tie");
    std::cout << "M50-15 sparse=2000 two sources, overlap, pins, shared pressure PASS\n";
}

WorldRead Synthetic(const WorldCellSpec& c, uint64_t, uint64_t) {
    return {{}, "Entities:\n  - Entity: " + std::to_string(100 + c.Key.Tile.X) + "\n"};
}

void Staging() {
    std::vector<WorldServices::Job> work;
    WorldServices service{[&](auto f) { work.push_back(std::move(f)); }, Synthetic};
    WorldStream stream;
    std::array sources{WorldSource{1, {0,0,0}}, WorldSource{2, {256,0,0}}};
    Check(stream.Open(Fixture(), service), "stream open");
    stream.Pump(sources);
    Check(work.size() == 2 && stream.Status(Key(0)).State == WorldState::Reading, "jobs");
    work[1](); work[1]();
    stream.Pump(sources);
    Check(stream.Status(Key(1)).State == WorldState::Staged && stream.StaleResults() == 1, "reorder duplicate");
    sources[0] = sources[1];
    stream.Pump(sources);
    work[0]();
    stream.Pump(sources);
    Check(stream.StaleResults() == 2 && stream.Planner().Bytes() == 250, "cancelled job");
    sources[0] = {1,{0,0,0}};
    stream.Pump(sources);
    Check(stream.Open(Fixture(), service), "reload");
    work.back()();
    stream.Pump(sources);
    Check(stream.Status(Key(0)).State == WorldState::Reading, "old epoch");
    stream.Stop();
    work.back()();
    Check(stream.Planner().Bytes() == 0, "worker after shutdown");
    service.Dispatch = [](auto f) { f(); };
    service.Read = [](auto&, auto, auto) { return WorldRead{{}, "Entities:\n  - Entity: 1\n  - Entity: 1\n"}; };
    Check(stream.Open(Fixture(), service), "bad data open");
    for (int i = 0; i < 5; ++i) stream.Pump(sources);
    Check(stream.Status(Key(0)).Failure == WorldFailure::Corrupt && !stream.Planner().Bytes(), "quarantine");
    int calls = 0;
    service.Read = [&](auto&, auto, auto) { ++calls; return WorldRead{WorldFailure::IO}; };
    Check(stream.Open(Fixture(1), service), "IO open");
    for (int i = 0; i < 16; ++i) stream.Pump(sources);
    Check(calls == 3 && !stream.Planner().Bytes(), "bounded retry");
    std::cout << "M50-16 reorder duplicate cancellation reload shutdown quarantine retry PASS\n";
}

void Lifecycle() {
    Scene scene;
    auto& stream = WorldStream::Attach(scene);
    auto world = Fixture(1);
    world.Cells[0].ExpandedBytes = 16000;
    WorldLimits limits;
    limits.Spawn = limits.Teardown = 2;
    limits.MutationMicros = 500000;
    int active = 0, released = 0;
    bool render = false;
    WorldServices services;
    services.Dispatch = [](auto f) { f(); };
    services.Read = [](auto&, auto, auto) {
        return WorldRead{{}, "Entities:\n  - Entity: 50\n    HierarchyComponent:\n      Parent: 100\n"
            "  - Entity: 100\n  - Entity: 200\n"};
    };
    services.Prepare = [&](auto, auto, Entity, WorldRelease& release) {
        ++active;
        release = [&] { --active; ++released; };
        return true;
    };
    services.RenderReady = [&](auto, auto) { return render; };
    std::array source{WorldSource{1}};
    Check(stream.Open(world, services, limits), "lifecycle open");
    stream.Pump(source);
    Check(!scene.GetEntityByUUID(UUID(50)), "premature publish");
    stream.Pump(source);
    auto child = scene.GetEntityByUUID(UUID(50));
    Check(child && child.GetComponent<HierarchyComponent>().Parent == scene.FindEntityHandleByUUID(UUID(100))
        && !scene.GetEntityByUUID(UUID(200)) && active == 2, "two-pass atomic hierarchy");
    stream.Pump(source);
    Check(stream.Ready(Key(0), false) && !stream.Ready(Key(0)) && active == 3, "simulation vs render");
    render = true;
    Check(stream.Ready(Key(0)) && stream.Resolve(88, 50) && !stream.Resolve(89, 50), "world-scoped link");
    auto independent = scene.CreateEntity("Passenger");
    independent.SetParent(child, false);
    Check(independent.GetComponent<HierarchyComponent>().Parent == entt::entity(child), "attach passenger");
    source[0].Position.x = 1000;
    stream.Pump(source);
    Check(!stream.Resolve(88, 50) && active == 2, "bounded retirement");
    stream.Pump(source);
    Check(!scene.GetEntityByUUID(UUID(50)) && active == 0 && released == 3 && !stream.Planner().Bytes(), "drain");
    Check(scene.GetRegistry().valid(independent) && independent.GetComponent<HierarchyComponent>().Parent == entt::null,
          "retirement preserves independent children");
    scene.DestroyEntity(independent);
    auto root = scene.CreateEntityWithUUID(UUID(100));
    source[0].Position.x = 0;
    stream.Pump(source);
    stream.Pump(source);
    Check(stream.Status(Key(0)).Failure == WorldFailure::Duplicate && root && !active, "preserve unrelated");
    scene.DestroyEntity(root);
    services.Prepare = [&](auto, auto, Entity, WorldRelease& release) {
        ++active;
        release = [&] { --active; ++released; };
        return active < 2;
    };
    Check(stream.Open(world, services, limits), "fault open");
    stream.Pump(source);
    stream.Pump(source);
    Check(stream.Status(Key(0)).Failure == WorldFailure::Registration && !active && released == 5 &&
          !scene.GetEntityByUUID(UUID(50)), "receipt rollback");
    services.Prepare = {};
    Check(stream.Open(world, services, limits), "shutdown open");
    stream.Pump(source);
    stream.Pump(source);
    scene.Clear();
    Check(!WorldStream::Get(scene) && !scene.GetEntityByUUID(UUID(100)), "shutdown during activation");
    std::cout << "M50-17 two-pass, rollback, delayed render, teardown PASS\n";
}

void LocalPublication() {
    Scene scene;
    auto& stream = WorldStream::Attach(scene);
    auto world = Fixture(1);
    world.Cells[0].ExpandedBytes = 16000;
    WorldLimits limits;
    limits.MutationMicros = 500000;
    WorldServices services;
    services.Dispatch = [](auto f) { f(); };
    services.Read = [](auto&, auto, auto) {
        // UUID order deliberately puts the leaf before both ancestors.
        return WorldRead{{}, R"(Entities:
  - Entity: 10
    TransformComponent:
      Translation: [1, 0, 0]
    HierarchyComponent:
      Parent: 20
  - Entity: 20
    TransformComponent:
      Translation: [3, 0, 0]
    HierarchyComponent:
      Parent: 30
      InheritScale: false
  - Entity: 30
    TransformComponent:
      Translation: [50, 0, 0]
      Scale: [2, 2, 2]
    EntityStateComponent:
      VisibleSelf: false
  - Entity: 40
    TransformComponent:
      Translation: [17, 0, 0]
)"};
    };
    for (int i = 0; i < 256; ++i) scene.CreateEntityWithUUID(UUID(1000 + i));
    scene.UpdateWorldTransforms();
    auto before = scene.GetTransformPropagationMetrics();
    Check(stream.Open(world, services, limits), "publication open");
    std::array source{WorldSource{1}};
    stream.Pump(source);
    stream.Pump(source);
    auto leaf = stream.Resolve(88, 10);
    auto single = stream.Resolve(88, 40);
    auto correct = [&] {
        return leaf && single && leaf.GetComponent<TransformComponent>().GetWorldTranslationD().x == 54 &&
            !leaf.GetComponent<EntityStateComponent>().VisibleInHierarchy &&
            single.GetComponent<TransformComponent>().GetWorldTranslationD().x == 17;
    };
    Check(correct(), "publish inherited state and complete ancestor transforms before extraction");
    Check(scene.GetTransformPropagationMetrics().HierarchyRebuilds == before.HierarchyRebuilds,
          "publishing independent groups must not rebuild the entire scene");
    scene.UpdateWorldTransforms();
    Check(correct(), "fixed phase agrees with immediately published transforms");
    auto published = scene.GetTransformPropagationMetrics();
    source[0].Position.x = 1000;
    stream.Pump(source);
    Check(!scene.GetEntityByUUID(UUID(10)) && scene.GetRegistry().view<IDComponent>().size() == 256 &&
          scene.GetTransformPropagationMetrics().HierarchyRebuilds == published.HierarchyRebuilds,
          "retire only the two streamed groups");
    std::cout << "M50 local publication, inherited visibility and transform parity PASS\n";
}

void Host() {
    Scene scene;
    auto& stream = WorldStream::Attach(scene);
    bool render = false;
    WorldServices services{[](auto f) { f(); }, Synthetic};
    services.RenderReady = [&](auto key, auto) { return key == Key(0) || render; };
    Check(stream.Open(Fixture(), services), "host open");
    auto vehicle = stream.SetSource({11, {0,0,0}});
    stream.FixedTick();
    stream.FixedTick();
    Check(stream.Ready(Key(0)), "vehicle support");
    auto dest = stream.RequestDestination(Key(1), 3);
    for (int i = 0; i < 4; ++i) stream.FixedTick();
    Check(stream.Poll(dest) == DestinationState::Failed && stream.Ready(Key(0)), "rollback");
    stream.Release(dest);
    render = true;
    auto next = stream.RequestDestination(Key(1), 20);
    for (int i = 0; i < 6; ++i) stream.FixedTick();
    Check(stream.Poll(next) == DestinationState::Ready, "render receipt");
    stream.SetSource({11, {256,0,0}});
    Check(stream.Planner().Pin(Key(0), next.Id), "external pin matches ticket ID");
    stream.Release(next);
    stream.FixedTick();
    Check(stream.Ready(Key(0)), "external pin survives destination release");
    stream.Planner().Unpin(next.Id);
    stream.FixedTick();
    Check(!stream.Resolve(88, 100) && stream.Ready(Key(1)), "soft link and safe move");
    stream.Release(vehicle);
    stream.Release(vehicle);
    stream.FixedTick();
    Check(stream.Ready(Key(1)), "no camera preserves support");
    auto primary = scene.CreateEntity("Primary");
    primary.AddComponent<TransformComponent>(glm::vec3{0, 2, 0});
    primary.AddComponent<CameraComponent>().Primary = true;
    scene.UpdateWorldTransforms();
    for (int tick = 0; tick < 5; ++tick) stream.FixedTick();
    Check(stream.Ready(Key(0)) && !stream.Ready(Key(1)), "fallback to primary camera");
    auto directed = scene.CreateEntity("Directed");
    directed.AddComponent<TransformComponent>(glm::vec3{256, 2, 0});
    directed.AddComponent<CameraComponent>().Priority = 10;
    scene.UpdateWorldTransforms();
    scene.GetCameraDirector().Evaluate(scene, 1.0f / 60.0f);
    directed.GetComponent<CameraComponent>().Priority = -1;
    Check(scene.GetPrimaryCameraEntity() == primary &&
          scene.GetCameraDirector().GetActiveCameraUUID() == directed.GetComponent<IDComponent>().ID,
          "independent primary and director");
    for (int tick = 0; tick < 5; ++tick) stream.FixedTick();
    Check(!stream.Ready(Key(0)) && stream.Ready(Key(1)), "director precedes fallback");
    WorldRegionEdit edit;
    std::string error;
    std::string text = "Entities:\n  - Entity: 1\n  - Entity: 2\n    Plugin:\n      Label: untouched\n";
    Check(edit.Begin(text, {1}, error) && edit.Apply(edit.Region() + "    TagComponent:\n      Tag: renamed\n",
        {}, error) && edit.Dirty() && edit.Complete().find("untouched") != std::string::npos, "merge");
    Check(!edit.Apply("Entities:\n", {2}, error) && edit.Undo() && edit.Complete() == text, "undo");
    scene.OnRuntimeStop();
    Check(!WorldStream::Get(scene), "play exit");
    std::cout << "M50-18 destination, vehicle, soft links, isolated region PASS\n";
}

void Persistence() {
    auto dir = std::filesystem::temp_directory_path() / ("kite-m50-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    auto file = dir / "save.kws";
    auto world = Fixture();
    world.Cells[0].Key.Layer = 4;
    world.Document.Layers.push_back({4, "Items", true, 0, 1, 0, WorldSavePolicy::Persistent});
    for (auto& c : world.Cells) c.ExpandedBytes = 65536;
    WorldServices services;
    services.Dispatch = [](auto f) { f(); };
    services.Read = [](auto& c, auto, auto) {
        return WorldRead{{}, c.Key.Layer ? "Entities:\n  - Entity: 50\n  - Entity: 100\n" :
                                           "Entities:\n  - Entity: 200\n"};
    };
    std::array sources{WorldSource{1}, WorldSource{2, {256,0,0}}};
    std::string error;
    auto pump = [&](auto& stream) {
        for (int i = 0; i < 8; ++i) stream.Pump(sources);
    };
    {
        Scene scene;
        auto& stream = WorldStream::Attach(scene);
        Check(stream.Open(world, services), "save open");
        pump(stream);
        Check(stream.Ready(Key(0,4)) && stream.Ready(Key(1)), "save ready");
        scene.GetEntityByUUID(UUID(50)).GetComponent<TransformComponent>().SetTranslationD({262.5,0,0});
        scene.GetEntityByUUID(UUID(200)).GetComponent<TagComponent>().Tag = "temporary";
        scene.DestroyEntity(scene.GetEntityByUUID(UUID(100)));
        Check(stream.Transfer(50, Key(1)), "transfer");
        auto original = sources;
        for (auto& source : sources) source.Position.x = -900;
        pump(stream);
        Check(!stream.Planner().Bytes() && !scene.GetEntityByUUID(UUID(50)), "capture on eviction");
        sources = original;
        Check(stream.Save(file, error) && stream.SaveGeneration() == 1, "first generation");
        Check(!stream.Save(file, error, [] { return true; }) && stream.SaveGeneration() == 1, "interruption");
        Check(!stream.Save(file / "bad", error) && stream.SaveGeneration() == 1, "storage failure");
    }
    {
        Scene scene;
        auto& stream = WorldStream::Attach(scene);
        ++world.Revision;
        Check(stream.Open(world, services) && !stream.Restore(file, error), "incompatible revision");
        --world.Revision;
        Check(stream.Open(world, services) && stream.Restore(file, error), "restore");
        pump(stream);
        auto actor = stream.Resolve(88, 50);
        Check(actor && actor.GetComponent<TransformComponent>().GetLocalTranslationD().x == 262.5 &&
              !stream.Resolve(88, 100) && stream.Resolve(88, 200).GetComponent<TagComponent>().Tag != "temporary",
              "move, tombstone, reset");
        Scene concurrent;
        auto& stale = WorldStream::Attach(concurrent);
        Check(stale.Open(world, services) && stale.Restore(file, error), "second reader");
        Check(stream.Save(file, error) && stream.SaveGeneration() == 2, "second generation");
        auto current = SHA256Hasher::ComputeFile(file);
        Check(!stale.Save(file, error) && stale.SaveGeneration() == 1 &&
              current == SHA256Hasher::ComputeFile(file), "stale save conflict");
    }
    std::filesystem::remove(file);
    std::filesystem::remove(dir);
    std::cout << "M50-19 transfer tombstone reset interrupted save and restore PASS\n";
}

void Container() {
    LiveWorldCell cell;
    cell.World = 81;
    cell.Revision = 3;
    cell.Layer = 2;
    cell.Payload.TileX = -1;
    cell.Payload.SceneDeltaText = "Entities:\n  - Entity: 13\n";
    cell.Payload.TerrainTilePaths = {"terrain/one"};
    cell.Payload.FoliageCellPaths = {"grass/two"};
    cell.Payload.EmbeddedSplineUUIDs = {55};
    cell.Dependencies = {"meshes/test"};
    cell.Roots = {13};
    cell.HLODAssetPath = "proxy/one";
    cell.Source = SHA256Hasher::ComputeString(cell.Payload.SceneDeltaText);
    cell.Min[0] = -33.25;
    std::vector<uint8_t> bytes, old;
    std::string error;
    LiveWorldCell out;
    WorldPartitionCellPayload legacy;
    Check(WorldCellContainer::Encode(cell, bytes, error) && WorldCellContainer::Decode(bytes, out, error) &&
        out.Min[0] == cell.Min[0] && out.World == 81 && out.Source == cell.Source &&
        out.Payload.TileX == -1 && out.Payload.EmbeddedSplineUUIDs == cell.Payload.EmbeddedSplineUUIDs &&
        out.Payload.TerrainTilePaths == cell.Payload.TerrainTilePaths && out.HLODAssetPath == cell.HLODAssetPath &&
        out.Dependencies == cell.Dependencies && out.Roots == cell.Roots, "v2 roundtrip");
    Check(WorldPartitionContainer::SerializeCell(cell.Payload, old) &&
        WorldPartitionContainer::DeserializeCell(old, legacy) && !WorldCellContainer::Decode(old, out, error) &&
        !WorldPartitionContainer::DeserializeCell(bytes, legacy), "v1 payload only");
    for (size_t i : {size_t(0), size_t(17), bytes.size()/2})
        Check(!WorldCellContainer::Decode(std::span(bytes).first(i), out, error), "truncated v2");
    SectionedBinaryReader reader;
    Check(reader.Parse(bytes), "v2 table");
    std::vector<SectionedBinaryWriter::SectionInput> sections;
    for (auto& entry : reader.Sections()) {
        std::span<const uint8_t> span;
        Check(reader.ReadSection(entry.SectionFourCC, 2, span) == SectionedBinaryReader::SectionReadStatus::Ok,
              "known sections");
        auto& copy = sections.emplace_back();
        std::copy_n(entry.SectionFourCC, 4, copy.FourCC);
        copy.SchemaVersion = 2;
        copy.Data.assign(span.begin(), span.end());
    }
    sections.push_back({{'T','E','S','T'}, 1, KTDC_SECTION_MANDATORY, {42}});
    auto extend = [&](bool required) {
        sections.back().Flags = required ? KTDC_SECTION_MANDATORY : KTDC_SECTION_OPTIONAL_FALLBACK;
        std::vector<uint8_t> extended;
        Check(SectionedBinaryWriter::Serialize("WPAR", reader.ProductKey(), sections, extended), "extend WPAR");
        return WorldCellContainer::Decode(extended, out, error);
    };
    Check(!extend(true) && extend(false), "unknown mandatory and optional WPAR sections");
    bytes[size_t(reader.FindSection("DATA")->Offset64)] ^= 1;
    Check(!WorldCellContainer::Decode(bytes, out, error) && out.World == 81, "corrupt v2");
    cell.HLODAssetPath = "../bad";
    Check(!WorldCellContainer::Encode(cell, bytes, error), "unsafe path");
    std::cout << "M50-20 WPAR v1/v2 roundtrip and corruption PASS\n";
}

std::string Header(uint64_t world = 88) {
    return "Scene: Fixture\nWorldPartition:\n  Version: 1\n  WorldUUID: " +
        std::to_string(world) + "\n  Enabled: true\n  CellSizeMeters: 256\n"
        "  StreamInRadiusMeters: 130\n  StreamOutRadiusMeters: 175\nEntities:\n";
}

std::string Record(uint64_t id, double x, double z = 0) {
    return "  - Entity: " + std::to_string(id) +
        "\n    TransformComponent:\n      Translation: [" + std::to_string(x) + ", 0, " +
        std::to_string(z) + "]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n";
}

void Builder() {
    auto a = Record(10,-0.25);
    auto b = Record(20,256);
    auto child = Record(5,400) + "    HierarchyComponent:\n      Parent: 10\n";
    auto camera = Record(42,0) + "    CameraComponent:\n      Primary: true\n";
    auto link = Record(43,0) + "    Link:\n      HardTargetUUID: 42\n";
    WorldBuild first, second;
    std::string error;
    Check(WorldPartitionBuilder::Build(Header() + a + b + child + camera + link, first, error), "first cook");
    Check(WorldPartitionBuilder::Build(Header() + link + child + camera + b + a, second, error) &&
          first.Files == second.Files && first.Root == second.Root, "deterministic cook");
    auto& cells = first.Manifest.Cells;
    Check(cells.size() == 2 && cells[0].Key == Key(-1) && cells[1].Key == Key(1) &&
          cells[0].Max.x > 256 && cells[0].Roots == std::vector<uint64_t>{10}, "negative edge and spanning");
    Check(first.Root.find("Entity: 42") != std::string::npos && first.Root.find("Entity: 43") != std::string::npos &&
          first.Root.find("Entity: 5") == std::string::npos, "root promotion");
    Check(WorldPartitionBuilder::Build(Header() + a + child + Record(20,260) + camera + link, second, error) &&
          first.Manifest.Revision != second.Manifest.Revision && first.Files.at(cells[0].Path) == second.Files.at(cells[0].Path) &&
          first.Files.at(cells[1].Path) != second.Files.at(cells[1].Path), "local recook");
    Check(WorldPartitionBuilder::Build(Header(89) + a, second, error) &&
          !second.Files.contains(cells[0].Path), "world scope");
    Check(!WorldPartitionBuilder::Build(Header() + a + a, second, error) &&
          !WorldPartitionBuilder::Build(Header() + link, second, error) &&
          !WorldPartitionBuilder::Build(Header() + a + "    KitePlugin_746573742f41:\n      Schema: 1\n"
          "      Required: true\n      EntityReferences: false\n      Payload: 41\n", second, error), "bad graph");
    const auto prefab = a + "    PrefabInstanceComponent:\n      IsDeltaInstance: false\n"
        "      NodeEntityUUIDMap:\n        - Node: 7\n          Entity: 20\n";
    Check(WorldPartitionBuilder::Build(Header() + prefab + b, second, error) &&
          second.Manifest.Cells.size() == 1 && second.Manifest.Cells.front().Key == Key(-1) &&
          second.Manifest.Cells.front().Max.x == 256, "prefab spans cells without duplicate ownership");
    const auto required = a + "    KitePlugin_746573742f41:\n      Schema: 1\n"
        "      Required: true\n      EntityReferences: false\n      Payload: 41\n";
    Check(WorldPartitionBuilder::Build(Header() + required + b, second, error,
          [](std::string_view type) { return type == "test/A"; }) &&
          second.Root.find("KitePlugin_746573742f41:") != std::string::npos &&
          second.Manifest.Cells.size() == 1, "available required provider remains in root");
    auto bytes = first.Files.at(WorldManifestCodec::Path(88));
    bytes.back() ^= 1;
    WorldManifest invalid;
    Check(!WorldManifestCodec::Decode(std::string(bytes.begin(),bytes.end()), first.Manifest.Document, invalid, error),
          "manifest checksum");
    std::cout << "M50-21 deterministic manifest, signed cells, promotion and graph validation PASS\n";
}

void CookedRecovery() {
    auto dir = std::filesystem::temp_directory_path() / ("kite-cooked-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string passive = "    OptionalDecoration:\n      Label: RetainVisible\n";
    auto first = Record(10,0) + "    TagComponent:\n      Tag: Visible\n" + passive;
    auto unseen = Record(20,256) + "    OptionalDecoration:\n      Label: PreserveMe\n";
    auto full = Header() + first + unseen;
    WorldBuild cooked;
    std::string error;
    Check(WorldPartitionBuilder::Build(full, cooked, error), "two-cell cook");
    // Publish a real world through the Cooker, then interrupt a changed revision
    // after staging. The first package must still mount and boot its original root.
    CookSettings settings;
    settings.ProjectPath = dir / "World.kiteproj";
    settings.AssetDirectory = dir / "assets";
    settings.OutputDirectory = dir / "Export";
    settings.CopyExecutables = settings.IncludeShaders = settings.PrewarmShaders = false;
    settings.CookPhysicsShapes = settings.CookNavMeshes = settings.CookTextures = false;
    settings.EnableDerivedCache = false;
    std::filesystem::create_directory(settings.AssetDirectory);
    const auto scenePath = settings.AssetDirectory / "Start.kitescene";
    Check(FileSystem::WriteTextFileAtomically(settings.ProjectPath,
          "Project:\n  SchemaVersion: 2\n  Name: World\n  StartScene: Start.kitescene\n  AssetDirectory: assets\n") &&
          FileSystem::WriteTextFileAtomically(scenePath, full), "write cook inputs");
    const auto published = ProjectCooker::CookProject(settings);
    Check(published.Success && published.VerifiedPackageIntegrity, published.ErrorMessage.c_str());
    const auto& pak = published.PackagePath;
    const auto packageHash = SHA256Hasher::ComputeFile(pak);
    const auto receiptHash = SHA256Hasher::ComputeFile(published.ReceiptPath);
    Check(FileSystem::WriteTextFileAtomically(scenePath, full + Record(30, 512)), "modify next revision");
    std::atomic_bool cancel{false};
    settings.CancelFlag = &cancel;
    const auto interrupted = ProjectCooker::CookProject(settings, [&](const std::string& stage, float) {
        if (stage == "Writing export receipt...") cancel = true;
    });
    Check(cancel && interrupted.Cancelled && !interrupted.Success &&
          SHA256Hasher::ComputeFile(pak) == packageHash &&
          SHA256Hasher::ComputeFile(published.ReceiptPath) == receiptHash, "cancel retained published generation");
    Check(FileSystem::MountPackage(pak), "mount KTPK");
    FileSystem::SetStrictPackageMode(true);
    {
        std::array source{WorldSource{1}};
        Scene scene;
        const auto root = FileSystem::ReadTextFile("assets/Start.kitescene");
        Check(root == cooked.Root && SceneSerializer(&scene).DeserializeFromString(root), "load prior root");
        WorldServices services{[](auto f) { f(); }, WorldStream::ReadPackage};
        Check(WorldStream::Mount(scene, error, services), "mount partition");
        auto* world = WorldStream::Get(scene);
        Check(world != nullptr, "stream available");
        world->Pump(source);
        world->Pump(source);
        auto old = scene.FindEntityHandleByUUID(UUID(10));
        Check(old != entt::null && !scene.GetEntityByUUID(UUID(20)), "first inventory");
        Check(world->Planner().Pin(Key(0), 44), "pin first");
        source[0].Position.x = 256;
        for (int i = 0; i < 5; ++i) world->Pump(source);
        Check(world->Resolve(88, 10) && world->Resolve(88, 20) && scene.GetRegistry().view<IDComponent>().size() == 2,
              "pin and neighbor");
        world->Planner().Unpin(44);
        world->Pump(source);
        Check(!scene.GetRegistry().valid(old) && !world->Resolve(88,10) && world->Resolve(88,20), "retired handle");
        auto corrupt = cooked.Manifest;
        auto mismatched = corrupt.Cells[0];
        ++mismatched.ContentRevision;
        Check(WorldStream::ReadPackage(mismatched, 88, 1).Failure == WorldFailure::Corrupt &&
              WorldStream::ReadPackage(corrupt.Cells[0], 89, 1).Failure == WorldFailure::Corrupt,
              "wrong content revision or world");
        corrupt.Cells[0].Hash.Bytes[0] ^= 1;
        Check(world->Open(std::move(corrupt), services), "inject hash");
        source[0].Position.x = 0;
        for (int i = 0; i < 4; ++i) world->Pump(source);
        Check(world->Status(Key(0)).Failure == WorldFailure::Corrupt && !world->Planner().Bytes() &&
              !scene.GetRegistry().view<IDComponent>().size(), "corrupt read invisible");
        auto half = cooked.Manifest;
        half.Document.Streaming.RamBudgetBytes = (half.Cells[0].ExpandedBytes + half.Cells[1].ExpandedBytes) / 2;
        auto fit = half.Cells[0].ExpandedBytes <= half.Cells[1].ExpandedBytes ? 0 : 1;
        Check(world->Open(half, services) && world->Planner().Pin(Key(fit), 45), "half budget open");
        for (int i = 0; i < 8; ++i) world->Pump(source);
        source[0].Position.x = 256.0 * (1 - fit);
        auto refused = world->RequestDestination(Key(1-fit), 4);
        for (int i = 0; i < 8; ++i) world->Pump(source);
        Check(world->Poll(refused) == DestinationState::Failed && world->Ready(Key(fit)) &&
              world->Planner().Peak() <= half.Document.Streaming.RamBudgetBytes, "pressure preserves support");
        world->Stop();
        Check(!scene.GetRegistry().view<IDComponent>().size(), "shutdown inventory");
    }
    FileSystem::SetStrictPackageMode(false);
    FileSystem::UnmountPackage();
    auto authored = dir / "source.kitescene", as = dir / "copy.kitescene";
    Check(FileSystem::WriteTextFileAtomically(authored, full), "authoring source");
    Editor::WorldRegionSession ui;
    Check(ui.Open(authored, {10}, error) && !ui.Preview().GetEntityByUUID(UUID(20)), "isolated preview");
    auto original = ui.Preview().GetEntityByUUID(UUID(10));
    original.GetComponent<TagComponent>().Tag = "Changed";
    Check(ui.Commit({}, error) && ui.Dirty(), "commit keyed edits");
    auto play = ui.PlayCopy();
    Check(bool(play), "play copy");
    play->OnRuntimeStart();
    Check(play->IsRuntimeActive(), "start isolated play session");
    play->DestroyEntity(play->GetEntityByUUID(UUID(10)));
    play->OnRuntimeStop();
    Check(!play->IsRuntimeActive() && !WorldStream::Get(*play), "stop isolated play session");
    play.reset();
    Check(original && ui.Dirty() && !ui.SaveAs(authored / "child", error) && ui.Dirty(), "play exit, failed save");
    Check(ui.SaveAs(as, error) && !ui.Dirty(), "partial save as");
    auto saved = FileSystem::ReadTextFile(as);
    Check(saved.find(passive) != std::string::npos && saved.find(unseen) != std::string::npos &&
          saved.find("Changed") != std::string::npos &&
          FileSystem::ReadTextFile(authored) == full, "raw unseen components preserved");
    Check(ui.Undo(error) && ui.Dirty() &&
          ui.Preview().GetEntityByUUID(UUID(10)).GetComponent<TagComponent>().Tag == "Visible", "undo after save");
    Check(FileSystem::WriteTextFileAtomically(as, saved + "# external edit\n") && !ui.SaveAs(as, error) &&
          ui.Dirty(), "external conflict");
    std::filesystem::remove_all(dir);
    std::cout << "M50-23 KTPK inventory, pressure, cancellation, invalidation, save as, play and undo PASS\n";
}

void Traversal() {
    std::string input = Header();
    for (int x = -2; x <= 2; ++x)
        for (int z = -2; z <= 2; ++z)
            input += Record(100 + (x + 2) * 5 + z + 2, x * 256 + 5, z * 256 + 5);
    std::string error;
    WorldBuild cooked;
    Check(WorldPartitionBuilder::Build(input, cooked, error) && cooked.Manifest.Cells.size() == 25, "grid");
    int handles = 0, callbacks = 0, releases = 0;
    uint64_t accepted = 0;
    WorldServices services;
    services.Dispatch = [](auto f) { f(); };
    services.Read = [&](const auto& cell, auto world, auto revision) {
        LiveWorldCell data;
        if (!WorldCellContainer::Decode(cooked.Files.at(cell.Path), data, error) || world != data.World ||
            revision != cooked.Manifest.Revision) return WorldRead{WorldFailure::Corrupt};
        return WorldRead{{}, std::move(data.Payload.SceneDeltaText)};
    };
    services.Prepare = [&](auto, auto, Entity, WorldRelease& release) {
        ++callbacks; ++handles;
        release = [&] { ++releases; --handles; };
        return true;
    };
    services.RenderReady = [&](auto, auto generation) { return generation == accepted; };
    Scene scene;
    auto& stream = WorldStream::Attach(scene);
    Check(stream.Open(cooked.Manifest, services), "route open");
    std::array source{WorldSource{1, {50000,0,0}}};
    uint64_t prior = 0;
    for (int step = 0; step < 50; ++step) {
        int i = step % 25;
        auto key = WorldCellKey{{i/5 - 2, i%5 - 2},0};
        const auto id = uint64_t(100 + i);
        auto ticket = stream.RequestDestination(key, 32);
        for (int tick = 0; tick < 8 && !stream.Ready(key, false); ++tick) stream.Pump(source);
        Check(stream.Ready(key, false) && !stream.Ready(key) &&
              stream.Poll(ticket) == DestinationState::Pending, "delayed representation");
        if (prior) Check(stream.Resolve(88, prior) && handles == 2, "old collision support");
        accepted = stream.Status(key).Generation;
        stream.Pump(source);
        Check(stream.Poll(ticket) == DestinationState::Ready, "generation receipt");
        source[0].Position = {key.Tile.X * 256.0 + 5, 0, key.Tile.Z * 256.0 + 5};
        stream.Release(ticket);
        for (int tick = 0; tick < 3; ++tick) stream.Pump(source);
        Check(stream.Resolve(88,id) && (!prior || !stream.Resolve(88,prior)) &&
              scene.GetRegistry().view<IDComponent>().size() == 1 && handles == 1, "per-step inventory");
        prior = id;
    }
    const WorldCellKey remote{{-2,-2},0};
    std::array pair{source[0], WorldSource{2, {-507,0,-507}}};
    accepted = 0;
    for (int i = 0; i < 6 && !stream.Ready(remote, false); ++i) stream.Pump(pair);
    Check(stream.Ready(remote, false) && stream.Resolve(88, 100) && stream.Resolve(88,prior) &&
          handles == 2, "two distant anchors");
    accepted = stream.Status({{2,2},0}).Generation;
    stream.Pump(source);
    Check(!stream.Resolve(88,100) && stream.Resolve(88,prior) && handles == 1, "remove second anchor");
    auto missing = stream.RequestDestination(Key(0), 4);
    for (int tick = 0; tick < 6; ++tick) stream.Pump(source);
    Check(stream.Poll(missing) == DestinationState::Failed && stream.Resolve(88,prior), "deadline rollback");
    stream.Release(missing);
    stream.Stop();
    Check(callbacks == releases && !handles && !stream.Planner().Bytes() &&
          scene.GetRegistry().view<IDComponent>().empty(), "final inventory");
    std::cout << "M50-24 traversals=2 delayed coverage, teleport rollback, receipts=" << releases << " PASS\n";
}
}

int main() {
    try {
        Log::Init();
        JobSystem::Init(2);
        struct StopJobs { ~StopJobs() { JobSystem::Shutdown(); } } stopJobs;
        Planner();
        Staging();
        Lifecycle();
        LocalPublication();
        Host();
        Persistence();
        Container();
        Builder();
        CookedRecovery();
        Traversal();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[M50] FAIL " << e.what() << '\n';
        return 1;
    }
}
