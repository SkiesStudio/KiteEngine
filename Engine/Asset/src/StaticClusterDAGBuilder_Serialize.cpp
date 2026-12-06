#include "StaticClusterDAGBuilderInternal.hpp"

#include <cstring>
#include <limits>

namespace Kite {
    using namespace Kite::Detail::ClusterDAG;

    bool StaticClusterDAGBuilder::SerializeClusterDAGSection(const StaticClusterDAGData& data,
                                                               std::vector<uint8_t>& outBytes,
                                                               std::string* outError) {
        outBytes.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }

        auto appendBytes = [&](const void* src, size_t n) {
            if (n == 0u) return;
            const auto* p = static_cast<const uint8_t*>(src);
            outBytes.insert(outBytes.end(), p, p + n);
        };

        if (data.SchemaVersion == kStaticClusterDAGSchemaVersionV1) {
            ClusterDAGSectionHeaderV1 hdr{};
            hdr.SchemaVersion = kStaticClusterDAGSchemaVersionV1;
            hdr.MeshOptimizerVersion = data.MeshOptimizerVersion;
            hdr.LevelCount = data.LevelCount;
            hdr.MaxVertices = data.MaxVertices;
            hdr.MaxTriangles = data.MaxTriangles;
            hdr.SourceVertexCount = data.SourceVertexCount;
            hdr.SourceIndexCount = data.SourceIndexCount;
            std::memcpy(hdr.SourceGeometryHash, data.SourceGeometryHash.Bytes.data(), 32u);
            std::memcpy(hdr.ProfileHash, data.ProfileHash.Bytes.data(), 32u);
            hdr.MaterialRangeCount = static_cast<uint32_t>(data.MaterialRanges.size());
            hdr.NodeCount = static_cast<uint32_t>(data.Nodes.size());
            hdr.GroupCount = static_cast<uint32_t>(data.Groups.size());
            hdr.RootNodeCount = static_cast<uint32_t>(data.RootNodeIndices.size());
            hdr.GroupChildNodeCount = static_cast<uint32_t>(data.GroupChildNodes.size());
            hdr.GroupParentNodeCount = static_cast<uint32_t>(data.GroupParentNodes.size());
            hdr.ClusterVertexCount = static_cast<uint32_t>(data.ClusterVertices.size());
            hdr.ClusterTriangleByteCount = static_cast<uint32_t>(data.ClusterTriangles.size());
            hdr.ClusterVertexBoundaryFlagCount = static_cast<uint32_t>(data.ClusterVertexBoundaryFlags.size());
            hdr.LeafSourceTriangleCount = static_cast<uint32_t>(data.LeafSourceTriangleIndices.size());
            hdr.Flags = data.Flags;
            appendBytes(&hdr, sizeof(hdr));
        } else {
            ClusterDAGSectionHeaderV2 hdr{};
            hdr.Base.SchemaVersion = kStaticClusterDAGSchemaVersion;
            hdr.Base.MeshOptimizerVersion = data.MeshOptimizerVersion;
            hdr.Base.LevelCount = data.LevelCount;
            hdr.Base.MaxVertices = data.MaxVertices;
            hdr.Base.MaxTriangles = data.MaxTriangles;
            hdr.Base.SourceVertexCount = data.SourceVertexCount;
            hdr.Base.SourceIndexCount = data.SourceIndexCount;
            std::memcpy(hdr.Base.SourceGeometryHash, data.SourceGeometryHash.Bytes.data(), 32u);
            std::memcpy(hdr.Base.ProfileHash, data.ProfileHash.Bytes.data(), 32u);
            hdr.Base.MaterialRangeCount = static_cast<uint32_t>(data.MaterialRanges.size());
            hdr.Base.NodeCount = static_cast<uint32_t>(data.Nodes.size());
            hdr.Base.GroupCount = static_cast<uint32_t>(data.Groups.size());
            hdr.Base.RootNodeCount = static_cast<uint32_t>(data.RootNodeIndices.size());
            hdr.Base.GroupChildNodeCount = static_cast<uint32_t>(data.GroupChildNodes.size());
            hdr.Base.GroupParentNodeCount = static_cast<uint32_t>(data.GroupParentNodes.size());
            hdr.Base.ClusterVertexCount = static_cast<uint32_t>(data.ClusterVertices.size());
            hdr.Base.ClusterTriangleByteCount = static_cast<uint32_t>(data.ClusterTriangles.size());
            hdr.Base.ClusterVertexBoundaryFlagCount = static_cast<uint32_t>(data.ClusterVertexBoundaryFlags.size());
            hdr.Base.LeafSourceTriangleCount = static_cast<uint32_t>(data.LeafSourceTriangleIndices.size());
            hdr.Base.Flags = data.Flags;
            hdr.QuantizeStepShift = data.QuantizeStepShift;
            hdr.QuantizedHeaderCount = static_cast<uint32_t>(data.QuantizedClusterHeaders.size());
            hdr.QuantizedVertexCount = static_cast<uint32_t>(data.QuantizedClusterVertices.size());
            hdr.BVHNodeCount = static_cast<uint32_t>(data.BVHNodes.size());
            hdr.BVHClusterIndexCount = static_cast<uint32_t>(data.BVHClusterIndices.size());
            hdr.RootBVHNodeIndex = data.RootBVHNodeIndex;
            hdr.MaxBVHDepth = data.MaxBVHDepth;
            appendBytes(&hdr, sizeof(hdr));
        }

