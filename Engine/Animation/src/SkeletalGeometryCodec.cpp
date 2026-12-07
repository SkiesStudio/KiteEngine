#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <bit>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite {
namespace {
    constexpr uint32_t Magic = 0x424D534B;
    struct Writer {
        std::vector<uint8_t> Bytes;
        void U8(uint8_t v) { Bytes.push_back(v); }
        void U16(uint16_t v) { Bytes.push_back(uint8_t(v & 0xFFu)); Bytes.push_back(uint8_t((v >> 8) & 0xFFu)); }
        void I16(int16_t v) { U16(std::bit_cast<uint16_t>(v)); }
        void UInt(uint32_t v) { for (int i = 0; i < 4; ++i) Bytes.push_back(uint8_t(v >> (i * 8))); }
        void Float(float v) { UInt(std::bit_cast<uint32_t>(v)); }
        void String(const std::string& v) { UInt(uint32_t(v.size())); Bytes.insert(Bytes.end(), v.begin(), v.end()); }
    };
    struct Reader {
        std::span<const uint8_t> Bytes; size_t Offset = 0; bool Good = true;
        size_t Left() const { return Bytes.size() - Offset; }
        uint8_t U8() {
            if (Left() < 1) { Good = false; return 0; }
            return Bytes[Offset++];
        }
        uint16_t U16() {
            if (Left() < 2) { Good = false; return 0; }
            const uint16_t v = static_cast<uint16_t>(Bytes[Offset]) | (static_cast<uint16_t>(Bytes[Offset + 1]) << 8);
            Offset += 2;
            return v;
        }
        int16_t I16() { return std::bit_cast<int16_t>(U16()); }
        uint32_t UInt() {
            if (Left() < 4) { Good = false; return 0; }
            uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= uint32_t(Bytes[Offset++]) << (i * 8);
            return v;
        }
        float Float() { return std::bit_cast<float>(UInt()); }
        std::string String() {
            const auto n = UInt();
            if (!Good || n > 1048576 || n > Left()) { Good = false; return {}; }
            std::string result(reinterpret_cast<const char*>(Bytes.data() + Offset), n); Offset += n; return result;
        }
    };
    void Bounds(const SkeletalMeshData& data, glm::vec3& lo, glm::vec3& hi) {
        lo = glm::vec3(std::numeric_limits<float>::max()); hi = -lo;
        for (const auto& vertex : data.Vertices) { lo = glm::min(lo, vertex.Position); hi = glm::max(hi, vertex.Position); }
    }

