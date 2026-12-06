#include <KiteTerrain/TerrainHLOD.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace KiteTerrain {
namespace {

class LocalSha256 {
public:
    LocalSha256() noexcept { Reset(); }

    void Reset() noexcept {
        m_State = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
        };
        m_BitCount = 0ull;
        m_BufferLen = 0u;
    }

    void Update(const void* data, std::size_t size) noexcept {
        if (!data || size == 0u) return;
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        m_BitCount += static_cast<std::uint64_t>(size) * 8ull;
        std::size_t offset = 0u;
        if (m_BufferLen > 0u) {
            const std::size_t copyLen = std::min(size, std::size_t(64u) - m_BufferLen);
            std::memcpy(m_Buffer.data() + m_BufferLen, bytes, copyLen);
            m_BufferLen += copyLen;
            offset += copyLen;
            if (m_BufferLen == 64u) {
                Transform(m_Buffer.data());
                m_BufferLen = 0u;
            }
        }
        while (offset + 64u <= size) {
            Transform(bytes + offset);
            offset += 64u;
        }
        if (offset < size) {
            const std::size_t rem = size - offset;
            std::memcpy(m_Buffer.data(), bytes + offset, rem);
            m_BufferLen = rem;
        }
    }

    std::array<std::uint8_t, 32> Finalize() noexcept {
        m_Buffer[m_BufferLen++] = 0x80u;
        if (m_BufferLen > 56u) {
            while (m_BufferLen < 64u) m_Buffer[m_BufferLen++] = 0u;
            Transform(m_Buffer.data());
            m_BufferLen = 0u;
        }
        while (m_BufferLen < 56u) m_Buffer[m_BufferLen++] = 0u;
        for (int i = 7; i >= 0; --i) {
            m_Buffer[m_BufferLen++] = static_cast<std::uint8_t>((m_BitCount >> (i * 8)) & 0xFFu);
        }
        Transform(m_Buffer.data());
        std::array<std::uint8_t, 32> digest{};
        for (int i = 0; i < 8; ++i) {
            digest[i * 4 + 0] = static_cast<std::uint8_t>((m_State[i] >> 24u) & 0xFFu);
            digest[i * 4 + 1] = static_cast<std::uint8_t>((m_State[i] >> 16u) & 0xFFu);
            digest[i * 4 + 2] = static_cast<std::uint8_t>((m_State[i] >> 8u) & 0xFFu);
            digest[i * 4 + 3] = static_cast<std::uint8_t>(m_State[i] & 0xFFu);
        }
        return digest;
    }

private:
    static std::uint32_t RotR(std::uint32_t x, std::uint32_t n) noexcept {
        return (x >> n) | (x << (32u - n));
    }

