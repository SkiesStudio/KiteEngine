#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/StaticHLODSimplifier.hpp>
#include <algorithm>
#include <cmath>
#include <set>

namespace Kite {
namespace {
    bool Append(const HLODSource& src, StaticHLOD& p, size_t target, float limit, std::string& error) {
        auto fail = [&](const char* why) { error = std::to_string(src.Member.Entity) + ": " + why; return false; };
        if (!target || src.Vertices.empty() || src.Vertices.size() > 4'000'000 ||
            src.Indices.empty() || src.Indices.size() > 12'000'000 || src.Indices.size() % 3)
            return fail("Invalid or oversized source");
        const glm::dmat3 basis(src.Model);
        const auto det = glm::determinant(basis);
        if (!std::isfinite(det) || std::abs(det) < 1e-15 || src.Model[0].w || src.Model[1].w ||
            src.Model[2].w || src.Model[3].w != 1) return fail("Invalid affine transform");
        auto normal = glm::transpose(glm::inverse(basis));
        auto vertices = src.Vertices;
        // Subtract before narrowing. World positions can be many kilometres from the origin.
        auto offset = glm::dvec3(src.Model[3]) - p.Origin;
        for (auto& v : vertices) {
            v.Position = glm::vec3(basis * glm::dvec3(v.Position) + offset);
            auto n = glm::normalize(normal * glm::dvec3(v.Normal));
            auto t = basis * glm::dvec3(v.Tangent);
            v.Normal = glm::vec3(n);
            v.Tangent = glm::vec4(glm::normalize(t - n * glm::dot(t,n)), det < 0 ? -v.Tangent.w : v.Tangent.w);
            if (!std::isfinite(glm::length(v.Position)) || !std::isfinite(glm::length(v.Normal)) ||
                !std::isfinite(glm::length(v.Tangent)) || !std::isfinite(glm::length(v.UV)) || std::abs(v.Tangent.w) != 1)
                return fail("Non-finite or degenerate vertex frame");
        }
        auto indices = src.Indices;
        for (auto i : indices) if (i >= vertices.size()) return fail("Bad index");
        for (size_t i = 0; i < indices.size(); i += 3) {
            if (det < 0) std::swap(indices[i+1], indices[i+2]);
            const auto a = vertices[indices[i]].Position;
            const auto b = vertices[indices[i+1]].Position;
            const auto c = vertices[indices[i+2]].Position;
            if (!(glm::length(glm::cross(b-a,c-a)) > 0)) return fail("Degenerate triangle");
        }
        if (indices.size() > 3 * target) {
            std::vector<uint32_t> reduced;
            float metric = 0;
            size_t count = SimplifyStaticHLOD(vertices, indices, target, limit, reduced, metric);
            if (!count || count > 3 * target || !(metric <= limit)) return fail("Split group to preserve borders or error bound");
            reduced.resize(count);
            indices.swap(reduced);
            p.ErrorMeters = std::max(p.ErrorMeters, metric);
        }
        std::vector<uint32_t> remap(vertices.size(), UINT32_MAX);
        for (auto i : indices) {
            if (remap[i] == UINT32_MAX) {
                auto& v = vertices[i];
                if (p.Vertices.empty()) p.Min = p.Max = v.Position;
                p.Min = glm::min(p.Min, v.Position);
                p.Max = glm::max(p.Max, v.Position);
                remap[i] = uint32_t(p.Vertices.size());
                p.Vertices.push_back(v);
            }
            p.Indices.push_back(remap[i]);
        }
        return true;
    }
}

bool StaticMeshHLODBaker::Geometry(const HLODBakeRequest& req, HLODBakeResult& out, std::string& error) {
    if (!req.MaxTriangles || req.MaxTriangles > 4000 || !(req.SwitchMeters > 0) ||
        !(req.FocalPixels > 0) || !std::isfinite(req.SwitchMeters + req.FocalPixels)) {
        error = "Invalid proxy limits";
        return false;
    }
    HLODBakeResult next;
    auto& p = next.Proxy;
    p.World = req.World; p.X = req.X; p.Z = req.Z; p.Layer = req.Layer; p.Origin = req.Origin;
    std::map<StaticHLODMember, const HLODSource*> ordered;
    for (const auto& s : req.Sources) {
        if (!s.Member.Entity || !ordered.emplace(s.Member, &s).second) { error = "Invalid or repeated owner"; return false; }
    }
    size_t total = 0;
    for (auto [member,s] : ordered) {
        if (s->Surface != HLODSurface::Opaque) { next.Excluded.emplace(member, s->Surface); continue; }
        if (!p.Members.empty() && s->CastShadow != p.CastShadow) { error = "Split shadow policies"; return false; }
        p.CastShadow = s->CastShadow;
        p.Members.push_back(member);
        total += s->Indices.size() / 3;
    }
    if (p.Members.empty() || p.Members.size() > req.MaxTriangles || !total) {
        error = "No viable static coverage";
        return false;
    }
    p.Coverage = p.CoverageKey();
    SHA256Hasher hash;
    hash.Update("StaticMeshHLOD/1");
    hash.Update(p.Coverage.Bytes.data(), 32);
    hash.UpdateU32(req.MaxTriangles); hash.UpdateU32(p.CastShadow);
    hash.Update(&req.SwitchMeters, sizeof(float)); hash.Update(&req.FocalPixels, sizeof(float));
    hash.Update(&req.Origin, sizeof(req.Origin));
    size_t budget = req.MaxTriangles, remaining = p.Members.size();
    for (auto member : p.Members) {
        auto& s = *ordered.at(member);
        size_t triangles = s.Indices.size() / 3;
        if (!triangles) { error = "Empty member"; return false; }
        --remaining;
        auto target = std::clamp(triangles * budget / total, size_t(1), budget - remaining);
        if (!Append(s, p, target, 2 * req.SwitchMeters / req.FocalPixels, error)) return false;
        total -= triangles;
        budget -= std::min(target, triangles);
        hash.UpdateU64(s.Vertices.size()); hash.UpdateU64(s.Indices.size());
        hash.Update(s.Vertices.data(), s.Vertices.size() * sizeof(StaticHLODVertex));
        hash.Update(s.Indices.data(), s.Indices.size() * sizeof(uint32_t));
        hash.Update(&s.Model, sizeof(s.Model));
        hash.Update(&s.LinearColor, sizeof(s.LinearColor));
        hash.Update(&s.Roughness, sizeof(float)); hash.Update(&s.Metallic, sizeof(float));
        hash.Update(s.MaterialRevision.Bytes.data(), 32);
    }
    p.Revision = hash.Finalize();
    if (!StaticHLODContainer::Encode(p, next.Files[p.Path()], error)) return false;
    out = std::move(next);
    return true;
}
}
