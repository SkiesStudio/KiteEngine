#include <Axle/ParticleMeshSampler.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace Axle {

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

    bool ParticleMeshSampler::LoadFromAxleBinaryBytes(const uint8_t* data, size_t size) {
        Reset();
        if (!data || size < 8) {
            m_LastError = "Invalid or empty .axlebin buffer";
            return false;
        }

        const uint8_t* ptr = data;
        size_t remaining = size;
        if (std::memcmp(ptr, "AXLEBIN", 7) != 0) {
            m_LastError = "Invalid .axlebin magic";
            return false;
        }
        ptr += 8;
        remaining -= 8;

        if (remaining < sizeof(uint32_t)) {
            m_LastError = "Truncated .axlebin version";
            return false;
        }
        uint32_t version = 0;
        std::memcpy(&version, ptr, sizeof(uint32_t));
        ptr += sizeof(uint32_t);
        remaining -= sizeof(uint32_t);
        if (version != 1 && version != 2) {
            m_LastError = "Unsupported .axlebin version";
            return false;
        }

        if (remaining < sizeof(uint32_t)) {
            m_LastError = "Truncated .axlebin name length";
            return false;
        }
        uint32_t nameLen = 0;
        std::memcpy(&nameLen, ptr, sizeof(uint32_t));
        ptr += sizeof(uint32_t);
        remaining -= sizeof(uint32_t);
        if (nameLen > remaining) {
            m_LastError = "Truncated .axlebin name";
            return false;
        }
        ptr += nameLen;
        remaining -= nameLen;

        struct HeaderProps {
            int32_t PatternMode;
            float TileScale;
            glm::vec4 ColorPrimary;
            glm::vec4 ColorSecondary;
            glm::vec3 BoundingSize;
            glm::vec3 HalfExtent;
        };
        if (remaining < sizeof(HeaderProps) + sizeof(uint32_t) * 2) {
            m_LastError = "Truncated .axlebin header properties";
            return false;
        }
        ptr += sizeof(HeaderProps);
        remaining -= sizeof(HeaderProps);

        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        std::memcpy(&vertexCount, ptr, sizeof(uint32_t));
        std::memcpy(&indexCount, ptr + sizeof(uint32_t), sizeof(uint32_t));
        ptr += sizeof(uint32_t) * 2;
        remaining -= sizeof(uint32_t) * 2;

        const uint64_t vertBytes = static_cast<uint64_t>(vertexCount) * sizeof(glm::vec3);
        const uint64_t idxBytes = static_cast<uint64_t>(indexCount) * sizeof(uint32_t);
        if (vertexCount == 0 || indexCount < 3 || vertBytes + idxBytes > remaining) {
            m_LastError = "Invalid or truncated .axlebin geometry payload";
            return false;
        }

        std::vector<glm::vec3> positions(vertexCount);
        std::memcpy(positions.data(), ptr, static_cast<size_t>(vertBytes));
        ptr += vertBytes;
        remaining -= static_cast<size_t>(vertBytes);

        std::vector<uint32_t> indices(indexCount);
        std::memcpy(indices.data(), ptr, static_cast<size_t>(idxBytes));
        ptr += idxBytes;
        remaining -= static_cast<size_t>(idxBytes);

        std::vector<glm::vec3> normals;
        if (version >= 2 && remaining >= sizeof(uint32_t) * 2) {
            uint32_t normalCount = 0;
            uint32_t uvCount = 0;
            std::memcpy(&normalCount, ptr, sizeof(uint32_t));
            std::memcpy(&uvCount, ptr + sizeof(uint32_t), sizeof(uint32_t));
            ptr += sizeof(uint32_t) * 2;
            remaining -= sizeof(uint32_t) * 2;
            (void)uvCount;
            const uint64_t normBytes = static_cast<uint64_t>(normalCount) * sizeof(glm::vec3);
            if (normalCount == vertexCount && normBytes <= remaining) {
                normals.resize(normalCount);
                std::memcpy(normals.data(), ptr, static_cast<size_t>(normBytes));
            }
        }

        return Build(positions, indices, normals);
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

        constexpr uint32_t kSkelGeomMagic = 0x424D5341u;
        if (readUInt() != kSkelGeomMagic) {
            m_LastError = "Invalid .skelgeom magic";
            return false;
        }
        const uint32_t version = readUInt();
        if (!good || version != 3) {
            m_LastError = "Unsupported .skelgeom schema version (expected v3)";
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

        constexpr uint64_t kSkeletalVertexStride = 96;
        const uint64_t requiredBytes = static_cast<uint64_t>(vertices) * kSkeletalVertexStride +
                                       static_cast<uint64_t>(indices) * sizeof(uint32_t);
        if (!good || vertices == 0 || indices < 3 || indices % 3 != 0 || requiredBytes > left()) {
            m_LastError = "Invalid or truncated .skelgeom v3 geometry payload";
            return false;
        }

        std::vector<glm::vec3> positions(vertices);
        std::vector<glm::vec3> normals(vertices);
        for (uint32_t i = 0; i < vertices; ++i) {
            positions[i] = glm::vec3(readFloat(), readFloat(), readFloat());
            normals[i] = glm::vec3(readFloat(), readFloat(), readFloat());
            // Skip Tangent(16) + TexCoord(8) + Color(16) + JointIndices(16) + JointWeights(16) = 72 bytes.
            if (!good || left() < 72) {
                m_LastError = "Truncated .skelgeom v3 vertex stride";
                return false;
            }
            offset += 72;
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
            m_LastError = "Raw .obj meshes are unsupported in VFS/Data.axlepak; use native .axlemesh/.axlebin or .skelgeom v3";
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

        if (ext == ".axlebin") {
            const auto bytes = FileSystem::ReadBinaryFile(path);
            if (bytes.empty()) {
                m_LastError = "Failed to read .axlebin from VFS: " + vfsPath;
                return false;
            }
            return LoadFromAxleBinaryBytes(bytes.data(), bytes.size());
        }

        if (ext == ".axleasset") {
            const std::string text = FileSystem::ReadTextFile(path);
            if (text.empty()) {
                m_LastError = "Failed to read .axleasset from VFS: " + vfsPath;
                return false;
            }
            AssetDocument doc;
            std::string err;
            if (!AssetDSL::ParseSource(text, doc, &err) || !doc.Root) {
                m_LastError = "Failed to parse mesh .axleasset: " + err;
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
                m_LastError = "Mesh .axleasset missing geometryRef/meshRef";
                return false;
            }
            return LoadFromVFS(meshRef);
        }

        if (ext == ".axlemesh" || ext == ".axle") {
            const auto cachePath = path.parent_path() / ".cache" / (path.stem().wstring() + L".axlebin");
            const auto cacheBytes = FileSystem::ReadBinaryFile(cachePath);
            if (!cacheBytes.empty() && LoadFromAxleBinaryBytes(cacheBytes.data(), cacheBytes.size())) {
                return true;
            }
            const auto loaded = AssetSerializer::LoadMesh(path);
            if (loaded.Success) {
                return Build(loaded.SourceData.Vertices, loaded.SourceData.Indices, loaded.SourceData.Normals);
            }
            m_LastError = "Failed to load native .axlemesh/.axle from VFS: " + vfsPath;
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

} // namespace Axle