    void Transform(const std::uint8_t block[64]) noexcept {
        static constexpr std::array<std::uint32_t, 64> K{
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
        };
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t(block[i * 4 + 0]) << 24u) |
                   (std::uint32_t(block[i * 4 + 1]) << 16u) |
                   (std::uint32_t(block[i * 4 + 2]) << 8u) |
                   std::uint32_t(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = RotR(w[i - 15], 7u) ^ RotR(w[i - 15], 18u) ^ (w[i - 15] >> 3u);
            const std::uint32_t s1 = RotR(w[i - 2], 17u) ^ RotR(w[i - 2], 19u) ^ (w[i - 2] >> 10u);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = m_State[0], b = m_State[1], c = m_State[2], d = m_State[3];
        std::uint32_t e = m_State[4], f = m_State[5], g = m_State[6], h = m_State[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = RotR(e, 6u) ^ RotR(e, 11u) ^ RotR(e, 25u);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + S1 + ch + K[i] + w[i];
            const std::uint32_t S0 = RotR(a, 2u) ^ RotR(a, 13u) ^ RotR(a, 22u);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        m_State[0] += a; m_State[1] += b; m_State[2] += c; m_State[3] += d;
        m_State[4] += e; m_State[5] += f; m_State[6] += g; m_State[7] += h;
    }

    std::array<std::uint32_t, 8> m_State{};
    std::uint64_t m_BitCount = 0ull;
    std::array<std::uint8_t, 64> m_Buffer{};
    std::size_t m_BufferLen = 0u;
};

struct HlodSectionHeaderPOD {
    std::uint32_t Magic = TerrainHlodSet::kSectionMagic;
    std::uint32_t SchemaVersion = 1u;
    std::uint8_t SourceLayrHash[32]{};
    std::uint32_t SuperChunksX = 0u;
    std::uint32_t SuperChunksZ = 0u;
};
static_assert(std::is_trivially_copyable_v<HlodSectionHeaderPOD>);

struct HlodChunkRecordHeaderPOD {
    std::uint32_t SuperX = 0u;
    std::uint32_t SuperZ = 0u;
    float BoundsMin[3]{};
    float BoundsMax[3]{};
    std::uint32_t VertexCount = 0u;
    std::uint32_t IndexCount = 0u;
};
static_assert(std::is_trivially_copyable_v<HlodChunkRecordHeaderPOD>);

template <typename T>
void AppendPod(std::vector<std::uint8_t>& dst, const T& val) {
    const auto* b = reinterpret_cast<const std::uint8_t*>(&val);
    dst.insert(dst.end(), b, b + sizeof(T));
}

template <typename T>
bool ReadPod(const std::uint8_t*& cur, const std::uint8_t* end, T& out) noexcept {
    if (static_cast<std::size_t>(end - cur) < sizeof(T)) return false;
    std::memcpy(&out, cur, sizeof(T));
    cur += sizeof(T);
    return true;
}

float SampleTerrainHeightBilinear(const NativeTerrain& terrain, float gxF, float gzF) noexcept {
    const float cx = std::clamp(gxF, 0.0f, static_cast<float>(terrain.Width - 1u));
    const float cz = std::clamp(gzF, 0.0f, static_cast<float>(terrain.Depth - 1u));
    const std::uint32_t x0 = static_cast<std::uint32_t>(std::floor(cx));
    const std::uint32_t z0 = static_cast<std::uint32_t>(std::floor(cz));
    const std::uint32_t x1 = std::min(x0 + 1u, terrain.Width - 1u);
    const std::uint32_t z1 = std::min(z0 + 1u, terrain.Depth - 1u);
    const float tx = cx - static_cast<float>(x0);
    const float tz = cz - static_cast<float>(z0);
    const std::size_t w = terrain.Width;
    const float h00 = terrain.Heights[static_cast<std::size_t>(z0) * w + x0];
    const float h10 = terrain.Heights[static_cast<std::size_t>(z0) * w + x1];
    const float h01 = terrain.Heights[static_cast<std::size_t>(z1) * w + x0];
    const float h11 = terrain.Heights[static_cast<std::size_t>(z1) * w + x1];
    const float hx0 = h00 + (h10 - h00) * tx;
    const float hx1 = h01 + (h11 - h01) * tx;
    return hx0 + (hx1 - hx0) * tz;
}

Kite::SDK::ProceduralVertexPOD MakeHlodVertex(const NativeTerrain& terrain,
                                              float gxF,
                                              float gzF,
                                              float skirtOffsetY,
                                              float u,
                                              float v) noexcept {
    const float h = terrain.Elevation + SampleTerrainHeightBilinear(terrain, gxF, gzF);
    const float hL = SampleTerrainHeightBilinear(terrain, gxF - 1.0f, gzF);
    const float hR = SampleTerrainHeightBilinear(terrain, gxF + 1.0f, gzF);
    const float hD = SampleTerrainHeightBilinear(terrain, gxF, gzF - 1.0f);
    const float hU = SampleTerrainHeightBilinear(terrain, gxF, gzF + 1.0f);
    const float span2 = std::max(1e-4f, 2.0f * terrain.Spacing);
    float nx = -(hR - hL) / span2;
    float ny = 1.0f;
    float nz = -(hU - hD) / span2;
    const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (nLen > 1e-6f) {
        nx /= nLen; ny /= nLen; nz /= nLen;
    } else {
        nx = 0.0f; ny = 1.0f; nz = 0.0f;
    }

    float tx = 1.0f;
    float ty = (hR - hL) / span2;
    const float tLen = std::sqrt(tx * tx + ty * ty);
    if (tLen > 1e-6f) { tx /= tLen; ty /= tLen; }

    std::array<float, 3> albedo{0.38f, 0.48f, 0.30f};
    if (!terrain.Layers.empty()) {
        albedo = terrain.Layers[0].GroundAlbedoRGB;
        const std::uint32_t cxCount = terrain.ChunksX();
        const std::uint32_t czCount = terrain.ChunksZ();
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        if (cxCount > 0u && czCount > 0u && !terrain.Chunks.empty() && terrain.SplatResolutionPerChunk > 0u) {
            const std::uint32_t cx = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, gxF)) / step, cxCount - 1u);
            const std::uint32_t cz = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, gzF)) / step, czCount - 1u);
            const std::uint32_t ci = cz * cxCount + cx;
            if (ci < terrain.Chunks.size()) {
                const auto& ch = terrain.Chunks[ci];
                const std::uint32_t res = terrain.SplatResolutionPerChunk;
                const std::size_t expected = static_cast<std::size_t>(res) * res * 4u;
                const float lu = std::clamp((gxF - static_cast<float>(cx * step)) / static_cast<float>(step), 0.0f, 1.0f);
                const float lv = std::clamp((gzF - static_cast<float>(cz * step)) / static_cast<float>(step), 0.0f, 1.0f);
                const std::uint32_t px = std::min<std::uint32_t>(static_cast<std::uint32_t>(lu * static_cast<float>(res - 1u)), res - 1u);
                const std::uint32_t py = std::min<std::uint32_t>(static_cast<std::uint32_t>(lv * static_cast<float>(res - 1u)), res - 1u);
                const std::size_t pOff = (static_cast<std::size_t>(py) * res + px) * 4u;
                std::array<float, 3> blended{0.0f, 0.0f, 0.0f};
                float wSum = 0.0f;
                const std::size_t layerCap = std::min<std::size_t>(terrain.Layers.size(), 8u);
                for (std::size_t l = 0u; l < layerCap; ++l) {
                    std::uint8_t wU8 = 0u;
                    if (l < 4u && ch.Splat0RGBA.size() == expected) wU8 = ch.Splat0RGBA[pOff + l];
                    else if (l >= 4u && ch.Splat1RGBA.size() == expected) wU8 = ch.Splat1RGBA[pOff + (l - 4u)];
                    if (wU8 > 0u) {
                        const float wf = static_cast<float>(wU8) / 255.0f;
                        blended[0] += terrain.Layers[l].GroundAlbedoRGB[0] * wf;
                        blended[1] += terrain.Layers[l].GroundAlbedoRGB[1] * wf;
                        blended[2] += terrain.Layers[l].GroundAlbedoRGB[2] * wf;
                        wSum += wf;
                    }
                }
                if (wSum > 1e-4f) {
                    albedo = {blended[0] / wSum, blended[1] / wSum, blended[2] / wSum};
                }
            }
        }
    }

    Kite::SDK::ProceduralVertexPOD pv{};
    pv.Position[0] = gxF * terrain.Spacing;
    pv.Position[1] = h + skirtOffsetY;
    pv.Position[2] = gzF * terrain.Spacing;
    pv.Normal[0] = nx; pv.Normal[1] = ny; pv.Normal[2] = nz;
    pv.Tangent[0] = tx; pv.Tangent[1] = ty; pv.Tangent[2] = 0.0f; pv.Tangent[3] = 1.0f;
    pv.TexCoord[0] = u; pv.TexCoord[1] = v;
    pv.Color[0] = albedo[0]; pv.Color[1] = albedo[1]; pv.Color[2] = albedo[2]; pv.Color[3] = 1.0f;
    return pv;
}

} // namespace

