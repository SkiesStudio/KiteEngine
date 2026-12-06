#include "StaticClusterDAGBuilderInternal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite {
    using namespace Kite::Detail::ClusterDAG;

    int32_t StaticClusterDAGBuilder::QuantizePositionAxis(float coord, int32_t stepShift) {
        const double invStep = std::ldexp(1.0, -stepShift);
        const double scaled = static_cast<double>(coord) * invStep;
        const long long q = std::llround(scaled);
        return static_cast<int32_t>(std::clamp<long long>(
            q,
            static_cast<long long>(std::numeric_limits<int32_t>::min() / 2),
            static_cast<long long>(std::numeric_limits<int32_t>::max() / 2)));
    }

    float StaticClusterDAGBuilder::DequantizePositionAxis(int32_t originAxis, int32_t deltaAxis, int32_t stepShift) {
        const int64_t grid = static_cast<int64_t>(originAxis) + static_cast<int64_t>(deltaAxis);
        return static_cast<float>(grid) * std::ldexp(1.0f, stepShift);
    }

    glm::vec3 StaticClusterDAGBuilder::DequantizePosition(const GPUQuantizedClusterHeader& header,
                                                            const QuantizedClusterVertex& vtx) {
        int32_t dx = 0, dy = 0, dz = 0;
        ExtractQuantizedDelta(vtx, dx, dy, dz);
        return glm::vec3(
            DequantizePositionAxis(header.OriginX, dx, header.QuantizeStepShift),
            DequantizePositionAxis(header.OriginY, dy, header.QuantizeStepShift),
            DequantizePositionAxis(header.OriginZ, dz, header.QuantizeStepShift));
    }

    uint16_t StaticClusterDAGBuilder::EncodeOctNormal16(const glm::vec3& normal) {
        glm::vec3 n = normal;
        const float len2 = glm::dot(n, n);
        n = (len2 > 1e-12f) ? (n / std::sqrt(len2)) : glm::vec3(0.0f, 0.0f, 1.0f);
        const float invL1 = 1.0f / (std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z));
        float ox = n.x * invL1;
        float oy = n.y * invL1;
        if (n.z < 0.0f) {
            const float wx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
            const float wy = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
            ox = wx;
            oy = wy;
        }
        const uint32_t qx = static_cast<uint32_t>(std::clamp(std::lround((ox * 0.5f + 0.5f) * 255.0f), 0l, 255l));
        const uint32_t qy = static_cast<uint32_t>(std::clamp(std::lround((oy * 0.5f + 0.5f) * 255.0f), 0l, 255l));
        return static_cast<uint16_t>(qx | (qy << 8u));
    }

    glm::vec3 StaticClusterDAGBuilder::DecodeOctNormal16(uint16_t packed) {
        const uint32_t ox = packed & 0xFFu;
        const uint32_t oy = (packed >> 8u) & 0xFFu;
        const float fx = static_cast<float>(ox) * (2.0f / 255.0f) - 1.0f;
        const float fy = static_cast<float>(oy) * (2.0f / 255.0f) - 1.0f;
        glm::vec3 n(fx, fy, 1.0f - std::fabs(fx) - std::fabs(fy));
        const float t = std::clamp(-n.z, 0.0f, 1.0f);
        n.x += (n.x >= 0.0f) ? -t : t;
        n.y += (n.y >= 0.0f) ? -t : t;
        const float len2 = glm::dot(n, n);
        return (len2 > 1e-12f) ? (n / std::sqrt(len2)) : glm::vec3(0.0f, 0.0f, 1.0f);
    }

    uint32_t StaticClusterDAGBuilder::EncodeTangentAngleSign(const glm::vec3& decodedNormal,
                                                             const glm::vec3& tangent,
                                                             float handednessSign,
                                                             uint32_t& outSignBit) {
        glm::vec3 b0, b1;
        BuildOrthonormalBasisCPU(decodedNormal, b0, b1);
        glm::vec3 tPerp = tangent - decodedNormal * glm::dot(decodedNormal, tangent);
        const float tLen2 = glm::dot(tPerp, tPerp);
        tPerp = (tLen2 > 1e-12f) ? (tPerp / std::sqrt(tLen2)) : b0;

        float theta = std::atan2(glm::dot(tPerp, b1), glm::dot(tPerp, b0));
        if (theta < 0.0f) {
            theta += kTwoPiF;
        }
        const uint32_t qAngle = static_cast<uint32_t>(std::lround((theta / kTwoPiF) * 1024.0f)) & 0x3FFu;
        outSignBit = (handednessSign < 0.0f) ? 1u : 0u;
        return qAngle;
    }

    glm::vec4 StaticClusterDAGBuilder::DecodeTangentAngleSign(const glm::vec3& decodedNormal,
                                                              uint32_t angle10,
                                                              uint32_t signBit) {
        glm::vec3 b0, b1;
        BuildOrthonormalBasisCPU(decodedNormal, b0, b1);
        const float angle = static_cast<float>(angle10 & 0x3FFu) * (kTwoPiF / 1024.0f);
        const glm::vec3 tangentDir = std::cos(angle) * b0 + std::sin(angle) * b1;
        return glm::vec4(tangentDir, (signBit != 0u) ? -1.0f : 1.0f);
    }

    QuantizedClusterVertex StaticClusterDAGBuilder::EncodeQuantizedClusterVertex(
        const GPUQuantizedClusterHeader& header,
        const glm::vec3& pos,
        const glm::vec3& normal,
        const glm::vec3& tangent,
        float tangentSign,
        bool hasTangent,
        const glm::vec2& uv0,
        bool isExteriorBoundary) {
        const int32_t qx = QuantizePositionAxis(pos.x, header.QuantizeStepShift);
        const int32_t qy = QuantizePositionAxis(pos.y, header.QuantizeStepShift);
        const int32_t qz = QuantizePositionAxis(pos.z, header.QuantizeStepShift);
        const int32_t dx = std::clamp(qx - header.OriginX, kStaticClusterDAGQuantizedDeltaMin, kStaticClusterDAGQuantizedDeltaMax);
        const int32_t dy = std::clamp(qy - header.OriginY, kStaticClusterDAGQuantizedDeltaMin, kStaticClusterDAGQuantizedDeltaMax);
        const int32_t dz = std::clamp(qz - header.OriginZ, kStaticClusterDAGQuantizedDeltaMin, kStaticClusterDAGQuantizedDeltaMax);

        const uint32_t ux = static_cast<uint32_t>(dx + kStaticClusterDAGQuantizedDeltaBias) & 0x3FFFu;
        const uint32_t uy = static_cast<uint32_t>(dy + kStaticClusterDAGQuantizedDeltaBias) & 0x3FFFu;
        const uint32_t uz = static_cast<uint32_t>(dz + kStaticClusterDAGQuantizedDeltaBias) & 0x3FFFu;

        uint32_t flags = 0u;
        if (isExteriorBoundary) {
            flags |= kStaticClusterDAGQVertexFlagExterior;
        }
        if (hasTangent) {
            flags |= kStaticClusterDAGQVertexFlagHasTangent;
        }

        const uint16_t oct16 = EncodeOctNormal16(normal);
        const glm::vec3 decN = DecodeOctNormal16(oct16);
        uint32_t signBit = 0u;
        const uint32_t angle10 = EncodeTangentAngleSign(decN, tangent, tangentSign, signBit);

        const float uNorm = (header.UVRangeX > 1e-8f) ? std::clamp((uv0.x - header.UVMinX) / header.UVRangeX, 0.0f, 1.0f) : 0.0f;
        const float vNorm = (header.UVRangeY > 1e-8f) ? std::clamp((uv0.y - header.UVMinY) / header.UVRangeY, 0.0f, 1.0f) : 0.0f;
        const uint32_t uQ = static_cast<uint32_t>(std::lround(uNorm * 2047.0f)) & 0x7FFu;
        const uint32_t vQ = static_cast<uint32_t>(std::lround(vNorm * 2047.0f)) & 0x7FFu;

        QuantizedClusterVertex outV{};
        outV.Word0 = ux | (uy << 14u) | ((flags & 0xFu) << 28u);
        outV.Word1 = uz | (static_cast<uint32_t>(oct16) << 14u) | (signBit << 30u) | ((hasTangent ? 1u : 0u) << 31u);
        outV.Word2 = (angle10 & 0x3FFu) | (uQ << 10u) | (vQ << 21u);
        return outV;
    }

    void StaticClusterDAGBuilder::DecodeQuantizedClusterVertex(const GPUQuantizedClusterHeader& header,
                                                               const QuantizedClusterVertex& vtx,
                                                               glm::vec3& outPos,
                                                               glm::vec3& outNormal,
                                                               glm::vec4& outTangent,
                                                               glm::vec2& outUV0,
                                                               bool* outExteriorBoundary,
                                                               bool* outHasTangent) {
        outPos = DequantizePosition(header, vtx);
        const uint16_t oct16 = static_cast<uint16_t>((vtx.Word1 >> 14u) & 0xFFFFu);
        outNormal = DecodeOctNormal16(oct16);
        const uint32_t angle10 = vtx.Word2 & 0x3FFu;
        const uint32_t signBit = (vtx.Word1 >> 30u) & 1u;
        outTangent = DecodeTangentAngleSign(outNormal, angle10, signBit);

        const uint32_t uQ = (vtx.Word2 >> 10u) & 0x7FFu;
        const uint32_t vQ = (vtx.Word2 >> 21u) & 0x7FFu;
        outUV0 = glm::vec2(
            header.UVMinX + static_cast<float>(uQ) * (header.UVRangeX / 2047.0f),
            header.UVMinY + static_cast<float>(vQ) * (header.UVRangeY / 2047.0f));

        const uint32_t flags = (vtx.Word0 >> 28u) & 0xFu;
        if (outExteriorBoundary) {
            *outExteriorBoundary = (flags & kStaticClusterDAGQVertexFlagExterior) != 0u;
        }
        if (outHasTangent) {
            *outHasTangent = (flags & kStaticClusterDAGQVertexFlagHasTangent) != 0u;
        }
    }

    bool StaticClusterDAGBuilder::PackQuantizedClusterPayload(const StaticClusterDAGData& data,
                                                              std::vector<uint8_t>& outPayload,
                                                              std::string* outError) {
        outPayload.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }
        if (data.SchemaVersion != kStaticClusterDAGSchemaVersion ||
            data.QuantizedClusterHeaders.size() != data.Nodes.size() ||
            data.QuantizedClusterVertices.size() != data.ClusterVertices.size()) {
            if (outError) {
                *outError = "PackQuantizedClusterPayload requires CDAG v2 quantized data";
            }
            return false;
        }

        const uint32_t nodeCount = static_cast<uint32_t>(data.Nodes.size());
        const uint32_t headersOff = static_cast<uint32_t>(sizeof(GPUQuantizedClusterPayloadHeader));
        const uint32_t headersBytes = nodeCount * static_cast<uint32_t>(sizeof(GPUQuantizedClusterHeader));
        const uint32_t vertsOff = AlignUp16U32(headersOff + headersBytes);
        const uint32_t vertsBytes = static_cast<uint32_t>(data.QuantizedClusterVertices.size() * sizeof(QuantizedClusterVertex));
        const uint32_t trisOff = AlignUp16U32(vertsOff + vertsBytes);

        std::vector<GPUQuantizedClusterHeader> gpuHeaders = data.QuantizedClusterHeaders;
        uint32_t runningTriBytes = 0u;
        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            const auto& n = data.Nodes[ni];
            gpuHeaders[ni].VertexByteOffset = vertsOff + n.VertexOffset * static_cast<uint32_t>(sizeof(QuantizedClusterVertex));
            gpuHeaders[ni].TriangleByteOffset = trisOff + runningTriBytes;
            runningTriBytes += AlignUp4U32(n.TriangleCount * 3u);
        }

        const uint32_t totalBytes = AlignUp16U32(trisOff + runningTriBytes);
        outPayload.assign(totalBytes, 0u);

        GPUQuantizedClusterPayloadHeader hdr{};
        hdr.Magic = kStaticClusterDAGQuantizedMagic;
        hdr.Version = kStaticClusterDAGQuantizedVersion;
        hdr.NodeCount = nodeCount;
        hdr.QuantizeStepShift = data.QuantizeStepShift;
        hdr.HeadersByteOffset = headersOff;
        hdr.VerticesByteOffset = vertsOff;
        hdr.TrianglesByteOffset = trisOff;
        hdr.TotalPayloadBytes = totalBytes;

        std::memcpy(outPayload.data(), &hdr, sizeof(hdr));
        std::memcpy(outPayload.data() + headersOff, gpuHeaders.data(), headersBytes);
        if (vertsBytes > 0u) {
            std::memcpy(outPayload.data() + vertsOff, data.QuantizedClusterVertices.data(), vertsBytes);
        }
        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            const auto& n = data.Nodes[ni];
            const size_t srcTriBytes = static_cast<size_t>(n.TriangleCount) * 3ull;
            if (srcTriBytes > 0u) {
                std::memcpy(outPayload.data() + gpuHeaders[ni].TriangleByteOffset,
                            data.ClusterTriangles.data() + n.TriangleOffset,
                            srcTriBytes);
            }
        }
        return true;
    }

    bool StaticClusterDAGBuilder::PackGPUHierarchyBlob(const StaticClusterDAGData& data,
                                                         std::vector<uint8_t>& outBlob,
                                                         std::string* outError) {
        outBlob.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }

        std::vector<uint32_t> expandedIndices;
        std::vector<uint32_t> nodeIndexOffsets(data.Nodes.size(), 0u);
        std::vector<uint32_t> tmp;
        for (size_t i = 0u; i < data.Nodes.size(); ++i) {
            nodeIndexOffsets[i] = static_cast<uint32_t>(expandedIndices.size());
            data.BuildNodeExpandedIndices(static_cast<uint32_t>(i), tmp);
            expandedIndices.insert(expandedIndices.end(), tmp.begin(), tmp.end());
        }

        const uint32_t memberChildCount = static_cast<uint32_t>(data.GroupChildNodes.size());
        const uint32_t memberTotalCount = memberChildCount + static_cast<uint32_t>(data.GroupParentNodes.size());

        const uint32_t headerPlusTableBytes = static_cast<uint32_t>(sizeof(GPUBlobHeaderV1) + sizeof(GPUBlobLevelTableV1));
        const uint32_t groupsByteOffset = AlignUp(headerPlusTableBytes, 64u);
        const uint32_t nodesByteOffset = AlignUp(groupsByteOffset + static_cast<uint32_t>(data.Groups.size() * sizeof(GPUBlobGroupV1)), 64u);
        const uint32_t membersByteOffset = AlignUp(nodesByteOffset + static_cast<uint32_t>(data.Nodes.size() * sizeof(GPUBlobNodeV1)), 16u);
        const uint32_t rootListByteOffset = AlignUp(membersByteOffset + memberTotalCount * static_cast<uint32_t>(sizeof(uint32_t)), 16u);
        const uint32_t indicesByteOffset = AlignUp(rootListByteOffset + static_cast<uint32_t>(data.RootNodeIndices.size() * sizeof(uint32_t)), 16u);
        const uint32_t totalBlobBytes = AlignUp(indicesByteOffset + static_cast<uint32_t>(expandedIndices.size() * sizeof(uint32_t)), 64u);

        outBlob.assign(totalBlobBytes, 0u);

        GPUBlobHeaderV1 hdr{};
        hdr.Magic = kStaticClusterDAGGPUMagic;
        hdr.Version = kStaticClusterDAGGPUVersion;
        hdr.NodeCount = static_cast<uint32_t>(data.Nodes.size());
        hdr.GroupCount = static_cast<uint32_t>(data.Groups.size());
        hdr.RootNodeCount = static_cast<uint32_t>(data.RootNodeIndices.size());
        hdr.LevelCount = data.LevelCount;
        hdr.TotalIndexCount = static_cast<uint32_t>(expandedIndices.size());
        hdr.Flags = 0u;
        hdr.GroupsByteOffset = groupsByteOffset;
        hdr.NodesByteOffset = nodesByteOffset;
        hdr.GroupMembersByteOffset = membersByteOffset;
        hdr.RootListByteOffset = rootListByteOffset;
        hdr.IndicesByteOffset = indicesByteOffset;
        hdr.TotalBlobBytes = totalBlobBytes;
        std::memcpy(&hdr.GeometryHashLo, data.SourceGeometryHash.Bytes.data(), 4u);
        std::memcpy(&hdr.GeometryHashHi, data.SourceGeometryHash.Bytes.data() + 4u, 4u);
        std::memcpy(outBlob.data(), &hdr, sizeof(hdr));

        GPUBlobLevelTableV1 lvlTable{};
        for (uint32_t l = 0u; l < 16u; ++l) {
            lvlTable.LevelGroupOffsets[l] = 0u;
            lvlTable.LevelGroupCounts[l] = 0u;
        }
        for (uint32_t gi = 0u; gi < static_cast<uint32_t>(data.Groups.size()); ++gi) {
            const uint32_t cl = std::min(data.Groups[gi].ChildLevel, 15u);
            if (lvlTable.LevelGroupCounts[cl] == 0u) {
                lvlTable.LevelGroupOffsets[cl] = gi;
            }
            lvlTable.LevelGroupCounts[cl] += 1u;
        }
        std::memcpy(outBlob.data() + sizeof(GPUBlobHeaderV1), &lvlTable, sizeof(lvlTable));

        for (size_t gi = 0u; gi < data.Groups.size(); ++gi) {
            const auto& g = data.Groups[gi];
            GPUBlobGroupV1 bg{};
            bg.BoundsSphere = glm::vec4(g.BoundsSphereCenter, g.BoundsSphereRadius);
            bg.Error = g.Error;
            bg.ChildLevel = g.ChildLevel;
            bg.MaterialSlot = g.MaterialSlot;
            bg.Flags = 0u;
            bg.ChildOffset = g.ChildOffset;
            bg.ChildCount = g.ChildCount;
            bg.ParentOffset = memberChildCount + g.ParentOffset;
            bg.ParentCount = g.ParentCount;
            std::memcpy(outBlob.data() + groupsByteOffset + gi * sizeof(GPUBlobGroupV1), &bg, sizeof(bg));
        }

        for (size_t ni = 0u; ni < data.Nodes.size(); ++ni) {
            const auto& n = data.Nodes[ni];
            GPUBlobNodeV1 bn{};
            bn.SelfSphere = glm::vec4(n.SelfSphereCenter, n.SelfSphereRadius);
            bn.ParentSphere = glm::vec4(n.ParentSphereCenter, n.ParentSphereRadius);
            bn.ConeApexAndCutoff = glm::vec4(n.ConeApex, n.ConeCutoff);
            bn.ConeAxisAndError = glm::vec4(n.ConeAxis, n.SelfError);
            bn.IndexRangeAndMeta = glm::uvec4(
                nodeIndexOffsets[ni],
                n.TriangleCount * 3u,
                n.Level,
                n.MaterialSlot);
            bn.LinksAndFlags = glm::uvec4(
                n.NodeIndex,
                n.ParentGroupIndex,
                n.ChildGroupIndex,
                n.Flags);
            std::memcpy(outBlob.data() + nodesByteOffset + ni * sizeof(GPUBlobNodeV1), &bn, sizeof(bn));
        }

        if (!data.GroupChildNodes.empty()) {
            std::memcpy(outBlob.data() + membersByteOffset,
                        data.GroupChildNodes.data(),
                        data.GroupChildNodes.size() * sizeof(uint32_t));
        }
        if (!data.GroupParentNodes.empty()) {
            std::memcpy(outBlob.data() + membersByteOffset + memberChildCount * sizeof(uint32_t),
                        data.GroupParentNodes.data(),
                        data.GroupParentNodes.size() * sizeof(uint32_t));
        }
        if (!data.RootNodeIndices.empty()) {
            std::memcpy(outBlob.data() + rootListByteOffset,
                        data.RootNodeIndices.data(),
                        data.RootNodeIndices.size() * sizeof(uint32_t));
        }
        if (!expandedIndices.empty()) {
            std::memcpy(outBlob.data() + indicesByteOffset,
                        expandedIndices.data(),
                        expandedIndices.size() * sizeof(uint32_t));
        }
        return true;
    }

    bool StaticClusterDAGBuilder::PackGPUBVHBlob(const StaticClusterDAGData& data,
                                                 std::vector<uint8_t>& outBlob,
                                                 std::string* outError,
                                                 bool includeExpandedIndices) {
        outBlob.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }
        if (data.SchemaVersion != kStaticClusterDAGSchemaVersion || data.BVHNodes.empty()) {
            if (outError) {
                *outError = "PackGPUBVHBlob requires CDAG v2 data with built ClusterBVH nodes";
            }
            return false;
        }

        std::vector<uint32_t> expandedIndices;
        std::vector<uint32_t> nodeIndexOffsets;
        if (includeExpandedIndices) {
            nodeIndexOffsets.resize(data.Nodes.size(), 0u);
            std::vector<uint32_t> tmp;
            for (size_t i = 0u; i < data.Nodes.size(); ++i) {
                nodeIndexOffsets[i] = static_cast<uint32_t>(expandedIndices.size());
                data.BuildNodeExpandedIndices(static_cast<uint32_t>(i), tmp);
                expandedIndices.insert(expandedIndices.end(), tmp.begin(), tmp.end());
            }
        }

        const uint32_t bvhNodeCount = static_cast<uint32_t>(data.BVHNodes.size());
        const uint32_t clusterIdxCount = static_cast<uint32_t>(data.BVHClusterIndices.size());
        const uint32_t dagNodeCount = static_cast<uint32_t>(data.Nodes.size());

        const uint32_t bvhNodesByteOffset = AlignUp(static_cast<uint32_t>(sizeof(ClusterBVHHeader)), 64u);
        const uint32_t clusterIndicesByteOffset = AlignUp(bvhNodesByteOffset + bvhNodeCount * static_cast<uint32_t>(sizeof(ClusterBVHNode)), 16u);
        const uint32_t dagNodesByteOffset = AlignUp(clusterIndicesByteOffset + clusterIdxCount * static_cast<uint32_t>(sizeof(uint32_t)), 64u);
        const uint32_t parentErrorsByteOffset = AlignUp(dagNodesByteOffset + dagNodeCount * static_cast<uint32_t>(sizeof(GPUBlobNodeV1)), 16u);
        const uint32_t indicesByteOffset = includeExpandedIndices
            ? AlignUp(parentErrorsByteOffset + dagNodeCount * static_cast<uint32_t>(sizeof(float)), 16u)
            : 0u;
        const uint32_t totalBlobBytes = includeExpandedIndices
            ? AlignUp(indicesByteOffset + static_cast<uint32_t>(expandedIndices.size() * sizeof(uint32_t)), 64u)
            : AlignUp(parentErrorsByteOffset + dagNodeCount * static_cast<uint32_t>(sizeof(float)), 64u);

        outBlob.assign(totalBlobBytes, 0u);

        ClusterBVHHeader hdr{};
        hdr.Magic = kStaticClusterDAGBVHMagic;
        hdr.Version = kStaticClusterDAGBVHVersion;
        hdr.BVHNodeCount = bvhNodeCount;
        hdr.BVHClusterIndexCount = clusterIdxCount;
        hdr.RootBVHNodeIndex = data.RootBVHNodeIndex;
        hdr.MaxBVHDepth = data.MaxBVHDepth;
        hdr.TotalDAGNodeCount = dagNodeCount;
        hdr.ParentErrorsByteOffset = parentErrorsByteOffset;
        hdr.BVHNodesByteOffset = bvhNodesByteOffset;
        hdr.ClusterIndicesByteOffset = clusterIndicesByteOffset;
        hdr.DAGNodesByteOffset = dagNodesByteOffset;
        hdr.TotalBlobBytes = totalBlobBytes;
        hdr.LevelCount = data.LevelCount;
        hdr.IndicesByteOffset = indicesByteOffset;
        std::memcpy(&hdr.GeometryHashLo, data.SourceGeometryHash.Bytes.data(), 4u);
        std::memcpy(&hdr.GeometryHashHi, data.SourceGeometryHash.Bytes.data() + 4u, 4u);

        std::memcpy(outBlob.data(), &hdr, sizeof(hdr));
        std::memcpy(outBlob.data() + bvhNodesByteOffset, data.BVHNodes.data(), bvhNodeCount * sizeof(ClusterBVHNode));
        if (clusterIdxCount > 0u) {
            std::memcpy(outBlob.data() + clusterIndicesByteOffset,
                        data.BVHClusterIndices.data(),
                        clusterIdxCount * sizeof(uint32_t));
        }

        for (uint32_t ni = 0u; ni < dagNodeCount; ++ni) {
            const auto& n = data.Nodes[ni];
            GPUBlobNodeV1 bn{};
            bn.SelfSphere = glm::vec4(n.SelfSphereCenter, n.SelfSphereRadius);
            bn.ParentSphere = glm::vec4(n.ParentSphereCenter, n.ParentSphereRadius);
            bn.ConeApexAndCutoff = glm::vec4(n.ConeApex, n.ConeCutoff);
            bn.ConeAxisAndError = glm::vec4(n.ConeAxis, n.SelfError);
            bn.IndexRangeAndMeta = glm::uvec4(
                includeExpandedIndices ? nodeIndexOffsets[ni] : n.TriangleOffset,
                n.TriangleCount * 3u,
                n.Level,
                n.MaterialSlot);
            bn.LinksAndFlags = glm::uvec4(
                n.NodeIndex,
                n.ParentGroupIndex,
                n.ChildGroupIndex,
                n.Flags);
            std::memcpy(outBlob.data() + dagNodesByteOffset + static_cast<size_t>(ni) * sizeof(GPUBlobNodeV1),
                        &bn, sizeof(bn));
            std::memcpy(outBlob.data() + parentErrorsByteOffset + static_cast<size_t>(ni) * sizeof(float),
                        &n.ParentError, sizeof(float));
        }
        if (includeExpandedIndices && !expandedIndices.empty()) {
            std::memcpy(outBlob.data() + indicesByteOffset,
                        expandedIndices.data(),
                        expandedIndices.size() * sizeof(uint32_t));
        }
        return true;
    }

} // namespace Kite
