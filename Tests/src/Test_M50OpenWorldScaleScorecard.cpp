#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/WorldHLOD.hpp>
#include <Kite/RenderSnapshotQueue.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/CookedTexture.hpp>
#include <chrono>
#include <Kite/Log.hpp>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace Kite;

namespace {
void Check(bool pass, const std::string& why) {
    if (!pass) throw std::runtime_error(why);
}

HLODBakeRequest District() {
    HLODBakeRequest req;
    req.World = 88;
    req.Origin = {1e9, 0, -1e9};
    for (uint64_t i = 0; i < 4; ++i) {
        HLODSource s;
        s.Member = {10 + i, 0};
        s.Surface = i == 3 ? HLODSurface::Terrain : i == 2 ? HLODSurface::Interactive : HLODSurface::Opaque;
        s.Model[0][0] = i ? -1 : 1;
        s.Model[3] = glm::dvec4(req.Origin + glm::dvec3(i ? 2.125 : 0.125,0,0),1);
        s.LinearColor = i ? glm::vec3(0.25f,0.5f,0.75f) : glm::vec3(0.8f,0.2f,0.1f);
        for (int k = 0; k < 4; ++k) {
            StaticHLODVertex v;
            v.UV = glm::vec2(k%2,k/2);
            v.Position = glm::vec3(v.UV,0);
            s.Vertices.push_back(v);
        }
        s.Indices = {0,1,2,2,1,3};
        req.Sources.push_back(std::move(s));
    }
    return req;
}

void Geometry() {
    auto req = District();
    HLODBakeResult a, b;
    std::string error;
    Check(StaticMeshHLODBaker::Geometry(req, a, error), error);
    std::reverse(req.Sources.begin(), req.Sources.end());
    Check(StaticMeshHLODBaker::Geometry(req, b, error) && a.Files == b.Files, "enumeration changed bytes");
    auto& bytes = a.Files.at(a.Proxy.Path());
    StaticHLOD p;
    Check(StaticHLODContainer::Decode(bytes, p, error), error);
    Check(p.Members == std::vector<StaticHLODMember>{{10,0},{11,0}} && a.Excluded.size() == 2, "coverage");
    Check(p.Min.x == 0.125f && p.Max.x == 2.125f && p.Vertices.size() == 8, "precision or border");
    for (size_t i = 0; i < p.Indices.size(); i += 3) {
        auto& v = p.Vertices[p.Indices[i]];
        auto b = p.Vertices[p.Indices[i+1]].Position;
        auto c = p.Vertices[p.Indices[i+2]].Position;
        Check(glm::dot(v.Normal, glm::cross(b-v.Position,c-v.Position)) > 0 &&
              v.Tangent.w == (i < 6 ? 1.f : -1.f), "mirrored frame");
    }
    SectionedBinaryReader reader;
    Check(!reader.Parse(bytes,"HLOD") && reader.Parse(bytes,"SHLD"), "terrain type separation");
    std::span<const uint8_t> mesh;
    Check(reader.ReadSection("MESH",1,mesh) == SectionedBinaryReader::SectionReadStatus::Ok, "mesh section");
    SectionedBinaryWriter::SectionInput section;
    std::memcpy(section.FourCC, "MESH", 4);
    section.Data.assign(mesh.begin(), mesh.end());
    section.SchemaVersion = 2;
    std::vector<uint8_t> invalid;
    for (auto domain : {"SHLD","HLOD"})
        Check(SectionedBinaryWriter::Serialize(domain,p.Revision,{section},invalid) &&
              !StaticHLODContainer::Decode(invalid,p,error), "unsupported type or schema");
    bytes[reader.Sections().front().Offset64 + mesh.size() - 1] ^= 1;
    Check(!StaticHLODContainer::Decode(bytes,p,error) && p.Coverage == a.Proxy.Coverage, "corrupt geometry");
    req.MaxTriangles = 2;
    Check(!StaticMeshHLODBaker::Geometry(req,b,error), "locked borders must not disappear");
    req.MaxTriangles = 4000;
    req.Sources.push_back(req.Sources.back());
    Check(!StaticMeshHLODBaker::Geometry(req,b,error), "duplicate ownership");
    std::cout << "M50-25 SHLD mirrored geometry, borders, coverage and exclusions PASS\n";
}

HLODBakeResult Atlas() {
    auto req = District();
    const auto temp = std::filesystem::temp_directory_path() / ("kite-shld-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    DerivedCacheStore cache(temp);
    HLODBakeResult first, again;
    std::string error;
    Check(StaticMeshHLODBaker::Bake(req,first,error,&cache),error);
    Check(!first.Reused && first.Files.size() == 4, "missing page");
    for (size_t i = 0; i < 3; ++i) {
        auto& bytes = first.Files.at(first.Proxy.PagePath(i));
        std::shared_ptr<DecodedImage> image;
        auto expected = i == 0 ? CookedPixelFormat::BC7_SRGB :
                        i == 1 ? CookedPixelFormat::BC5_UNORM : CookedPixelFormat::BC7_UNORM;
        Check(SHA256Hasher::Compute(bytes) == first.Proxy.Pages[i] &&
              CookedTextureCodec::Deserialize(bytes,image,&error) && image->Format == expected &&
              image->Mips.size() == 10 && image->Mips[0].Width == 512, "atlas mips and color space");
    }
    std::swap(req.Sources[0],req.Sources[1]);
    Check(StaticMeshHLODBaker::Bake(req,again,error,&cache),error);
    Check(again.Reused && again.Files == first.Files, "no-op reuse");
    req.Sources[0].Model[3].z -= 0.25;
    Check(StaticMeshHLODBaker::Bake(req,again,error,&cache) && !again.Reused &&
          again.Proxy.Coverage == first.Proxy.Coverage && again.Proxy.Revision != first.Proxy.Revision &&
          again.Proxy.Pages == first.Proxy.Pages, "transform invalidation");
    auto prior = again.Proxy;
    req.Sources[0].LinearColor.x += 0.15f;
    Check(StaticMeshHLODBaker::Bake(req,again,error,&cache) && !again.Reused &&
          again.Proxy.Pages[0] != prior.Pages[0] && again.Proxy.Pages[1] == prior.Pages[1] &&
          again.Proxy.Pages[2] == prior.Pages[2], "material invalidation");
    prior = again.Proxy;
    req.Sources[0].Vertices[0].Position.z += 0.125f;
    Check(StaticMeshHLODBaker::Bake(req,again,error,&cache) && !again.Reused &&
          again.Proxy.Revision != prior.Revision && again.Proxy.Pages == prior.Pages, "mesh invalidation");
    std::filesystem::remove_all(temp);
    std::cout << "M50-26 BC7/BC5 pages, mips, cache and invalidation PASS\n";
    return first;
}
void Snapshots() {
    auto state = std::make_shared<WorldHLODState>();
    Check(!state->Select(300,230,260,500,false,true) &&
          !state->Select(240,230,260,500,true,true) &&
          state->Select(300,230,260,500,true,true), "delay and approach");
    RenderSnapshotQueue queue(1);
    RenderSnapshotTicket first, dropped;
    auto asset = std::make_shared<int>(23);
    std::weak_ptr<int> lease = asset;
    first.ProtectedRequest = true;
    first.LeaseAnchor = std::move(asset);
    TrackWorldCoverage(first.World,state,true);
    TrackWorldCoverage(dropped.World,state,false);
    Check(queue.Push(std::move(first)) == RenderSnapshotPushResult::Accepted &&
          queue.Push(std::move(dropped)) == RenderSnapshotPushResult::RejectedFull &&
          !state->Proxy() && !lease.expired(), "queue rejection");
    auto accepted = queue.Pop();
    Check(bool(accepted) && !state->Proxy(), "pop is not submission");
    accepted->World.CoverageReceipt->Accept();
    Check(state->Proxy() && state->Select(240,230,260,500,true,true) &&
          !state->Select(220,230,260,500,true,true) && state->Select(220,230,260,500,true,false) &&
          !state->Select(600,230,260,500,true,true), "hysteresis and draw limit");
    RenderWorld reverse;
    TrackWorldCoverage(reverse,state,false);
    reverse.CoverageReceipt->Accept();
    accepted->World.CoverageReceipt->Accept();
    Check(!state->Proxy() && !lease.expired(), "out-of-order retirement");
    accepted.reset();
    Check(lease.expired(), "release old frame lease");
    state.reset();
    reverse.CoverageReceipt->Accept();
    std::cout << "M50-27 rejection, delayed coverage, hysteresis, stale receipt and leases PASS\n";
}
}

WorldBuild BuildHLODTestWorld() {
    std::string text = "Scene: District\nWorldPartition:\n  Version: 1\n  WorldUUID: 88\n  Enabled: true\nEntities:\n";
    for (int i=1; i<=2; ++i)
        text += "  - Entity: " + std::to_string(i) +
            "\n    TransformComponent:\n      Translation: [" + std::to_string(i*2) +
            ", 0, 0]\n      Scale: [1, 1, 1]\n      Rotation: [1, 0, 0, 0]\n"
            "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n"
            "      Color1: [0.25, 0.5, 0.75, 1]\n      HLODParticipation: Include\n";
    WorldBuild built;
    std::string error;
    Check(WorldPartitionBuilder::Build(text,built,error),error);
    Check(built.Manifest.Cells.size() == 1 && built.Manifest.Cells.front().Dependencies.size() == 4,
          "expected three pages and one static geometry dependency");
    LiveWorldCell cell;
    Check(WorldCellContainer::Decode(built.Files.at(built.Manifest.Cells.front().Path),cell,error) &&
          !cell.HLODAssetPath.empty() && built.Files.contains(cell.HLODAssetPath),"cell HLOD path");
    return built;
}

void CheckProxyGPU(std::string_view backend, const HLODBakeRequest&, const HLODBakeResult&);

int RunWorldTrial(int argc, char** argv);

int main(int argc, char** argv) {
    try {
        Log::Init();
        JobSystem::Init(4);
        struct StopJobs { ~StopJobs() { JobSystem::Shutdown(); } } stop;
        if (argc>3) return RunWorldTrial(argc,argv);
        Geometry();
        auto product = Atlas();
        Snapshots();
        BuildHLODTestWorld();
        if (argc == 3 && std::string_view(argv[1]) == "--gpu") {
            auto district = District();
            for (auto& s : district.Sources) {
                s.Model[3] = glm::dvec4(district.Origin + 64.0 * (glm::dvec3(s.Model[3]) - district.Origin),1);
                for (int i = 0; i < 3; ++i) s.Model[i] *= 64;
            }
            std::string error;
            Check(StaticMeshHLODBaker::Bake(district,product,error),error);
            CheckProxyGPU(argv[2],district,product);
        } else Check(argc == 1,"unsupported arguments");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[M50] FAIL " << e.what() << '\n';
        return 1;
    }
}