std::array<std::uint8_t, 32> TerrainHlodSet::ComputeSha256Concat(const std::uint8_t* partA,
                                                                 std::size_t sizeA,
                                                                 const std::uint8_t* partB,
                                                                 std::size_t sizeB) noexcept {
    LocalSha256 hasher;
    hasher.Update(partA, sizeA);
    hasher.Update(partB, sizeB);
    return hasher.Finalize();
}

void TerrainHlodSet::Clear() noexcept {
    m_SourceHash.fill(0u);
    m_SuperChunksX = 0u;
    m_SuperChunksZ = 0u;
    m_SuperChunks.clear();
}

bool TerrainHlodSet::BuildFromTerrain(const NativeTerrain& terrain,
                                      const std::array<std::uint8_t, 32>& sourceLayrAndHeightHash) {
    Clear();
    if (!terrain.Valid() || terrain.Heights.size() != static_cast<std::size_t>(terrain.Width) * terrain.Depth) {
        return false;
    }
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return false;

    m_SourceHash = sourceLayrAndHeightHash;
    m_SuperChunksX = (cxCount + kSuperChunkSpan - 1u) / kSuperChunkSpan;
    m_SuperChunksZ = (czCount + kSuperChunkSpan - 1u) / kSuperChunkSpan;
    m_SuperChunks.resize(static_cast<std::size_t>(m_SuperChunksX) * m_SuperChunksZ);

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    constexpr std::uint32_t N = kCoarseGridSide;
    constexpr std::uint32_t Q = N - 1u;

    for (std::uint32_t sz = 0u; sz < m_SuperChunksZ; ++sz) {
        for (std::uint32_t sx = 0u; sx < m_SuperChunksX; ++sx) {
            auto& sc = m_SuperChunks[static_cast<std::size_t>(sz) * m_SuperChunksX + sx];
            sc.SuperX = sx;
            sc.SuperZ = sz;

            const std::uint32_t startX = sx * kSuperChunkSpan * step;
            const std::uint32_t startZ = sz * kSuperChunkSpan * step;
            const std::uint32_t endX = std::min((sx + 1u) * kSuperChunkSpan * step, terrain.Width - 1u);
            const std::uint32_t endZ = std::min((sz + 1u) * kSuperChunkSpan * step, terrain.Depth - 1u);
            if (endX <= startX || endZ <= startZ) continue;

            const float worldSpan = static_cast<float>(std::max(endX - startX, endZ - startZ)) * terrain.Spacing;
            const float skirtDrop = std::max(terrain.Spacing * 4.0f, worldSpan * 0.08f);

            sc.Vertices.reserve(static_cast<std::size_t>(N) * N + static_cast<std::size_t>(N) * 8u);
            float minY = 1e20f;
            float maxY = -1e20f;
            for (std::uint32_t iz = 0u; iz < N; ++iz) {
                const float v = static_cast<float>(iz) / static_cast<float>(Q);
                const float gzF = static_cast<float>(startZ) + v * static_cast<float>(endZ - startZ);
                for (std::uint32_t ix = 0u; ix < N; ++ix) {
                    const float u = static_cast<float>(ix) / static_cast<float>(Q);
                    const float gxF = static_cast<float>(startX) + u * static_cast<float>(endX - startX);
                    const auto pv = MakeHlodVertex(terrain, gxF, gzF, 0.0f, u, v);
                    minY = std::min(minY, pv.Position[1]);
                    maxY = std::max(maxY, pv.Position[1]);
                    sc.Vertices.push_back(pv);
                }
            }

            sc.LocalBoundsMin = {
                static_cast<float>(startX) * terrain.Spacing,
                minY - skirtDrop,
                static_cast<float>(startZ) * terrain.Spacing
            };
            sc.LocalBoundsMax = {
                static_cast<float>(endX) * terrain.Spacing,
                maxY,
                static_cast<float>(endZ) * terrain.Spacing
            };

            sc.Indices.reserve(static_cast<std::size_t>(Q) * Q * 6u + static_cast<std::size_t>(Q) * 24u);
            for (std::uint32_t qz = 0u; qz < Q; ++qz) {
                for (std::uint32_t qx = 0u; qx < Q; ++qx) {
                    const std::uint32_t i00 = qz * N + qx;
                    const std::uint32_t i10 = i00 + 1u;
                    const std::uint32_t i01 = i00 + N;
                    const std::uint32_t i11 = i01 + 1u;
                    sc.Indices.push_back(i00); sc.Indices.push_back(i01); sc.Indices.push_back(i10);
                    sc.Indices.push_back(i10); sc.Indices.push_back(i01); sc.Indices.push_back(i11);
                }
            }

            auto appendSkirt = [&](std::uint32_t top0, std::uint32_t top1, bool reverse) {
                const std::uint32_t s0 = static_cast<std::uint32_t>(sc.Vertices.size());
                auto v0 = sc.Vertices[top0];
                v0.Position[1] -= skirtDrop;
                sc.Vertices.push_back(v0);
                const std::uint32_t s1 = static_cast<std::uint32_t>(sc.Vertices.size());
                auto v1 = sc.Vertices[top1];
                v1.Position[1] -= skirtDrop;
                sc.Vertices.push_back(v1);
                if (!reverse) {
                    sc.Indices.push_back(top0); sc.Indices.push_back(top1); sc.Indices.push_back(s0);
                    sc.Indices.push_back(top1); sc.Indices.push_back(s1); sc.Indices.push_back(s0);
                } else {
                    sc.Indices.push_back(top0); sc.Indices.push_back(s0); sc.Indices.push_back(top1);
                    sc.Indices.push_back(top1); sc.Indices.push_back(s0); sc.Indices.push_back(s1);
                }
            };
            for (std::uint32_t qx = 0u; qx < Q; ++qx) {
                appendSkirt(qx, qx + 1u, false);
                appendSkirt((N - 1u) * N + qx, (N - 1u) * N + qx + 1u, true);
            }
            for (std::uint32_t qz = 0u; qz < Q; ++qz) {
                appendSkirt(qz * N, (qz + 1u) * N, true);
                appendSkirt(qz * N + (N - 1u), (qz + 1u) * N + (N - 1u), false);
            }
        }
    }
    return !m_SuperChunks.empty();
}