    template<bool IsV4>
    bool DecodeRawKSMBImpl(std::span<const uint8_t> bytes, SkeletalMeshData& data,
                           std::string* signature, std::string* diagnostic,
                           const std::string& expectedSignature) {
        const auto fail = [&](const char* text) { if (diagnostic) *diagnostic = text; return false; };
        Reader reader{bytes};
        if (reader.UInt() != Magic) return fail("Invalid geometry magic");
        const auto version = reader.UInt();
        if constexpr (IsV4) {
            if (version != 4u) return fail("Unsupported geometry schema version (expected v4)");
        } else {
            if (version != 3u) return fail("Unsupported geometry schema version (expected v3)");
        }
        const auto rig = reader.String();
        if (!reader.Good || rig.empty() || rig.size() > 1024 || (!expectedSignature.empty() && rig != expectedSignature))
            return fail("Missing or incompatible geometry skeleton signature");
        SkeletalMeshData candidate;
        candidate.Name = reader.String();
        const auto vertices = reader.UInt(), indices = reader.UInt();
        const auto submeshes = reader.UInt(), slots = reader.UInt();
        if (!reader.Good || vertices == 0 || vertices > 10000000 || indices == 0 || indices > 30000000 || indices % 3 || submeshes > 4096 || slots > 4096)
            return fail("Invalid geometry counts");
        glm::vec3 lo, hi;
        for (int i = 0; i < 3; ++i) lo[i] = reader.Float();
        for (int i = 0; i < 3; ++i) hi[i] = reader.Float();
        for (int i = 0; i < 3; ++i) if (!std::isfinite(lo[i]) || !std::isfinite(hi[i]) || lo[i] > hi[i]) return fail("Invalid geometry bounds");
        constexpr uint64_t kDiskVertexBytes = IsV4 ? 48ull : 96ull;
        const uint64_t minimum = uint64_t(vertices) * kDiskVertexBytes + uint64_t(indices) * 4 + uint64_t(submeshes) * 12 + uint64_t(slots) * 12;
        if (!reader.Good || minimum > reader.Left()) return fail("Truncated geometry payload");
        candidate.Vertices.resize(vertices); candidate.Indices.resize(indices);
        for (auto& vertex : candidate.Vertices) {
            if constexpr (IsV4) {
                for (int i = 0; i < 3; ++i) vertex.Position[i] = reader.Float();
                for (int i = 0; i < 2; ++i) vertex.NormalOct[i] = reader.I16();
                for (int i = 0; i < 2; ++i) vertex.TangentOct[i] = reader.I16();
                for (int i = 0; i < 2; ++i) vertex.TexCoord[i] = reader.U16();
                for (int i = 0; i < 4; ++i) vertex.Color[i] = reader.U8();
                for (int i = 0; i < 4; ++i) vertex.JointIndices[i] = reader.U16();
                for (int i = 0; i < 4; ++i) vertex.JointWeights[i] = reader.U8();
                for (int i = 0; i < 2; ++i) vertex.TexCoord1[i] = reader.U16();
                vertex.MorphVertexIndexOrAux = reader.UInt();
            } else {
                SkeletalVertexUnpacked legacy;
                for (int i = 0; i < 3; ++i) legacy.Position[i] = reader.Float();
                for (int i = 0; i < 3; ++i) legacy.Normal[i] = reader.Float();
                for (int i = 0; i < 4; ++i) legacy.Tangent[i] = reader.Float();
                for (int i = 0; i < 2; ++i) legacy.TexCoord[i] = reader.Float();
                for (int i = 0; i < 4; ++i) legacy.Color[i] = reader.Float();
                for (int i = 0; i < 4; ++i) legacy.JointIndices[i] = reader.UInt();
                for (int i = 0; i < 4; ++i) legacy.JointWeights[i] = reader.Float();
                vertex = SkeletalVertex::FromUnpacked(legacy);
            }
        }
        for (auto& index : candidate.Indices) index = reader.UInt();
        for (uint32_t i = 0; i < submeshes; ++i) candidate.Submeshes.push_back({reader.UInt(), reader.UInt(), reader.UInt()});
        for (uint32_t i = 0; i < slots; ++i) {
            SkeletalMaterialSlot slot;
            slot.Id = reader.String();
            slot.Name = reader.String();
            slot.DefaultMaterialRef = reader.String();
            candidate.MaterialSlots.push_back(std::move(slot));
        }
        const uint32_t jointBoundsCount = reader.UInt();
        if (!reader.Good || jointBoundsCount > 1024 || uint64_t(jointBoundsCount) * 28 > reader.Left()) {
            return fail("Invalid or truncated per-joint influence bounds");
        }
        candidate.JointBounds.resize(jointBoundsCount);
        for (uint32_t i = 0; i < jointBoundsCount; ++i) {
            const uint32_t validFlag = reader.UInt();
            if (!reader.Good || validFlag > 1u) return fail("Invalid joint bound flag");
            auto& jb = candidate.JointBounds[i];
            jb.Valid = (validFlag != 0u);
            for (int a = 0; a < 3; ++a) jb.Min[a] = reader.Float();
            for (int a = 0; a < 3; ++a) jb.Max[a] = reader.Float();
        }
        if (!reader.Good || reader.Left() != 0) return fail("Invalid or trailing geometry payload");
        if (!candidate.Validate(diagnostic)) return false;
        Bounds(candidate, candidate.BoundsMin, candidate.BoundsMax);
        for (int i = 0; i < 3; ++i) {
            const float tolerance = 1e-5f * std::max({1.0f, std::abs(lo[i]), std::abs(hi[i])});
            if (std::abs(lo[i] - candidate.BoundsMin[i]) > tolerance || std::abs(hi[i] - candidate.BoundsMax[i]) > tolerance)
                return fail("Geometry bounds do not match vertices");
        }
        data = std::move(candidate); if (signature) *signature = rig; return true;
    }

