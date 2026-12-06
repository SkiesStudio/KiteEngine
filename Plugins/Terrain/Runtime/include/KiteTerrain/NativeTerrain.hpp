#pragma once
#include <KiteTerrain/TerrainLayerStack.hpp>
#include <KiteTerrain/TerrainSplatPool.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace KiteTerrain {

struct TerrainLayerInfo {
    std::string Name = "Default";
    std::string AlbedoPath;
    std::string NormalPath;
    std::string ORMPath;
    std::string SurfaceTag = "Terrain";
    float TilingScale = 0.25f;
    float RoughnessScale = 1.0f;
    float MetallicScale = 0.0f;
    std::array<float, 3> GroundAlbedoRGB{0.38f, 0.52f, 0.28f};
    float SlopeMinDeg = 0.0f;
    float SlopeMaxDeg = 90.0f;
    float HeightMin = -10000.0f;
    float HeightMax = 10000.0f;
};

struct TerrainChunkRuntimeState {
    std::vector<std::uint8_t> Splat0RGBA; // Layers 0..3 (SplatRes * SplatRes * 4)
    std::vector<std::uint8_t> Splat1RGBA; // Layers 4..7 (SplatRes * SplatRes * 4)
    std::uint64_t RenderProxyId = 0u;
    std::uint64_t PhysicsBodyId = 0u;
    bool PhysicsIsMesh = false;
    bool PhysicsHasHoles = false;
    std::uint32_t DirtyFlags = 0x3Fu; // bits 0..2: render heights/holes/splats, bits 3..5: physics heights/holes/splats
};

