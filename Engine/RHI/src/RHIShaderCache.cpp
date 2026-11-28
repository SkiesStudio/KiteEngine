#include <Axle/RHI/RHIShaderCache.hpp>
#include <Axle/SectionedBinaryContainer.hpp>

#include <cstring>

namespace Axle::RHI {

    namespace {
        constexpr uint32_t kMetaMagicVersion = 1;
        constexpr uint32_t kReflectionMagicVersion = 1;
        constexpr uint32_t kMaxReflectionEntries = 4096;
        constexpr uint32_t kMaxShaderStringLength = 1024u * 1024u;

        class ByteWriter {
        public:
            std::vector<uint8_t> Bytes;

            void WriteU8(uint8_t value) { Bytes.push_back(value); }

            void WriteU32(uint32_t value) {
                for (int i = 0; i < 4; ++i) {
                    Bytes.push_back(static_cast<uint8_t>((value >> (i * 8)) & 0xFFu));
                }
            }

            void WriteString(std::string_view text) {
                const uint32_t len = static_cast<uint32_t>(text.size());
                WriteU32(len);
                if (len > 0) {
                    const size_t offset = Bytes.size();
                    Bytes.resize(offset + len);
                    std::memcpy(Bytes.data() + offset, text.data(), len);
                }
            }

            void WriteBytes(const void* data, size_t size) {
                if (size == 0) {
                    return;
                }
                const size_t offset = Bytes.size();
                Bytes.resize(offset + size);
                std::memcpy(Bytes.data() + offset, data, size);
            }
        };

        class ByteReader {
        public:
            explicit ByteReader(std::span<const uint8_t> data) : m_Data(data) {}

            bool ReadU8(uint8_t& outValue) {
                if (m_Offset + 1 > m_Data.size()) {
                    return false;
                }
                outValue = m_Data[m_Offset++];
                return true;
            }

            bool ReadU32(uint32_t& outValue) {
                if (m_Offset + 4 > m_Data.size()) {
                    return false;
                }
                outValue = static_cast<uint32_t>(m_Data[m_Offset]) |
                           (static_cast<uint32_t>(m_Data[m_Offset + 1]) << 8) |
                           (static_cast<uint32_t>(m_Data[m_Offset + 2]) << 16) |
                           (static_cast<uint32_t>(m_Data[m_Offset + 3]) << 24);
                m_Offset += 4;
                return true;
            }

            bool ReadString(std::string& outValue) {
                uint32_t len = 0;
                if (!ReadU32(len) || len > kMaxShaderStringLength) {
                    return false;
                }
                if (m_Offset + len > m_Data.size()) {
                    return false;
                }
                outValue.assign(reinterpret_cast<const char*>(m_Data.data() + m_Offset), len);
                m_Offset += len;
                return true;
            }

            bool ReadBytes(void* outData, size_t size) {
                if (m_Offset + size > m_Data.size()) {
                    return false;
                }
                if (size > 0) {
                    std::memcpy(outData, m_Data.data() + m_Offset, size);
                    m_Offset += size;
                }
                return true;
            }

            bool IsAtEnd() const { return m_Offset == m_Data.size(); }

        private:
            std::span<const uint8_t> m_Data;
            size_t m_Offset = 0;
        };
    } // namespace

    std::string NormalizeShaderTextLineEndings(std::string_view text) {
        std::string out;
        out.reserve(text.size());
        for (size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            if (c == '\r') {
                if (i + 1 < text.size() && text[i + 1] == '\n') {
                    ++i;
                }
                out.push_back('\n');
            } else {
                out.push_back(c);
            }
        }
        return out;
    }