    bool DecodeRawKSMBAnyVersion(std::span<const uint8_t> bytes, SkeletalMeshData& data,
                                 std::string* signature, std::string* diagnostic,
                                 const std::string& expectedSignature) {
        if (bytes.size() >= 8u) {
            uint32_t ver = 0u;
            std::memcpy(&ver, bytes.data() + 4u, sizeof(ver));
            if (ver == 4u) {
                return DecodeRawKSMBImpl<true>(bytes, data, signature, diagnostic, expectedSignature);
            }
            if (ver == 3u) {
                return DecodeRawKSMBImpl<false>(bytes, data, signature, diagnostic, expectedSignature);
            }
        }
        return DecodeRawKSMBImpl<true>(bytes, data, signature, diagnostic, expectedSignature);
    }
}

bool AnimationAssetCodec::EncodeGeometry(const SkeletalMeshData& data, const std::string& signature,
                                        std::vector<uint8_t>& bytes, std::string* diagnostic) {
    if (!data.Validate(diagnostic)) return false;
    if (signature.empty() || signature.size() > 1024 || data.Name.size() > 1048576 || data.Submeshes.size() > 4096 || data.MaterialSlots.size() > 4096) {
        if (diagnostic) *diagnostic = "Invalid geometry metadata limits"; return false;
    }
    for (const auto& slot : data.MaterialSlots) {
        if (slot.Id.size() > 1048576 || slot.Name.size() > 1048576 || slot.DefaultMaterialRef.size() > 1048576) {
            return false;
        }
    }
    Writer writer; writer.UInt(Magic); writer.UInt(4u); writer.String(signature); writer.String(data.Name);
    writer.UInt(uint32_t(data.Vertices.size())); writer.UInt(uint32_t(data.Indices.size()));
    writer.UInt(uint32_t(data.Submeshes.size())); writer.UInt(uint32_t(data.MaterialSlots.size()));
    glm::vec3 lo, hi; Bounds(data, lo, hi);
    for (int i = 0; i < 3; ++i) writer.Float(lo[i]);
    for (int i = 0; i < 3; ++i) writer.Float(hi[i]);
    for (const auto& vertex : data.Vertices) {
        for (int i = 0; i < 3; ++i) writer.Float(vertex.Position[i]);
        for (int i = 0; i < 2; ++i) writer.I16(vertex.NormalOct[i]);
        for (int i = 0; i < 2; ++i) writer.I16(vertex.TangentOct[i]);
        for (int i = 0; i < 2; ++i) writer.U16(vertex.TexCoord[i]);
        for (int i = 0; i < 4; ++i) writer.U8(vertex.Color[i]);
        for (int i = 0; i < 4; ++i) writer.U16(vertex.JointIndices[i]);
        for (int i = 0; i < 4; ++i) writer.U8(vertex.JointWeights[i]);
        for (int i = 0; i < 2; ++i) writer.U16(vertex.TexCoord1[i]);
        writer.UInt(vertex.MorphVertexIndexOrAux);
    }
    for (auto index : data.Indices) writer.UInt(index);
    for (const auto& range : data.Submeshes) { writer.UInt(range.FirstIndex); writer.UInt(range.IndexCount); writer.UInt(range.MaterialSlot); }
    for (const auto& slot : data.MaterialSlots) {
        writer.String(slot.Id);
        writer.String(slot.Name);
        writer.String(slot.DefaultMaterialRef);
    }
    std::vector<JointLocalBounds> computedJointBounds;
    const std::vector<JointLocalBounds>* jointBoundsPtr = &data.JointBounds;
    if (jointBoundsPtr->empty() && data.SkeletonRef) {
        SkeletalMeshData::ComputeJointInfluenceBounds(*data.SkeletonRef, data.Vertices, computedJointBounds);
        jointBoundsPtr = &computedJointBounds;
    }
    writer.UInt(uint32_t(jointBoundsPtr->size()));
    for (const auto& jb : *jointBoundsPtr) {
        writer.UInt(jb.Valid ? 1u : 0u);
        for (int i = 0; i < 3; ++i) writer.Float(jb.Min[i]);
        for (int i = 0; i < 3; ++i) writer.Float(jb.Max[i]);
    }
    bytes = std::move(writer.Bytes); return true;
}

