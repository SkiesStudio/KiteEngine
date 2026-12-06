#include <Kite/StaticRTFallbackProxy.hpp>
#include <Kite/AssetSerializer.hpp>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite {

    namespace {

        bool IsFiniteVec3(const glm::vec3& v) noexcept {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        struct alignas(4) RTProxyBinaryHeader {
            uint32_t Magic = kStaticRTFallbackProxyMagic;
            uint32_t SchemaVersion = kStaticRTFallbackProxySchemaVersion;
            uint32_t SourceTriangleCount = 0u;
            uint32_t SourceVertexCount = 0u;
            uint32_t VertexCount = 0u;
            uint32_t IndexCount = 0u;
            float RelativeError = 0.0f;
            float ObjectSpaceError = 0.0f;
            float BoundsMin[3]{};
            float BoundsMax[3]{};
            uint8_t SourceGeometryHash[32]{};
        };
        static_assert(sizeof(RTProxyBinaryHeader) == 88u, "RTProxyBinaryHeader must remain 88 bytes");

    } // namespace

    SHA256Digest StaticRTFallbackProxyBuilder::ComputeProfileHash(const StaticRTFallbackProxyProfile& profile) {
        SHA256Hasher hasher;
        hasher.Update("KITE_RTPR_PROFILE_V1");
        hasher.Update(&profile.TargetTriangleRatio, sizeof(profile.TargetTriangleRatio));
        hasher.UpdateU32(profile.MinTriangleCount);
        hasher.UpdateU32(profile.MaxTriangleCount);
        hasher.Update(&profile.MaxRelativeError, sizeof(profile.MaxRelativeError));
        hasher.UpdateU32(profile.OptimizeVertexFetch ? 1u : 0u);
        return hasher.Finalize();
    }

    SHA256Digest StaticRTFallbackProxyBuilder::ComputeSourceGeometryHash(const KiteMeshSource& source) {
        SHA256Hasher hasher;
        hasher.Update("KITE_RTPR_SRC_V1");
        hasher.UpdateU32(static_cast<uint32_t>(source.Vertices.size()));
        hasher.UpdateU32(static_cast<uint32_t>(source.Indices.size()));
        if (!source.Vertices.empty()) {
            hasher.Update(source.Vertices.data(), source.Vertices.size() * sizeof(glm::vec3));
        }
        if (!source.Indices.empty()) {
            hasher.Update(source.Indices.data(), source.Indices.size() * sizeof(uint32_t));
        }
        return hasher.Finalize();
    }

    StaticRTFallbackProxyBuildResult StaticRTFallbackProxyBuilder::Build(
        const KiteMeshSource& source,
        const StaticRTFallbackProxyProfile& profile) {
        StaticRTFallbackProxyBuildResult result;
        if (source.Vertices.empty() || source.Indices.empty() || (source.Indices.size() % 3u) != 0u) {
            result.ErrorMessage = "RT proxy source mesh must have non-empty vertices and triangle indices";
            return result;
        }
        for (const uint32_t idx : source.Indices) {
            if (idx >= source.Vertices.size()) {
                result.ErrorMessage = "RT proxy source index out of range";
                return result;
            }
        }
        for (const auto& p : source.Vertices) {
            if (!IsFiniteVec3(p)) {
                result.ErrorMessage = "RT proxy source vertex contains non-finite coordinates";
                return result;
            }
        }

        const uint32_t srcIndexCount = static_cast<uint32_t>(source.Indices.size());
        const uint32_t srcTriCount = srcIndexCount / 3u;
        const float ratio = std::clamp(profile.TargetTriangleRatio, 0.005f, 1.0f);
        const uint32_t desiredTrisByRatio = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<double>(srcTriCount) * ratio)));
        const uint32_t minTris = std::min(srcTriCount, std::max(1u, profile.MinTriangleCount));
        const uint32_t maxTris = std::max(minTris, profile.MaxTriangleCount);
        const uint32_t targetTris = std::min(srcTriCount, std::clamp(desiredTrisByRatio, minTris, maxTris));
        const size_t targetIndexCount = static_cast<size_t>(targetTris) * 3u;

        std::vector<uint32_t> proxyIndices = source.Indices;
        float relError = 0.0f;
        if (srcIndexCount > targetIndexCount) {
            std::vector<uint32_t> simplified(srcIndexCount);
            const size_t simplifiedCount = meshopt_simplify(
                simplified.data(),
                source.Indices.data(),
                srcIndexCount,
                &source.Vertices[0].x,
                source.Vertices.size(),
                sizeof(glm::vec3),
                targetIndexCount,
                std::clamp(profile.MaxRelativeError, 0.0001f, 1.0f),
                0u,
                &relError);
            if (simplifiedCount >= 3u && (simplifiedCount % 3u) == 0u) {
                simplified.resize(simplifiedCount);
                proxyIndices = std::move(simplified);
            } else {
                relError = 0.0f;
            }
        }

        std::vector<unsigned int> remap(source.Vertices.size(), ~0u);
        const size_t uniqueVerts = meshopt_optimizeVertexFetchRemap(
            remap.data(), proxyIndices.data(), proxyIndices.size(), source.Vertices.size());
        if (uniqueVerts == 0u) {
            result.ErrorMessage = "RT proxy compaction produced 0 vertices";
            return result;
        }

        result.Data.SchemaVersion = kStaticRTFallbackProxySchemaVersion;
        result.Data.SourceTriangleCount = srcTriCount;
        result.Data.SourceVertexCount = static_cast<uint32_t>(source.Vertices.size());
        result.Data.RelativeError = relError;
        result.Data.SourceGeometryHash = ComputeSourceGeometryHash(source);
        result.Data.Positions.resize(uniqueVerts);
        meshopt_remapVertexBuffer(
            result.Data.Positions.data(),
            source.Vertices.data(),
            source.Vertices.size(),
            sizeof(glm::vec3),
            remap.data());
        result.Data.Indices = std::move(proxyIndices);
        meshopt_remapIndexBuffer(
            result.Data.Indices.data(),
            result.Data.Indices.data(),
            result.Data.Indices.size(),
            remap.data());

        if (profile.OptimizeVertexFetch) {
            meshopt_optimizeVertexCache(
                result.Data.Indices.data(),
                result.Data.Indices.data(),
                result.Data.Indices.size(),
                uniqueVerts);
        }

        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        for (const auto& p : result.Data.Positions) {
            bMin = glm::min(bMin, p);
            bMax = glm::max(bMax, p);
        }
        result.Data.BoundsMin = bMin;
        result.Data.BoundsMax = bMax;
        result.Data.ObjectSpaceError = relError * glm::length(bMax - bMin);
        result.Success = Validate(result.Data, &source, &result.ErrorMessage);
        return result;
    }

    bool StaticRTFallbackProxyBuilder::Validate(
        const StaticRTFallbackProxyData& proxy,
        const KiteMeshSource* expectedSource,
        std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };
        if (proxy.SchemaVersion != kStaticRTFallbackProxySchemaVersion) {
            return fail("Unsupported RT fallback proxy schema version");
        }
        if (proxy.Positions.empty() || proxy.Indices.empty() || (proxy.Indices.size() % 3u) != 0u) {
            return fail("RT fallback proxy has empty or non-triangle geometry");
        }
        if (!IsFiniteVec3(proxy.BoundsMin) || !IsFiniteVec3(proxy.BoundsMax)) {
            return fail("RT fallback proxy contains non-finite bounds");
        }
        for (const auto& p : proxy.Positions) {
            if (!IsFiniteVec3(p)) {
                return fail("RT fallback proxy contains non-finite vertex position");
            }
        }
        const uint32_t vCount = static_cast<uint32_t>(proxy.Positions.size());
        for (const uint32_t idx : proxy.Indices) {
            if (idx >= vCount) {
                return fail("RT fallback proxy index out of range");
            }
        }
        if (expectedSource) {
            const auto expectedHash = ComputeSourceGeometryHash(*expectedSource);
            if (proxy.SourceGeometryHash != expectedHash) {
                return fail("RT fallback proxy source geometry hash mismatch");
            }
        }
        return true;
    }

    bool StaticRTFallbackProxyBuilder::SerializeRTProxySection(
        const StaticRTFallbackProxyData& proxy,
        std::vector<uint8_t>& outPayload,
        std::string* outError) {
        if (!Validate(proxy, nullptr, outError)) {
            return false;
        }
        RTProxyBinaryHeader hdr{};
        hdr.Magic = kStaticRTFallbackProxyMagic;
        hdr.SchemaVersion = proxy.SchemaVersion;
        hdr.SourceTriangleCount = proxy.SourceTriangleCount;
        hdr.SourceVertexCount = proxy.SourceVertexCount;
        hdr.VertexCount = static_cast<uint32_t>(proxy.Positions.size());
        hdr.IndexCount = static_cast<uint32_t>(proxy.Indices.size());
        hdr.RelativeError = proxy.RelativeError;
        hdr.ObjectSpaceError = proxy.ObjectSpaceError;
        hdr.BoundsMin[0] = proxy.BoundsMin.x;
        hdr.BoundsMin[1] = proxy.BoundsMin.y;
        hdr.BoundsMin[2] = proxy.BoundsMin.z;
        hdr.BoundsMax[0] = proxy.BoundsMax.x;
        hdr.BoundsMax[1] = proxy.BoundsMax.y;
        hdr.BoundsMax[2] = proxy.BoundsMax.z;
        std::memcpy(hdr.SourceGeometryHash, proxy.SourceGeometryHash.Bytes.data(), 32u);

        const size_t posBytes = proxy.Positions.size() * sizeof(glm::vec3);
        const size_t idxBytes = proxy.Indices.size() * sizeof(uint32_t);
        outPayload.resize(sizeof(RTProxyBinaryHeader) + posBytes + idxBytes);
        std::memcpy(outPayload.data(), &hdr, sizeof(RTProxyBinaryHeader));
        std::memcpy(outPayload.data() + sizeof(RTProxyBinaryHeader), proxy.Positions.data(), posBytes);
        std::memcpy(outPayload.data() + sizeof(RTProxyBinaryHeader) + posBytes, proxy.Indices.data(), idxBytes);
        return true;
    }

    bool StaticRTFallbackProxyBuilder::DeserializeRTProxySection(
        std::span<const uint8_t> payload,
        StaticRTFallbackProxyData& outProxy,
        std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };
        if (payload.size() < sizeof(RTProxyBinaryHeader)) {
            return fail("RTPR payload smaller than header");
        }
        RTProxyBinaryHeader hdr{};
        std::memcpy(&hdr, payload.data(), sizeof(RTProxyBinaryHeader));
        if (hdr.Magic != kStaticRTFallbackProxyMagic || hdr.SchemaVersion != kStaticRTFallbackProxySchemaVersion) {
            return fail("Invalid RTPR header magic or schema version");
        }
        if (hdr.VertexCount == 0u || hdr.IndexCount == 0u || (hdr.IndexCount % 3u) != 0u) {
            return fail("Invalid RTPR vertex/index counts");
        }
        const uint64_t posBytes = static_cast<uint64_t>(hdr.VertexCount) * sizeof(glm::vec3);
        const uint64_t idxBytes = static_cast<uint64_t>(hdr.IndexCount) * sizeof(uint32_t);
        const uint64_t expectedSize = static_cast<uint64_t>(sizeof(RTProxyBinaryHeader)) + posBytes + idxBytes;
        if (payload.size() != expectedSize) {
            return fail("RTPR payload size mismatch");
        }

        StaticRTFallbackProxyData decoded{};
        decoded.SchemaVersion = hdr.SchemaVersion;
        decoded.SourceTriangleCount = hdr.SourceTriangleCount;
        decoded.SourceVertexCount = hdr.SourceVertexCount;
        decoded.RelativeError = hdr.RelativeError;
        decoded.ObjectSpaceError = hdr.ObjectSpaceError;
        decoded.BoundsMin = { hdr.BoundsMin[0], hdr.BoundsMin[1], hdr.BoundsMin[2] };
        decoded.BoundsMax = { hdr.BoundsMax[0], hdr.BoundsMax[1], hdr.BoundsMax[2] };
        std::memcpy(decoded.SourceGeometryHash.Bytes.data(), hdr.SourceGeometryHash, 32u);
        decoded.Positions.resize(hdr.VertexCount);
        decoded.Indices.resize(hdr.IndexCount);
        std::memcpy(decoded.Positions.data(), payload.data() + sizeof(RTProxyBinaryHeader), static_cast<size_t>(posBytes));
        std::memcpy(decoded.Indices.data(), payload.data() + sizeof(RTProxyBinaryHeader) + static_cast<size_t>(posBytes), static_cast<size_t>(idxBytes));

        if (!Validate(decoded, nullptr, outError)) {
            return false;
        }
        outProxy = std::move(decoded);
        return true;
    }

    bool StaticRTFallbackProxyBuilder::MakeKTDCSection(
        const StaticRTFallbackProxyData& proxy,
        SectionedBinaryWriter::SectionInput& outSection,
        std::string* outError) {
        std::vector<uint8_t> payload;
        if (!SerializeRTProxySection(proxy, payload, outError)) {
            return false;
        }
        std::memcpy(outSection.FourCC, "RTPR", 4);
        outSection.SchemaVersion = kStaticRTFallbackProxySchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        outSection.UncompressedSizeOrFlags = static_cast<uint32_t>(payload.size());
        outSection.Data = std::move(payload);
        return true;
    }

} // namespace Kite
