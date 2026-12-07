#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/SkeletalMesh.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace Kite {

    namespace {
        constexpr uint32_t kMRPHSectionMagic = 0x4850524Du; // 'MRPH'
        constexpr uint32_t kMaxCSRSpanStart = (1u << 24u) - 1u;

        struct ByteWriter {
            std::vector<uint8_t> Bytes;
            void U32(uint32_t v) {
                for (int i = 0; i < 4; ++i) Bytes.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
            }
            void F32(float v) { U32(std::bit_cast<uint32_t>(v)); }
            void Str(std::string_view s) {
                U32(static_cast<uint32_t>(s.size()));
                Bytes.insert(Bytes.end(), s.begin(), s.end());
            }
        };

        struct ByteReader {
            std::span<const uint8_t> Bytes;
            size_t Offset = 0u;
            bool Good = true;

            size_t Left() const noexcept { return (Offset <= Bytes.size()) ? (Bytes.size() - Offset) : 0u; }

            uint32_t U32() {
                if (Left() < 4u) {
                    Good = false;
                    return 0u;
                }
                uint32_t v = 0u;
                for (int i = 0; i < 4; ++i) {
                    v |= static_cast<uint32_t>(Bytes[Offset++]) << (i * 8);
                }
                return v;
            }

            float F32() { return std::bit_cast<float>(U32()); }

            std::string Str() {
                const uint32_t len = U32();
                if (!Good || len > 1048576u || len > Left()) {
                    Good = false;
                    return {};
                }
                std::string s(reinterpret_cast<const char*>(Bytes.data() + Offset), len);
                Offset += len;
                return s;
            }
        };

        bool IsFiniteVec3(const glm::vec3& v) noexcept {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsNonZeroDelta(const SkeletalMorphVertexDelta& d) noexcept {
            if (glm::length(d.DeltaPos) > kMorphDeltaEpsilon) return true;
            if (d.HasNormal && glm::length(d.DeltaNormal) > kMorphDeltaEpsilon) return true;
            if (d.HasTangent && glm::length(d.DeltaTangent) > kMorphDeltaEpsilon) return true;
            return false;
        }
    } // namespace

    bool SkeletalMorphTargetData::BuildFromSparseInput(uint32_t vertexCount,
                                                       std::span<const SkeletalMorphTargetInput> targets,
                                                       std::span<SkeletalVertex> ioVertices,
                                                       SkeletalMorphTargetData& outData,
                                                       std::string* outDiagnostic) {
        auto fail = [&](const std::string& msg) {
            if (outDiagnostic) *outDiagnostic = msg;
            return false;
        };

        outData = {};
        if (vertexCount == 0u || ioVertices.size() != vertexCount) {
            return fail("Morph build requires non-empty vertices matching vertexCount");
        }
        if (targets.size() > kMaxMorphTargetsPerMesh) {
            return fail("Morph target count exceeds kMaxMorphTargetsPerMesh (256)");
        }

        for (auto& v : ioVertices) {
            v.MorphVertexIndexOrAux = 0u;
        }

        outData.SchemaVersion = kSkeletalMorphSchemaVersion;
        outData.SourceVertexCount = vertexCount;
        outData.Targets.resize(targets.size());

        struct VertexGroupedEntry {
            uint32_t VertexIndex = 0u;
            uint32_t TargetIndex = 0u;
            SkeletalMorphCSRDelta Packed{};
        };

        std::vector<VertexGroupedEntry> entries;
        std::unordered_set<std::string> seenNames;

        for (size_t ti = 0u; ti < targets.size(); ++ti) {
            const auto& src = targets[ti];
            std::string resolvedName = src.Name.empty() ? ("MorphTarget_" + std::to_string(ti)) : src.Name;
            if (!seenNames.insert(resolvedName).second) {
                resolvedName += "_" + std::to_string(ti);
                seenNames.insert(resolvedName);
            }

            auto& meta = outData.Targets[ti];
            meta.Name = std::move(resolvedName);
            meta.DefaultWeight = std::isfinite(src.DefaultWeight) ? src.DefaultWeight : 0.0f;
            meta.MaxAbsPosDelta = glm::vec3(0.0f);
            meta.AffectedVertexCount = 0u;

            for (const auto& d : src.Deltas) {
                if (d.VertexIndex >= vertexCount) {
                    return fail("Morph target vertex index out of bounds");
                }
                if (!IsFiniteVec3(d.DeltaPos) ||
                    (d.HasNormal && !IsFiniteVec3(d.DeltaNormal)) ||
                    (d.HasTangent && !IsFiniteVec3(d.DeltaTangent))) {
                    return fail("Morph target contains non-finite delta");
                }
                if (!IsNonZeroDelta(d)) {
                    continue;
                }

                VertexGroupedEntry entry;
                entry.VertexIndex = d.VertexIndex;
                entry.TargetIndex = static_cast<uint32_t>(ti);
                entry.Packed.DeltaPos = d.DeltaPos;
                entry.Packed.SetEncodedVectors(entry.TargetIndex, d.DeltaNormal, d.HasNormal, d.DeltaTangent, d.HasTangent);
                entries.push_back(entry);

                meta.MaxAbsPosDelta = glm::max(meta.MaxAbsPosDelta, glm::abs(d.DeltaPos));
                meta.AffectedVertexCount += 1u;
            }
        }

        std::sort(entries.begin(), entries.end(), [](const VertexGroupedEntry& a, const VertexGroupedEntry& b) {
            if (a.VertexIndex != b.VertexIndex) return a.VertexIndex < b.VertexIndex;
            return a.TargetIndex < b.TargetIndex;
        });

        // Deduplicate multiple deltas on the same (VertexIndex, TargetIndex) by keeping the last entry.
        std::vector<VertexGroupedEntry> deduped;
        deduped.reserve(entries.size());
        for (const auto& e : entries) {
            if (!deduped.empty() &&
                deduped.back().VertexIndex == e.VertexIndex &&
                deduped.back().TargetIndex == e.TargetIndex) {
                deduped.back() = e;
            } else {
                deduped.push_back(e);
            }
        }

        outData.CSRDeltas.reserve(deduped.size());
        size_t i = 0u;
        while (i < deduped.size()) {
            const uint32_t vIdx = deduped[i].VertexIndex;
            size_t j = i + 1u;
            while (j < deduped.size() && deduped[j].VertexIndex == vIdx) {
                ++j;
            }
            const size_t spanCount = j - i;
            if (spanCount > 255u) {
                return fail("Single vertex influenced by >255 morph targets exceeds CSR 8-bit count");
            }
            const size_t spanStart = outData.CSRDeltas.size();
            if (spanStart > kMaxCSRSpanStart) {
                return fail("Total CSR morph delta entries exceed 24-bit vertex span limit");
            }
            ioVertices[vIdx].MorphVertexIndexOrAux =
                PackMorphVertexAux(static_cast<uint32_t>(spanStart), static_cast<uint32_t>(spanCount));
            for (size_t k = i; k < j; ++k) {
                outData.CSRDeltas.push_back(deduped[k].Packed);
            }
            i = j;
        }

        if (outDiagnostic) outDiagnostic->clear();
        return true;
    }

    int32_t SkeletalMorphTargetData::FindTargetIndex(std::string_view name) const noexcept {
        for (size_t i = 0u; i < Targets.size(); ++i) {
            if (Targets[i].Name == name) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    glm::vec3 SkeletalMorphTargetData::ComputeConservativeMaxAbsDelta(std::span<const float> weights) const noexcept {
        glm::vec3 total(0.0f);
        const size_t n = std::min(Targets.size(), weights.size());
        for (size_t i = 0u; i < n; ++i) {
            const float w = weights[i];
            if (std::isfinite(w) && std::abs(w) > 1e-6f) {
                total += std::abs(w) * Targets[i].MaxAbsPosDelta;
            }
        }
        return total;
    }

    bool SkeletalMorphTargetData::Validate(uint32_t vertexCount,
                                           std::span<const SkeletalVertex> vertices,
                                           std::string* outDiagnostic) const {
        auto fail = [&](const char* msg) {
            if (outDiagnostic) *outDiagnostic = msg;
            return false;
        };

        if (SchemaVersion != kSkeletalMorphSchemaVersion) {
            return fail("Unsupported SkeletalMorphTargetData schema version");
        }
        if (vertexCount == 0u || SourceVertexCount != vertexCount || vertices.size() != vertexCount) {
            return fail("Morph data vertex count mismatches skeletal mesh");
        }
        if (Targets.size() > kMaxMorphTargetsPerMesh) {
            return fail("Morph target count exceeds kMaxMorphTargetsPerMesh");
        }
        for (const auto& meta : Targets) {
            if (meta.Name.empty() || !std::isfinite(meta.DefaultWeight) || !IsFiniteVec3(meta.MaxAbsPosDelta)) {
                return fail("Invalid morph target metadata");
            }
        }
        for (const auto& d : CSRDeltas) {
            if (!IsFiniteVec3(d.DeltaPos) || d.GetTargetIndex() >= Targets.size()) {
                return fail("Invalid CSR morph delta entry or target index out of range");
            }
        }
        for (uint32_t v = 0u; v < vertexCount; ++v) {
            const uint32_t aux = vertices[v].MorphVertexIndexOrAux;
            const uint32_t spanStart = UnpackMorphVertexSpanStart(aux);
            const uint32_t spanCount = UnpackMorphVertexSpanCount(aux);
            if (spanCount == 0u) {
                if (spanStart != 0u) {
                    return fail("Morph vertex aux must be 0 when CSR span count is 0");
                }
                continue;
            }
            if (static_cast<uint64_t>(spanStart) + static_cast<uint64_t>(spanCount) > CSRDeltas.size()) {
                return fail("Morph vertex CSR span exceeds CSRDeltas size");
            }
        }
        return true;
    }

    bool SkeletalMorphTargetData::SerializeMRPHSection(const SkeletalMorphTargetData& data,
                                                       std::vector<uint8_t>& outBytes,
                                                       std::string* outDiagnostic) {
        auto fail = [&](const char* msg) {
            if (outDiagnostic) *outDiagnostic = msg;
            return false;
        };
        if (data.SchemaVersion != kSkeletalMorphSchemaVersion ||
            data.SourceVertexCount == 0u ||
            data.Targets.size() > kMaxMorphTargetsPerMesh) {
            return fail("Cannot serialize invalid SkeletalMorphTargetData");
        }
        for (const auto& d : data.CSRDeltas) {
            if (d.GetTargetIndex() >= data.Targets.size() || !IsFiniteVec3(d.DeltaPos)) {
                return fail("Invalid CSR delta during MRPH serialization");
            }
        }

        ByteWriter w;
        w.U32(kMRPHSectionMagic);
        w.U32(data.SchemaVersion);
        w.U32(data.SourceVertexCount);
        w.U32(static_cast<uint32_t>(data.Targets.size()));
        w.U32(static_cast<uint32_t>(data.CSRDeltas.size()));

        for (const auto& meta : data.Targets) {
            w.Str(meta.Name);
            w.F32(meta.DefaultWeight);
            w.F32(meta.MaxAbsPosDelta.x);
            w.F32(meta.MaxAbsPosDelta.y);
            w.F32(meta.MaxAbsPosDelta.z);
            w.U32(meta.AffectedVertexCount);
        }

        for (const auto& d : data.CSRDeltas) {
            w.F32(d.DeltaPos.x);
            w.F32(d.DeltaPos.y);
            w.F32(d.DeltaPos.z);
            w.U32(d.TargetIndexAndFlags);
            w.U32(d.DeltaNormalXY);
            w.U32(d.DeltaNormalZTangentX);
            w.U32(d.DeltaTangentYZ);
            w.U32(d.Reserved);
        }

        outBytes = std::move(w.Bytes);
        return true;
    }

    bool SkeletalMorphTargetData::DeserializeMRPHSection(std::span<const uint8_t> bytes,
                                                         SkeletalMorphTargetData& outData,
                                                         std::string* outDiagnostic) {
        auto fail = [&](const char* msg) {
            if (outDiagnostic) *outDiagnostic = msg;
            return false;
        };
        outData = {};
        ByteReader r{ bytes };
        if (r.U32() != kMRPHSectionMagic) return fail("Invalid MRPH section magic");
        const uint32_t ver = r.U32();
        if (ver != kSkeletalMorphSchemaVersion) return fail("Unsupported MRPH section schema version");
        const uint32_t vertCount = r.U32();
        const uint32_t targetCount = r.U32();
        const uint32_t deltaCount = r.U32();
        if (!r.Good || vertCount == 0u || vertCount > 10000000u || targetCount > kMaxMorphTargetsPerMesh) {
            return fail("Invalid MRPH header counts");
        }
        if (static_cast<uint64_t>(deltaCount) * 32ull > r.Left()) {
            return fail("Truncated MRPH CSR delta payload");
        }

        outData.SchemaVersion = ver;
        outData.SourceVertexCount = vertCount;
        outData.Targets.resize(targetCount);
        for (uint32_t i = 0u; i < targetCount; ++i) {
            auto& meta = outData.Targets[i];
            meta.Name = r.Str();
            meta.DefaultWeight = r.F32();
            meta.MaxAbsPosDelta.x = r.F32();
            meta.MaxAbsPosDelta.y = r.F32();
            meta.MaxAbsPosDelta.z = r.F32();
            meta.AffectedVertexCount = r.U32();
            if (!r.Good || meta.Name.empty() || !std::isfinite(meta.DefaultWeight) || !IsFiniteVec3(meta.MaxAbsPosDelta)) {
                return fail("Corrupt MRPH target metadata");
            }
        }

        if (static_cast<uint64_t>(deltaCount) * 32ull != r.Left()) {
            return fail("MRPH CSR delta payload size mismatch");
        }

        outData.CSRDeltas.resize(deltaCount);
        for (uint32_t i = 0u; i < deltaCount; ++i) {
            auto& d = outData.CSRDeltas[i];
            d.DeltaPos.x = r.F32();
            d.DeltaPos.y = r.F32();
            d.DeltaPos.z = r.F32();
            d.TargetIndexAndFlags = r.U32();
            d.DeltaNormalXY = r.U32();
            d.DeltaNormalZTangentX = r.U32();
            d.DeltaTangentYZ = r.U32();
            d.Reserved = r.U32();
            if (!r.Good || !IsFiniteVec3(d.DeltaPos) || d.GetTargetIndex() >= targetCount) {
                return fail("Corrupt MRPH CSR delta entry");
            }
        }
        return r.Good && r.Left() == 0u;
    }

    bool SkeletalMorphTargetData::MakeMRPHSectionInput(const SkeletalMorphTargetData& data,
                                                        SectionedBinaryWriter::SectionInput& outSection,
                                                        std::string* outDiagnostic) {
        std::memcpy(outSection.FourCC, kSkeletalMorphSectionFourCC, 4u);
        outSection.SchemaVersion = kSkeletalMorphSchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        outSection.UncompressedSizeOrFlags = 0u;
        return SerializeMRPHSection(data, outSection.Data, outDiagnostic);
    }

} // namespace Kite