    bool CookedShaderCodec::SerializeReflection(const RHIShaderReflection& reflection,
                                                std::vector<uint8_t>& outBytes) {
        ByteWriter writer;
        writer.WriteU32(kReflectionMagicVersion);
        writer.WriteU8(static_cast<uint8_t>(reflection.Stage));
        writer.WriteU8(static_cast<uint8_t>(reflection.Format));
        writer.WriteU8(0);
        writer.WriteU8(0);
        writer.WriteU32(static_cast<uint32_t>(reflection.AdditionalStages));
        writer.WriteString(reflection.EntryPoint);
        writer.WriteU32(reflection.ThreadGroupSizeX);
        writer.WriteU32(reflection.ThreadGroupSizeY);
        writer.WriteU32(reflection.ThreadGroupSizeZ);

        writer.WriteU32(static_cast<uint32_t>(reflection.Resources.size()));
        for (const auto& res : reflection.Resources) {
            writer.WriteString(res.Name);
            writer.WriteU8(static_cast<uint8_t>(res.Type));
            writer.WriteU8(static_cast<uint8_t>(res.Stage));
            writer.WriteU8(0);
            writer.WriteU8(0);
            writer.WriteU32(res.BindPoint);
            writer.WriteU32(res.BindCount);
            writer.WriteU32(res.Space);
            writer.WriteU32(res.TextureDimension);
            writer.WriteU32(static_cast<uint32_t>(res.AdditionalStages));
        }

        writer.WriteU32(static_cast<uint32_t>(reflection.ConstantBuffers.size()));
        for (const auto& cb : reflection.ConstantBuffers) {
            writer.WriteString(cb.Name);
            writer.WriteU32(cb.BindPoint);
            writer.WriteU32(cb.Space);
            writer.WriteU32(cb.Size);
            writer.WriteU32(static_cast<uint32_t>(cb.Variables.size()));
            for (const auto& var : cb.Variables) {
                writer.WriteString(var.Name);
                writer.WriteU32(var.Offset);
                writer.WriteU32(var.Size);
                writer.WriteU8(static_cast<uint8_t>(var.ScalarType));
                writer.WriteU8(var.RowMajor ? 1u : 0u);
                writer.WriteU8(0);
                writer.WriteU8(0);
                writer.WriteU32(var.Rows);
                writer.WriteU32(var.Columns);
                writer.WriteU32(var.Elements);
            }
        }

        writer.WriteU32(static_cast<uint32_t>(reflection.VertexInputs.size()));
        for (const auto& attr : reflection.VertexInputs) {
            writer.WriteString(attr.SemanticName);
            writer.WriteU32(attr.SemanticIndex);
            writer.WriteU32(attr.Register);
            writer.WriteU32(attr.ComponentCount);
        }

        outBytes = std::move(writer.Bytes);
        return true;
    }

    bool CookedShaderCodec::DeserializeReflection(std::span<const uint8_t> bytes,
                                                  RHIShaderReflection& outReflection,
                                                  std::string* outError) {
        outReflection = RHIShaderReflection{};
        ByteReader reader(bytes);

        uint32_t version = 0;
        if (!reader.ReadU32(version) || version != kReflectionMagicVersion) {
            if (outError) {
                *outError = "Unsupported shader reflection schema version.";
            }
            return false;
        }

        uint8_t stageRaw = 0;
        uint8_t formatRaw = 0;
        uint8_t pad0 = 0;
        uint8_t pad1 = 0;
        uint32_t additionalStagesRaw = 0;
        if (!reader.ReadU8(stageRaw) || !reader.ReadU8(formatRaw) ||
            !reader.ReadU8(pad0) || !reader.ReadU8(pad1) ||
            !reader.ReadU32(additionalStagesRaw) ||
            !reader.ReadString(outReflection.EntryPoint) ||
            !reader.ReadU32(outReflection.ThreadGroupSizeX) ||
            !reader.ReadU32(outReflection.ThreadGroupSizeY) ||
            !reader.ReadU32(outReflection.ThreadGroupSizeZ)) {
            if (outError) {
                *outError = "Truncated shader reflection header.";
            }
            return false;
        }

        outReflection.Stage = static_cast<RHIShaderStage>(stageRaw);
        outReflection.Format = static_cast<RHIShaderFormat>(formatRaw);
        outReflection.AdditionalStages = static_cast<nri::StageBits>(additionalStagesRaw);

        uint32_t resCount = 0;
        if (!reader.ReadU32(resCount) || resCount > kMaxReflectionEntries) {
            if (outError) {
                *outError = "Invalid shader reflection resource count.";
            }
            return false;
        }
        outReflection.Resources.reserve(resCount);
        for (uint32_t i = 0; i < resCount; ++i) {
            RHIShaderResourceBinding res{};
            uint8_t typeRaw = 0;
            uint8_t resStageRaw = 0;
            uint8_t rPad0 = 0;
            uint8_t rPad1 = 0;
            uint32_t resAddStages = 0;
            if (!reader.ReadString(res.Name) ||
                !reader.ReadU8(typeRaw) || !reader.ReadU8(resStageRaw) ||
                !reader.ReadU8(rPad0) || !reader.ReadU8(rPad1) ||
                !reader.ReadU32(res.BindPoint) || !reader.ReadU32(res.BindCount) ||
                !reader.ReadU32(res.Space) || !reader.ReadU32(res.TextureDimension) ||
                !reader.ReadU32(resAddStages)) {
                if (outError) {
                    *outError = "Truncated shader reflection resource binding.";
                }
                return false;
            }
            res.Type = static_cast<RHIResourceType>(typeRaw);
            res.Stage = static_cast<RHIShaderStage>(resStageRaw);
            res.AdditionalStages = static_cast<nri::StageBits>(resAddStages);
            outReflection.Resources.push_back(std::move(res));
        }

        uint32_t cbCount = 0;
        if (!reader.ReadU32(cbCount) || cbCount > kMaxReflectionEntries) {
            if (outError) {
                *outError = "Invalid shader reflection cbuffer count.";
            }
            return false;
        }
        outReflection.ConstantBuffers.reserve(cbCount);
        for (uint32_t i = 0; i < cbCount; ++i) {
            RHIShaderConstantBuffer cb{};
            uint32_t varCount = 0;
            if (!reader.ReadString(cb.Name) ||
                !reader.ReadU32(cb.BindPoint) || !reader.ReadU32(cb.Space) ||
                !reader.ReadU32(cb.Size) ||
                !reader.ReadU32(varCount) || varCount > kMaxReflectionEntries) {
                if (outError) {
                    *outError = "Truncated or invalid shader reflection cbuffer.";
                }
                return false;
            }
            cb.Variables.reserve(varCount);
            for (uint32_t j = 0; j < varCount; ++j) {
                RHIShaderVariable var{};
                uint8_t scalarRaw = 0;
                uint8_t rowMajorRaw = 0;
                uint8_t vPad0 = 0;
                uint8_t vPad1 = 0;
                if (!reader.ReadString(var.Name) ||
                    !reader.ReadU32(var.Offset) || !reader.ReadU32(var.Size) ||
                    !reader.ReadU8(scalarRaw) || !reader.ReadU8(rowMajorRaw) ||
                    !reader.ReadU8(vPad0) || !reader.ReadU8(vPad1) ||
                    !reader.ReadU32(var.Rows) || !reader.ReadU32(var.Columns) ||
                    !reader.ReadU32(var.Elements)) {
                    if (outError) {
                        *outError = "Truncated shader reflection variable.";
                    }
                    return false;
                }
                var.ScalarType = static_cast<RHIShaderScalarType>(scalarRaw);
                var.RowMajor = (rowMajorRaw != 0);
                cb.Variables.push_back(std::move(var));
            }
            outReflection.ConstantBuffers.push_back(std::move(cb));
        }

        uint32_t attrCount = 0;
        if (!reader.ReadU32(attrCount) || attrCount > kMaxReflectionEntries) {
            if (outError) {
                *outError = "Invalid shader reflection vertex input count.";
            }
            return false;
        }
        outReflection.VertexInputs.reserve(attrCount);
        for (uint32_t i = 0; i < attrCount; ++i) {
            RHIVertexAttribute attr{};
            if (!reader.ReadString(attr.SemanticName) ||
                !reader.ReadU32(attr.SemanticIndex) ||
                !reader.ReadU32(attr.Register) ||
                !reader.ReadU32(attr.ComponentCount)) {
                if (outError) {
                    *outError = "Truncated shader reflection vertex attribute.";
                }
                return false;
            }
            outReflection.VertexInputs.push_back(std::move(attr));
        }

        if (!reader.IsAtEnd()) {
            if (outError) {
                *outError = "Unexpected trailing bytes in shader reflection section.";
            }
            return false;
        }

        return true;
    }