bool AnimationAssetCodec::EncodeGeometryWithLODs(const SkeletalMeshData& data,
                                                 const std::string& signature,
                                                 const SHA256Digest& productKey,
                                                 const SkeletalMeshLODProfile& lodProfile,
                                                 bool generateLODs,
                                                 std::vector<uint8_t>& outBytes,
                                                 std::string* diagnostic,
                                                 SkeletalMeshLODChain* outChain,
                                                 bool generateClusters,
                                                 SkeletalClusterData* outClusters) {
    outBytes.clear();
    std::vector<uint8_t> baseBytes;
    if (!EncodeGeometry(data, signature, baseBytes, diagnostic)) {
        return false;
    }

    SectionedBinaryWriter::SectionInput baseSection;
    std::memcpy(baseSection.FourCC, "BASE", 4);
    baseSection.SchemaVersion = 4u;
    baseSection.Flags = KTDC_SECTION_MANDATORY;
    baseSection.Data = std::move(baseBytes);

    std::vector<SectionedBinaryWriter::SectionInput> sections;
    sections.push_back(std::move(baseSection));

    SkeletalMeshLODChain chainToStore;
    bool hasChain = false;
    if (data.LODChain && !data.LODChain->Levels.empty() &&
        SkeletalMeshLODBuilder::ValidateChainAgainstBase(data, *data.LODChain)) {
        chainToStore = *data.LODChain;
        hasChain = true;
    } else if (generateLODs) {
        SkeletalMeshLODBuildResult buildRes = SkeletalMeshLODBuilder::Build(data, lodProfile);
        if (!buildRes.Success) {
            if (diagnostic) *diagnostic = buildRes.ErrorMessage;
            return false;
        }
        chainToStore = std::move(buildRes.Chain);
        hasChain = true;
    } else {
        chainToStore = SkeletalMeshLODBuilder::BuildLOD0FallbackChain(data);
        hasChain = !chainToStore.Levels.empty();
    }

    if (hasChain) {
        SectionedBinaryWriter::SectionInput lodSection;
        if (!SkeletalMeshLODBuilder::MakeLODSectionInput(chainToStore, lodSection, diagnostic)) {
            return false;
        }
        sections.push_back(std::move(lodSection));
        if (outChain) {
            *outChain = std::move(chainToStore);
        }
    }

    SkeletalClusterData clustersToStore;
    bool hasClusters = false;
    if (data.ClusterData && SkeletalClusterBuilder::Validate(*data.ClusterData, data)) {
        clustersToStore = *data.ClusterData;
        hasClusters = true;
    } else if (generateClusters) {
        SkeletalClusterBuildResult clusterRes = SkeletalClusterBuilder::Build(data);
        if (!clusterRes.Success) {
            if (diagnostic) *diagnostic = clusterRes.ErrorMessage;
            return false;
        }
        clustersToStore = std::move(clusterRes.Data);
        hasClusters = true;
    }
    if (hasClusters) {
        SectionedBinaryWriter::SectionInput clusterSection;
        if (!SkeletalClusterBuilder::MakeSCLUSectionInput(clustersToStore, clusterSection, diagnostic)) {
            return false;
        }
        sections.push_back(std::move(clusterSection));
        if (outClusters) {
            *outClusters = std::move(clustersToStore);
        }
    }

    if (data.MorphData && !data.MorphData->Targets.empty()) {
        SectionedBinaryWriter::SectionInput morphSection;
        if (!SkeletalMorphTargetData::MakeMRPHSectionInput(*data.MorphData, morphSection, diagnostic)) {
            return false;
        }
        sections.push_back(std::move(morphSection));
    }

    return SectionedBinaryWriter::Serialize(
        kSkeletalGeometryKTDCDomain, productKey, sections, outBytes, 0u, diagnostic);
}

