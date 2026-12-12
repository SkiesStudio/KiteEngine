#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/JobSystem.hpp>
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
}

int main(int argc, char** argv) {
    try {
        Log::Init();
        JobSystem::Init(4);
        struct StopJobs { ~StopJobs() { JobSystem::Shutdown(); } } stop;
        Geometry();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[M50] FAIL " << e.what() << '\n';
        return 1;
    }
}