bool TerrainHlodSet::SerializeSection(std::vector<std::uint8_t>& outSectionBytes) const {
    outSectionBytes.clear();
    if (m_SuperChunksX == 0u || m_SuperChunksZ == 0u || m_SuperChunks.empty()) {
        return false;
    }
    HlodSectionHeaderPOD hdr{};
    hdr.Magic = kSectionMagic;
    hdr.SchemaVersion = 1u;
    std::memcpy(hdr.SourceLayrHash, m_SourceHash.data(), 32u);
    hdr.SuperChunksX = m_SuperChunksX;
    hdr.SuperChunksZ = m_SuperChunksZ;
    AppendPod(outSectionBytes, hdr);

    for (const auto& sc : m_SuperChunks) {
        HlodChunkRecordHeaderPOD rec{};
        rec.SuperX = sc.SuperX;
        rec.SuperZ = sc.SuperZ;
        std::memcpy(rec.BoundsMin, sc.LocalBoundsMin.data(), sizeof(rec.BoundsMin));
        std::memcpy(rec.BoundsMax, sc.LocalBoundsMax.data(), sizeof(rec.BoundsMax));
        rec.VertexCount = static_cast<std::uint32_t>(sc.Vertices.size());
        rec.IndexCount = static_cast<std::uint32_t>(sc.Indices.size());
        AppendPod(outSectionBytes, rec);
        if (!sc.Vertices.empty()) {
            const auto* vb = reinterpret_cast<const std::uint8_t*>(sc.Vertices.data());
            outSectionBytes.insert(outSectionBytes.end(), vb, vb + sc.Vertices.size() * sizeof(Kite::SDK::ProceduralVertexPOD));
        }
        if (!sc.Indices.empty()) {
            const auto* ib = reinterpret_cast<const std::uint8_t*>(sc.Indices.data());
            outSectionBytes.insert(outSectionBytes.end(), ib, ib + sc.Indices.size() * sizeof(std::uint32_t));
        }
    }
    return true;
}