namespace detail {

inline std::string EncodeHexToken(std::string_view text) {
    if (text.empty()) return "-";
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = "h:";
    out.reserve(2u + text.size() * 2u);
    for (unsigned char c : text) {
        out.push_back(kHex[(c >> 4u) & 0xFu]);
        out.push_back(kHex[c & 0xFu]);
    }
    return out;
}

inline bool DecodeHexToken(std::string_view token, std::string& outText) {
    outText.clear();
    if (token == "-") return true;
    if (token.size() < 2u || token[0] != 'h' || token[1] != ':' || ((token.size() - 2u) % 2u) != 0u) {
        return false;
    }
    auto nibble = [](char c, std::uint8_t& val) -> bool {
        if (c >= '0' && c <= '9') { val = static_cast<std::uint8_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { val = static_cast<std::uint8_t>(10 + c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { val = static_cast<std::uint8_t>(10 + c - 'A'); return true; }
        return false;
    };
    outText.reserve((token.size() - 2u) / 2u);
    for (std::size_t i = 2u; i < token.size(); i += 2u) {
        std::uint8_t hi = 0u, lo = 0u;
        if (!nibble(token[i], hi) || !nibble(token[i + 1u], lo)) return false;
        outText.push_back(static_cast<char>((hi << 4u) | lo));
    }
    return true;
}

} // namespace detail

struct ProceduralTerrainConfig {
    bool Enabled = false;
    std::uint64_t Seed = 1337ull;
    float BaseElevation = 0.0f;
    float Amplitude = 80.0f;
    float Frequency = 0.0025f;
    std::uint32_t Octaves = 5u;
    float Lacunarity = 2.0f;
    float Persistence = 0.5f;
    float MountainRidgeWeight = 0.35f;
};

struct TerrainWorldGridConfig {
    std::uint32_t TileVertsPerSide = 129u;
    std::uint32_t ChunkSize = 33u;
    std::uint32_t SplatResPerChunk = 32u;
    float Spacing = 2.0f;
    double WorldOriginX = 0.0;
    double WorldOriginZ = 0.0;
    ProceduralTerrainConfig Procedural{};
};

// DLL-owned terrain component state. Compact v2 metadata (< 2 KB) is serialized
// inline in scene files while bulky chunk height/hole/splat arrays live in KTDC TERR.
struct NativeTerrain {
    std::uint32_t Width = 129u;
    std::uint32_t Depth = 129u;
    std::uint32_t ChunkSize = 33u;
    std::uint32_t SplatResolutionPerChunk = 32u;
    float Spacing = 2.0f;
    float Elevation = 0.0f;
    float MinHeight = 0.0f;
    float MaxHeight = 60.0f;
    float Friction = 0.85f;
    float Restitution = 0.05f;
    std::string SurfaceTag = "Terrain";
    std::string AssetPath;
    std::string DataPath;
    std::string MaterialPath;
    std::vector<TerrainLayerInfo> Layers{TerrainLayerInfo{}};

    // M34 World Streaming configuration (serialized inline as optional trailing token when enabled)
    bool EnableStreaming = false;
    float StreamInRadius = 512.0f;
    float StreamOutRadius = 640.0f;
    std::uint64_t StreamRamBudgetBytes = 64ull * 1024ull * 1024ull;
    std::uint64_t StreamVramBudgetBytes = 64ull * 1024ull * 1024ull;
    std::uint32_t StreamMaxConcurrentLoads = 4u;
    TerrainWorldGridConfig WorldGridConfig{};

    // Runtime arrays (populated via KTDC load, v1 migration, or heightmap import)
    std::vector<float> Heights = std::vector<float>(std::size_t(129u) * 129u, 0.0f);
    std::vector<std::uint8_t> HoleQuads = std::vector<std::uint8_t>(std::size_t(128u) * 128u, 0u);
    std::vector<TerrainChunkRuntimeState> Chunks;
    TerrainLayerStack LayerStack;
    std::vector<std::uint8_t> ErosionFlowMask;
    std::vector<std::uint8_t> ErosionDepositionMask;

    // Transient runtime/ownership handles (never serialized)
    bool Running = false;
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint64_t AlbedoArrayTexId = 0u;
    std::uint64_t NormalArrayTexId = 0u;
    std::uint64_t ORMArrayTexId = 0u;
    std::uint64_t Splat0ArrayTexId = 0u;
    std::uint64_t Splat1ArrayTexId = 0u;
    TerrainSplatPool SplatPool;
    bool MaterialArraysDirty = true;
    bool SplatsDirty = true;
    bool ErosionPending = false;
    bool HasUnbakedRuntimeEdits = false;
    std::uint64_t CookedPhysicsBodyId = 0u;

    std::uint32_t ChunksX() const noexcept {
        const std::uint32_t step = (ChunkSize > 1u) ? (ChunkSize - 1u) : 1u;
        return (Width <= 1u) ? 0u : ((Width - 2u) / step + 1u);
    }

    std::uint32_t ChunksZ() const noexcept {
        const std::uint32_t step = (ChunkSize > 1u) ? (ChunkSize - 1u) : 1u;
        return (Depth <= 1u) ? 0u : ((Depth - 2u) / step + 1u);
    }

    std::uint32_t ChunkCount() const noexcept {
        return ChunksX() * ChunksZ();
    }

    void EnsureRuntimeStorage(bool resetData = false) {
        if (ChunkSize != 33u && ChunkSize != 65u) ChunkSize = 33u;
        if (SplatResolutionPerChunk == 0u || SplatResolutionPerChunk > 512u) SplatResolutionPerChunk = 32u;
        if (Layers.empty()) Layers.push_back(TerrainLayerInfo{});
        if (Layers.size() > 8u) Layers.resize(8u);

        const std::uint32_t totalChunks = ChunkCount();
        if (EnableStreaming) {
            // Keep large worlds O(1) idle in memory; resident chunks hold their own payloads in TerrainStreamPager.
            if (resetData) {
                Heights.clear();
                HoleQuads.clear();
                LayerStack.Clear();
                ErosionFlowMask.clear();
                ErosionDepositionMask.clear();
            }
            if (Chunks.size() != totalChunks) {
                Chunks.resize(totalChunks);
                for (auto& c : Chunks) {
                    c.Splat0RGBA.clear();
                    c.Splat1RGBA.clear();
                    c.DirtyFlags = 0u;
                }
            }
            return;
        }

        const std::size_t vertCount = static_cast<std::size_t>(Width) * Depth;
        const std::size_t quadCount = (Width > 1u && Depth > 1u)
            ? static_cast<std::size_t>(Width - 1u) * (Depth - 1u)
            : 0u;
        if (resetData || Heights.size() != vertCount) {
            Heights.assign(vertCount, 0.0f);
            if (resetData) {
                LayerStack.Clear();
                ErosionFlowMask.clear();
                ErosionDepositionMask.clear();
            }
        }
        if (resetData || HoleQuads.size() != quadCount) {
            HoleQuads.assign(quadCount, 0u);
        }

        const std::size_t splatBytes = static_cast<std::size_t>(SplatResolutionPerChunk) * SplatResolutionPerChunk * 4u;
        if (resetData || Chunks.size() != totalChunks) {
            Chunks.resize(totalChunks);
            for (auto& c : Chunks) {
                if (resetData || c.Splat0RGBA.size() != splatBytes) {
                    c.Splat0RGBA.assign(splatBytes, 0u);
                    for (std::size_t p = 0u; p < splatBytes; p += 4u) {
                        c.Splat0RGBA[p] = 255u;
                    }
                }
                if (resetData || c.Splat1RGBA.size() != splatBytes) {
                    c.Splat1RGBA.assign(splatBytes, 0u);
                }
                c.DirtyFlags = 0x3Fu;
            }
        } else {
            for (auto& c : Chunks) {
                if (c.Splat0RGBA.size() != splatBytes) {
                    c.Splat0RGBA.assign(splatBytes, 0u);
                    for (std::size_t p = 0u; p < splatBytes; p += 4u) {
                        c.Splat0RGBA[p] = 255u;
                    }
                    c.DirtyFlags |= 0x24u;
                }
                if (c.Splat1RGBA.size() != splatBytes) {
                    c.Splat1RGBA.assign(splatBytes, 0u);
                    c.DirtyFlags |= 0x24u;
                }
            }
        }
    }

    bool Valid() const {
        if (Width < 2u || Depth < 2u || Width > 8192u || Depth > 8192u) return false;
        if (ChunkSize != 33u && ChunkSize != 65u) return false;
        if (SplatResolutionPerChunk == 0u || SplatResolutionPerChunk > 512u) return false;
        if (!std::isfinite(Spacing) || Spacing < 0.001f || Spacing > 10000.0f) return false;
        if (!std::isfinite(Elevation) || std::abs(Elevation) > 1000000.0f) return false;
        if (!std::isfinite(MinHeight) || !std::isfinite(MaxHeight) || MaxHeight < MinHeight) return false;
        if (!std::isfinite(Friction) || Friction < 0.0f || !std::isfinite(Restitution) || Restitution < 0.0f || Restitution > 1.0f) return false;
        if (Layers.empty() || Layers.size() > 8u) return false;
        const std::size_t expectedVerts = static_cast<std::size_t>(Width) * Depth;
        if (!Heights.empty() && Heights.size() != expectedVerts) return false;
        for (float v : Heights) {
            if (!std::isfinite(v) || std::abs(v) > 1000000.0f) return false;
        }
        return true;
    }

    void MarkAllChunksDirty(std::uint32_t mask = 0x7u) {
        const std::uint32_t combined = (mask & 0x7u) | ((mask & 0x7u) << 3u);
        for (auto& c : Chunks) c.DirtyFlags |= combined;
        if (mask & 0x4u) SplatsDirty = true;
    }

    bool Read(const std::string& text) {
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        std::string tag;
        if (!(in >> tag)) return false;

        if (tag == "terrain-native-v1") {
            NativeTerrain parsed;
            if (!(in >> parsed.Width >> parsed.Depth >> parsed.Spacing >> parsed.Elevation >> parsed.Friction >> parsed.Restitution) ||
                parsed.Width < 2u || parsed.Depth < 2u || parsed.Width > 8192u || parsed.Depth > 8192u) {
                return false;
            }
            parsed.ChunkSize = 33u;
            parsed.Heights.resize(static_cast<std::size_t>(parsed.Width) * parsed.Depth);
            float hMin = 1e20f, hMax = -1e20f;
            for (auto& v : parsed.Heights) {
                if (!(in >> v)) return false;
                hMin = std::min(hMin, v);
                hMax = std::max(hMax, v);
            }
            parsed.MinHeight = std::min(0.0f, hMin);
            parsed.MaxHeight = std::max(60.0f, std::max(parsed.MinHeight + 1.0f, hMax));
            in >> std::ws;
            if (!in.eof()) {
                std::string opt;
                if (!(in >> opt) || opt.rfind("surfaceTag=", 0) != 0) return false;
                parsed.SurfaceTag = opt.substr(11);
                if (parsed.SurfaceTag.empty()) parsed.SurfaceTag = "Terrain";
                in >> std::ws;
                if (!in.eof()) return false;
            }
            parsed.Layers[0].SurfaceTag = parsed.SurfaceTag;
            parsed.EnsureRuntimeStorage(false);
            if (!parsed.Valid()) return false;
            *this = std::move(parsed);
            return true;
        }

        if (tag == "terrain-native-v2") {
            NativeTerrain parsed;
            std::string assetTok, dataTok, matTok, tagTok;
            std::size_t layerCount = 0u;
            if (!(in >> parsed.Width >> parsed.Depth >> parsed.ChunkSize >> parsed.SplatResolutionPerChunk >>
                  parsed.Spacing >> parsed.Elevation >> parsed.MinHeight >> parsed.MaxHeight >>
                  parsed.Friction >> parsed.Restitution >> tagTok >> assetTok >> dataTok >> matTok >> layerCount)) {
                return false;
            }
            if (layerCount < 1u || layerCount > 8u) return false;
            if (!detail::DecodeHexToken(tagTok, parsed.SurfaceTag) ||
                !detail::DecodeHexToken(assetTok, parsed.AssetPath) ||
                !detail::DecodeHexToken(dataTok, parsed.DataPath) ||
                !detail::DecodeHexToken(matTok, parsed.MaterialPath)) {
                return false;
            }
            if (parsed.SurfaceTag.empty()) parsed.SurfaceTag = "Terrain";

            parsed.Layers.resize(layerCount);
            for (std::size_t i = 0u; i < layerCount; ++i) {
                auto& l = parsed.Layers[i];
                std::string nTok, aTok, noTok, oTok, sTok;
                if (!(in >> nTok >> aTok >> noTok >> oTok >> sTok >>
                      l.TilingScale >> l.RoughnessScale >> l.MetallicScale >>
                      l.GroundAlbedoRGB[0] >> l.GroundAlbedoRGB[1] >> l.GroundAlbedoRGB[2] >>
                      l.SlopeMinDeg >> l.SlopeMaxDeg >> l.HeightMin >> l.HeightMax)) {
                    return false;
                }
                if (!detail::DecodeHexToken(nTok, l.Name) ||
                    !detail::DecodeHexToken(aTok, l.AlbedoPath) ||
                    !detail::DecodeHexToken(noTok, l.NormalPath) ||
                    !detail::DecodeHexToken(oTok, l.ORMPath) ||
                    !detail::DecodeHexToken(sTok, l.SurfaceTag)) {
                    return false;
                }
                if (l.Name.empty()) l.Name = "Layer" + std::to_string(i);
                if (l.SurfaceTag.empty()) l.SurfaceTag = parsed.SurfaceTag;
            }
            in >> std::ws;
            while (!in.eof()) {
                std::string opt;
                if (!(in >> opt)) return false;
                if (opt.rfind("streaming=", 0) == 0) {
                    const int en = std::stoi(opt.substr(10));
                    std::uint32_t conc = 4u;
                    if (!(in >> parsed.StreamInRadius >> parsed.StreamOutRadius >>
                          parsed.StreamRamBudgetBytes >> parsed.StreamVramBudgetBytes >> conc)) {
                        return false;
                    }
                    parsed.EnableStreaming = (en != 0);
                    parsed.StreamMaxConcurrentLoads = std::clamp(conc, 1u, 16u);
                } else {
                    return false;
                }
                in >> std::ws;
            }
            parsed.EnsureRuntimeStorage(true);
            if (!parsed.Valid()) return false;
            *this = std::move(parsed);
            return true;
        }

        return false;
    }

    std::string Write() const {
        if (!Valid()) return {};
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(9)
            << "terrain-native-v2 "
            << Width << ' '
            << Depth << ' '
            << ChunkSize << ' '
            << SplatResolutionPerChunk << ' '
            << Spacing << ' '
            << Elevation << ' '
            << MinHeight << ' '
            << MaxHeight << ' '
            << Friction << ' '
            << Restitution << ' '
            << detail::EncodeHexToken(SurfaceTag.empty() ? "Terrain" : SurfaceTag) << ' '
            << detail::EncodeHexToken(AssetPath) << ' '
            << detail::EncodeHexToken(DataPath) << ' '
            << detail::EncodeHexToken(MaterialPath) << ' '
            << Layers.size();
        for (const auto& l : Layers) {
            out << ' ' << detail::EncodeHexToken(l.Name)
                << ' ' << detail::EncodeHexToken(l.AlbedoPath)
                << ' ' << detail::EncodeHexToken(l.NormalPath)
                << ' ' << detail::EncodeHexToken(l.ORMPath)
                << ' ' << detail::EncodeHexToken(l.SurfaceTag)
                << ' ' << l.TilingScale
                << ' ' << l.RoughnessScale
                << ' ' << l.MetallicScale
                << ' ' << l.GroundAlbedoRGB[0]
                << ' ' << l.GroundAlbedoRGB[1]
                << ' ' << l.GroundAlbedoRGB[2]
                << ' ' << l.SlopeMinDeg
                << ' ' << l.SlopeMaxDeg
                << ' ' << l.HeightMin
                << ' ' << l.HeightMax;
        }
        if (EnableStreaming) {
            out << " streaming=1 "
                << StreamInRadius << ' '
                << StreamOutRadius << ' '
                << StreamRamBudgetBytes << ' '
                << StreamVramBudgetBytes << ' '
                << StreamMaxConcurrentLoads;
        }
        return out.str();
    }
};

} // namespace KiteTerrain