        appendBytes(data.MaterialRanges.data(), data.MaterialRanges.size() * sizeof(StaticMeshMaterialRange));

        for (const auto& n : data.Nodes) {
            ClusterDAGNodeRecordV1 r{};
            r.StableNodeID = n.StableNodeID;
            r.NodeIndex = n.NodeIndex;
            r.Level = n.Level;
            r.MaterialSlot = n.MaterialSlot;
            r.ParentGroupIndex = n.ParentGroupIndex;
            r.ChildGroupIndex = n.ChildGroupIndex;
            r.VertexOffset = n.VertexOffset;
            r.VertexCount = n.VertexCount;
            r.TriangleOffset = n.TriangleOffset;
            r.TriangleCount = n.TriangleCount;
            r.LeafSourceTriangleOffset = n.LeafSourceTriangleOffset;
            r.Flags = n.Flags;
            r.LockedExteriorVertexCount = n.LockedExteriorVertexCount;
            r.BoundsMin[0] = n.BoundsMin.x; r.BoundsMin[1] = n.BoundsMin.y; r.BoundsMin[2] = n.BoundsMin.z;
            r.BoundsMax[0] = n.BoundsMax.x; r.BoundsMax[1] = n.BoundsMax.y; r.BoundsMax[2] = n.BoundsMax.z;
            r.SelfSphereCenter[0] = n.SelfSphereCenter.x; r.SelfSphereCenter[1] = n.SelfSphereCenter.y; r.SelfSphereCenter[2] = n.SelfSphereCenter.z;
            r.SelfSphereRadius = n.SelfSphereRadius;
            r.SelfError = n.SelfError;
            r.ParentSphereCenter[0] = n.ParentSphereCenter.x; r.ParentSphereCenter[1] = n.ParentSphereCenter.y; r.ParentSphereCenter[2] = n.ParentSphereCenter.z;
            r.ParentSphereRadius = n.ParentSphereRadius;
            r.ParentError = n.ParentError;
            r.ConeApex[0] = n.ConeApex.x; r.ConeApex[1] = n.ConeApex.y; r.ConeApex[2] = n.ConeApex.z;
            r.ConeAxis[0] = n.ConeAxis.x; r.ConeAxis[1] = n.ConeAxis.y; r.ConeAxis[2] = n.ConeAxis.z;
            r.ConeCutoff = n.ConeCutoff;
            appendBytes(&r, sizeof(r));
        }