bool TerrainHlodSet::DeserializeSection(const std::uint8_t* data, std::size_t size) {
    Clear();
    if (!data || size < sizeof(HlodSectionHeaderPOD)) return false;
    const std::uint8_t* cur = data;
    const std::uint8_t* end = data + size;

    HlodSectionHeaderPOD hdr{};
    if (!ReadPod(cur, end, hdr) || hdr.Magic != kSectionMagic || hdr.SchemaVersion != 1u ||
        hdr.SuperChunksX == 0u || hdr.SuperChunksZ == 0u) {
        return false;
    }
    const std::uint64_t total = static_cast<std::uint64_t>(hdr.SuperChunksX) * hdr.SuperChunksZ;
    if (total > 65536ull) return false;

    std::memcpy(m_SourceHash.data(), hdr.SourceLayrHash, 32u);
    m_SuperChunksX = hdr.SuperChunksX;
    m_SuperChunksZ = hdr.SuperChunksZ;
    m_SuperChunks.resize(static_cast<std::size_t>(total));

    for (std::size_t i = 0u; i < m_SuperChunks.size(); ++i) {
        HlodChunkRecordHeaderPOD rec{};
        if (!ReadPod(cur, end, rec)) {
            Clear();
            return false;
        }
        const std::size_t vBytes = static_cast<std::size_t>(rec.VertexCount) * sizeof(Kite::SDK::ProceduralVertexPOD);
        const std::size_t iBytes = static_cast<std::size_t>(rec.IndexCount) * sizeof(std::uint32_t);
        if (vBytes + iBytes > static_cast<std::size_t>(end - cur)) {
            Clear();
            return false;
        }
        auto& sc = m_SuperChunks[i];
        sc.SuperX = rec.SuperX;
        sc.SuperZ = rec.SuperZ;
        std::memcpy(sc.LocalBoundsMin.data(), rec.BoundsMin, sizeof(rec.BoundsMin));
        std::memcpy(sc.LocalBoundsMax.data(), rec.BoundsMax, sizeof(rec.BoundsMax));
        sc.Vertices.resize(rec.VertexCount);
        if (vBytes > 0u) {
            std::memcpy(sc.Vertices.data(), cur, vBytes);
            cur += vBytes;
        }
        sc.Indices.resize(rec.IndexCount);
        if (iBytes > 0u) {
            std::memcpy(sc.Indices.data(), cur, iBytes);
            cur += iBytes;
        }
    }
    return true;
}

