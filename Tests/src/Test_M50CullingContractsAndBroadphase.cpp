#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/WorldPartitionDocument.hpp>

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
}

int main() {
    Kite::RegisterCoreEngineSubsystems();
    std::string error;
    if (!Kite::EngineSubsystemRegistry::Get().InitAll(&error)) {
        std::cerr << error << '\n';
        return 1;
    }
    int result = 0;
    try {
        TestWorldRoundTrip();
        TestLegacyAndInvalidWorlds();
    } catch (const std::exception& e) {
        std::cerr << "[M50] FAIL " << e.what() << '\n';
        result = 1;
    }
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    return result;
}
