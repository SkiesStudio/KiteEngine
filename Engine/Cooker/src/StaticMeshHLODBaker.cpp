#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/StaticHLODSimplifier.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/TextureCooker.hpp>
#include <Kite/CookedTexture.hpp>
#include <algorithm>
#include <cstring>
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
    if (p.Members.size() > 256) { error = "Split atlas at 256 surfaces"; return false; }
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

namespace Kite {
namespace {
    // Constant opaque materials use inset tiles. Padding repeats the edge value
    // across the entire tile, including the compressed blocks at its boundary.
    uint32_t GridSide(size_t count) {
        uint32_t side = 1;
        while (side * side < count) side *= 2;
        return side;
    }

    uint8_t Pack(float x, bool srgb = false) {
        if (srgb) x = x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1/2.4f) - 0.055f;
        return uint8_t(std::lround(std::clamp(x, 0.f, 1.f) * 255));
    }

    bool Page(const std::vector<const HLODSource*>& sources, size_t channel,
              std::vector<uint8_t>& out, std::string& error, DerivedCacheStore* cache, bool& reused) {
        constexpr size_t size = 512;
        const auto side = GridSide(sources.size());
        // Feed an in-memory top-left BGRA TGA to the regular texture pipeline.
        std::vector<uint8_t> pixels(18 + size * size * 4);
        pixels[2] = 2; pixels[13] = pixels[15] = 2; pixels[16] = 32; pixels[17] = 40;
        std::vector<std::array<uint8_t,4>> colors;
        for (auto s : sources) {
            const auto c = s->LinearColor;
            if (channel == 0) colors.push_back({Pack(c.b,true), Pack(c.g,true), Pack(c.r,true), 255});
            if (channel == 1) colors.push_back({255,128,128,255});
            if (channel == 2) colors.push_back({Pack(s->Metallic),Pack(s->Roughness),255,255});
        }
        for (size_t y = 0; y < size; ++y) for (size_t x = 0; x < size; ++x) {
            const size_t tile = (y * side / size) * side + x * side / size;
            auto color = colors[std::min(tile,colors.size()-1)];
            std::memcpy(pixels.data() + 18 + (y * size + x) * 4, color.data(), 4);
        }
        TextureCookRequest request;
        request.AuthoredRef = "hlod/atlas_" + std::to_string(channel) + ".tga";
        request.UsageTag = channel == 0 ? "Color_sRGB" : channel == 1 ? "NormalMap" : "Data_Linear";
        request.CompressionHint = channel == 1 ? "BC5" : "BC7";
        request.ProfileHash = DerivedCacheStore::ComputeCookProfileHash(request.Profile);
        const auto digest = SHA256Hasher::Compute(pixels);
        const auto key = TextureCooker::ComputeTextureProductKey(request, digest);
        auto produce = [&](std::vector<uint8_t>& bytes, std::string& why) {
            auto cooked = TextureCooker::CookImageBytes(pixels, request, &digest);
            if (!cooked.Success) { why = cooked.ErrorMessage; return false; }
            bytes = std::move(cooked.KiteTexBytes);
            return true;
        };
        if (!cache) return produce(out,error);
        bool hit = false;
        if (!cache->GetOrBuild(key,"TEX2",produce,out,&hit,&error)) return false;
        reused &= hit;
        return true;
    }
}

bool StaticMeshHLODBaker::Bake(const HLODBakeRequest& req, HLODBakeResult& out, std::string& error,
                               DerivedCacheStore* cache) {
    std::vector<const HLODSource*> sources;
    for (auto& s : req.Sources) if (s.Surface == HLODSurface::Opaque) {
        for (float c : {s.LinearColor.x,s.LinearColor.y,s.LinearColor.z,s.Roughness,s.Metallic})
            if (!(c >= 0 && c <= 1)) { error = "Unsupported PBR value"; return false; }
        sources.push_back(&s);
    }
    std::sort(sources.begin(),sources.end(),[](auto a, auto b) { return a->Member < b->Member; });
    if (sources.empty() || sources.size() > 256) { error = "Expected 1 to 256 eligible surfaces"; return false; }
    HLODBakeResult next;
    auto& p = next.Proxy;
    const auto side = GridSide(sources.size());
    HLODBakeRequest mapped = req;
    // Geometry retains all seam vertices. Each atlas tile has at least an
    // eight-texel gutter even at the maximum number of surfaces.
    SHA256Hasher originalUV;
    for (auto src : sources) for (const auto& v : src->Vertices) originalUV.Update(&v.UV, sizeof(v.UV));
    for (auto& s : mapped.Sources) if (s.Surface == HLODSurface::Opaque) {
        const auto i = std::lower_bound(sources.begin(),sources.end(),s.Member,
            [](auto a, auto b) { return a->Member < b; }) - sources.begin();
        for (auto& v : s.Vertices) {
            if (!std::isfinite(glm::length(v.UV))) { error = "Invalid atlas UV"; return false; }
            auto local = glm::clamp(v.UV, glm::vec2(0), glm::vec2(1));
            v.UV = (glm::vec2(i % side, i / side) + 0.25f + local * 0.5f) / float(side);
        }
    }
    if (!Geometry(mapped,next,error)) return false;
    next.Files.clear();
    next.Reused = cache != nullptr;
    SHA256Hasher hash;
    hash.Update("SHLD/atlas/1");
    hash.Update(p.Revision.Bytes.data(),32);
    hash.Update(originalUV.Finalize().Bytes.data(),32);
    for (size_t i = 0; i < p.Pages.size(); ++i) {
        std::vector<uint8_t> bytes;
        if (!Page(sources,i,bytes,error,cache,next.Reused)) return false;
        p.Pages[i] = SHA256Hasher::Compute(bytes);
        hash.Update(p.Pages[i].Bytes.data(),32);
        next.Files.emplace(p.PagePath(i), std::move(bytes));
    }
    p.Revision = hash.Finalize();
    auto& mesh = next.Files[p.Path()];
    if (cache && cache->TryGet(p.Revision,"SHLD",mesh)) {
        StaticHLOD verified;
        if (!StaticHLODContainer::Decode(mesh,verified,error) || verified.Coverage != p.Coverage ||
            verified.Pages != p.Pages || verified.Revision != p.Revision) { error = "Stale SHLD cache entry"; return false; }
        p = std::move(verified);
    } else {
        next.Reused = false;
        if (!StaticHLODContainer::Encode(p,mesh,error) ||
            (cache && !cache->Put(p.Revision,"SHLD",mesh,&error))) return false;
    }
    out = std::move(next);
    return true;
}
}