    bool CookedShaderCodec::Serialize(const CookedShaderMetadata& meta,
                                      std::span<const uint8_t> bytecode,
                                      const RHIShaderReflection& reflection,
                                      std::vector<uint8_t>& outBytes,
                                      std::string* outError) {
        if (bytecode.empty()) {
            if (outError) {
                *outError = "Cannot serialize empty shader bytecode.";
            }
            return false;
        }
        if (meta.ContentKey.IsZero()) {
            if (outError) {
                *outError = "Cannot serialize cooked shader without a content key.";
            }
            return false;
        }

        ByteWriter metaWriter;
        metaWriter.WriteU32(kMetaMagicVersion);
        metaWriter.WriteU8(static_cast<uint8_t>(meta.Format));
        metaWriter.WriteU8(static_cast<uint8_t>(meta.Stage));
        metaWriter.WriteU8(meta.Optimization ? 1u : 0u);
        metaWriter.WriteU8(meta.GenerateDebugInfo ? 1u : 0u);
        metaWriter.WriteU8(meta.EnableVulkanDXLayout ? 1u : 0u);
        metaWriter.WriteU8(0);
        metaWriter.WriteU8(0);
        metaWriter.WriteU8(0);
        metaWriter.WriteU32(static_cast<uint32_t>(bytecode.size()));
        metaWriter.WriteBytes(meta.ContentKey.Bytes.data(), meta.ContentKey.Bytes.size());
        metaWriter.WriteString(meta.EntryPoint);
        metaWriter.WriteString(meta.ShaderModel);
        metaWriter.WriteString(meta.HLSLVersion);
        metaWriter.WriteString(meta.VulkanTargetEnv);
        metaWriter.WriteString(meta.SourcePath);

        std::vector<uint8_t> reflBytes;
        if (!SerializeReflection(reflection, reflBytes)) {
            if (outError) {
                *outError = "Failed to serialize shader reflection.";
            }
            return false;
        }

        std::vector<SectionedBinaryWriter::SectionInput> sections(3);
        std::memcpy(sections[0].FourCC, kMetaFourCC, 4);
        sections[0].SchemaVersion = kSectionSchemaVersion;
        sections[0].Flags = AXDC_SECTION_MANDATORY;
        sections[0].Data = std::move(metaWriter.Bytes);

        std::memcpy(sections[1].FourCC, kBytecodeFourCC, 4);
        sections[1].SchemaVersion = kSectionSchemaVersion;
        sections[1].Flags = AXDC_SECTION_MANDATORY;
        sections[1].Data.assign(bytecode.begin(), bytecode.end());

        std::memcpy(sections[2].FourCC, kReflectionFourCC, 4);
        sections[2].SchemaVersion = kSectionSchemaVersion;
        sections[2].Flags = AXDC_SECTION_MANDATORY;
        sections[2].Data = std::move(reflBytes);

        return SectionedBinaryWriter::Serialize(kDomainFourCC, meta.ContentKey, sections, outBytes, 0, outError);
    }

