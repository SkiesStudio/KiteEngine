#include "WorldPreview.hpp"
#include "WorldRegionSession.hpp"
#include <Kite/WorldCellContainer.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Components.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>
#include <sstream>
#include <chrono>

namespace Kite::Editor {
bool WorldPreview::Start(std::string source, const std::filesystem::path& cacheRoot, bool rebuild) {
    if (Pending) return false;
    Pending = std::make_shared<Build>();
    Pending->Source = SHA256Hasher::ComputeString(source);
    // Passive SceneData still needs an owner boundary. Like export, build on
    // a separate owner thread outside nested scheduler tasks.
    try {
        Job = std::async(std::launch::async,[state = Pending, text = std::move(source), cacheRoot, rebuild]() {
            try {
                if (state->Cancelled) return;
                DerivedCacheStore store(cacheRoot);
                auto start = std::chrono::steady_clock::now();
                state->Success = WorldPartitionBuilder::Build(text,state->Product,state->Error,{},rebuild ? nullptr : &store);
                state->Millis = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                state->Hits = store.GetStats().Hits;
            } catch (const std::exception& e) { state->Error = e.what(); }
        });
    } catch (const std::exception& e) { Pending.reset(); Message = e.what(); return false; }
    Message = "Building world";
    return true;
}

WorldPreview::~WorldPreview() {
    Cancel();
    if (Job.valid()) Job.wait();
}

bool WorldPreview::Finish(std::string_view current, const std::filesystem::path& output) {
    if (!Pending || !Complete()) return false;
    Job.get();
    auto built = std::move(Pending);
    if (built->Cancelled) { Message = "Cancelled. Previous preview retained."; return false; }
    if (built->Source != SHA256Hasher::ComputeString(current)) {
        Message = "The source changed during the build. Rebuild to preview it.";
        return false;
    }
    if (!built->Success) { Message = built->Error; return false; }
    auto scene = std::make_shared<Scene>();
    if (!SceneSerializer(scene.get()).DeserializeFromString(built->Product.Root)) {
        Message = "Cannot open preview root";
        return false;
    }
    auto& stream = WorldStream::Attach(*scene);
    WorldServices services;
    services.Read = [built](auto& spec, uint64_t world, uint64_t revision) {
        LiveWorldCell cell;
        std::string why;
        auto& bytes = built->Product.Files.at(spec.Path);
        if (revision != built->Product.Manifest.Revision || SHA256Hasher::Compute(bytes) != spec.Hash ||
            !WorldCellContainer::Decode(bytes,cell,why) || cell.World != world || cell.Revision != spec.ContentRevision)
            return WorldRead{WorldFailure::Corrupt,{},why};
        WorldRead result{{},std::move(cell.Payload.SceneDeltaText)};
        if (!cell.HLODAssetPath.empty()) {
            auto input = std::make_shared<WorldProxyInput>();
            input->Key = spec.Key;
            input->Mesh = built->Product.Files.at(cell.HLODAssetPath);
            StaticHLOD proxy;
            if (!StaticHLODContainer::Decode(input->Mesh,proxy,why) || proxy.Path() != cell.HLODAssetPath)
                return result;
            for (size_t i=0; i<proxy.Pages.size(); ++i) {
                input->Pages[i] = built->Product.Files.at(proxy.PagePath(i));
                if (SHA256Hasher::Compute(input->Pages[i]) != proxy.Pages[i]) return result;
            }
            result.Proxy = std::move(input);
        }
        return result;
    };
    if (!stream.Open(built->Product.Manifest,services)) { Message = "Cannot admit preview"; return false; }
    // File names include content hashes. Publish the inventory last, so cancellation
    // or failed validation cannot replace the last usable revision.
    std::error_code io;
    std::filesystem::create_directories(output/"objects",io);
    if (io) { Message = io.message(); return false; }
    std::ostringstream index;
    index << "KWP1 " << built->Product.Manifest.Document.WorldUUID << ' ' << built->Product.Manifest.Revision << '\n';
    auto write = [&](const std::string& name, const void* data, size_t size) {
        auto digest = SHA256Hasher::Compute(data,size);
        auto path = output / "objects" / digest.ToHex();
        if ((!std::filesystem::exists(path) || SHA256Hasher::ComputeFile(path) != digest) &&
            !FileSystem::WriteBinaryFileAtomically(path,data,size,&Message)) return false;
        index << digest.ToHex() << ' ' << name << '\n';
        return true;
    };
    auto& root = built->Product.Root;
    if (!write("root.kitescene",root.data(),root.size())) return false;
    for (auto& [name,bytes] : built->Product.Files) if (!write(name,bytes.data(),bytes.size())) return false;
    if (!FileSystem::WriteTextFileAtomically(output/"world.index",index.str(),&Message)) return false;
    Live = std::move(scene);
    Active = std::move(built);
    Pinned.clear();
    Message = "Preview ready";
    return true;
}

void WorldPreview::Pump() {
    auto* stream = Stream();
    if (!stream) return;
    std::array source{WorldSource{1, Streaming ? Position : glm::dvec3(1e15)}};
    auto begin = std::chrono::steady_clock::now();
    stream->Pump(source);
    PumpMs = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
}

bool WorldPreview::Pin(WorldCellKey key, bool enabled) {
    auto* stream = Stream();
    if (!stream) return false;
    if (!enabled) {
        auto it = Pinned.find(key);
        if (it != Pinned.end()) { stream->Planner().Unpin(it->second); Pinned.erase(it); }
    } else if (!Pinned.contains(key)) {
        auto& plan = stream->Planner();
        if (!plan.Find(key)) return false;
        auto remaining = plan.Manifest().Document.Streaming.RamBudgetBytes;
        std::set<std::string> charged;
        auto reserve = [&](WorldCellKey item) {
            const auto& spec = *plan.Find(item);
            if (spec.ExpandedBytes>remaining || spec.Bytes>plan.Limits().WorkerBytes) return false;
            remaining -= spec.ExpandedBytes;
            for (const auto& dep : spec.Dependencies) if (charged.insert(dep.Path).second) {
                if (dep.Bytes>remaining) return false;
                remaining -= dep.Bytes;
            }
            return true;
        };
        bool fits = reserve(key);
        for (auto& [p,id] : Pinned) fits = fits && reserve(p);
        if (!fits || !plan.Pin(key,++Serial)) {
            Message = "Layer disabled or selected region exceeds its CPU budget";
            return false;
        }
        Pinned[key] = Serial;
    }
    return true;
}

void WorldPreview::LoadAll() {
    if (!Active) return;
    auto old = Pinned;
    for (auto& c : Active->Product.Manifest.Cells) {
        if (!Stream()->Planner().Layers().at(c.Key.Layer).Enabled) continue;
        if (!Pin(c.Key,true)) {
            for (auto& item : Active->Product.Manifest.Cells) if (!old.contains(item.Key)) Pin(item.Key,false);
            return;
        }
    }
}

int VerifyWorldPartition(const std::filesystem::path& output) {
    Log::Init();
    JobSystem::Init(4);
    struct Stop { ~Stop() { JobSystem::Shutdown(); } } stop;
    try {
        WorldPreview preview;
        auto check = [&](bool ok,const char* label) {
            if (!ok) throw std::runtime_error(std::string(label) + " " + preview.Message);
        };
        std::string text = "Scene: Preview\nWorldPartition:\n  Version: 1\n  WorldUUID: 88\n"
            "  Enabled: true\n  StreamInRadiusMeters: 130\n  StreamOutRadiusMeters: 175\nEntities:\n";
        for (int id : {1,2})
            text += "  - Entity: " + std::to_string(id) + "\n    TransformComponent:\n      Translation: [" +
                    std::to_string(256*(id-1)) + ", 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                    "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n"
                    "      HLODParticipation: Include\n";
        const auto dir = output / "world";
        std::filesystem::create_directories(dir/"objects");
        auto run = [&](bool full, bool cancel) {
            check(preview.Start(text,output/"cache",full),"start");
            if (cancel) preview.Cancel();
            preview.Job.wait();
            check(preview.Finish(text,dir) != cancel,"publish");
        };
        run(true,false);
        auto first = SHA256Hasher::ComputeFile(dir/"world.index");
        run(false,false);
        run(false,false);
        check(preview.Active->Hits && SHA256Hasher::ComputeFile(dir/"world.index")==first,"no-op");
        WorldBuild independent;
        std::string error;
        check(WorldPartitionBuilder::Build(text,independent,error) && independent.Files == preview.Active->Product.Files &&
              independent.Root == preview.Active->Product.Root,"headless parity");
        text += "  - Entity: 3\n    TransformComponent:\n      Translation: [600, 0, 0]\n";
        run(false,true);
        auto lastGood = preview.Active;
        check(preview.Start(text,output/"cache",false),"start stale build");
        preview.Job.wait();
        check(!preview.Finish(text+"\n",dir) && preview.Active==lastGood,"reject stale result");
        check(preview.Start("malformed",output/"cache",false),"start invalid build");
        preview.Job.wait();
        check(!preview.Finish("malformed",dir) && preview.Active==lastGood,"reject invalid result");
        check(SHA256Hasher::ComputeFile(dir/"world.index")==first,"last good build");
        auto& cells = preview.Active->Product.Manifest.Cells;
        check(cells.size()==2,"cell inventory");
        auto key = cells.front().Key;
        auto& stream = *preview.Stream();
        auto& firstSpec = cells.front();
        WorldPreview limited;
        limited.Live = std::make_shared<Scene>();
        auto tight = preview.Active->Product.Manifest;
        tight.Document.Streaming.RamBudgetBytes = firstSpec.ExpandedBytes;
        WorldServices tightServices;
        tightServices.Read = WorldStream::ReadPackage;
        check(WorldStream::Attach(*limited.Live).Open(std::move(tight),std::move(tightServices)) &&
              !limited.Pin(key,true) && limited.Pinned.empty(),"atlas reservation");
        preview.LoadAll();
        auto settle = [&] {
            for (int i=0;i<6;++i) { preview.Pump(); JobSystem::WaitForAll(); }
        };
        settle();
        check(stream.Ready(key) && stream.Ready(cells.back().Key),"load all");
        preview.Pin(cells.back().Key,false);
        settle();
        check(!stream.Ready(cells.back().Key) && stream.Ready(key),"unload unpinned");
        const auto pinned = stream.Status(key);
        const auto pinnedBytes = stream.Planner().Bytes();
        auto input = stream.ProxyFor(1);
        check(input && input->Generation==pinned.Generation,"generation trace");
        StaticHLOD product;
        std::string decoding;
        check(StaticHLODContainer::Decode(input->Mesh,product,decoding) &&
              product.Members.size()==1 && product.Members.front().Entity==1,"coverage trace");
        check(!stream.Planner().SetLayers({{0,false}}),"pinned layer protection");
        PerspectiveCamera camera;
        camera.SetPositionD({0,0,10});
        SceneExtractionOptions options;
        options.CameraOverride = &camera;
        options.ResolveResources = false;
        auto snapshot = ExtractRenderWorld(*preview.Live,options);
        check(snapshot.Meshes.size()==1 && snapshot.Meshes.front().StableUUID==1,"blocked snapshot trace");
        preview.Pin(key,false);
        check(stream.Planner().SetLayers({{0,false}}),"layer off");
        settle();
        check(!stream.Planner().Bytes(),"drain");
        check(stream.Planner().SetLayers({{0,true}}),"layer on");
        preview.Streaming = true;
        settle();
        check(stream.Ready(key) && !stream.Ready(cells.back().Key),"preview source");
        const auto source = output/"author.kitescene";
        check(FileSystem::WriteTextFileAtomically(source,text),"write authored");
        WorldRegionSession session;
        check(session.Open(source,{1},error),"open region");
        session.Preview().GetEntityByUUID(UUID(1)).GetComponent<TransformComponent>().SetTranslationD({300,0,0});
        check(session.Commit({},error) && session.Dirty() && session.Undo(error) && !session.Dirty(),"undo");
        check(session.Redo(error) && session.Dirty() && session.Undo(error) && !session.Dirty(),"redo");
        check(FileSystem::ReadTextFile(source)==text,"source bytes");
        std::ostringstream trace;
        trace << "world,cell_x,cell_z,layer,generation,entities,reserved_bytes,blocked_operation,reason,index_sha256,"
                 "coverage_sha256,source_uuid,snapshot_uuid,reloaded_generation\n"
              << "88," << key.Tile.X << "," << key.Tile.Z << "," << unsigned(key.Layer) << "," << pinned.Generation
              << "," << pinned.Prepared << "," << pinnedBytes << ",disable_layer,pinned," << first.ToHex() << ","
              << product.Coverage.ToHex() << "," << product.Members.front().Entity << ","
              << snapshot.Meshes.front().StableUUID << "," << stream.Status(key).Generation << "\n";
        check(FileSystem::WriteTextFileAtomically(output/"world.csv",trace.str()),"trace");
        KITE_INFO("WORLD_EDITOR cells=2 cancel=1 cache=1 undo=1 headless_parity=1");
        return 0;
    } catch (const std::exception& e) { KITE_ERROR("World preview verification failed: {0}",e.what()); return 1; }
}
}