void TerrainHlodSet::SyncVisibility(const Kite::SDK::ProceduralGeometryService* procGeo,
                                    std::uint64_t owner,
                                    const NativeTerrain& terrain,
                                    std::uint32_t chunksX,
                                    std::uint32_t chunksZ,
                                    const std::vector<bool>& chunkResidentMask,
                                    std::uint32_t& outVisibleCount) {
    outVisibleCount = 0u;
    if (m_SuperChunks.empty() || chunksX == 0u || chunksZ == 0u) return;

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    constexpr std::uint32_t Q = kCoarseGridSide - 1u;
    constexpr std::size_t kSurfaceIndices = static_cast<std::size_t>(Q) * Q * 6u;

    for (auto& sc : m_SuperChunks) {
        const std::uint32_t cxStart = sc.SuperX * kSuperChunkSpan;
        const std::uint32_t czStart = sc.SuperZ * kSuperChunkSpan;
        const std::uint32_t cxEnd = std::min(cxStart + kSuperChunkSpan, chunksX);
        const std::uint32_t czEnd = std::min(czStart + kSuperChunkSpan, chunksZ);

        // Compute per-child residency bitmask across the 4x4 sub-chunks (1 = covered by high-detail chunk or OOB).
        std::uint16_t residencyMask = 0xFFFFu;
        for (std::uint32_t lz = 0u; lz < kSuperChunkSpan; ++lz) {
            for (std::uint32_t lx = 0u; lx < kSuperChunkSpan; ++lx) {
                const std::uint32_t cx = cxStart + lx;
                const std::uint32_t cz = czStart + lz;
                if (cx >= cxEnd || cz >= czEnd) continue;
                const std::uint32_t ci = cz * chunksX + cx;
                const bool resident = (ci < chunkResidentMask.size() && chunkResidentMask[ci]);
                if (!resident) {
                    residencyMask &= static_cast<std::uint16_t>(~(1u << (lz * kSuperChunkSpan + lx)));
                }
            }
        }

        const bool wantVisible = (residencyMask != 0xFFFFu) && !sc.Indices.empty();
        sc.Visible = wantVisible;
        if (wantVisible) {
            ++outVisibleCount;
        }

        std::vector<std::uint32_t> maskedIndices;
        const bool needRebuild = (sc.LastResidencyMask != residencyMask) ||
                                 (wantVisible && sc.ActiveTriangleCount == 0u);
        if (wantVisible && needRebuild) {
            maskedIndices.reserve(sc.Indices.size());
            const std::uint32_t startXVert = cxStart * step;
            const std::uint32_t startZVert = czStart * step;
            const std::uint32_t endXVert = std::min((sc.SuperX + 1u) * kSuperChunkSpan * step, terrain.Width - 1u);
            const std::uint32_t endZVert = std::min((sc.SuperZ + 1u) * kSuperChunkSpan * step, terrain.Depth - 1u);
            const float spanXVert = static_cast<float>(std::max(1u, endXVert - startXVert));
            const float spanZVert = static_cast<float>(std::max(1u, endZVert - startZVert));

            std::array<std::uint8_t, Q * Q> quadEmitted{};
            for (std::uint32_t qz = 0u; qz < Q; ++qz) {
                const float vMid = (static_cast<float>(qz) + 0.5f) / static_cast<float>(Q);
                const float gzMid = static_cast<float>(startZVert) + vMid * spanZVert;
                const std::uint32_t cz = std::min(static_cast<std::uint32_t>(gzMid) / step, chunksZ - 1u);
                for (std::uint32_t qx = 0u; qx < Q; ++qx) {
                    const float uMid = (static_cast<float>(qx) + 0.5f) / static_cast<float>(Q);
                    const float gxMid = static_cast<float>(startXVert) + uMid * spanXVert;
                    const std::uint32_t cx = std::min(static_cast<std::uint32_t>(gxMid) / step, chunksX - 1u);
                    const std::uint32_t ci = cz * chunksX + cx;
                    if (ci < chunkResidentMask.size() && chunkResidentMask[ci]) {
                        continue; // Resident child renders at full detail -> omit overlapping HLOD quads (0 Z-fighting).
                    }
                    quadEmitted[qz * Q + qx] = 1u;
                    const std::size_t qOff = (static_cast<std::size_t>(qz) * Q + qx) * 6u;
                    if (qOff + 6u <= sc.Indices.size()) {
                        maskedIndices.insert(maskedIndices.end(),
                                             sc.Indices.begin() + static_cast<std::ptrdiff_t>(qOff),
                                             sc.Indices.begin() + static_cast<std::ptrdiff_t>(qOff + 6u));
                    }
                }
            }

            if (sc.Indices.size() >= kSurfaceIndices + Q * 24u) {
                for (std::uint32_t qx = 0u; qx < Q; ++qx) {
                    if (quadEmitted[qx] != 0u) {
                        const std::size_t off = kSurfaceIndices + static_cast<std::size_t>(qx) * 12u;
                        maskedIndices.insert(maskedIndices.end(), sc.Indices.begin() + off, sc.Indices.begin() + off + 6u);
                    }
                    if (quadEmitted[(Q - 1u) * Q + qx] != 0u) {
                        const std::size_t off = kSurfaceIndices + static_cast<std::size_t>(qx) * 12u + 6u;
                        maskedIndices.insert(maskedIndices.end(), sc.Indices.begin() + off, sc.Indices.begin() + off + 6u);
                    }
                }
                for (std::uint32_t qz = 0u; qz < Q; ++qz) {
                    if (quadEmitted[qz * Q] != 0u) {
                        const std::size_t off = kSurfaceIndices + Q * 12u + static_cast<std::size_t>(qz) * 12u;
                        maskedIndices.insert(maskedIndices.end(), sc.Indices.begin() + off, sc.Indices.begin() + off + 6u);
                    }
                    if (quadEmitted[qz * Q + (Q - 1u)] != 0u) {
                        const std::size_t off = kSurfaceIndices + Q * 12u + static_cast<std::size_t>(qz) * 12u + 6u;
                        maskedIndices.insert(maskedIndices.end(), sc.Indices.begin() + off, sc.Indices.begin() + off + 6u);
                    }
                }
            }
            sc.ActiveTriangleCount = static_cast<std::uint32_t>(maskedIndices.size() / 3u);
            sc.LastResidencyMask = residencyMask;
        } else if (!wantVisible) {
            sc.ActiveTriangleCount = 0u;
            sc.LastResidencyMask = residencyMask;
        }

        if (!procGeo || terrain.SceneId == 0u || terrain.EntityId == 0u || owner == 0u) {
            continue;
        }
        bool justCreated = false;
        if (wantVisible && sc.RenderProxyId == 0u && procGeo->CreateMeshProxy) {
            Kite::SDK::ProceduralMeshProxyDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.AttachedEntity = {terrain.SceneId, terrain.EntityId};
            desc.RotationWxyz[0] = 1.0f;
            desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
            std::memcpy(desc.LocalBoundsMin, sc.LocalBoundsMin.data(), sizeof(desc.LocalBoundsMin));
            std::memcpy(desc.LocalBoundsMax, sc.LocalBoundsMax.data(), sizeof(desc.LocalBoundsMax));
            desc.UseEntityTransform = 1u;
            desc.Visible = 1u;
            desc.CastsShadows = 0u;
            desc.MaterialPath = terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str();
            if (procGeo->CreateMeshProxy(procGeo->User, owner, terrain.SceneId, &desc, &sc.RenderProxyId) ==
                Kite::SDK::ProceduralGeometryStatus::Ok && sc.RenderProxyId != 0u) {
                justCreated = true;
            }
        }
        if (sc.RenderProxyId != 0u && wantVisible && (justCreated || !maskedIndices.empty()) && procGeo->UpdateMeshProxy) {
            const auto& idxToUpload = maskedIndices.empty() ? sc.Indices : maskedIndices;
            Kite::SDK::ProceduralMeshLODDescPOD lod0{};
            lod0.StructSize = sizeof(lod0);
            lod0.Version = Kite::SDK::Version;
            lod0.Vertices = sc.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(sc.Vertices.size());
            lod0.Indices = idxToUpload.data();
            lod0.IndexCount = static_cast<std::uint32_t>(idxToUpload.size());
            lod0.MaxDistance = 100000.0f;
            (void)procGeo->UpdateMeshProxy(procGeo->User, owner, terrain.SceneId, sc.RenderProxyId, &lod0);
        }
        if (sc.RenderProxyId != 0u && wantVisible && procGeo->SetProxyMaterialAndOverrides) {
            std::array<Kite::SDK::ProceduralScalarOverridePOD, 3> scalars{};
            scalars[0].StructSize = sizeof(scalars[0]);
            scalars[0].Version = Kite::SDK::Version;
            scalars[0].Name = "ChunkSliceIndex";
            scalars[0].ComponentCount = 1u;
            scalars[0].Value[0] = 0.0f;

            scalars[1].StructSize = sizeof(scalars[1]);
            scalars[1].Version = Kite::SDK::Version;
            scalars[1].Name = "LayerCount";
            scalars[1].ComponentCount = 1u;
            scalars[1].Value[0] = static_cast<float>(terrain.Layers.size());

            std::uint32_t scalarCount = 2u;
            if (terrain.MaterialPath.empty() &&
                (terrain.Layers.empty() || terrain.Layers[0].AlbedoPath.empty())) {
                scalars[2].StructSize = sizeof(scalars[2]);
                scalars[2].Version = Kite::SDK::Version;
                scalars[2].Name = "ProceduralWorldChecker";
                scalars[2].ComponentCount = 1u;
                scalars[2].Value[0] = 1.0f / std::max(0.25f, terrain.Spacing);
                scalarCount = 3u;
            }

            std::array<Kite::SDK::ProceduralTextureBindingPOD, 5> bindings{};
            std::uint32_t bindCount = 0u;
            auto pushBind = [&](const char* slot, std::uint64_t texId) {
                if (texId == 0u) return;
                auto& b = bindings[bindCount++];
                b.StructSize = sizeof(b);
                b.Version = Kite::SDK::Version;
                b.SlotName = slot;
                b.TextureId = texId;
            };
            pushBind("AlbedoArray", terrain.AlbedoArrayTexId);
            pushBind("NormalArray", terrain.NormalArrayTexId);
            pushBind("ORMArray", terrain.ORMArrayTexId);
            pushBind("SplatWeightArray0", terrain.Splat0ArrayTexId);
            pushBind("SplatWeightArray1", terrain.Splat1ArrayTexId);

            (void)procGeo->SetProxyMaterialAndOverrides(
                procGeo->User, owner, terrain.SceneId, sc.RenderProxyId,
                terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str(),
                scalars.data(), scalarCount, bindings.data(), bindCount);
        }
        if (sc.RenderProxyId != 0u && procGeo->SetProxyVisibility) {
            (void)procGeo->SetProxyVisibility(procGeo->User, owner, terrain.SceneId, sc.RenderProxyId, wantVisible, false);
        }
    }
}

void TerrainHlodSet::DestroyHandles(const Kite::SDK::ProceduralGeometryService* procGeo,
                                    std::uint64_t owner,
                                    std::uint64_t sceneId) noexcept {
    for (auto& sc : m_SuperChunks) {
        if (sc.RenderProxyId != 0u && procGeo && procGeo->DestroyMeshProxy && sceneId != 0u && owner != 0u) {
            procGeo->DestroyMeshProxy(procGeo->User, owner, sceneId, sc.RenderProxyId);
        }
        sc.RenderProxyId = 0u;
        sc.Visible = false;
    }
}

} // namespace KiteTerrain