    bool CookedShaderCodec::Deserialize(std::span<const uint8_t> bytes,
                                        CookedShaderMetadata& outMeta,
                                        RHIShaderBytecode& outBytecode,
                                        RHIShaderReflection& outReflection,
                                        std::string* outError) {
        outMeta = CookedShaderMetadata{};
        outBytecode = RHIShaderBytecode{};
        outReflection = RHIShaderReflection{};

        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kDomainFourCC, outError)) {
            return false;
        }
        if (!reader.ValidateMandatorySections(outError)) {
            return false;
        }

        std::span<const uint8_t> metaSpan;
        if (reader.ReadSection(kMetaFourCC, kSectionSchemaVersion, metaSpan, outError) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        std::span<const uint8_t> bcodSpan;
        if (reader.ReadSection(kBytecodeFourCC, kSectionSchemaVersion, bcodSpan, outError) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        std::span<const uint8_t> reflSpan;
        if (reader.ReadSection(kReflectionFourCC, kSectionSchemaVersion, reflSpan, outError) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        ByteReader metaReader(metaSpan);
        uint32_t metaVersion = 0;
        uint8_t formatRaw = 0;
        uint8_t stageRaw = 0;
        uint8_t optRaw = 0;
        uint8_t dbgRaw = 0;
        uint8_t vkDxRaw = 0;
        uint8_t r0 = 0, r1 = 0, r2 = 0;
        if (!metaReader.ReadU32(metaVersion) || metaVersion != kMetaMagicVersion ||
            !metaReader.ReadU8(formatRaw) || !metaReader.ReadU8(stageRaw) ||
            !metaReader.ReadU8(optRaw) || !metaReader.ReadU8(dbgRaw) ||
            !metaReader.ReadU8(vkDxRaw) || !metaReader.ReadU8(r0) ||
            !metaReader.ReadU8(r1) || !metaReader.ReadU8(r2) ||
            !metaReader.ReadU32(outMeta.BytecodeSize) ||
            !metaReader.ReadBytes(outMeta.ContentKey.Bytes.data(), outMeta.ContentKey.Bytes.size()) ||
            !metaReader.ReadString(outMeta.EntryPoint) ||
            !metaReader.ReadString(outMeta.ShaderModel) ||
            !metaReader.ReadString(outMeta.HLSLVersion) ||
            !metaReader.ReadString(outMeta.VulkanTargetEnv) ||
            !metaReader.ReadString(outMeta.SourcePath) ||
            !metaReader.IsAtEnd()) {
            if (outError) {
                *outError = "Malformed .axleshader META section.";
            }
            return false;
        }

        outMeta.Format = static_cast<RHIShaderFormat>(formatRaw);
        outMeta.Stage = static_cast<RHIShaderStage>(stageRaw);
        outMeta.Optimization = (optRaw != 0);
        outMeta.GenerateDebugInfo = (dbgRaw != 0);
        outMeta.EnableVulkanDXLayout = (vkDxRaw != 0);

        if (outMeta.ContentKey != reader.ProductKey()) {
            if (outError) {
                *outError = "Cooked shader content key mismatch with AXDC header.";
            }
            return false;
        }
        if (bcodSpan.empty() || bcodSpan.size() != outMeta.BytecodeSize) {
            if (outError) {
                *outError = "Cooked shader BCOD size mismatch.";
            }
            return false;
        }

        if (!DeserializeReflection(reflSpan, outReflection, outError)) {
            return false;
        }

        outBytecode.Data.assign(bcodSpan.begin(), bcodSpan.end());
        outBytecode.Format = outMeta.Format;
        outBytecode.Stage = outMeta.Stage;
        outBytecode.EntryPoint = outMeta.EntryPoint;
        return true;
    }

} // namespace Axle::RHI
