#include <Kite/WorldStream.hpp>
#include <array>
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
}

int main() {
    try {
        Planner();
        Staging();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[M50] FAIL " << e.what() << '\n';
        return 1;
    }
}