bool AnimationAssetCodec::DecodeGeometry(std::span<const uint8_t> bytes, SkeletalMeshData& data,
                                        std::string* signature, std::string* diagnostic,
                                        const std::string& expectedSignature) {
    if (bytes.size() >= 4u && std::memcmp(bytes.data(), "KTDC", 4) == 0) {
        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kSkeletalGeometryKTDCDomain, diagnostic) ||
            !reader.ValidateMandatorySections(diagnostic)) {
            return false;
        }

        std::span<const uint8_t> baseSpan;
        bool decodedBase = false;
        if (reader.ReadSection("BASE", 4u, baseSpan, diagnostic) ==
            SectionedBinaryReader::SectionReadStatus::Ok) {
            SkeletalMeshData candidate;
            std::string rigSig;
            if (!DecodeRawKSMBImpl<true>(baseSpan, candidate, &rigSig, diagnostic, expectedSignature)) {
                return false;
            }
            data = std::move(candidate);
            if (signature) *signature = std::move(rigSig);
            decodedBase = true;
        } else if (reader.ReadSection("BASE", 3u, baseSpan, diagnostic) ==
                   SectionedBinaryReader::SectionReadStatus::Ok) {
            SkeletalMeshData candidate;
            std::string rigSig;
            if (!DecodeRawKSMBImpl<false>(baseSpan, candidate, &rigSig, diagnostic, expectedSignature)) {
                return false;
            }
            data = std::move(candidate);
            if (signature) *signature = std::move(rigSig);
            decodedBase = true;
        }
        if (!decodedBase) {
            return false;
        }
        SkeletalMeshData candidate = std::move(data);
        std::string rigSig = signature ? *signature : std::string{};

        std::span<const uint8_t> lodSpan;
        std::string lodSectionDiag;
        const auto lodStatus = reader.ReadSection(
            "LODS", kSkeletalMeshLODSchemaVersion, lodSpan, &lodSectionDiag);
        bool recoveredToLOD0 = false;
        std::string recoveryReason;
        if (lodStatus == SectionedBinaryReader::SectionReadStatus::Ok) {
            SkeletalMeshLODChain decodedChain;
            std::string lodValErr;
            if (SkeletalMeshLODBuilder::DeserializeLODSection(lodSpan, decodedChain, &lodValErr) &&
                SkeletalMeshLODBuilder::ValidateChainAgainstBase(candidate, decodedChain, &lodValErr)) {
                candidate.DeformationSupport = decodedChain.DeformationSupport;
                candidate.LODChain = std::make_shared<SkeletalMeshLODChain>(std::move(decodedChain));
            } else {
                recoveredToLOD0 = true;
                recoveryReason = lodValErr.empty() ? "Skeletal LODS chain validation failed" : lodValErr;
            }
        } else if (lodStatus == SectionedBinaryReader::SectionReadStatus::NotFound) {
            recoveredToLOD0 = true;
            recoveryReason = "Optional LODS section absent";
        } else {
            recoveredToLOD0 = true;
            recoveryReason = lodSectionDiag.empty() ? "Corrupt or incompatible LODS section" : lodSectionDiag;
        }

        if (recoveredToLOD0) {
            candidate.LODChain = std::make_shared<SkeletalMeshLODChain>(
                SkeletalMeshLODBuilder::BuildLOD0FallbackChain(candidate));
            candidate.LODDiagnostic = "SKELETAL_LODS_FALLBACK_TO_LOD0: " + recoveryReason;
        }

        std::span<const uint8_t> scluSpan;
        std::string scluDiag;
        const auto scluStatus = reader.ReadSection(
            kSkeletalClusterSectionFourCC, kSkeletalClusterSchemaVersion, scluSpan, &scluDiag);
        if (scluStatus == SectionedBinaryReader::SectionReadStatus::Ok) {
            SkeletalClusterData decodedClusters;
            std::string scluValErr;
            if (SkeletalClusterBuilder::DeserializeSCLUSection(scluSpan, decodedClusters, &scluValErr) &&
                SkeletalClusterBuilder::Validate(decodedClusters, candidate, &scluValErr)) {
                candidate.ClusterData = std::make_shared<SkeletalClusterData>(std::move(decodedClusters));
            } else {
                candidate.ClusterDiagnostic = "SKELETAL_SCLU_IGNORED: " +
                    (scluValErr.empty() ? std::string("Skeletal SCLU validation failed") : scluValErr);
            }
        } else if (scluStatus != SectionedBinaryReader::SectionReadStatus::NotFound) {
            candidate.ClusterDiagnostic = "SKELETAL_SCLU_IGNORED: " +
                (scluDiag.empty() ? std::string("Corrupt or incompatible SCLU section") : scluDiag);
        }

        std::span<const uint8_t> mrphSpan;
        std::string mrphDiag;
        const auto mrphStatus = reader.ReadSection(
            kSkeletalMorphSectionFourCC, kSkeletalMorphSchemaVersion, mrphSpan, &mrphDiag);
        if (mrphStatus == SectionedBinaryReader::SectionReadStatus::Ok) {
            SkeletalMorphTargetData decodedMorphs;
            std::string morphValErr;
            if (SkeletalMorphTargetData::DeserializeMRPHSection(mrphSpan, decodedMorphs, &morphValErr) &&
                decodedMorphs.Validate(static_cast<uint32_t>(candidate.Vertices.size()), candidate.Vertices, &morphValErr)) {
                candidate.MorphData = std::make_shared<SkeletalMorphTargetData>(std::move(decodedMorphs));
                candidate.DeformationSupport = SkeletalDeformationSupport::MorphTargets;
            } else {
                candidate.MorphDiagnostic = "SKELETAL_MRPH_IGNORED: " +
                    (morphValErr.empty() ? std::string("Skeletal MRPH validation failed") : morphValErr);
            }
        } else if (mrphStatus != SectionedBinaryReader::SectionReadStatus::NotFound) {
            candidate.MorphDiagnostic = "SKELETAL_MRPH_IGNORED: " +
                (mrphDiag.empty() ? std::string("Corrupt or incompatible MRPH section") : mrphDiag);
        }

        data = std::move(candidate);
        if (signature) *signature = rigSig;
        return true;
    }

    return DecodeRawKSMBAnyVersion(bytes, data, signature, diagnostic, expectedSignature);
}

