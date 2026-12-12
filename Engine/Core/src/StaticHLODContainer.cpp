#include <Kite/StaticHLODContainer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace Kite {
namespace {
    static_assert(std::endian::native == std::endian::little);
    constexpr size_t MaxTriangles = 4000, MaxMembers = 4096;
    struct Writer {
        std::vector<uint8_t> Bytes;
        template<class T> void Add(const T& value) {
            static_assert(std::is_trivially_copyable_v<T>);
            auto p = reinterpret_cast<const uint8_t*>(&value);
            Bytes.insert(Bytes.end(), p, p + sizeof(T));
        }
    };
    struct Reader {
        std::span<const uint8_t> Bytes;
        template<class T> bool Get(T& out) {
            if (Bytes.size() < sizeof(T)) return false;
            std::memcpy(&out, Bytes.data(), sizeof(T));
            Bytes = Bytes.subspan(sizeof(T));
            return true;
        }
    };
    bool Valid(const StaticHLOD& p) {
        if (!p.World || p.Layer > 255 || p.Revision.IsZero() || !std::isfinite(p.ErrorMeters) ||
            p.ErrorMeters < 0 || !std::isfinite(glm::length(p.Origin)) ||
            p.Members.empty() || p.Members.size() > MaxMembers || p.Coverage != p.CoverageKey() ||
            !p.Members.front().Entity || !std::is_sorted(p.Members.begin(), p.Members.end()) ||
            std::adjacent_find(p.Members.begin(), p.Members.end()) != p.Members.end() ||
            p.Indices.empty() || p.Indices.size() % 3 || p.Indices.size() > MaxTriangles * 3 ||
            p.Vertices.empty() || p.Vertices.size() > MaxTriangles * 3) return false;
        for (auto& page : p.Pages) if (page.IsZero() != p.Pages[0].IsZero()) return false;
        auto lo = p.Vertices.front().Position, hi = lo;
        for (const auto& v : p.Vertices) {
            if (!std::isfinite(glm::length(v.Position)) || !std::isfinite(glm::length(v.UV)) ||
                !(std::abs(glm::length(v.Normal) - 1) < 0.001f) ||
                !(std::abs(glm::length(glm::vec3(v.Tangent)) - 1) < 0.001f) ||
                !(std::abs(glm::dot(v.Normal, glm::vec3(v.Tangent))) < 0.001f) ||
                std::abs(v.Tangent.w) != 1) return false;
            lo = glm::min(lo, v.Position);
            hi = glm::max(hi, v.Position);
        }
        for (auto i : p.Indices) if (i >= p.Vertices.size()) return false;
        return lo == p.Min && hi == p.Max;
    }
}

SHA256Digest StaticHLOD::CoverageKey() const {
    SHA256Hasher h;
    h.Update("SHLD/coverage/1");
    h.UpdateU64(World);
    h.UpdateU32(uint32_t(X));
    h.UpdateU32(uint32_t(Z));
    h.UpdateU32(Layer);
    for (auto m : Members) { h.UpdateU64(m.Entity); h.UpdateU32(m.Submesh); }
    return h.Finalize();
}

std::string StaticHLOD::Path() const {
    return "worlds/" + std::to_string(World) + "/hlod/" + Coverage.ToHex() + "_" + Revision.ToHex() + ".kitehlod";
}

std::string StaticHLOD::PagePath(size_t page) const {
    return "worlds/" + std::to_string(World) + "/hlod/" + Pages.at(page).ToHex() + ".kitetex";
}

bool StaticHLODContainer::Encode(const StaticHLOD& p, std::vector<uint8_t>& out, std::string& error) {
    if (!Valid(p)) { error = "Invalid SHLD geometry or ownership"; return false; }
    Writer w;
    w.Add(p.World); w.Add(p.X); w.Add(p.Z); w.Add(p.Layer);
    w.Add(uint32_t(0)); // Tier 0
    w.Add(uint32_t(p.CastShadow));
    w.Add(p.Origin); w.Add(p.Min); w.Add(p.Max); w.Add(p.ErrorMeters);
    w.Add(p.Coverage); w.Add(p.Pages);
    w.Add(uint32_t(p.Members.size())); w.Add(uint32_t(p.Vertices.size())); w.Add(uint32_t(p.Indices.size()));
    for (auto m : p.Members) { w.Add(m.Entity); w.Add(m.Submesh); }
    for (const auto& v : p.Vertices) w.Add(v);
    for (auto i : p.Indices) w.Add(i);
    SectionedBinaryWriter::SectionInput section;
    std::memcpy(section.FourCC, "MESH", 4);
    section.Data = std::move(w.Bytes);
    return SectionedBinaryWriter::Serialize("SHLD", p.Revision, {section}, out, 0, &error);
}

bool StaticHLODContainer::Decode(std::span<const uint8_t> bytes, StaticHLOD& out, std::string& error) {
    SectionedBinaryReader r;
    std::span<const uint8_t> mesh;
    if (bytes.size() > (1u << 20) || !r.Parse(bytes, "SHLD", &error) || r.Sections().size() != 1 ||
        r.Sections()[0].SectionFlags != KTDC_SECTION_MANDATORY || r.Header().Flags ||
        r.ReadSection("MESH", 1, mesh, &error) != SectionedBinaryReader::SectionReadStatus::Ok) {
        error = "Unsupported or corrupt SHLD container";
        return false;
    }
    Reader in{mesh};
    StaticHLOD next;
    next.Revision = r.ProductKey();
    uint32_t tier, shadow, members, vertices, indices;
    auto fail = [&] { error = "Invalid SHLD mesh or coverage"; return false; };
    if (!in.Get(next.World) || !in.Get(next.X) || !in.Get(next.Z) || !in.Get(next.Layer) ||
        !in.Get(tier) || tier || !in.Get(shadow) || shadow > 1 ||
        !in.Get(next.Origin) || !in.Get(next.Min) || !in.Get(next.Max) || !in.Get(next.ErrorMeters) ||
        !in.Get(next.Coverage) || !in.Get(next.Pages) ||
        !in.Get(members) || !in.Get(vertices) || !in.Get(indices) ||
        members > MaxMembers || vertices > 3 * MaxTriangles || indices > 3 * MaxTriangles ||
        in.Bytes.size() != members * 12 + vertices * sizeof(StaticHLODVertex) + indices * 4) return fail();
    next.CastShadow = shadow != 0;
    next.Members.resize(members);
    next.Vertices.resize(vertices);
    next.Indices.resize(indices);
    for (auto& m : next.Members) if (!in.Get(m.Entity) || !in.Get(m.Submesh)) return fail();
    for (auto& v : next.Vertices) if (!in.Get(v)) return fail();
    for (auto& i : next.Indices) if (!in.Get(i)) return fail();
    if (!Valid(next)) return fail();
    out = std::move(next);
    return true;
}
}
