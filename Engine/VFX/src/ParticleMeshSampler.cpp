#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/VertexPacking.hpp>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace Kite {

    namespace {
        std::string LowerExt(const std::filesystem::path& p) {
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return ext;
        }

        uint64_t FNV1aMix(uint64_t h, const void* data, size_t size) noexcept {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                h ^= static_cast<uint64_t>(bytes[i]);
                h *= 1099511628211ULL;
            }
            return h;
        }

        std::mutex& SamplerCacheMutex() {
            static std::mutex m;
            return m;
        }

        std::unordered_map<std::string, std::shared_ptr<const ParticleMeshSampler>>& SamplerCacheMap() {
            static std::unordered_map<std::string, std::shared_ptr<const ParticleMeshSampler>> cache;
            return cache;
        }
    } // namespace

    void ParticleMeshSampler::Reset() {
        m_Triangles.clear();
        m_Vertices.clear();
        m_AliasTable.clear();
        m_Cdf.clear();
        m_TotalArea = 0.0f;
        m_ContentHash = 0ull;
        m_LastError.clear();
    }

    void ParticleMeshSampler::RebuildDistributionAndHash() {
        const size_t n = m_Triangles.size();
        m_Cdf.resize(n);
        m_AliasTable.resize(n);

        double accum = 0.0;
        for (size_t i = 0; i < n; ++i) {
            accum += static_cast<double>(m_Triangles[i].Area);
            m_Cdf[i] = static_cast<float>(accum / static_cast<double>(m_TotalArea));
        }
        m_Cdf.back() = 1.0f;

        if (n == 1u) {
            m_AliasTable[0].ProbThreshold = 1.0f;
            m_AliasTable[0].AliasIndex = 0u;
        } else {
            // Vose O(N) alias table weighted by triangle surface area
            std::vector<double> scaled(n, 0.0);
            std::vector<uint32_t> smallWork;
            std::vector<uint32_t> largeWork;
            smallWork.reserve(n);
            largeWork.reserve(n);

            const double invTotal = static_cast<double>(n) / static_cast<double>(m_TotalArea);
            for (size_t i = 0; i < n; ++i) {
                scaled[i] = static_cast<double>(m_Triangles[i].Area) * invTotal;
                if (scaled[i] < 1.0) {
                    smallWork.push_back(static_cast<uint32_t>(i));
                } else {
                    largeWork.push_back(static_cast<uint32_t>(i));
                }
            }

            while (!smallWork.empty() && !largeWork.empty()) {
                const uint32_t s = smallWork.back();
                smallWork.pop_back();
                const uint32_t l = largeWork.back();
                largeWork.pop_back();

                m_AliasTable[s].ProbThreshold = std::clamp(static_cast<float>(scaled[s]), 0.0f, 1.0f);
                m_AliasTable[s].AliasIndex = l;

                scaled[l] = (scaled[l] + scaled[s]) - 1.0;
                if (scaled[l] < 1.0) {
                    smallWork.push_back(l);
                } else {
                    largeWork.push_back(l);
                }
            }

            for (uint32_t idx : largeWork) {
                m_AliasTable[idx].ProbThreshold = 1.0f;
                m_AliasTable[idx].AliasIndex = idx;
            }
            for (uint32_t idx : smallWork) {
                m_AliasTable[idx].ProbThreshold = 1.0f;
                m_AliasTable[idx].AliasIndex = idx;
            }
        }

        uint64_t h = 14695981039346656037ULL;
        const uint32_t vCount = static_cast<uint32_t>(m_Vertices.size());
        const uint32_t tCount = static_cast<uint32_t>(m_AliasTable.size());
        h = FNV1aMix(h, &vCount, sizeof(vCount));
        h = FNV1aMix(h, &tCount, sizeof(tCount));
        if (!m_Vertices.empty()) {
            h = FNV1aMix(h, m_Vertices.data(), m_Vertices.size() * sizeof(ParticleMeshVertex));
        }
        if (!m_AliasTable.empty()) {
            h = FNV1aMix(h, m_AliasTable.data(), m_AliasTable.size() * sizeof(ParticleMeshAliasEntry));
        }
        m_ContentHash = h;
    }

    bool ParticleMeshSampler::Build(const std::vector<glm::vec3>& positions,
                                   const std::vector<uint32_t>& indices,
                                   const std::vector<glm::vec3>& normals) {
        Reset();
        if (positions.empty() || indices.size() < 3) {
            m_LastError = "Mesh positions or indices are empty";
            return false;
        }

        const bool hasNormals = (normals.size() == positions.size());
        m_Vertices.resize(positions.size());
        for (size_t vi = 0; vi < positions.size(); ++vi) {
            m_Vertices[vi].Position = positions[vi];
            m_Vertices[vi].Normal = hasNormals ? normals[vi] : glm::vec3(0.0f, 1.0f, 0.0f);
        }

        m_Triangles.reserve(indices.size() / 3);
        m_AliasTable.reserve(indices.size() / 3);
        float accumArea = 0.0f;

        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            const uint32_t idx0 = indices[i];
            const uint32_t idx1 = indices[i + 1];
            const uint32_t idx2 = indices[i + 2];
            if (idx0 >= positions.size() || idx1 >= positions.size() || idx2 >= positions.size()) {
                continue;
            }

            const glm::vec3& v0 = positions[idx0];
            const glm::vec3& v1 = positions[idx1];
            const glm::vec3& v2 = positions[idx2];

            const glm::vec3 crossP = glm::cross(v1 - v0, v2 - v0);
            const float area = 0.5f * glm::length(crossP);
            if (area <= 1e-7f || !std::isfinite(area)) {
                continue; // Exclude degenerate triangle
            }

            ParticleMeshTriangle tri;
            tri.V0 = v0;
            tri.V1 = v1;
            tri.V2 = v2;
            tri.Area = area;
            tri.HasNormals = hasNormals;
            if (hasNormals) {
                tri.N0 = normals[idx0];
                tri.N1 = normals[idx1];
                tri.N2 = normals[idx2];
            }
            m_Triangles.push_back(tri);

            ParticleMeshAliasEntry alias{};
            alias.I0 = idx0;
            alias.I1 = idx1;
            alias.I2 = idx2;
            alias.Flags = hasNormals ? 1u : 0u;
            m_AliasTable.push_back(alias);
            accumArea += area;
        }

        if (m_Triangles.empty() || accumArea <= 1e-7f) {
            Reset();
            m_LastError = "No non-degenerate triangles found in mesh";
            return false;
        }

        m_TotalArea = accumArea;
        RebuildDistributionAndHash();
        return true;
    }

    bool ParticleMeshSampler::BuildFromTriangles(const std::vector<ParticleMeshTriangle>& triangles) {
        Reset();
        m_Triangles.reserve(triangles.size());
        m_Vertices.reserve(triangles.size() * 3u);
        m_AliasTable.reserve(triangles.size());
        float accumArea = 0.0f;

        for (const auto& tri : triangles) {
            if (tri.Area > 1e-7f && std::isfinite(tri.Area)) {
                const uint32_t baseV = static_cast<uint32_t>(m_Vertices.size());
                m_Vertices.push_back({ tri.V0, tri.HasNormals ? tri.N0 : glm::vec3(0.0f, 1.0f, 0.0f) });
                m_Vertices.push_back({ tri.V1, tri.HasNormals ? tri.N1 : glm::vec3(0.0f, 1.0f, 0.0f) });
                m_Vertices.push_back({ tri.V2, tri.HasNormals ? tri.N2 : glm::vec3(0.0f, 1.0f, 0.0f) });

                ParticleMeshAliasEntry alias{};
                alias.I0 = baseV + 0u;
                alias.I1 = baseV + 1u;
                alias.I2 = baseV + 2u;
                alias.Flags = tri.HasNormals ? 1u : 0u;
                m_AliasTable.push_back(alias);

                m_Triangles.push_back(tri);
                accumArea += tri.Area;
            }
        }

        if (m_Triangles.empty() || accumArea <= 1e-7f) {
            Reset();
            m_LastError = "No non-degenerate triangles found in mesh";
            return false;
        }

        m_TotalArea = accumArea;
        RebuildDistributionAndHash();
        return true;
    }

    bool ParticleMeshSampler::LoadFromKiteBinaryBytes(const uint8_t* data, size_t size) {
        Reset();
        if (!data || size < sizeof(KTDCHeader)) {
            m_LastError = "Invalid or empty .kitebin buffer";
            return false;
        }

        KiteMeshSource mesh;
        KiteBinaryLoadDiagnostics diag;
        if (!AssetSerializer::DeserializeKiteBinaryFromMemory(
                std::span<const uint8_t>(data, size), mesh, &diag)) {
            m_LastError = "Failed decoding KTDC v3 .kitebin payload";
            return false;
        }
        return Build(mesh.Vertices, mesh.Indices, mesh.Normals);
    }

    bool ParticleMeshSampler::LoadFromSkelGeomV3Bytes(const uint8_t* data, size_t size) {
        Reset();
        if (!data || size < 16) {
            m_LastError = "Invalid or empty .skelgeom buffer";
            return false;
        }

        size_t offset = 0;
        auto left = [&]() -> size_t { return size - offset; };
        bool good = true;
        auto readUInt = [&]() -> uint32_t {
            if (left() < 4) { good = false; return 0; }
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(data[offset++]) << (i * 8);
            return v;
        };
        auto readFloat = [&]() -> float {
            return std::bit_cast<float>(readUInt());
        };
        auto skipString = [&]() {
            const uint32_t len = readUInt();
            if (!good || len > 1048576 || len > left()) { good = false; return; }
            offset += len;
        };

        if (size >= 4u && std::memcmp(data, "KTDC", 4) == 0) {
            SectionedBinaryReader reader;
            std::string err;
            if (!reader.Parse(std::span<const uint8_t>(data, size), "SKLG", &err)) {
                m_LastError = err.empty() ? "Invalid KTDC SKLG header" : err;
                return false;
            }
            std::span<const uint8_t> baseSpan;
            if (reader.ReadSection("BASE", 4u, baseSpan, &err) != SectionedBinaryReader::SectionReadStatus::Ok &&
                reader.ReadSection("BASE", 3u, baseSpan, &err) != SectionedBinaryReader::SectionReadStatus::Ok) {
                m_LastError = err.empty() ? "Missing BASE section in KTDC SKLG" : err;
                return false;
            }
            return LoadFromSkelGeomV3Bytes(baseSpan.data(), baseSpan.size());
        }

        constexpr uint32_t kSkelGeomMagic = 0x424D534Bu;
        if (readUInt() != kSkelGeomMagic) {
            m_LastError = "Invalid .skelgeom magic";
            return false;
        }
        const uint32_t version = readUInt();
        if (!good || (version != 3u && version != 4u)) {
            m_LastError = "Unsupported .skelgeom schema version (expected v3 or v4)";
            return false;
        }
        skipString(); // skeleton signature
        skipString(); // mesh name
        const uint32_t vertices = readUInt();
        const uint32_t indices = readUInt();
        const uint32_t submeshes = readUInt();
        const uint32_t slots = readUInt();
        for (int i = 0; i < 6; ++i) (void)readFloat(); // bounds lo/hi
        (void)submeshes;
        (void)slots;

        const uint64_t kSkeletalVertexStride = (version == 4u) ? 48ull : 96ull;
        const uint64_t requiredBytes = static_cast<uint64_t>(vertices) * kSkeletalVertexStride +
                                       static_cast<uint64_t>(indices) * sizeof(uint32_t);
        if (!good || vertices == 0 || indices < 3 || indices % 3 != 0 || requiredBytes > left()) {
            m_LastError = "Invalid or truncated .skelgeom geometry payload";
            return false;
        }

        std::vector<glm::vec3> positions(vertices);
        std::vector<glm::vec3> normals(vertices);
        for (uint32_t i = 0; i < vertices; ++i) {
            positions[i] = glm::vec3(readFloat(), readFloat(), readFloat());
            if (version == 4u) {
                if (!good || left() < 36) {
                    m_LastError = "Truncated .skelgeom v4 vertex stride";
                    return false;
                }
                int16_t oct[2]{};
                std::memcpy(oct, data + offset, sizeof(oct));
                normals[i] = VertexPacking::UnpackOctahedralSnorm16(oct);
                // Skip NormalOct(4) + TangentOct(4) + TexCoord(4) + Color(4) + JointIndices(8) + JointWeights(4) + TexCoord1(4) + MorphAux(4) = 36 bytes.
                offset += 36;
            } else {
                normals[i] = glm::vec3(readFloat(), readFloat(), readFloat());
                // Skip Tangent(16) + TexCoord(8) + Color(16) + JointIndices(16) + JointWeights(16) = 72 bytes.
                if (!good || left() < 72) {
                    m_LastError = "Truncated .skelgeom v3 vertex stride";
                    return false;
                }
                offset += 72;
            }
        }

        std::vector<uint32_t> indexVec(indices);
        for (uint32_t i = 0; i < indices; ++i) {
            indexVec[i] = readUInt();
        }
        if (!good) {
            m_LastError = "Truncated .skelgeom v3 index buffer";
            return false;
        }

        return Build(positions, indexVec, normals);
    }

    bool ParticleMeshSampler::LoadFromVFS(const std::string& vfsPath) {
        Reset();
        if (vfsPath.empty()) {
            m_LastError = "Empty VFS mesh path";
            return false;
        }

        const auto path = PathFromUtf8(vfsPath);
        const std::string ext = LowerExt(path);
        if (ext == ".obj") {
            m_LastError = "Raw .obj meshes are unsupported in VFS/Data.kitepak; use native .kiteasset/.kitemesh/.kitebin or .skelgeom v3";
            return false;
        }

        if (ext == ".skelgeom") {
            const auto bytes = FileSystem::ReadBinaryFile(path);
            if (bytes.empty()) {
                m_LastError = "Failed to read .skelgeom from VFS: " + vfsPath;
                return false;
            }
            return LoadFromSkelGeomV3Bytes(bytes.data(), bytes.size());
        }

        if (ext == ".kitebin") {
            const auto bytes = FileSystem::ReadBinaryFile(path);
            if (bytes.empty()) {
                m_LastError = "Failed to read .kitebin from VFS: " + vfsPath;
                return false;
            }
            return LoadFromKiteBinaryBytes(bytes.data(), bytes.size());
        }

        auto tryLoadCachedOrResolvedMesh = [&](const std::string& formatLabel) -> bool {
            const auto cachePath = path.parent_path() / ".cache" / (path.stem().wstring() + L".kitebin");
            const auto cacheBytes = FileSystem::ReadBinaryFile(cachePath);
            if (!cacheBytes.empty() && LoadFromKiteBinaryBytes(cacheBytes.data(), cacheBytes.size())) {
                return true;
            }
            const auto resolved = FileSystem::ResolveAssetPath(path);
            const auto loaded = AssetSerializer::LoadMesh(resolved.empty() ? path : resolved);
            if (loaded.Success) {
                return Build(loaded.SourceData.Vertices, loaded.SourceData.Indices, loaded.SourceData.Normals);
            }
            m_LastError = "Failed to load " + formatLabel + " from VFS: " + vfsPath;
            return false;
        };

        if (ext == ".kiteasset") {
            const std::string text = FileSystem::ReadTextFile(path);
            if (text.empty()) {
                m_LastError = "Failed to read .kiteasset from VFS: " + vfsPath;
                return false;
            }
            AssetDocument doc;
            std::string err;
            if (!AssetDSL::ParseSource(text, doc, &err) || !doc.Root) {
                m_LastError = "Failed to parse mesh .kiteasset: " + err;
                return false;
            }
            if (doc.Kind == AssetKind::SkeletalMesh || doc.Root->Type == "SkeletalMesh") {
                const std::string geomRef = doc.Root->GetString("geometryRef");
                if (geomRef.empty()) {
                    m_LastError = "SkeletalMesh asset missing geometryRef";
                    return false;
                }
                return LoadFromVFS(geomRef);
            }
            const std::string meshRef = doc.Root->HasProperty("geometryRef")
                ? doc.Root->GetString("geometryRef")
                : doc.Root->GetString("meshRef", doc.Root->GetString("sourcePath"));
            if (!meshRef.empty()) {
                return LoadFromVFS(meshRef);
            }
            if (doc.Kind == AssetKind::Mesh || doc.Root->Type == "Mesh") {
                if (doc.Root->HasProperty("vertices") && doc.Root->HasProperty("indices")) {
                    const auto cachePath = path.parent_path() / ".cache" / (path.stem().wstring() + L".kitebin");
                    const auto cacheBytes = FileSystem::ReadBinaryFile(cachePath);
                    if (!cacheBytes.empty() && LoadFromKiteBinaryBytes(cacheBytes.data(), cacheBytes.size())) {
                        return true;
                    }
                    const auto positions = doc.Root->GetProperty("vertices")->AsVec3Array();
                    const auto normals = doc.Root->HasProperty("normals")
                        ? doc.Root->GetProperty("normals")->AsVec3Array()
                        : std::vector<glm::vec3>{};
                    const auto tris = doc.Root->GetProperty("indices")->AsIVec3Array();
                    std::vector<uint32_t> indices;
                    indices.reserve(tris.size() * 3u);
                    for (const auto& t : tris) {
                        if (t.x >= 0 && t.y >= 0 && t.z >= 0) {
                            indices.push_back(static_cast<uint32_t>(t.x));
                            indices.push_back(static_cast<uint32_t>(t.y));
                            indices.push_back(static_cast<uint32_t>(t.z));
                        }
                    }
                    if (!positions.empty() && !indices.empty()) {
                        return Build(positions, indices, normals);
                    }
                }
                return tryLoadCachedOrResolvedMesh("native mesh .kiteasset");
            }
            m_LastError = "Mesh .kiteasset missing geometryRef/meshRef";
            return false;
        }

        if (ext == ".kitemesh" || ext == ".kite") {
            return tryLoadCachedOrResolvedMesh("native .kitemesh/.kite");
        }

        m_LastError = "Unsupported VFS mesh extension for ParticleMeshSampler: " + ext;
        return false;
    }

    std::shared_ptr<const ParticleMeshSampler> ParticleMeshSampler::AcquireCached(const std::string& vfsPath) {
        if (vfsPath.empty()) return nullptr;
        const std::string key = vfsPath + "|" + PathToUtf8(FileSystem::GetAssetDirectory());
        {
            std::scoped_lock lock(SamplerCacheMutex());
            const auto it = SamplerCacheMap().find(key);
            if (it != SamplerCacheMap().end()) {
                return it->second;
            }
        }

        auto sampler = std::make_shared<ParticleMeshSampler>();
        if (!sampler->LoadFromVFS(vfsPath) || !sampler->IsValid()) {
            return nullptr;
        }

        std::scoped_lock lock(SamplerCacheMutex());
        const auto [it, inserted] = SamplerCacheMap().emplace(key, sampler);
        (void)inserted;
        return it->second;
    }

    void ParticleMeshSampler::ClearCache() {
        std::scoped_lock lock(SamplerCacheMutex());
        SamplerCacheMap().clear();
    }

    bool ParticleMeshSampler::Sample(glm::vec3& outPos, glm::vec3& outNormal, std::mt19937& rng) const {
        if (!IsValid()) {
            m_LastError = "MeshSurface sampler has no valid geometry (empty or degenerate); falling back to origin point.";
            outPos = glm::vec3(0.0f);
            outNormal = glm::vec3(0.0f, 1.0f, 0.0f);
            return false;
        }

        std::uniform_real_distribution<float> dist01(0.0f, 1.0f);
        return SampleDeterministic(outPos, outNormal, dist01(rng), dist01(rng), dist01(rng));
    }

    bool ParticleMeshSampler::SampleDeterministic(glm::vec3& outPos, glm::vec3& outNormal, float uTri, float uBary1, float uBary2) const {
        if (!IsValid()) {
            m_LastError = "MeshSurface sampler has no valid geometry (empty or degenerate); falling back to origin point.";
            outPos = glm::vec3(0.0f);
            outNormal = glm::vec3(0.0f, 1.0f, 0.0f);
            return false;
        }

        uTri = std::clamp(uTri, 0.0f, 1.0f);
        uBary1 = std::clamp(uBary1, 0.0f, 1.0f);
        uBary2 = std::clamp(uBary2, 0.0f, 1.0f);

        auto it = std::lower_bound(m_Cdf.begin(), m_Cdf.end(), uTri);
        size_t triIdx = 0;
        if (it != m_Cdf.end()) {
            triIdx = std::min(static_cast<size_t>(std::distance(m_Cdf.begin(), it)), m_Triangles.size() - 1);
        } else {
            triIdx = m_Triangles.size() - 1;
        }

        const auto& tri = m_Triangles[triIdx];

        // Square-root barycentric coordinates (Turk 1990)
        float sqrtU1 = std::sqrt(uBary1);
        float u = 1.0f - sqrtU1;
        float v = uBary2 * sqrtU1;
        float w = 1.0f - u - v;

        outPos = u * tri.V0 + v * tri.V1 + w * tri.V2;

        if (tri.HasNormals) {
            glm::vec3 interpNormal = u * tri.N0 + v * tri.N1 + w * tri.N2;
            float lenSq = glm::dot(interpNormal, interpNormal);
            if (lenSq > 1e-8f) {
                outNormal = interpNormal * (1.0f / std::sqrt(lenSq));
                return true;
            }
        }

        glm::vec3 e1 = tri.V1 - tri.V0;
        glm::vec3 e2 = tri.V2 - tri.V0;
        glm::vec3 faceNormal = glm::cross(e1, e2);
        float fnLenSq = glm::dot(faceNormal, faceNormal);
        if (fnLenSq > 1e-8f) {
            outNormal = faceNormal * (1.0f / std::sqrt(fnLenSq));
        } else {
            outNormal = glm::vec3(0.0f, 1.0f, 0.0f);
        }
        return true;
    }

    bool ParticleMeshSampler::SampleAliasDeterministic(glm::vec3& outPos,
                                                       glm::vec3& outNormal,
                                                       float uTri,
                                                       float uCoin,
                                                       float uBary1,
                                                       float uBary2) const {
        if (!IsValid() || m_AliasTable.empty() || m_Vertices.empty()) {
            m_LastError = "MeshSurface sampler has no valid geometry (empty or degenerate); falling back to origin point.";
            outPos = glm::vec3(0.0f);
            outNormal = glm::vec3(0.0f, 1.0f, 0.0f);
            return false;
        }

        const uint32_t triCount = static_cast<uint32_t>(m_AliasTable.size());
        const float triScaled = std::clamp(uTri, 0.0f, 0.9999999f) * static_cast<float>(triCount);
        const uint32_t bucket = std::min(triCount - 1u, static_cast<uint32_t>(triScaled));
        const auto& bEntry = m_AliasTable[bucket];
        const uint32_t chosenIdx = (std::clamp(uCoin, 0.0f, 1.0f) < bEntry.ProbThreshold)
            ? bucket
            : bEntry.AliasIndex;
        const auto& chosen = m_AliasTable[std::min(chosenIdx, triCount - 1u)];

        const float b1 = std::clamp(uBary1, 0.0f, 1.0f);
        const float b2 = std::clamp(uBary2, 0.0f, 1.0f);
        const float sqrtU1 = std::sqrt(b1);
        const float u = 1.0f - sqrtU1;
        const float v = b2 * sqrtU1;
        const float w = 1.0f - u - v;

        const auto& v0 = m_Vertices[chosen.I0];
        const auto& v1 = m_Vertices[chosen.I1];
        const auto& v2 = m_Vertices[chosen.I2];
        outPos = u * v0.Position + v * v1.Position + w * v2.Position;

        if ((chosen.Flags & 1u) != 0u) {
            const glm::vec3 interpNormal = u * v0.Normal + v * v1.Normal + w * v2.Normal;
            const float lenSq = glm::dot(interpNormal, interpNormal);
            if (lenSq > 1e-8f) {
                outNormal = interpNormal * (1.0f / std::sqrt(lenSq));
                return true;
            }
        }

        const glm::vec3 faceNormal = glm::cross(v1.Position - v0.Position, v2.Position - v0.Position);
        const float fnLenSq = glm::dot(faceNormal, faceNormal);
        outNormal = (fnLenSq > 1e-8f) ? (faceNormal * (1.0f / std::sqrt(fnLenSq))) : glm::vec3(0.0f, 1.0f, 0.0f);
        return true;
    }

} // namespace Kite
