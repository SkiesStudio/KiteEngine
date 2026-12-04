#include <Kite/FoliageImpostorBaker.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace Kite {
namespace {

struct RasterMesh {
    std::vector<glm::vec3> Positions;
    std::vector<glm::vec3> Normals;
    std::vector<glm::vec4> Colors;
    std::vector<uint32_t> Indices;
};

void AppendProceduralTreeProxy(const std::array<float, 3>& baseColor, RasterMesh& out) {
    auto pushTri = [&](glm::vec3 p0, glm::vec3 p1, glm::vec3 p2, glm::vec4 col) {
        const glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
        const float l = glm::length(n);
        const glm::vec3 nrm = (l > 1e-6f) ? (n / l) : glm::vec3(0.0f, 1.0f, 0.0f);
        const uint32_t baseIdx = static_cast<uint32_t>(out.Positions.size());
        out.Positions.push_back(p0);
        out.Positions.push_back(p1);
        out.Positions.push_back(p2);
        out.Normals.push_back(nrm);
        out.Normals.push_back(nrm);
        out.Normals.push_back(nrm);
        out.Colors.push_back(col);
        out.Colors.push_back(col);
        out.Colors.push_back(col);
        out.Indices.push_back(baseIdx);
        out.Indices.push_back(baseIdx + 1u);
        out.Indices.push_back(baseIdx + 2u);
    };

    // Trunk oct-prism
    const glm::vec4 bark(0.32f, 0.22f, 0.14f, 1.0f);
    constexpr int kTrunkSides = 8;
    const float trunkR = 0.22f;
    for (int i = 0; i < kTrunkSides; ++i) {
        const float a0 = (static_cast<float>(i) / kTrunkSides) * 6.2831853f;
        const float a1 = (static_cast<float>((i + 1) % kTrunkSides) / kTrunkSides) * 6.2831853f;
        const glm::vec3 b0(std::cos(a0) * trunkR, 0.0f, std::sin(a0) * trunkR);
        const glm::vec3 b1(std::cos(a1) * trunkR, 0.0f, std::sin(a1) * trunkR);
        const glm::vec3 t0(std::cos(a0) * trunkR * 0.7f, 1.8f, std::sin(a0) * trunkR * 0.7f);
        const glm::vec3 t1(std::cos(a1) * trunkR * 0.7f, 1.8f, std::sin(a1) * trunkR * 0.7f);
        pushTri(b0, t0, t1, bark);
        pushTri(b0, t1, b1, bark);
    }

    // Dual foliage canopy tiers (icosphere/octahedral cones)
    const glm::vec4 leaf(baseColor[0], baseColor[1], baseColor[2], 1.0f);
    for (int tier = 0; tier < 2; ++tier) {
        const float yBase = (tier == 0) ? 1.2f : 2.1f;
        const float yApex = (tier == 0) ? 3.2f : 4.2f;
        const float rad = (tier == 0) ? 1.45f : 1.05f;
        constexpr int kSegs = 12;
        const glm::vec3 apex(0.0f, yApex, 0.0f);
        const glm::vec3 center(0.0f, yBase, 0.0f);
        for (int i = 0; i < kSegs; ++i) {
            const float a0 = (static_cast<float>(i) / kSegs) * 6.2831853f;
            const float a1 = (static_cast<float>((i + 1) % kSegs) / kSegs) * 6.2831853f;
            const glm::vec3 r0(std::cos(a0) * rad, yBase, std::sin(a0) * rad);
            const glm::vec3 r1(std::cos(a1) * rad, yBase, std::sin(a1) * rad);
            pushTri(r0, apex, r1, leaf);
            pushTri(r1, center, r0, leaf);
        }
    }
}

RasterMesh BuildRasterMesh(const FoliageImpostorBakeRequest& req) {
    RasterMesh mesh;
    const size_t vertCount = req.VerticesXYZ.size() / 3u;
    if (vertCount < 3u || req.Indices.size() < 3u) {
        AppendProceduralTreeProxy(req.BaseColorRGB, mesh);
        return mesh;
    }

    mesh.Positions.resize(vertCount);
    mesh.Normals.assign(vertCount, glm::vec3(0.0f, 1.0f, 0.0f));
    mesh.Colors.assign(vertCount, glm::vec4(req.BaseColorRGB[0], req.BaseColorRGB[1], req.BaseColorRGB[2], 1.0f));
    for (size_t i = 0; i < vertCount; ++i) {
        mesh.Positions[i] = glm::vec3(req.VerticesXYZ[i * 3u], req.VerticesXYZ[i * 3u + 1u], req.VerticesXYZ[i * 3u + 2u]);
        if (req.NormalsXYZ.size() >= (i + 1u) * 3u) {
            const glm::vec3 n(req.NormalsXYZ[i * 3u], req.NormalsXYZ[i * 3u + 1u], req.NormalsXYZ[i * 3u + 2u]);
            const float l = glm::length(n);
            mesh.Normals[i] = (l > 1e-6f) ? (n / l) : glm::vec3(0.0f, 1.0f, 0.0f);
        }
        if (req.ColorsRGBA.size() >= (i + 1u) * 4u) {
            mesh.Colors[i] = glm::vec4(
                req.ColorsRGBA[i * 4u], req.ColorsRGBA[i * 4u + 1u],
                req.ColorsRGBA[i * 4u + 2u], req.ColorsRGBA[i * 4u + 3u]);
        }
    }
    mesh.Indices = req.Indices;
    return mesh;
}

uint8_t FloatToByte01(float v) noexcept {
    return static_cast<uint8_t>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
}

std::vector<uint8_t> EncodeUncompressedTgaRGBA(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> out(18u + static_cast<size_t>(width) * height * 4u, 0u);
    out[2] = 2u; // Uncompressed true-color
    out[12] = static_cast<uint8_t>(width & 0xFFu);
    out[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
    out[14] = static_cast<uint8_t>(height & 0xFFu);
    out[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
    out[16] = 32u;   // Bits per pixel
    out[17] = 0x28u; // Top-left origin + 8-bit alpha
    const size_t pixelCount = static_cast<size_t>(width) * height;
    for (size_t i = 0; i < pixelCount; ++i) {
        out[18u + i * 4u + 0u] = rgba[i * 4u + 2u]; // B
        out[18u + i * 4u + 1u] = rgba[i * 4u + 1u]; // G
        out[18u + i * 4u + 2u] = rgba[i * 4u + 0u]; // R
        out[18u + i * 4u + 3u] = rgba[i * 4u + 3u]; // A
    }
    return out;
}

bool WriteBytesFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& outErr) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        outErr = "IMPOSTOR_IO: failed to open '" + path.string() + "' for writing";
        return false;
    }
    if (!bytes.empty()) {
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    if (!ofs.good()) {
        outErr = "IMPOSTOR_IO: failed while writing '" + path.string() + "'";
        return false;
    }
    return true;
}

} // namespace