bool AnimationAssetCodec::BakeSkeletalMeshGeometry(const std::string& path, const SkeletalMeshData& data,
                                                 const std::string& signature, std::string* diagnostic) {
    std::vector<uint8_t> bytes;
    return EncodeGeometry(data, signature, bytes, diagnostic) && WriteBinaryFileAtomically(path, bytes.data(), bytes.size(), diagnostic);
}

bool AnimationAssetCodec::BakeSkeletalMeshGeometryWithLODs(const std::string& path,
                                                         const SkeletalMeshData& data,
                                                         const std::string& skeletonSignature,
                                                         const SHA256Digest& productKey,
                                                         const SkeletalMeshLODProfile& lodProfile,
                                                         bool generateLODs,
                                                         std::string* outError,
                                                         SkeletalMeshLODChain* outChain,
                                                         bool generateClusters,
                                                         SkeletalClusterData* outClusters) {
    std::vector<uint8_t> bytes;
    return EncodeGeometryWithLODs(
               data, skeletonSignature, productKey, lodProfile, generateLODs,
               bytes, outError, outChain, generateClusters, outClusters) &&
           WriteBinaryFileAtomically(path, bytes.data(), bytes.size(), outError);
}

bool AnimationAssetCodec::LoadSkeletalMeshGeometry(const std::string& path, SkeletalMeshData& data,
                                                 std::string* signature, std::string* diagnostic) {
    const auto bytes = FileSystem::ReadBinaryFile(path);
    return DecodeGeometry(bytes, data, signature, diagnostic);
}
}
