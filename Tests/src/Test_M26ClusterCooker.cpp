#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    static_assert(sizeof(GPUClusterDAGQuantizedVertex) == sizeof(QuantizedClusterVertex));
    static_assert(sizeof(GPUClusterDAGQuantizedHeader) == sizeof(GPUQuantizedClusterHeader));
    static_assert(sizeof(GPUClusterDAGQuantizedPayloadHeader) == sizeof(GPUQuantizedClusterPayloadHeader));
    static_assert(kClusterDAGQuantizedMagic == kStaticClusterDAGQuantizedMagic);
    static_assert(kClusterDAGQuantizedVersion == kStaticClusterDAGQuantizedVersion);
    static_assert(sizeof(GPUClusterBVHChildSlot) == sizeof(ClusterBVHChildSlot));
    static_assert(sizeof(GPUClusterBVHNode) == sizeof(ClusterBVHNode));
    static_assert(sizeof(GPUClusterBVHHeader) == sizeof(ClusterBVHHeader));
    static_assert(kClusterDAGBVHMagic == kStaticClusterDAGBVHMagic);
    static_assert(kClusterDAGBVHVersion == kStaticClusterDAGBVHVersion);
    static_assert(kClusterDAGBVHFanout == kStaticClusterDAGBVHFanout);
    static_assert(kClusterDAGBVHMaxDepth == kStaticClusterDAGBVHMaxDepth);

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    KiteMeshSource MakeDenseWaveGridMesh(uint32_t gridN) {
        // gridN x gridN quads -> 2 * gridN * gridN triangles (8192 tris when gridN == 64).
        KiteMeshSource src{};
        src.Name = "M26DenseWaveGrid";
        const uint32_t stride = gridN + 1u;
        const size_t vCount = static_cast<size_t>(stride) * stride;
        src.Vertices.resize(vCount);
        src.Normals.resize(vCount);
        src.UVs.resize(vCount);

        constexpr float kExtent = 8.0f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = (v - 0.5f) * kExtent;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * kExtent;
                const float wy = 0.45f * std::sin(wx * 1.25f) * std::cos(wz * 1.15f);
                const float dYdx = 0.45f * 1.25f * std::cos(wx * 1.25f) * std::cos(wz * 1.15f);
                const float dYdz = -0.45f * 1.15f * std::sin(wx * 1.25f) * std::sin(wz * 1.15f);
                const glm::vec3 n = glm::normalize(glm::vec3(-dYdx, 1.0f, -dYdz));

                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = glm::vec3(wx, wy, wz);
                src.Normals[idx] = n;
                src.UVs[idx] = glm::vec2(u * 4.0f, v * 4.0f);
            }
        }

        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.push_back(i00);
                src.Indices.push_back(i01);
                src.Indices.push_back(i10);
                src.Indices.push_back(i10);
                src.Indices.push_back(i01);
                src.Indices.push_back(i11);
            }
        }
        return src;
    }

    bool TestQuantizedCodecPrecision() {
        bool ok = true;

        // Verify Octahedral 8.8 round-trip across cardinal, negative-Z hemisphere, and diagonal normals.
        const glm::vec3 testNormals[] = {
            {  0.0f,  0.0f,  1.0f },
            {  0.0f,  0.0f, -1.0f },
            {  1.0f,  0.0f,  0.0f },
            {  0.0f,  1.0f,  0.0f },
            glm::normalize(glm::vec3( 0.42f, -0.71f,  0.56f)),
            glm::normalize(glm::vec3(-0.63f,  0.34f, -0.69f))
        };
        for (const glm::vec3& n : testNormals) {
            const uint16_t packed = StaticClusterDAGBuilder::EncodeOctNormal16(n);
            const glm::vec3 dec = StaticClusterDAGBuilder::DecodeOctNormal16(packed);
            const float cosAngle = glm::clamp(glm::dot(n, dec), -1.0f, 1.0f);
            ok &= Check(std::fabs(glm::length(dec) - 1.0f) < 1e-4f, "DecodeOctNormal16 must return unit normal");
            ok &= Check(cosAngle > 0.998f, "OctNormal16 round-trip error must remain < ~3.5 degrees (actually <0.5 deg)");

            for (float sign : { 1.0f, -1.0f }) {
                for (float deg = 0.0f; deg < 360.0f; deg += 37.5f) {
                    const float rad = glm::radians(deg);
                    const glm::vec3 rawT = glm::vec3(std::cos(rad), std::sin(rad), 0.31f);
                    glm::vec3 perpT = rawT - dec * glm::dot(dec, rawT);
                    if (glm::length(perpT) < 1e-4f) {
                        perpT = glm::cross(dec, std::fabs(dec.z) < 0.9f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(1.0f, 0.0f, 0.0f));
                    }
                    perpT = glm::normalize(perpT);
                    uint32_t outSignBit = 0u;
                    const uint32_t qAngle = StaticClusterDAGBuilder::EncodeTangentAngleSign(dec, perpT, sign, outSignBit);
                    const glm::vec4 decT = StaticClusterDAGBuilder::DecodeTangentAngleSign(dec, qAngle, outSignBit);
                    ok &= Check(std::fabs(decT.w - sign) < 1e-6f, "Tangent sign bit must round-trip exactly");
                    ok &= Check(std::fabs(glm::dot(glm::vec3(decT), dec)) < 1e-4f,
                                "Decoded tangent must stay orthogonal to decoded normal");
                    ok &= Check(glm::dot(glm::vec3(decT), perpT) > 0.9999f,
                                "10-bit tangent angle error must remain < 0.2 deg");
                }
            }
        }

        // Verify vertex encode/decode including flat UVRange == 0 and exterior boundary flags.
        GPUQuantizedClusterHeader ch{};
        ch.QuantizeStepShift = -13;
        ch.OriginX = StaticClusterDAGBuilder::QuantizePositionAxis(1.25f, ch.QuantizeStepShift);
        ch.OriginY = StaticClusterDAGBuilder::QuantizePositionAxis(-0.5f, ch.QuantizeStepShift);
        ch.OriginZ = StaticClusterDAGBuilder::QuantizePositionAxis(3.0f, ch.QuantizeStepShift);
        ch.UVMinX = 1.5f;
        ch.UVMinY = 2.0f;
        ch.UVRangeX = 0.0f;
        ch.UVRangeY = 4.0f;

        const glm::vec3 pos(1.40f, -0.35f, 2.85f);
        const glm::vec3 nrm = glm::normalize(glm::vec3(0.3f, 0.8f, 0.5f));
        const glm::vec3 tan = glm::normalize(glm::vec3(0.9f, -0.1f, -0.3f));
        const glm::vec2 uv(1.5f, 3.25f);
        const QuantizedClusterVertex qv = StaticClusterDAGBuilder::EncodeQuantizedClusterVertex(
            ch, pos, nrm, tan, -1.0f, true, uv, true);

        glm::vec3 outPos(0.0f);
        glm::vec3 outN(0.0f);
        glm::vec4 outT(0.0f);
        glm::vec2 outUV(0.0f);
        bool isExt = false;
        bool hasTan = false;
        StaticClusterDAGBuilder::DecodeQuantizedClusterVertex(
            ch, qv, outPos, outN, outT, outUV, &isExt, &hasTan);

        const float step = std::ldexp(1.0f, ch.QuantizeStepShift);
        ok &= Check(glm::length(outPos - pos) <= step * 0.9f, "Quantized vertex position within step tolerance");
        ok &= Check(std::fabs(outUV.x - 1.5f) < 1e-6f && std::fabs(outUV.y - 3.25f) < 0.002f,
                    "Quantized vertex UV0 must preserve flat and tiled coordinates");
        ok &= Check(isExt && hasTan, "Quantized vertex flags must round-trip cleanly");
        return ok;
    }

    bool TestDenseMultiMaterialMeshAndCrackFreeSeams() {
        bool ok = true;
        const KiteMeshSource src = MakeDenseWaveGridMesh(64u); // 8,192 triangles, 4,225 vertices
        const uint32_t totalTris = static_cast<uint32_t>(src.Indices.size() / 3u);
        ok &= Check(totalTris == 8192u, "Dense test mesh must contain 8192 triangles");

        // Split across a midline Z seam into 2 material slots to stress both LOD and material seams.
        const uint32_t halfIndices = static_cast<uint32_t>(src.Indices.size() / 2u);
        std::vector<StaticMeshMaterialRange> ranges = {
            { 0u, 0u, halfIndices },
            { 1u, halfIndices, static_cast<uint32_t>(src.Indices.size()) - halfIndices }
        };

        const auto buildRes = StaticClusterDAGBuilder::Build(src, {}, ranges);
        ok &= Check(buildRes.Success, "Dense 8192-tri multi-material DAG build must succeed: " + buildRes.ErrorMessage);
        if (!buildRes.Success) {
            return false;
        }

        const StaticClusterDAGData& dag = buildRes.Data;
        ok &= Check(dag.SchemaVersion == kStaticClusterDAGSchemaVersion, "Built DAG must use CDAG schema v2");
        ok &= Check(dag.LevelCount >= 3u, "8192-tri DAG must produce >= 3 hierarchy levels");
        ok &= Check(dag.QuantizedClusterHeaders.size() == dag.Nodes.size(),
                    "QuantizedClusterHeaders count must match Nodes count");
        ok &= Check(dag.QuantizedClusterVertices.size() == dag.ClusterVertices.size(),
                    "QuantizedClusterVertices count must match ClusterVertices count");

        std::vector<uint8_t> gpuPayload;
        std::string err;
        ok &= Check(StaticClusterDAGBuilder::PackQuantizedClusterPayload(dag, gpuPayload, &err),
                    "PackQuantizedClusterPayload must succeed: " + err);
        ok &= Check((gpuPayload.size() % 16u) == 0u && gpuPayload.size() >= sizeof(GPUQuantizedClusterPayloadHeader),
                    "CDGQ payload must be 16-byte aligned");

        GPUQuantizedClusterPayloadHeader pHdr{};
        std::memcpy(&pHdr, gpuPayload.data(), sizeof(pHdr));
        ok &= Check(pHdr.Magic == kStaticClusterDAGQuantizedMagic && pHdr.Version == kStaticClusterDAGQuantizedVersion,
                    "CDGQ payload header magic/version mismatch");
        ok &= Check(pHdr.NodeCount == dag.Nodes.size() && pHdr.TotalPayloadBytes == gpuPayload.size(),
                    "CDGQ payload header node count / byte size mismatch");

        // Compression check vs raw uncompressed per-cluster attributes (48B vertex: Pos12+Norm12+Tan16+UV8 + 12B/tri uint32).
        const size_t rawUncompressedBytes =
            dag.ClusterVertices.size() * 48ull +
            (dag.ClusterTriangles.size() / 3ull) * 12ull;
        const double ratio = static_cast<double>(rawUncompressedBytes) / static_cast<double>(gpuPayload.size());
        std::cout << "[INFO] Dense 8192-tri CDGQ payload=" << gpuPayload.size()
                  << " bytes vs uncompressed=" << rawUncompressedBytes
                  << " bytes (ratio=" << ratio << "x, levels=" << dag.LevelCount
                  << ", nodes=" << dag.Nodes.size() << ", stepShift=" << dag.QuantizeStepShift << ")\n";
        ok &= Check(ratio >= 3.5, "CDAG v2 quantized cluster payload must achieve >= 3.5x compression");

        // Crack-free seam & multi-LOD shared vertex parity check: 0.0f delta for every shared source vertex.
        std::vector<uint8_t> seenVertex(src.Vertices.size(), 0u);
        std::vector<glm::vec3> firstDecodedPos(src.Vertices.size(), glm::vec3(0.0f));
        std::vector<uint32_t> firstNodeLevel(src.Vertices.size(), 0u);
        float maxCrackDelta = 0.0f;
        float maxPosErr = 0.0f;
        uint32_t crossLevelSharedCount = 0u;
        uint32_t sameLevelSharedCount = 0u;
        uint32_t smoothTanChecked = 0u;

        for (uint32_t ni = 0u; ni < static_cast<uint32_t>(dag.Nodes.size()); ++ni) {
            GPUQuantizedClusterHeader ch{};
            std::memcpy(&ch,
                        gpuPayload.data() + pHdr.HeadersByteOffset + ni * sizeof(GPUQuantizedClusterHeader),
                        sizeof(GPUQuantizedClusterHeader));
            const auto& n = dag.Nodes[ni];
            ok &= Check(ch.VertexCount == n.VertexCount && ch.TriangleCount == n.TriangleCount,
                        "Packed CDGQ cluster header counts must match DAG node");

            for (uint32_t lv = 0u; lv < ch.VertexCount; ++lv) {
                QuantizedClusterVertex qv{};
                std::memcpy(&qv,
                            gpuPayload.data() + ch.VertexByteOffset + lv * sizeof(QuantizedClusterVertex),
                            sizeof(QuantizedClusterVertex));

                glm::vec3 decPos(0.0f);
                glm::vec3 decN(0.0f);
                glm::vec4 decT(0.0f);
                glm::vec2 decUV(0.0f);
                bool isExt = false;
                bool hasTan = false;
                StaticClusterDAGBuilder::DecodeQuantizedClusterVertex(
                    ch, qv, decPos, decN, decT, decUV, &isExt, &hasTan);

                const uint32_t gv = dag.ClusterVertices[n.VertexOffset + lv];
                maxPosErr = std::max(maxPosErr, glm::length(decPos - src.Vertices[gv]));

                ok &= Check(glm::dot(decN, src.Normals[gv]) > 0.998f,
                            "Decoded normal on dense mesh must stay within < 3 deg of source normal");
                if (hasTan) {
                    ++smoothTanChecked;
                    ok &= Check(std::fabs(glm::dot(glm::vec3(decT), decN)) < 1e-4f,
                                "Decoded smooth tangent on dense mesh must be orthogonal to normal");
                    ok &= Check(std::fabs(glm::length(glm::vec3(decT)) - 1.0f) < 1e-4f,
                                "Decoded smooth tangent must be unit length");
                }
                ok &= Check(glm::length(decUV - src.UVs[gv]) < 0.005f,
                            "Decoded UV0 on dense mesh must match source UV within cluster precision");

                if (seenVertex[gv] == 0u) {
                    seenVertex[gv] = 1u;
                    firstDecodedPos[gv] = decPos;
                    firstNodeLevel[gv] = n.Level;
                } else {
                    const float crack = glm::length(decPos - firstDecodedPos[gv]);
                    maxCrackDelta = std::max(maxCrackDelta, crack);
                    if (std::memcmp(&decPos, &firstDecodedPos[gv], sizeof(glm::vec3)) != 0) {
                        ok = false;
                        std::cerr << "[FAIL] Non-identical shared quantized vertex across clusters gv=" << gv
                                  << " levelA=" << firstNodeLevel[gv] << " levelB=" << n.Level
                                  << " delta=" << crack << "\n";
                        break;
                    }
                    if (n.Level != firstNodeLevel[gv]) {
                        ++crossLevelSharedCount;
                    } else {
                        ++sameLevelSharedCount;
                    }
                }
            }
        }

        const float maxAllowedStep = std::ldexp(1.0f, dag.QuantizeStepShift);
        std::cout << "[INFO] Seam parity: sameLevelShared=" << sameLevelSharedCount
                  << ", crossLevelShared=" << crossLevelSharedCount
                  << ", smoothTangents=" << smoothTanChecked
                  << ", maxCrackDelta=" << maxCrackDelta
                  << ", maxPosErr=" << maxPosErr << "\n";
        ok &= Check(maxCrackDelta == 0.0f, "Shared vertex positions across clusters/LODs must have 0.0f crack delta");
        ok &= Check(sameLevelSharedCount > 0u && crossLevelSharedCount > 0u,
                    "Dense mesh test must exercise both same-LOD seam and cross-LOD boundary sharing");
        ok &= Check(maxPosErr <= maxAllowedStep * 0.9f + 1e-4f, "Max position quantization error exceeded bound");
        return ok;
    }

    bool TestKTDCV2RoundTripV1CompatAndFallback() {
        bool ok = true;
        const KiteMeshSource src = MakeDenseWaveGridMesh(32u); // 2048 tris

        // 1. Direct CDAG v2 section serialization round-trip
        const auto buildRes = StaticClusterDAGBuilder::Build(src);
        ok &= Check(buildRes.Success, "2048-tri DAG build must succeed");
        if (!buildRes.Success) {
            return false;
        }

        std::vector<uint8_t> secBytes;
        std::string err;
        ok &= Check(StaticClusterDAGBuilder::SerializeClusterDAGSection(buildRes.Data, secBytes, &err),
                    "SerializeClusterDAGSection v2 must succeed: " + err);
        StaticClusterDAGData decodedDag{};
        ok &= Check(StaticClusterDAGBuilder::DeserializeClusterDAGSection(secBytes, decodedDag, &err),
                    "DeserializeClusterDAGSection v2 must succeed: " + err);
        ok &= Check(decodedDag == buildRes.Data, "CDAG v2 round-trip data must match bit-identically");

        // 2. Full KTDC v3 binary round-trip with CDAG v2
        std::vector<uint8_t> ktV2Bytes;
        ok &= Check(AssetSerializer::SerializeKiteBinaryWithDerived(src, ktV2Bytes),
                    "SerializeKiteBinaryWithDerived with CDAG v2 must succeed");
        KiteMeshSource loadedV2{};
        KiteBinaryLoadDiagnostics diagV2{};
        ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(ktV2Bytes, loadedV2, &diagV2),
                    "DeserializeKiteBinaryFromMemory CDAG v2 must succeed");
        ok &= Check(diagV2.HasDerivedClusterDAG && !diagV2.ClusterDAGFallbackToDiscreteLOD,
                    "KTDC v2 load must produce DerivedClusterDAG without fallback");
        ok &= Check(loadedV2.DerivedClusterDAG.SchemaVersion == kStaticClusterDAGSchemaVersion,
                    "Loaded DerivedClusterDAG must report SchemaVersion == 2");
        ok &= Check(loadedV2.DerivedClusterDAG == buildRes.Data,
                    "KTDC v2 loaded ClusterDAG must match built ClusterDAG");

        // 3. Backward-compatibility check for legacy v1 CDAG inside KTDC
        StaticClusterDAGData v1Dag = buildRes.Data;
        v1Dag.SchemaVersion = kStaticClusterDAGSchemaVersionV1;
        v1Dag.QuantizedClusterHeaders.clear();
        v1Dag.QuantizedClusterVertices.clear();
        v1Dag.BVHNodes.clear();
        v1Dag.BVHClusterIndices.clear();
        v1Dag.RootBVHNodeIndex = 0u;
        v1Dag.MaxBVHDepth = 0u;
        for (auto& n : v1Dag.Nodes) {
            n.QuantizedOrigin[0] = 0;
            n.QuantizedOrigin[1] = 0;
            n.QuantizedOrigin[2] = 0;
            n.QuantizedUVMin[0] = 0.0f;
            n.QuantizedUVMin[1] = 0.0f;
            n.QuantizedUVRange[0] = 0.0f;
            n.QuantizedUVRange[1] = 0.0f;
        }
        SectionedBinaryWriter::SectionInput v1Section{};
        ok &= Check(StaticClusterDAGBuilder::MakeClusterDAGSectionInput(v1Dag, v1Section, &err),
                    "MakeClusterDAGSectionInput v1 must succeed: " + err);
        ok &= Check(v1Section.SchemaVersion == kStaticClusterDAGSchemaVersionV1,
                    "v1 section entry SchemaVersion must be 1");

        std::vector<uint8_t> ktV1Bytes;
        ok &= Check(AssetSerializer::SerializeKiteBinaryWithLODs(src, ktV1Bytes, {}, {}, true, { v1Section }),
                    "SerializeKiteBinaryWithLODs with legacy v1 CDAG section must succeed");
        KiteMeshSource loadedV1{};
        KiteBinaryLoadDiagnostics diagV1{};
        ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(ktV1Bytes, loadedV1, &diagV1),
                    "DeserializeKiteBinaryFromMemory must load legacy v1 CDAG cleanly");
        ok &= Check(diagV1.HasDerivedClusterDAG && !diagV1.ClusterDAGFallbackToDiscreteLOD &&
                    loadedV1.DerivedClusterDAG.SchemaVersion == kStaticClusterDAGSchemaVersionV1,
                    "Legacy v1 CDAG must remain readable for backward compatibility");

        // 4. Corrupt CDAG fallback check (corrupt last byte inside CDAG section payload)
        std::vector<uint8_t> corruptBytes = ktV2Bytes;
        SectionedBinaryReader ktdcReader;
        ok &= Check(ktdcReader.Parse(corruptBytes, nullptr, &err), "KTDC parse for corrupt injection must succeed: " + err);
        for (const auto& sec : ktdcReader.Sections()) {
            if (std::memcmp(sec.SectionFourCC, "CDAG", 4) == 0 && sec.Size64 > 0u) {
                corruptBytes[static_cast<size_t>(sec.Offset64 + sec.Size64 - 1ull)] ^= 0xFFu;
                break;
            }
        }
        KiteMeshSource loadedCorrupt{};
        KiteBinaryLoadDiagnostics diagCorrupt{};
        ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(corruptBytes, loadedCorrupt, &diagCorrupt),
                    "KTDC with corrupt optional CDAG must still load base mesh + discrete LOD fallback");
        ok &= Check(!diagCorrupt.HasDerivedClusterDAG && diagCorrupt.ClusterDAGFallbackToDiscreteLOD,
                    "Corrupt optional CDAG must trigger discrete LOD fallback");
        return ok;
    }

    GPUInstanceData MakeTestIdentityInstance(uint32_t hierOff, uint32_t hierSize) {
        GPUInstanceData inst{};
        inst.WorldCol0 = { 1.0f, 0.0f, 0.0f, 0.0f };
        inst.WorldCol1 = { 0.0f, 1.0f, 0.0f, 0.0f };
        inst.WorldCol2 = { 0.0f, 0.0f, 1.0f, 0.0f };
        inst.WorldCol3 = { 0.0f, 0.0f, 0.0f, 1.0f };
        inst.LocalBoundsMinAndScale = { -5.0f, -1.0f, -5.0f, 1.0f };
        inst.MaterialAndFlags.z = kGPUInstanceFlagHasClusterDAG;
        inst.ClusterAndReserved.y = hierOff;
        inst.ClusterAndReserved.z = hierSize;
        inst.IdentityAndGeneration.w = 1u;
        return inst;
    }

    bool TestClusterBVHExactCutEquivalence() {
        bool ok = true;
        const KiteMeshSource src = MakeDenseWaveGridMesh(64u); // 8,192 tris (~214 nodes <= 4096)
        const uint32_t halfIndices = static_cast<uint32_t>(src.Indices.size() / 2u);
        std::vector<StaticMeshMaterialRange> ranges = {
            { 0u, 0u, halfIndices },
            { 1u, halfIndices, static_cast<uint32_t>(src.Indices.size()) - halfIndices }
        };

        const auto buildRes = StaticClusterDAGBuilder::Build(src, {}, ranges);
        ok &= Check(buildRes.Success, "BVH parity mesh DAG build must succeed: " + buildRes.ErrorMessage);
        if (!buildRes.Success) return false;

        std::vector<uint8_t> dagBlob;
        std::vector<uint8_t> bvhBlob;
        std::string err;
        ok &= Check(StaticClusterDAGBuilder::PackGPUHierarchyBlob(buildRes.Data, dagBlob, &err),
                    "PackGPUHierarchyBlob must succeed: " + err);
        ok &= Check(StaticClusterDAGBuilder::PackGPUBVHBlob(buildRes.Data, bvhBlob, &err),
                    "PackGPUBVHBlob must succeed: " + err);

        constexpr uint32_t kHierOff = 256u;
        std::vector<uint8_t> arenaBytes(kHierOff + dagBlob.size(), 0u);
        std::memcpy(arenaBytes.data() + kHierOff, dagBlob.data(), dagBlob.size());

        const GPUInstanceData inst = MakeTestIdentityInstance(kHierOff, static_cast<uint32_t>(dagBlob.size()));
        DAGInstanceInput inp{};
        inp.InstanceIndex = 0u;
        inp.MaxLocalClustersOverride = kClusterDAGMaxGPUNodesPerMesh;

        const float distances[] = { 1.5f, 15.0f, 180.0f };
        for (float d : distances) {
            DAGCutConstants constants{};
            constants.CameraPosAndNear = { 0.0f, d, 0.5f, 0.1f };
            constants.ProjectionParams = { 720.0f, 1.5f, 720.0f, 1.0f };
            constants.Budgets = { 1u, 4096u, 4096u, kClusterDAGMaxGPUNodesPerMesh };
            constants.FlagsAndArena = { 0u, static_cast<uint32_t>(arenaBytes.size()), 1u, 0u };

            const auto dagCut = EvaluateClusterDAGCutCPU(
                arenaBytes, std::span<const GPUInstanceData>(&inst, 1u), std::span<const DAGInstanceInput>(&inp, 1u), constants);
            std::vector<uint32_t> dagSelected;
            dagSelected.reserve(dagCut.SelectedClusters.size());
            for (const auto& sc : dagCut.SelectedClusters) {
                dagSelected.push_back(sc.ClusterIndex);
            }
            std::sort(dagSelected.begin(), dagSelected.end());

            std::vector<uint32_t> bvhSelected;
            uint32_t visited = 0u;
            uint32_t pruned = 0u;
            ok &= Check(EvaluateClusterBVHCutCPU(bvhBlob, inst, constants, bvhSelected, &visited, &pruned),
                        "EvaluateClusterBVHCutCPU must succeed at d=" + std::to_string(d));
            std::sort(bvhSelected.begin(), bvhSelected.end());

            std::cout << "[INFO] BVH vs DAG cut at d=" << d << ": dagNodes=" << dagSelected.size()
                      << ", bvhNodes=" << bvhSelected.size()
                      << ", visitedBVH=" << visited << ", prunedSlots=" << pruned << "\n";
            ok &= Check(dagSelected == bvhSelected,
                        "ClusterBVH cut must exactly match unbounded ClusterDAG cut at d=" + std::to_string(d));
            if (d >= 15.0f) {
                ok &= Check(pruned > 0u, "ClusterBVH conservative error bounds must prune subtrees at mid/far distance");
            }
        }
        return ok;
    }

    bool TestDeterministicBuildAndOneMillionTriScale() {
        bool ok = true;

        // 1. Strict binary determinism check on 32,768 triangles (128x128x2)
        const KiteMeshSource srcDet = MakeDenseWaveGridMesh(128u);
        StaticClusterDAGProfile profDet{};
        profDet.MaxLevels = 16u;
        const auto detA = StaticClusterDAGBuilder::Build(srcDet, profDet);
        const auto detB = StaticClusterDAGBuilder::Build(srcDet, profDet);
        ok &= Check(detA.Success && detB.Success, "Determinism 32768-tri builds must succeed");
        if (detA.Success && detB.Success) {
            std::vector<uint8_t> secA, secB, bvhA, bvhB;
            ok &= Check(StaticClusterDAGBuilder::SerializeClusterDAGSection(detA.Data, secA) &&
                        StaticClusterDAGBuilder::SerializeClusterDAGSection(detB.Data, secB) &&
                        secA == secB,
                        "Serialized CDAG v2 sections must be bit-identical across builds");
            ok &= Check(StaticClusterDAGBuilder::PackGPUBVHBlob(detA.Data, bvhA) &&
                        StaticClusterDAGBuilder::PackGPUBVHBlob(detB.Data, bvhB) &&
                        bvhA == bvhB,
                        "Packed CBVH GPU blobs must be bit-identical across builds");
        }

        // 2. 1M+ triangle cooker, validator, quantized payload, serialization, and cap-free BVH cut test
        const auto tGen0 = std::chrono::steady_clock::now();
        const KiteMeshSource src1M = MakeDenseWaveGridMesh(725u); // 725*725*2 = 1,051,250 tris, 527,076 verts
        const uint32_t triCount1M = static_cast<uint32_t>(src1M.Indices.size() / 3u);
        ok &= Check(triCount1M > 1000000u, "Scale test mesh must exceed 1,000,000 triangles");

        const uint32_t halfIdx1M = static_cast<uint32_t>(src1M.Indices.size() / 2u);
        std::vector<StaticMeshMaterialRange> ranges1M = {
            { 0u, 0u, halfIdx1M },
            { 1u, halfIdx1M, static_cast<uint32_t>(src1M.Indices.size()) - halfIdx1M }
        };

        StaticClusterDAGProfile prof1M{};
        prof1M.MaxLevels = 16u;
        const auto tBuild0 = std::chrono::steady_clock::now();
        const auto build1M = StaticClusterDAGBuilder::Build(src1M, prof1M, ranges1M);
        const auto tBuild1 = std::chrono::steady_clock::now();
        const double genSec = std::chrono::duration<double>(tBuild0 - tGen0).count();
        const double buildSec = std::chrono::duration<double>(tBuild1 - tBuild0).count();

        ok &= Check(build1M.Success, "1,051,250-tri ClusterDAG+ClusterBVH build must succeed: " + build1M.ErrorMessage);
        if (!build1M.Success) return false;

        const StaticClusterDAGData& dag1M = build1M.Data;
        ok &= Check(dag1M.Nodes.size() > kClusterDAGMaxGPUNodesPerMesh,
                    "1M+ tri mesh must exceed legacy 4096 GPU node cap");
        ok &= Check(dag1M.MaxBVHDepth >= 2u && dag1M.MaxBVHDepth <= kStaticClusterDAGBVHMaxDepth,
                    "1M+ tri ClusterBVH depth must be bounded within [2, 10]");

        std::string err;
        std::vector<uint8_t> sec1M;
        ok &= Check(StaticClusterDAGBuilder::SerializeClusterDAGSection(dag1M, sec1M, &err),
                    "SerializeClusterDAGSection on 1M+ tri mesh must succeed: " + err);
        StaticClusterDAGData rt1M{};
        ok &= Check(StaticClusterDAGBuilder::DeserializeClusterDAGSection(sec1M, rt1M, &err),
                    "DeserializeClusterDAGSection on 1M+ tri mesh must succeed: " + err);
        ok &= Check(rt1M.BVHNodes.size() == dag1M.BVHNodes.size() &&
                    rt1M.BVHClusterIndices.size() == dag1M.BVHClusterIndices.size() &&
                    rt1M.MaxBVHDepth == dag1M.MaxBVHDepth &&
                    rt1M.RootBVHNodeIndex == dag1M.RootBVHNodeIndex,
                    "Deserialized 1M+ tri ClusterBVH metadata/counts must match");

        std::vector<uint8_t> cdgq1M;
        ok &= Check(StaticClusterDAGBuilder::PackQuantizedClusterPayload(dag1M, cdgq1M, &err),
                    "PackQuantizedClusterPayload on 1M+ tri mesh must succeed: " + err);
        const size_t rawBytes1M =
            dag1M.ClusterVertices.size() * 48ull +
            (dag1M.ClusterTriangles.size() / 3ull) * 12ull;
        const double ratio1M = static_cast<double>(rawBytes1M) / static_cast<double>(cdgq1M.size());
        ok &= Check(ratio1M >= 3.5, "1M+ tri CDGQ payload must achieve >= 3.5x compression");

        std::vector<uint8_t> cbvh1M;
        ok &= Check(StaticClusterDAGBuilder::PackGPUBVHBlob(dag1M, cbvh1M, &err),
                    "PackGPUBVHBlob on 1M+ tri mesh must succeed: " + err);

        const GPUInstanceData inst1M = MakeTestIdentityInstance(0u, 0u);
        std::vector<uint32_t> farSel, nearSel;
        uint32_t farVisited = 0u, farPruned = 0u, nearVisited = 0u, nearPruned = 0u;

        DAGCutConstants farConst{};
        farConst.CameraPosAndNear = { 0.0f, 500.0f, 0.0f, 0.1f };
        farConst.ProjectionParams = { 720.0f, 2.0f, 720.0f, 1.0f };
        farConst.Budgets = { 1u, 1000000u, 1000000u, 1000000u };
        ok &= Check(EvaluateClusterBVHCutCPU(cbvh1M, inst1M, farConst, farSel, &farVisited, &farPruned),
                    "1M+ tri far BVH cut evaluation must succeed");

        DAGCutConstants nearConst{};
        nearConst.CameraPosAndNear = { 0.0f, 0.5f, 0.0f, 0.05f };
        nearConst.ProjectionParams = { 1200.0f, 0.02f, 1080.0f, 1.0f };
        nearConst.Budgets = { 1u, 1000000u, 1000000u, 1000000u };
        ok &= Check(EvaluateClusterBVHCutCPU(cbvh1M, inst1M, nearConst, nearSel, &nearVisited, &nearPruned),
                    "1M+ tri near BVH cut evaluation must succeed");

        std::cout << "[INFO] 1M+ Scale (" << triCount1M << " tris): gen=" << genSec << "s, cook=" << buildSec
                  << "s, dagNodes=" << dag1M.Nodes.size() << ", groups=" << dag1M.Groups.size()
                  << ", roots=" << dag1M.RootNodeIndices.size() << ", levels=" << dag1M.LevelCount
                  << ", bvhNodes=" << dag1M.BVHNodes.size() << ", bvhDepth=" << dag1M.MaxBVHDepth
                  << ", cbvhBytes=" << cbvh1M.size() << ", ratio=" << ratio1M << "x"
                  << ", farCut=" << farSel.size() << ", nearCut=" << nearSel.size() << "\n";
        ok &= Check(!farSel.empty() && farSel.size() < 256u, "Far 1M+ cut must select coarse root clusters");
        ok &= Check(nearSel.size() > kClusterDAGMaxGPUNodesPerMesh,
                    "Near 1M+ BVH cut must select > 4096 clusters without node cap");

        DAGCutConstants frozenNearConst = nearConst;
        frozenNearConst.ProjectionParams.y = farConst.ProjectionParams.y;
        frozenNearConst.FlagsAndArena.x |= kDAGCutFlagFreezeLODCut | kDAGCutFlagFreezeLODPerspective;
        frozenNearConst.LODCameraPosAndScale = {
            farConst.CameraPosAndNear.x,
            farConst.CameraPosAndNear.y,
            farConst.CameraPosAndNear.z,
            farConst.ProjectionParams.x
        };
        std::vector<uint32_t> frozenNearSel;
        ok &= Check(EvaluateClusterBVHCutCPU(cbvh1M, inst1M, frozenNearConst, frozenNearSel),
                    "Frozen LOD cut evaluation from near camera must succeed");
        ok &= Check(frozenNearSel == farSel,
                    "kDAGCutFlagFreezeLODCut must preserve far cluster cut when live camera moves near");
        return ok;
    }

    bool TestClusterDAGCommonSM60ShaderCompile() {
        bool ok = true;
        auto& compiler = RHI::RHIShaderCompiler::Get();
        const bool initializedHere = !compiler.IsInitialized() && compiler.Init();
        ok &= Check(compiler.IsInitialized() || initializedHere, "RHIShaderCompiler::Init must succeed");
        if (!compiler.IsInitialized()) {
            return false;
        }

        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders";
        const std::string testShaderSource = R"(
#include "GPUInstanceCommon.hlsli"
#include "ClusterDAGCommon.hlsli"

ByteAddressBuffer gPayload : register(t0);
RWStructuredBuffer<float4> gOut : register(u0);

[numthreads(1, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    KiteQuantizedClusterPayloadHeader ph = KiteLoadQuantizedClusterPayloadHeader(gPayload, 0u);
    KiteQuantizedClusterHeader ch = KiteLoadQuantizedClusterHeader(gPayload, 0u, ph.HeadersByteOffset, tid.x);
    KiteDecodedClusterVertex v = KiteDecodeQuantizedClusterVertex(gPayload, 0u, ch, 0u);
    uint3 tri = KiteLoadClusterLocalTriangleIndices(gPayload, 0u, ch, 0u);
    KiteClusterBVHHeader bh = KiteLoadClusterBVHHeader(gPayload, 0u);
    KiteClusterBVHChildSlot bs = KiteLoadClusterBVHChildSlot(gPayload, 0u, bh.BVHNodesByteOffset, bh.RootBVHNodeIndex, 0u);
    GPUInstanceData inst;
    inst.WorldCol0 = float4(1, 0, 0, 0);
    inst.WorldCol1 = float4(0, 1, 0, 0);
    inst.WorldCol2 = float4(0, 0, 1, 0);
    inst.WorldCol3 = float4(0, 0, 0, 1);
    inst.LocalBoundsMinAndScale = float4(0, 0, 0, 1);
    DAGCutConstants cut;
    cut.CameraPosAndNear = float4(0, 5, 0, 0.1);
    cut.ProjectionParams = float4(720, 1.5, 720, 1);
    bool keepSlot = KiteClusterBVHSlotMayContainCut(bs, inst, cut);
    GPUClusterDAGNode dn = KiteLoadDAGNode(gPayload, 0u, bh.DAGNodesByteOffset, 0u);
    float pErr = KiteLoadClusterParentError(gPayload, 0u, bh.ParentErrorsByteOffset, 0u);
    bool matchCut = KiteClusterMatchesExactCut(dn, pErr, inst, cut);
    gOut[0] = float4(v.Position, asfloat(tri.x))
            + float4(v.Normal, v.Tangent.w)
            + float4(v.Tangent.xyz, v.UV0.x + v.UV0.y + float(v.Flags))
            + float4(keepSlot ? 1.0 : 0.0, matchCut ? 1.0 : 0.0, float(bs.ChildCount), float(bh.MaxBVHDepth));
}
)";

        for (auto fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = testShaderSource;
            cd.SourcePath = (shaderDir / "M26C11_QuantizedDecodeProbe.hlsl").string();
            cd.IncludeDirs = { shaderDir.string() };
            cd.EntryPoint = "CSMain";
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                std::cerr << "[FAIL] SM 6_0 compile diagnostic ("
                          << (fmt == RHI::RHIShaderFormat::DXIL ? "DXIL" : "SPIRV")
                          << "): " << res.ErrorMessage << "\n";
            }
            ok &= Check(res.Success && res.Bytecode.IsValid(),
                        fmt == RHI::RHIShaderFormat::DXIL
                            ? "ClusterDAGCommon.hlsli quantized helpers must compile SM 6_0 DXIL"
                            : "ClusterDAGCommon.hlsli quantized helpers must compile SM 6_0 SPIRV");
        }

        if (initializedHere) {
            compiler.Shutdown();
        }
        return ok;
    }

} // namespace

int main() {
    bool allOk = true;
    allOk &= TestQuantizedCodecPrecision();
    allOk &= TestDenseMultiMaterialMeshAndCrackFreeSeams();
    allOk &= TestKTDCV2RoundTripV1CompatAndFallback();
    allOk &= TestClusterBVHExactCutEquivalence();
    allOk &= TestDeterministicBuildAndOneMillionTriScale();
    allOk &= TestClusterDAGCommonSM60ShaderCompile();
    if (!allOk) {
        std::cerr << "[FAIL] KiteM26ClusterCookerTests failed\n";
        return 1;
    }
    std::cout << "[PASS] KiteM26ClusterCookerTests passed (codec + >=3.5x compression + 0.0f crack seams + v1/v2/fallback + SM 6.0 DXIL/SPIRV)\n";
    return 0;
}