        for (const auto& g : data.Groups) {
            ClusterDAGGroupRecordV1 r{};
            r.StableGroupID = g.StableGroupID;
            r.GroupIndex = g.GroupIndex;
            r.ChildLevel = g.ChildLevel;
            r.MaterialSlot = g.MaterialSlot;
            r.ChildOffset = g.ChildOffset;
            r.ChildCount = g.ChildCount;
            r.ParentOffset = g.ParentOffset;
            r.ParentCount = g.ParentCount;
            r.BoundsSphereCenter[0] = g.BoundsSphereCenter.x;
            r.BoundsSphereCenter[1] = g.BoundsSphereCenter.y;
            r.BoundsSphereCenter[2] = g.BoundsSphereCenter.z;
            r.BoundsSphereRadius = g.BoundsSphereRadius;
            r.Error = g.Error;
            r.ExteriorBoundaryEdgeCount = g.ExteriorBoundaryEdgeCount;
            r.ExteriorBoundaryHash = g.ExteriorBoundaryHash;
            appendBytes(&r, sizeof(r));
        }

        appendBytes(data.RootNodeIndices.data(), data.RootNodeIndices.size() * sizeof(uint32_t));
        appendBytes(data.GroupChildNodes.data(), data.GroupChildNodes.size() * sizeof(uint32_t));
        appendBytes(data.GroupParentNodes.data(), data.GroupParentNodes.size() * sizeof(uint32_t));
        appendBytes(data.ClusterVertices.data(), data.ClusterVertices.size() * sizeof(uint32_t));
        appendBytes(data.ClusterTriangles.data(), data.ClusterTriangles.size() * sizeof(uint8_t));
        appendBytes(data.ClusterVertexBoundaryFlags.data(), data.ClusterVertexBoundaryFlags.size() * sizeof(uint8_t));
        appendBytes(data.LeafSourceTriangleIndices.data(), data.LeafSourceTriangleIndices.size() * sizeof(uint32_t));
        if (data.SchemaVersion == kStaticClusterDAGSchemaVersion) {
            appendBytes(data.QuantizedClusterHeaders.data(),
                        data.QuantizedClusterHeaders.size() * sizeof(GPUQuantizedClusterHeader));
            appendBytes(data.QuantizedClusterVertices.data(),
                        data.QuantizedClusterVertices.size() * sizeof(QuantizedClusterVertex));
            appendBytes(data.BVHNodes.data(),
                        data.BVHNodes.size() * sizeof(ClusterBVHNode));
            appendBytes(data.BVHClusterIndices.data(),
                        data.BVHClusterIndices.size() * sizeof(uint32_t));
        }
        return true;
    }

    bool StaticClusterDAGBuilder::DeserializeClusterDAGSection(std::span<const uint8_t> bytes,
                                                                 StaticClusterDAGData& outData,
                                                                 std::string* outError) {
        outData = {};
        auto fail = [&](std::string msg) {
            outData = {};
            if (outError) *outError = std::move(msg);
            return false;
        };

        const uint8_t* ptr = bytes.data();
        size_t remaining = bytes.size();
        auto readBytes = [&](void* dst, size_t n) -> bool {
            if (n > remaining) return false;
            if (n > 0u) std::memcpy(dst, ptr, n);
            ptr += n;
            remaining -= n;
            return true;
        };

        ClusterDAGSectionHeaderV2 hdrV2{};
        ClusterDAGSectionHeaderV1& hdr = hdrV2.Base;
        if (!readBytes(&hdr, sizeof(hdr))) {
            return fail("CDAG section smaller than header");
        }
        if (std::memcmp(hdr.Magic, "CDAG", 4) != 0) {
            return fail("CDAG section magic mismatch");
        }
        if (hdr.SchemaVersion != kStaticClusterDAGSchemaVersionV1 &&
            hdr.SchemaVersion != kStaticClusterDAGSchemaVersion) {
            return fail("CDAG schema version mismatch");
        }
        const bool isV2 = (hdr.SchemaVersion == kStaticClusterDAGSchemaVersion);
        if (isV2) {
            const size_t extBytes = sizeof(ClusterDAGSectionHeaderV2) - sizeof(ClusterDAGSectionHeaderV1);
            if (!readBytes(reinterpret_cast<uint8_t*>(&hdrV2) + sizeof(ClusterDAGSectionHeaderV1), extBytes)) {
                return fail("CDAG v2 section smaller than extended header");
            }
            if (hdrV2.QuantizedHeaderCount != hdr.NodeCount ||
                hdrV2.QuantizedVertexCount != hdr.ClusterVertexCount) {
                return fail("CDAG v2 quantized counts mismatch");
            }
        }
        if (hdr.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("CDAG meshoptimizer version mismatch");
        }
        if ((hdr.Flags & ~kStaticClusterDAGFlagPreserveArea) != 0u) {
            return fail("CDAG unsupported header flags");
        }
        if (hdr.MaterialRangeCount == 0u || hdr.NodeCount == 0u || hdr.RootNodeCount == 0u ||
            hdr.ClusterVertexCount == 0u || hdr.ClusterTriangleByteCount == 0u ||
            hdr.ClusterVertexBoundaryFlagCount != hdr.ClusterVertexCount ||
            hdr.LeafSourceTriangleCount == 0u) {
            return fail("CDAG section array counts invalid");
        }

        auto checkedMul = [](uint32_t c, size_t s, size_t& out) -> bool {
            if (static_cast<uint64_t>(c) > std::numeric_limits<size_t>::max() / s) return false;
            out = static_cast<size_t>(c) * s;
            return true;
        };
        size_t rangeB = 0u, nodeB = 0u, grpB = 0u, rootB = 0u, gChildB = 0u, gParB = 0u, vB = 0u, tB = 0u, bfB = 0u, ltB = 0u;
        size_t qhB = 0u, qvB = 0u, bvhNB = 0u, bvhIB = 0u;
        if (!checkedMul(hdr.MaterialRangeCount, sizeof(StaticMeshMaterialRange), rangeB) ||
            !checkedMul(hdr.NodeCount, sizeof(ClusterDAGNodeRecordV1), nodeB) ||
            !checkedMul(hdr.GroupCount, sizeof(ClusterDAGGroupRecordV1), grpB) ||
            !checkedMul(hdr.RootNodeCount, sizeof(uint32_t), rootB) ||
            !checkedMul(hdr.GroupChildNodeCount, sizeof(uint32_t), gChildB) ||
            !checkedMul(hdr.GroupParentNodeCount, sizeof(uint32_t), gParB) ||
            !checkedMul(hdr.ClusterVertexCount, sizeof(uint32_t), vB) ||
            !checkedMul(hdr.ClusterTriangleByteCount, sizeof(uint8_t), tB) ||
            !checkedMul(hdr.ClusterVertexBoundaryFlagCount, sizeof(uint8_t), bfB) ||
            !checkedMul(hdr.LeafSourceTriangleCount, sizeof(uint32_t), ltB) ||
            (isV2 && (!checkedMul(hdrV2.QuantizedHeaderCount, sizeof(GPUQuantizedClusterHeader), qhB) ||
                      !checkedMul(hdrV2.QuantizedVertexCount, sizeof(QuantizedClusterVertex), qvB) ||
                      !checkedMul(hdrV2.BVHNodeCount, sizeof(ClusterBVHNode), bvhNB) ||
                      !checkedMul(hdrV2.BVHClusterIndexCount, sizeof(uint32_t), bvhIB)))) {
            return fail("CDAG payload byte size overflow");
        }

        size_t totalNeeded = 0u;
        for (size_t p : { rangeB, nodeB, grpB, rootB, gChildB, gParB, vB, tB, bfB, ltB, qhB, qvB, bvhNB, bvhIB }) {
            if (p > std::numeric_limits<size_t>::max() - totalNeeded) return fail("CDAG total payload overflow");
            totalNeeded += p;
        }
        if (totalNeeded != remaining) {
            return fail("CDAG payload size mismatch or truncated");
        }

        outData.SchemaVersion = hdr.SchemaVersion;
        outData.MeshOptimizerVersion = hdr.MeshOptimizerVersion;
        outData.LevelCount = hdr.LevelCount;
        outData.MaxVertices = hdr.MaxVertices;
        outData.MaxTriangles = hdr.MaxTriangles;
        outData.SourceVertexCount = hdr.SourceVertexCount;
        outData.SourceIndexCount = hdr.SourceIndexCount;
        outData.Flags = hdr.Flags;
        std::memcpy(outData.SourceGeometryHash.Bytes.data(), hdr.SourceGeometryHash, 32u);
        std::memcpy(outData.ProfileHash.Bytes.data(), hdr.ProfileHash, 32u);

        outData.MaterialRanges.resize(hdr.MaterialRangeCount);
        if (!readBytes(outData.MaterialRanges.data(), rangeB)) return fail("CDAG failed reading MaterialRanges");

        outData.Nodes.resize(hdr.NodeCount);
        for (uint32_t i = 0u; i < hdr.NodeCount; ++i) {
            ClusterDAGNodeRecordV1 r{};
            if (!readBytes(&r, sizeof(r))) return fail("CDAG failed reading node record");
            auto& n = outData.Nodes[i];
            n.StableNodeID = r.StableNodeID;
            n.NodeIndex = r.NodeIndex;
            n.Level = r.Level;
            n.MaterialSlot = r.MaterialSlot;
            n.ParentGroupIndex = r.ParentGroupIndex;
            n.ChildGroupIndex = r.ChildGroupIndex;
            n.VertexOffset = r.VertexOffset;
            n.VertexCount = r.VertexCount;
            n.TriangleOffset = r.TriangleOffset;
            n.TriangleCount = r.TriangleCount;
            n.LeafSourceTriangleOffset = r.LeafSourceTriangleOffset;
            n.Flags = r.Flags;
            n.LockedExteriorVertexCount = r.LockedExteriorVertexCount;
            n.BoundsMin = { r.BoundsMin[0], r.BoundsMin[1], r.BoundsMin[2] };
            n.BoundsMax = { r.BoundsMax[0], r.BoundsMax[1], r.BoundsMax[2] };
            n.SelfSphereCenter = { r.SelfSphereCenter[0], r.SelfSphereCenter[1], r.SelfSphereCenter[2] };
            n.SelfSphereRadius = r.SelfSphereRadius;
            n.SelfError = r.SelfError;
            n.ParentSphereCenter = { r.ParentSphereCenter[0], r.ParentSphereCenter[1], r.ParentSphereCenter[2] };
            n.ParentSphereRadius = r.ParentSphereRadius;
            n.ParentError = r.ParentError;
            n.ConeApex = { r.ConeApex[0], r.ConeApex[1], r.ConeApex[2] };
            n.ConeAxis = { r.ConeAxis[0], r.ConeAxis[1], r.ConeAxis[2] };
            n.ConeCutoff = r.ConeCutoff;
        }

        outData.Groups.resize(hdr.GroupCount);
        for (uint32_t i = 0u; i < hdr.GroupCount; ++i) {
            ClusterDAGGroupRecordV1 r{};
            if (!readBytes(&r, sizeof(r))) return fail("CDAG failed reading group record");
            auto& g = outData.Groups[i];
            g.StableGroupID = r.StableGroupID;
            g.GroupIndex = r.GroupIndex;
            g.ChildLevel = r.ChildLevel;
            g.MaterialSlot = r.MaterialSlot;
            g.ChildOffset = r.ChildOffset;
            g.ChildCount = r.ChildCount;
            g.ParentOffset = r.ParentOffset;
            g.ParentCount = r.ParentCount;
            g.BoundsSphereCenter = { r.BoundsSphereCenter[0], r.BoundsSphereCenter[1], r.BoundsSphereCenter[2] };
            g.BoundsSphereRadius = r.BoundsSphereRadius;
            g.Error = r.Error;
            g.ExteriorBoundaryEdgeCount = r.ExteriorBoundaryEdgeCount;
            g.ExteriorBoundaryHash = r.ExteriorBoundaryHash;
        }

        outData.RootNodeIndices.resize(hdr.RootNodeCount);
        outData.GroupChildNodes.resize(hdr.GroupChildNodeCount);
        outData.GroupParentNodes.resize(hdr.GroupParentNodeCount);
        outData.ClusterVertices.resize(hdr.ClusterVertexCount);
        outData.ClusterTriangles.resize(hdr.ClusterTriangleByteCount);
        outData.ClusterVertexBoundaryFlags.resize(hdr.ClusterVertexBoundaryFlagCount);
        outData.LeafSourceTriangleIndices.resize(hdr.LeafSourceTriangleCount);

        if (!readBytes(outData.RootNodeIndices.data(), rootB) ||
            !readBytes(outData.GroupChildNodes.data(), gChildB) ||
            !readBytes(outData.GroupParentNodes.data(), gParB) ||
            !readBytes(outData.ClusterVertices.data(), vB) ||
            !readBytes(outData.ClusterTriangles.data(), tB) ||
            !readBytes(outData.ClusterVertexBoundaryFlags.data(), bfB) ||
            !readBytes(outData.LeafSourceTriangleIndices.data(), ltB)) {
            return fail("CDAG failed reading payload arrays");
        }

        if (isV2) {
            outData.QuantizeStepShift = hdrV2.QuantizeStepShift;
            outData.RootBVHNodeIndex = hdrV2.RootBVHNodeIndex;
            outData.MaxBVHDepth = hdrV2.MaxBVHDepth;
            outData.QuantizedClusterHeaders.resize(hdrV2.QuantizedHeaderCount);
            outData.QuantizedClusterVertices.resize(hdrV2.QuantizedVertexCount);
            outData.BVHNodes.resize(hdrV2.BVHNodeCount);
            outData.BVHClusterIndices.resize(hdrV2.BVHClusterIndexCount);
            if (!readBytes(outData.QuantizedClusterHeaders.data(), qhB) ||
                !readBytes(outData.QuantizedClusterVertices.data(), qvB) ||
                !readBytes(outData.BVHNodes.data(), bvhNB) ||
                !readBytes(outData.BVHClusterIndices.data(), bvhIB)) {
                return fail("CDAG v2 failed reading quantized/BVH arrays");
            }
            for (uint32_t i = 0u; i < hdr.NodeCount; ++i) {
                const auto& ch = outData.QuantizedClusterHeaders[i];
                auto& n = outData.Nodes[i];
                n.QuantizedOrigin[0] = ch.OriginX;
                n.QuantizedOrigin[1] = ch.OriginY;
                n.QuantizedOrigin[2] = ch.OriginZ;
                n.QuantizedUVMin[0] = ch.UVMinX;
                n.QuantizedUVMin[1] = ch.UVMinY;
                n.QuantizedUVRange[0] = ch.UVRangeX;
                n.QuantizedUVRange[1] = ch.UVRangeY;
            }
        }

        return Validate(outData, nullptr, outError);
    }

    bool StaticClusterDAGBuilder::MakeClusterDAGSectionInput(const StaticClusterDAGData& data,
                                                               SectionedBinaryWriter::SectionInput& outSection,
                                                               std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, "CDAG", 4);
        outSection.SchemaVersion = data.SchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        return SerializeClusterDAGSection(data, outSection.Data, outError);
    }

} // namespace Kite