glm::vec3 FoliageImpostorBaker::OctahedralHemiDecode(float u, float v) noexcept {
    // Map [0,1]^2 -> [-1,1]^2 rotated diamond (hemi-octahedral upper hemisphere, Y >= 0)
    const float sx = u * 2.0f - 1.0f;
    const float sz = v * 2.0f - 1.0f;
    const float tx = 0.5f * (sx + sz);
    const float tz = 0.5f * (sx - sz);
    const float y = std::max(0.0f, 1.0f - std::abs(tx) - std::abs(tz));
    glm::vec3 dir(tx, y, tz);
    const float len = glm::length(dir);
    return (len > 1e-6f) ? (dir / len) : glm::vec3(0.0f, 1.0f, 0.0f);
}

FoliageImpostorBakeResult FoliageImpostorBaker::BakeToMemory(const FoliageImpostorBakeRequest& request) {
    FoliageImpostorBakeResult result;
    const uint32_t grid = std::clamp(request.GridSize, 2u, 16u);
    const uint32_t tile = std::clamp(request.TileResolution, 16u, 256u);
    const uint32_t atlasW = grid * tile;
    const uint32_t atlasH = grid * tile;
    result.GridSize = grid;
    result.AtlasWidth = atlasW;
    result.AtlasHeight = atlasH;

    const RasterMesh mesh = BuildRasterMesh(request);
    glm::vec3 bMin(std::numeric_limits<float>::max());
    glm::vec3 bMax(std::numeric_limits<float>::lowest());
    for (const auto& p : mesh.Positions) {
        bMin = glm::min(bMin, p);
        bMax = glm::max(bMax, p);
    }
    const glm::vec3 center = 0.5f * (bMin + bMax);
    const float radius = std::max(0.25f, 0.5f * glm::length(bMax - bMin));

    const size_t pixelCount = static_cast<size_t>(atlasW) * atlasH;
    std::vector<uint8_t> albedoRGBA(pixelCount * 4u, 0u);
    std::vector<uint8_t> normalRGBA(pixelCount * 4u, 0u);
    std::vector<uint8_t> depthRGBA(pixelCount * 4u, 0u);
    for (size_t i = 0; i < pixelCount; ++i) {
        normalRGBA[i * 4u + 0u] = 128u;
        normalRGBA[i * 4u + 1u] = 128u;
        normalRGBA[i * 4u + 2u] = 255u;
        normalRGBA[i * 4u + 3u] = 0u;
    }

    std::vector<float> zBuffer(static_cast<size_t>(tile) * tile, std::numeric_limits<float>::infinity());
    const float denomGrid = static_cast<float>(std::max(1u, grid - 1u));

    for (uint32_t ty = 0u; ty < grid; ++ty) {
        for (uint32_t tx = 0u; tx < grid; ++tx) {
            const float u = static_cast<float>(tx) / denomGrid;
            const float v = static_cast<float>(ty) / denomGrid;
            const glm::vec3 viewDir = OctahedralHemiDecode(u, v); // points from target to camera
            const glm::vec3 refUp = (std::abs(viewDir.y) > 0.96f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 right = glm::normalize(glm::cross(refUp, viewDir));
            const glm::vec3 camUp = glm::normalize(glm::cross(viewDir, right));

            std::fill(zBuffer.begin(), zBuffer.end(), std::numeric_limits<float>::infinity());

            const size_t triCount = mesh.Indices.size() / 3u;
            for (size_t ti = 0; ti < triCount; ++ti) {
                const uint32_t i0 = mesh.Indices[ti * 3u + 0u];
                const uint32_t i1 = mesh.Indices[ti * 3u + 1u];
                const uint32_t i2 = mesh.Indices[ti * 3u + 2u];
                if (i0 >= mesh.Positions.size() || i1 >= mesh.Positions.size() || i2 >= mesh.Positions.size()) continue;

                auto toScreen = [&](const glm::vec3& wp, float& outDepth01) -> glm::vec2 {
                    const glm::vec3 rel = wp - center;
                    const float xOrtho = glm::dot(rel, right) / radius;
                    const float yOrtho = glm::dot(rel, camUp) / radius;
                    const float zDepth = radius - glm::dot(rel, viewDir); // front = 0, back = 2*radius
                    outDepth01 = std::clamp(zDepth / (2.0f * radius), 0.0f, 1.0f);
                    const float px = (xOrtho * 0.5f + 0.5f) * static_cast<float>(tile - 1u);
                    const float py = (0.5f - yOrtho * 0.5f) * static_cast<float>(tile - 1u);
                    return glm::vec2(px, py);
                };

                float d0 = 0.0f, d1 = 0.0f, d2 = 0.0f;
                const glm::vec2 s0 = toScreen(mesh.Positions[i0], d0);
                const glm::vec2 s1 = toScreen(mesh.Positions[i1], d1);
                const glm::vec2 s2 = toScreen(mesh.Positions[i2], d2);

                const float area = (s1.x - s0.x) * (s2.y - s0.y) - (s1.y - s0.y) * (s2.x - s0.x);
                if (std::abs(area) < 1e-6f) continue;

                const int32_t minX = std::max(0, static_cast<int32_t>(std::floor(std::min({ s0.x, s1.x, s2.x }))));
                const int32_t maxX = std::min(static_cast<int32_t>(tile) - 1, static_cast<int32_t>(std::ceil(std::max({ s0.x, s1.x, s2.x }))));
                const int32_t minY = std::max(0, static_cast<int32_t>(std::floor(std::min({ s0.y, s1.y, s2.y }))));
                const int32_t maxY = std::min(static_cast<int32_t>(tile) - 1, static_cast<int32_t>(std::ceil(std::max({ s0.y, s1.y, s2.y }))));

                for (int32_t py = minY; py <= maxY; ++py) {
                    for (int32_t px = minX; px <= maxX; ++px) {
                        const glm::vec2 p(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f);
                        float w0 = ((s2.x - s1.x) * (p.y - s1.y) - (s2.y - s1.y) * (p.x - s1.x)) / area;
                        float w1 = ((s0.x - s2.x) * (p.y - s2.y) - (s0.y - s2.y) * (p.x - s2.x)) / area;
                        float w2 = ((s1.x - s0.x) * (p.y - s0.y) - (s1.y - s0.y) * (p.x - s0.x)) / area;
                        if (w0 < -1e-3f || w1 < -1e-3f || w2 < -1e-3f) continue;
                        const float depth = w0 * d0 + w1 * d1 + w2 * d2;
                        const size_t localIdx = static_cast<size_t>(py) * tile + static_cast<size_t>(px);
                        if (depth >= zBuffer[localIdx]) continue;
                        zBuffer[localIdx] = depth;

                        const glm::vec4 col = w0 * mesh.Colors[i0] + w1 * mesh.Colors[i1] + w2 * mesh.Colors[i2];
                        glm::vec3 n = w0 * mesh.Normals[i0] + w1 * mesh.Normals[i1] + w2 * mesh.Normals[i2];
                        const float nl = glm::length(n);
                        n = (nl > 1e-6f) ? (n / nl) : viewDir;

                        const size_t gx = static_cast<size_t>(tx) * tile + static_cast<size_t>(px);
                        const size_t gy = static_cast<size_t>(ty) * tile + static_cast<size_t>(py);
                        const size_t globalIdx = (gy * atlasW + gx) * 4u;

                        albedoRGBA[globalIdx + 0u] = FloatToByte01(col.r);
                        albedoRGBA[globalIdx + 1u] = FloatToByte01(col.g);
                        albedoRGBA[globalIdx + 2u] = FloatToByte01(col.b);
                        albedoRGBA[globalIdx + 3u] = 255u;

                        normalRGBA[globalIdx + 0u] = FloatToByte01(n.x * 0.5f + 0.5f);
                        normalRGBA[globalIdx + 1u] = FloatToByte01(n.y * 0.5f + 0.5f);
                        normalRGBA[globalIdx + 2u] = FloatToByte01(n.z * 0.5f + 0.5f);
                        normalRGBA[globalIdx + 3u] = 255u;

                        const uint8_t dByte = FloatToByte01(depth);
                        depthRGBA[globalIdx + 0u] = dByte;
                        depthRGBA[globalIdx + 1u] = dByte;
                        depthRGBA[globalIdx + 2u] = dByte;
                        depthRGBA[globalIdx + 3u] = 255u;
                    }
                }
            }
        }
    }

    auto cookAtlas = [&](const std::vector<uint8_t>& rgba,
                         const char* usage,
                         const char* compression,
                         const char* suffix,
                         std::vector<uint8_t>& outBytes) -> bool {
        const std::vector<uint8_t> tga = EncodeUncompressedTgaRGBA(atlasW, atlasH, rgba);
        TextureCookRequest treq{};
        treq.AuthoredRef = "impostors/" + request.SpeciesId + suffix;
        treq.UsageTag = usage;
        treq.CompressionHint = compression;
        treq.GenerateMips = true;
        treq.AlphaWeightedMips = true;
        treq.HighQualityBC7 = request.HighQualityBC7;
        treq.Profile = request.Profile;
        treq.SourceUUID = request.SourceUUID;
        const TextureCookResult cres = TextureCooker::CookImageBytes(tga, treq);
        if (!cres.Success || cres.KiteTexBytes.empty()) {
            result.ErrorMessage = cres.ErrorMessage.empty()
                ? ("FoliageImpostorBaker: failed to cook " + treq.AuthoredRef)
                : cres.ErrorMessage;
            return false;
        }
        outBytes = cres.KiteTexBytes;
        return true;
    };

    if (!cookAtlas(albedoRGBA, "Color_sRGB", "BC7", "_albedo.kitetex", result.AlbedoKiteTex) ||
        !cookAtlas(normalRGBA, "NormalMap", "BC5", "_normal.kitetex", result.NormalKiteTex) ||
        !cookAtlas(depthRGBA, "Data_Linear", "BC7", "_depth.kitetex", result.DepthKiteTex)) {
        return result;
    }

    result.Success = true;
    return result;
}

FoliageImpostorBakeResult FoliageImpostorBaker::BakeToFiles(const FoliageImpostorBakeRequest& request,
                                                            const std::filesystem::path& albedoOutPath,
                                                            const std::filesystem::path& normalOutPath,
                                                            const std::filesystem::path& depthOutPath) {
    FoliageImpostorBakeResult res = BakeToMemory(request);
    if (!res.Success) return res;
    if (!WriteBytesFile(albedoOutPath, res.AlbedoKiteTex, res.ErrorMessage) ||
        !WriteBytesFile(normalOutPath, res.NormalKiteTex, res.ErrorMessage) ||
        !WriteBytesFile(depthOutPath, res.DepthKiteTex, res.ErrorMessage)) {
        res.Success = false;
    }
    return res;
}

} // namespace Kite
