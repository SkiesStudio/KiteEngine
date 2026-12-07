#include <Kite/ParticleVectorField.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Path.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace Kite {
namespace {

    uint64_t FNV1aMix(uint64_t h, const void* data, size_t size) noexcept {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= static_cast<uint64_t>(bytes[i]);
            h *= 1099511628211ULL;
        }
        return h;
    }

    bool ParseFGATokens(std::string_view text, std::vector<double>& outValues) {
        outValues.clear();
        const char* cur = text.data();
        const char* end = cur + text.size();
        while (cur < end) {
            const unsigned char ch = static_cast<unsigned char>(*cur);
            if (std::isspace(ch) || ch == ',' || ch == ';') {
                ++cur;
                continue;
            }
            if (ch == '#') {
                while (cur < end && *cur != '\n') ++cur;
                continue;
            }
            // strtod requires null-terminated string if token touches buffer end; parse bounded token
            const char* tokStart = cur;
            while (cur < end) {
                const unsigned char tc = static_cast<unsigned char>(*cur);
                if (std::isspace(tc) || tc == ',' || tc == ';') break;
                ++cur;
            }
            const size_t tokLen = static_cast<size_t>(cur - tokStart);
            if (tokLen == 0u || tokLen > 127u) return false;
            char buf[128];
            std::memcpy(buf, tokStart, tokLen);
            buf[tokLen] = '\0';
            char* parseEnd = nullptr;
            const double val = std::strtod(buf, &parseEnd);
            if (parseEnd != buf + tokLen || !std::isfinite(val)) {
                return false;
            }
            outValues.push_back(val);
        }
        return true;
    }

    struct VFCacheKey {
        std::string Path;
        uint64_t Revision = 0ull;
        bool operator==(const VFCacheKey& other) const {
            return Revision == other.Revision && Path == other.Path;
        }
    };

    struct VFCacheKeyHash {
        size_t operator()(const VFCacheKey& k) const {
            return std::hash<std::string>{}(k.Path) ^ (k.Revision * 1099511628211ULL);
        }
    };

    struct VectorFieldCacheState {
        std::mutex Mutex;
        std::unordered_map<VFCacheKey, std::weak_ptr<const ParticleVectorFieldData>, VFCacheKeyHash> Entries;
    };

    VectorFieldCacheState& GetVFCacheState() {
        static VectorFieldCacheState s_State;
        return s_State;
    }

    uint64_t ComputeRevisionTag(const std::string& path) {
        uint64_t h = 14695981039346656037ULL;
        const uint64_t gen = FileSystem::GetSourceGeneration();
        h ^= gen + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        const auto st = FileSystem::StatFile(PathFromUtf8(path));
        if (st.Exists) {
            h ^= st.Size + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            h ^= static_cast<uint64_t>(st.LastWriteTicks) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            h ^= st.WriteRevision + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        }
        return h == 0ull ? 1ull : h;
    }

    std::string ResolveRelativeAssetRef(const std::string& ownerPath, const std::string& relRef) {
        if (relRef.empty()) return {};
        if (FileSystem::Exists(PathFromUtf8(relRef))) return relRef;
        const auto parent = PathFromUtf8(ownerPath).parent_path();
        if (!parent.empty()) {
            const auto joined = (parent / PathFromUtf8(relRef)).lexically_normal();
            const std::string joinedUtf8 = PathToUtf8(joined);
            if (FileSystem::Exists(joined)) return joinedUtf8;
        }
        return relRef;
    }

} // namespace

    ParticleVectorFieldData::~ParticleVectorFieldData() {
        UpdateTrackedMemoryBytes(0u);
    }

    ParticleVectorFieldData::ParticleVectorFieldData(const ParticleVectorFieldData& other)
        : SizeX(other.SizeX)
        , SizeY(other.SizeY)
        , SizeZ(other.SizeZ)
        , BoundsMin(other.BoundsMin)
        , BoundsMax(other.BoundsMax)
        , Vectors(other.Vectors)
        , PackedRGBA16F(other.PackedRGBA16F)
        , ContentHash(other.ContentHash) {
        UpdateTrackedMemoryBytes(other.m_TrackedMemoryBytes);
    }

    ParticleVectorFieldData& ParticleVectorFieldData::operator=(const ParticleVectorFieldData& other) {
        if (this == &other) return *this;
        SizeX = other.SizeX;
        SizeY = other.SizeY;
        SizeZ = other.SizeZ;
        BoundsMin = other.BoundsMin;
        BoundsMax = other.BoundsMax;
        Vectors = other.Vectors;
        PackedRGBA16F = other.PackedRGBA16F;
        ContentHash = other.ContentHash;
        UpdateTrackedMemoryBytes(other.m_TrackedMemoryBytes);
        return *this;
    }

    ParticleVectorFieldData::ParticleVectorFieldData(ParticleVectorFieldData&& other) noexcept
        : SizeX(other.SizeX)
        , SizeY(other.SizeY)
        , SizeZ(other.SizeZ)
        , BoundsMin(other.BoundsMin)
        , BoundsMax(other.BoundsMax)
        , Vectors(std::move(other.Vectors))
        , PackedRGBA16F(std::move(other.PackedRGBA16F))
        , ContentHash(other.ContentHash)
        , m_TrackedMemoryBytes(other.m_TrackedMemoryBytes) {
        other.SizeX = 0u;
        other.SizeY = 0u;
        other.SizeZ = 0u;
        other.ContentHash = 0ull;
        other.m_TrackedMemoryBytes = 0u;
    }

    ParticleVectorFieldData& ParticleVectorFieldData::operator=(ParticleVectorFieldData&& other) noexcept {
        if (this == &other) return *this;
        UpdateTrackedMemoryBytes(0u);
        SizeX = other.SizeX;
        SizeY = other.SizeY;
        SizeZ = other.SizeZ;
        BoundsMin = other.BoundsMin;
        BoundsMax = other.BoundsMax;
        Vectors = std::move(other.Vectors);
        PackedRGBA16F = std::move(other.PackedRGBA16F);
        ContentHash = other.ContentHash;
        m_TrackedMemoryBytes = other.m_TrackedMemoryBytes;
        other.SizeX = 0u;
        other.SizeY = 0u;
        other.SizeZ = 0u;
        other.ContentHash = 0ull;
        other.m_TrackedMemoryBytes = 0u;
        return *this;
    }

    void ParticleVectorFieldData::UpdateTrackedMemoryBytes(size_t newBytes) noexcept {
        if (newBytes == m_TrackedMemoryBytes) return;
        auto& reg = MemoryTelemetryRegistry::Get();
        if (newBytes > m_TrackedMemoryBytes) {
            reg.RecordAlloc(MemoryDomain::VFXVectorFields, static_cast<uint64_t>(newBytes - m_TrackedMemoryBytes));
        } else {
            reg.RecordFree(MemoryDomain::VFXVectorFields, static_cast<uint64_t>(m_TrackedMemoryBytes - newBytes));
        }
        m_TrackedMemoryBytes = newBytes;
    }

    void ParticleVectorFieldData::Clear() {
        SizeX = 0u;
        SizeY = 0u;
        SizeZ = 0u;
        BoundsMin = glm::vec3(-1.0f);
        BoundsMax = glm::vec3(1.0f);
        Vectors.clear();
        PackedRGBA16F.clear();
        ContentHash = 0ull;
        UpdateTrackedMemoryBytes(0u);
    }

    void ParticleVectorFieldData::FinalizeFromVectors() {
        const uint64_t voxelCount = static_cast<uint64_t>(SizeX) * SizeY * SizeZ;
        if (voxelCount == 0ull || Vectors.size() != voxelCount) {
            Clear();
            return;
        }
        PackedRGBA16F.resize(voxelCount * 4ull);
        for (uint64_t i = 0; i < voxelCount; ++i) {
            const glm::vec3 v = Vectors[static_cast<size_t>(i)];
            const uint16_t hx = glm::packHalf1x16(v.x);
            const uint16_t hy = glm::packHalf1x16(v.y);
            const uint16_t hz = glm::packHalf1x16(v.z);
            const uint16_t hw = glm::packHalf1x16(0.0f);
            PackedRGBA16F[static_cast<size_t>(i) * 4u + 0u] = hx;
            PackedRGBA16F[static_cast<size_t>(i) * 4u + 1u] = hy;
            PackedRGBA16F[static_cast<size_t>(i) * 4u + 2u] = hz;
            PackedRGBA16F[static_cast<size_t>(i) * 4u + 3u] = hw;
            // Decode quantized half-floats back into Vectors so CPU sampling matches GPU Texture3D RGBA16F.
            Vectors[static_cast<size_t>(i)] = glm::vec3(
                glm::unpackHalf1x16(hx),
                glm::unpackHalf1x16(hy),
                glm::unpackHalf1x16(hz));
        }

        uint64_t h = 14695981039346656037ULL;
        h = FNV1aMix(h, &SizeX, sizeof(SizeX));
        h = FNV1aMix(h, &SizeY, sizeof(SizeY));
        h = FNV1aMix(h, &SizeZ, sizeof(SizeZ));
        h = FNV1aMix(h, &BoundsMin, sizeof(BoundsMin));
        h = FNV1aMix(h, &BoundsMax, sizeof(BoundsMax));
        h = FNV1aMix(h, PackedRGBA16F.data(), PackedRGBA16F.size() * sizeof(uint16_t));
        ContentHash = (h == 0ull) ? 1ull : h;

        const size_t totalBytes =
            Vectors.size() * sizeof(glm::vec3) + PackedRGBA16F.size() * sizeof(uint16_t);
        UpdateTrackedMemoryBytes(totalBytes);
    }

    glm::vec3 ParticleVectorFieldData::SampleTrilinear(const glm::vec3& localPos, bool tiled) const noexcept {
        if (!IsValid()) return glm::vec3(0.0f);
        const glm::vec3 extent = glm::max(BoundsMax - BoundsMin, glm::vec3(1e-5f));
        glm::vec3 uvw = (localPos - BoundsMin) / extent;
        if (tiled) {
            uvw = uvw - glm::floor(uvw);
        } else {
            if (uvw.x < 0.0f || uvw.y < 0.0f || uvw.z < 0.0f ||
                uvw.x > 1.0f || uvw.y > 1.0f || uvw.z > 1.0f) {
                return glm::vec3(0.0f);
            }
        }

        const glm::vec3 fSize(static_cast<float>(SizeX), static_cast<float>(SizeY), static_cast<float>(SizeZ));
        const glm::vec3 coord = uvw * fSize - glm::vec3(0.5f);
        const glm::vec3 baseFloor = glm::floor(coord);
        const glm::vec3 t = glm::clamp(coord - baseFloor, glm::vec3(0.0f), glm::vec3(1.0f));

        auto wrapOrClamp = [tiled](int32_t idx, uint32_t dim) -> uint32_t {
            const int32_t iDim = static_cast<int32_t>(dim);
            if (tiled) {
                const int32_t m = idx % iDim;
                return static_cast<uint32_t>(m < 0 ? (m + iDim) : m);
            }
            return static_cast<uint32_t>(std::clamp(idx, 0, iDim - 1));
        };

        const int32_t ix0 = static_cast<int32_t>(baseFloor.x);
        const int32_t iy0 = static_cast<int32_t>(baseFloor.y);
        const int32_t iz0 = static_cast<int32_t>(baseFloor.z);

        const uint32_t x0 = wrapOrClamp(ix0, SizeX);
        const uint32_t x1 = wrapOrClamp(ix0 + 1, SizeX);
        const uint32_t y0 = wrapOrClamp(iy0, SizeY);
        const uint32_t y1 = wrapOrClamp(iy0 + 1, SizeY);
        const uint32_t z0 = wrapOrClamp(iz0, SizeZ);
        const uint32_t z1 = wrapOrClamp(iz0 + 1, SizeZ);

        auto fetch = [this](uint32_t x, uint32_t y, uint32_t z) -> const glm::vec3& {
            const size_t idx = static_cast<size_t>(x) +
                               static_cast<size_t>(SizeX) * (static_cast<size_t>(y) + static_cast<size_t>(SizeY) * z);
            return Vectors[idx];
        };

        const glm::vec3 c000 = fetch(x0, y0, z0);
        const glm::vec3 c100 = fetch(x1, y0, z0);
        const glm::vec3 c010 = fetch(x0, y1, z0);
        const glm::vec3 c110 = fetch(x1, y1, z0);
        const glm::vec3 c001 = fetch(x0, y0, z1);
        const glm::vec3 c101 = fetch(x1, y0, z1);
        const glm::vec3 c011 = fetch(x0, y1, z1);
        const glm::vec3 c111 = fetch(x1, y1, z1);

        const glm::vec3 c00 = glm::mix(c000, c100, t.x);
        const glm::vec3 c10 = glm::mix(c010, c110, t.x);
        const glm::vec3 c01 = glm::mix(c001, c101, t.x);
        const glm::vec3 c11 = glm::mix(c011, c111, t.x);
        const glm::vec3 c0 = glm::mix(c00, c10, t.y);
        const glm::vec3 c1 = glm::mix(c01, c11, t.y);
        return glm::mix(c0, c1, t.z);
    }

    bool ParticleVectorFieldData::ParseFGA(std::string_view fgaText,
                                           ParticleVectorFieldData& outData,
                                           std::string* outError) {
        if (outError) outError->clear();
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            return false;
        };

        std::vector<double> vals;
        if (!ParseFGATokens(fgaText, vals)) {
            return fail("Malformed numeric token in .fga vector field");
        }
        if (vals.size() < 9u) {
            return fail(".fga header requires at least 9 numeric values (dims + boundsMin + boundsMax)");
        }

        const double rx = vals[0], ry = vals[1], rz = vals[2];
        if (rx < 1.0 || ry < 1.0 || rz < 1.0 ||
            rx > static_cast<double>(kVFXVectorFieldMaxDim) ||
            ry > static_cast<double>(kVFXVectorFieldMaxDim) ||
            rz > static_cast<double>(kVFXVectorFieldMaxDim) ||
            std::floor(rx) != rx || std::floor(ry) != ry || std::floor(rz) != rz) {
            return fail("Invalid .fga grid dimensions");
        }

        const uint32_t sx = static_cast<uint32_t>(rx);
        const uint32_t sy = static_cast<uint32_t>(ry);
        const uint32_t sz = static_cast<uint32_t>(rz);
        const uint64_t voxelCount = static_cast<uint64_t>(sx) * sy * sz;
        if (voxelCount == 0ull || voxelCount > kVFXVectorFieldMaxVoxels) {
            return fail(".fga grid exceeds maximum allowed voxel count");
        }
        const size_t expectedValues = 9u + static_cast<size_t>(voxelCount) * 3u;
        if (vals.size() < expectedValues) {
            return fail(".fga vector payload truncated");
        }

        const glm::vec3 bMin(static_cast<float>(vals[3]), static_cast<float>(vals[4]), static_cast<float>(vals[5]));
        const glm::vec3 bMax(static_cast<float>(vals[6]), static_cast<float>(vals[7]), static_cast<float>(vals[8]));
        if (bMin.x >= bMax.x || bMin.y >= bMax.y || bMin.z >= bMax.z) {
            return fail(".fga boundsMin must be strictly less than boundsMax on all axes");
        }

        outData.Clear();
        outData.SizeX = sx;
        outData.SizeY = sy;
        outData.SizeZ = sz;
        outData.BoundsMin = bMin;
        outData.BoundsMax = bMax;
        outData.Vectors.resize(static_cast<size_t>(voxelCount));
        for (uint64_t i = 0; i < voxelCount; ++i) {
            const size_t base = 9u + static_cast<size_t>(i) * 3u;
            outData.Vectors[static_cast<size_t>(i)] = glm::vec3(
                static_cast<float>(vals[base + 0u]),
                static_cast<float>(vals[base + 1u]),
                static_cast<float>(vals[base + 2u]));
        }
        outData.FinalizeFromVectors();
        return outData.IsValid();
    }

    bool ParticleVectorFieldData::SerializeToKTDC(const ParticleVectorFieldData& data,
                                                  const std::array<uint8_t, 32>& productKey,
                                                  std::vector<uint8_t>& outBytes,
                                                  std::string* outError) {
        if (outError) outError->clear();
        if (!data.IsValid()) {
            if (outError) *outError = "Cannot serialize invalid ParticleVectorFieldData to KTDC VFLD";
            return false;
        }

        VFXVectorFieldGridHeader hdr{};
        hdr.SizeX = data.SizeX;
        hdr.SizeY = data.SizeY;
        hdr.SizeZ = data.SizeZ;
        hdr.BoundsMin[0] = data.BoundsMin.x;
        hdr.BoundsMin[1] = data.BoundsMin.y;
        hdr.BoundsMin[2] = data.BoundsMin.z;
        hdr.BoundsMax[0] = data.BoundsMax.x;
        hdr.BoundsMax[1] = data.BoundsMax.y;
        hdr.BoundsMax[2] = data.BoundsMax.z;

        const size_t payloadBytes = data.PackedRGBA16F.size() * sizeof(uint16_t);
        std::vector<uint8_t> secData(sizeof(VFXVectorFieldGridHeader) + payloadBytes);
        std::memcpy(secData.data(), &hdr, sizeof(VFXVectorFieldGridHeader));
        if (payloadBytes > 0u) {
            std::memcpy(secData.data() + sizeof(VFXVectorFieldGridHeader), data.PackedRGBA16F.data(), payloadBytes);
        }

        std::vector<SectionedBinaryWriter::SectionInput> sections(1);
        std::memcpy(sections[0].FourCC, kVFXVectorFieldSectionFourCC, 4u);
        sections[0].SchemaVersion = kVFXVectorFieldSchemaVersion;
        sections[0].Flags = KTDC_SECTION_MANDATORY;
        sections[0].Data = std::move(secData);

        SHA256Digest pk{};
        pk.Bytes = productKey;
        return SectionedBinaryWriter::Serialize(kVFXVectorFieldKTDCDomain, pk, sections, outBytes, 0u, outError);
    }

    bool ParticleVectorFieldData::DeserializeFromKTDC(std::span<const uint8_t> ktdcBytes,
                                                       ParticleVectorFieldData& outData,
                                                       std::string* outError) {
        if (outError) outError->clear();
        auto fail = [&](const std::string& msg) {
            if (outError) *outError = msg;
            return false;
        };

        SectionedBinaryReader reader;
        if (!reader.Parse(ktdcBytes, kVFXVectorFieldKTDCDomain, outError)) {
            return false;
        }
        std::span<const uint8_t> payload;
        if (reader.ReadSection(kVFXVectorFieldSectionFourCC, kVFXVectorFieldSchemaVersion, payload, outError) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            if (outError && outError->empty()) {
                *outError = "Missing GRID v1 section in KTDC VFLD binary";
            }
            return false;
        }
        if (payload.size() < sizeof(VFXVectorFieldGridHeader)) {
            return fail("KTDC VFLD GRID section smaller than header");
        }

        VFXVectorFieldGridHeader hdr{};
        std::memcpy(&hdr, payload.data(), sizeof(VFXVectorFieldGridHeader));
        if (hdr.SizeX == 0u || hdr.SizeY == 0u || hdr.SizeZ == 0u ||
            hdr.SizeX > kVFXVectorFieldMaxDim || hdr.SizeY > kVFXVectorFieldMaxDim || hdr.SizeZ > kVFXVectorFieldMaxDim) {
            return fail("KTDC VFLD dimensions out of valid range");
        }
        const uint64_t voxelCount = static_cast<uint64_t>(hdr.SizeX) * hdr.SizeY * hdr.SizeZ;
        if (voxelCount > kVFXVectorFieldMaxVoxels) {
            return fail("KTDC VFLD voxel count exceeds maximum cap");
        }
        const size_t expectedHalfBytes = static_cast<size_t>(voxelCount) * 4u * sizeof(uint16_t);
        if (payload.size() != sizeof(VFXVectorFieldGridHeader) + expectedHalfBytes) {
            return fail("KTDC VFLD GRID section size mismatch");
        }

        const glm::vec3 bMin(hdr.BoundsMin[0], hdr.BoundsMin[1], hdr.BoundsMin[2]);
        const glm::vec3 bMax(hdr.BoundsMax[0], hdr.BoundsMax[1], hdr.BoundsMax[2]);
        if (!std::isfinite(bMin.x) || !std::isfinite(bMin.y) || !std::isfinite(bMin.z) ||
            !std::isfinite(bMax.x) || !std::isfinite(bMax.y) || !std::isfinite(bMax.z) ||
            bMin.x >= bMax.x || bMin.y >= bMax.y || bMin.z >= bMax.z) {
            return fail("KTDC VFLD bounds invalid");
        }

        outData.Clear();
        outData.SizeX = hdr.SizeX;
        outData.SizeY = hdr.SizeY;
        outData.SizeZ = hdr.SizeZ;
        outData.BoundsMin = bMin;
        outData.BoundsMax = bMax;
        outData.PackedRGBA16F.resize(static_cast<size_t>(voxelCount) * 4u);
        std::memcpy(outData.PackedRGBA16F.data(), payload.data() + sizeof(VFXVectorFieldGridHeader), expectedHalfBytes);

        outData.Vectors.resize(static_cast<size_t>(voxelCount));
        for (uint64_t i = 0; i < voxelCount; ++i) {
            outData.Vectors[static_cast<size_t>(i)] = glm::vec3(
                glm::unpackHalf1x16(outData.PackedRGBA16F[static_cast<size_t>(i) * 4u + 0u]),
                glm::unpackHalf1x16(outData.PackedRGBA16F[static_cast<size_t>(i) * 4u + 1u]),
                glm::unpackHalf1x16(outData.PackedRGBA16F[static_cast<size_t>(i) * 4u + 2u]));
        }

        uint64_t h = 14695981039346656037ULL;
        h = FNV1aMix(h, &outData.SizeX, sizeof(outData.SizeX));
        h = FNV1aMix(h, &outData.SizeY, sizeof(outData.SizeY));
        h = FNV1aMix(h, &outData.SizeZ, sizeof(outData.SizeZ));
        h = FNV1aMix(h, &outData.BoundsMin, sizeof(outData.BoundsMin));
        h = FNV1aMix(h, &outData.BoundsMax, sizeof(outData.BoundsMax));
        h = FNV1aMix(h, outData.PackedRGBA16F.data(), expectedHalfBytes);
        outData.ContentHash = (h == 0ull) ? 1ull : h;

        const size_t totalBytes =
            outData.Vectors.size() * sizeof(glm::vec3) + expectedHalfBytes;
        outData.UpdateTrackedMemoryBytes(totalBytes);
        return outData.IsValid();
    }

    bool ParticleVectorFieldData::LoadFromFile(const std::string& path,
                                             ParticleVectorFieldData& outData,
                                             std::string* outError) {
        if (outError) outError->clear();
        if (path.empty()) {
            if (outError) *outError = "Empty vector field path";
            return false;
        }

        const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(PathFromUtf8(path));
        if (bytes.empty()) {
            if (outError) *outError = "Cannot read vector field asset: " + path;
            return false;
        }

        if (bytes.size() >= 4u && std::memcmp(bytes.data(), "KTDC", 4u) == 0) {
            return DeserializeFromKTDC(bytes, outData, outError);
        }

        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (AssetDSL::PeekAssetKind(text) == AssetKind::VectorField) {
            AssetDocument doc;
            std::string parseErr;
            if (!AssetDSL::ParseSource(text, doc, &parseErr) || !doc.Root) {
                if (outError) *outError = parseErr.empty() ? ("Malformed VectorField AssetDSL: " + path) : parseErr;
                return false;
            }
            std::string srcRef = doc.Root->GetString("source", "");
            if (srcRef.empty()) srcRef = doc.Root->GetString("sourcePath", "");
            if (srcRef.empty()) srcRef = doc.Root->GetString("fgaPath", "");
            if (srcRef.empty()) srcRef = doc.Root->GetString("file", "");
            if (srcRef.empty()) {
                if (outError) *outError = "VectorField AssetDSL missing 'source' path: " + path;
                return false;
            }
            const std::string resolvedSrc = ResolveRelativeAssetRef(path, srcRef);
            if (!LoadFromFile(resolvedSrc, outData, outError)) {
                return false;
            }
            if (doc.Root->HasProperty("boundsMin") || doc.Root->HasProperty("boundsMax")) {
                const glm::vec3 bMin = doc.Root->GetVec3("boundsMin", outData.BoundsMin);
                const glm::vec3 bMax = doc.Root->GetVec3("boundsMax", outData.BoundsMax);
                if (bMin.x < bMax.x && bMin.y < bMax.y && bMin.z < bMax.z) {
                    outData.BoundsMin = bMin;
                    outData.BoundsMax = bMax;
                    outData.FinalizeFromVectors();
                }
            }
            return true;
        }

        return ParseFGA(text, outData, outError);
    }

    std::shared_ptr<const ParticleVectorFieldData> ParticleVectorFieldData::AcquireCached(
        const std::string& path,
        std::string* outError) {
        if (outError) outError->clear();
        if (path.empty()) return nullptr;

        const uint64_t rev = ComputeRevisionTag(path);
        const VFCacheKey key{ path, rev };
        {
            auto& state = GetVFCacheState();
            std::lock_guard<std::mutex> lock(state.Mutex);
            auto it = state.Entries.find(key);
            if (it != state.Entries.end()) {
                if (auto existing = it->second.lock()) {
                    return existing;
                }
            }
        }

        auto loaded = std::make_shared<ParticleVectorFieldData>();
        if (!LoadFromFile(path, *loaded, outError)) {
            return nullptr;
        }

        {
            auto& state = GetVFCacheState();
            std::lock_guard<std::mutex> lock(state.Mutex);
            for (auto it = state.Entries.begin(); it != state.Entries.end();) {
                if (it->second.expired()) {
                    it = state.Entries.erase(it);
                } else {
                    ++it;
                }
            }
            state.Entries[key] = loaded;
        }
        return loaded;
    }

    void ParticleVectorFieldData::ClearCache() {
        auto& state = GetVFCacheState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Entries.clear();
    }

} // namespace Kite
