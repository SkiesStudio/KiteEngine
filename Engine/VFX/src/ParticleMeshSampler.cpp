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

namespace Kite {

    namespace {
        std::string LowerExt(const std::filesystem::path& p) {
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return ext;
        }
    } // namespace

    void ParticleMeshSampler::Reset() {
        m_Triangles.clear();
        m_Cdf.clear();
        m_TotalArea = 0.0f;
        m_LastError.clear();
    }

    bool ParticleMeshSampler::Build(const std::vector<glm::vec3>& positions,
                                   const std::vector<uint32_t>& indices,
                                   const std::vector<glm::vec3>& normals) {
        Reset();
        if (positions.empty() || indices.size() < 3) {
            m_LastError = "Mesh positions or indices are empty";
            return false;
        }

        bool hasNormals = (normals.size() == positions.size());
        std::vector<ParticleMeshTriangle> candidateTriangles;
        candidateTriangles.reserve(indices.size() / 3);

        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            uint32_t idx0 = indices[i];
            uint32_t idx1 = indices[i + 1];
            uint32_t idx2 = indices[i + 2];
            if (idx0 >= positions.size() || idx1 >= positions.size() || idx2 >= positions.size()) {
                continue;
            }

            glm::vec3 v0 = positions[idx0];
            glm::vec3 v1 = positions[idx1];
            glm::vec3 v2 = positions[idx2];

            glm::vec3 crossP = glm::cross(v1 - v0, v2 - v0);
            float area = 0.5f * glm::length(crossP);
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
            candidateTriangles.push_back(tri);
        }

        return BuildFromTriangles(candidateTriangles);
    }

    bool ParticleMeshSampler::BuildFromTriangles(const std::vector<ParticleMeshTriangle>& triangles) {
        Reset();
        m_Triangles.reserve(triangles.size());
        float accumArea = 0.0f;

        for (const auto& tri : triangles) {
            if (tri.Area > 1e-7f && std::isfinite(tri.Area)) {
                m_Triangles.push_back(tri);
                accumArea += tri.Area;
            }
        }

        if (m_Triangles.empty() || accumArea <= 1e-7f) {
            m_LastError = "No non-degenerate triangles found in mesh";
            return false;
        }

        m_TotalArea = accumArea;
        m_Cdf.resize(m_Triangles.size());
        float runningSum = 0.0f;
        for (size_t i = 0; i < m_Triangles.size(); ++i) {
            runningSum += m_Triangles[i].Area;
            m_Cdf[i] = runningSum / m_TotalArea;
        }
        m_Cdf.back() = 1.0f;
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
            m_LastError = "Raw .obj meshes are unsupported in VFS/Data.kitepak; use native .kitemesh/.kitebin or .skelgeom v3";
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
            if (meshRef.empty()) {
                m_LastError = "Mesh .kiteasset missing geometryRef/meshRef";
                return false;
            }
            return LoadFromVFS(meshRef);
        }

        if (ext == ".kitemesh" || ext == ".kite") {
            const auto cachePath = path.parent_path() / ".cache" / (path.stem().wstring() + L".kitebin");
            const auto cacheBytes = FileSystem::ReadBinaryFile(cachePath);
            if (!cacheBytes.empty() && LoadFromKiteBinaryBytes(cacheBytes.data(), cacheBytes.size())) {
                return true;
            }
            const auto loaded = AssetSerializer::LoadMesh(path);
            if (loaded.Success) {
                return Build(loaded.SourceData.Vertices, loaded.SourceData.Indices, loaded.SourceData.Normals);
            }
            m_LastError = "Failed to load native .kitemesh/.kite from VFS: " + vfsPath;
            return false;
        }

        m_LastError = "Unsupported VFS mesh extension for ParticleMeshSampler: " + ext;
        return false;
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

} // namespace Kite
