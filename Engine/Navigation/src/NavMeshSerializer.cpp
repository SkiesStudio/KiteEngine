#include <Kite/Navigation/NavMeshSerializer.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <cstring>

namespace Kite::Navigation {

    namespace {

        constexpr char kNavmDomain[4] = { 'N', 'A', 'V', 'M' };
        constexpr char kMetaFourCC[4] = { 'M', 'E', 'T', 'A' };
        constexpr char kTileFourCC[4] = { 'T', 'I', 'L', 'E' };
        constexpr uint32_t kMaxSerializedItems = 1048576u;

        class BinWriter {
        public:
            std::vector<uint8_t> Bytes;

            void WriteU8(uint8_t v) { Bytes.push_back(v); }

            void WriteU32(uint32_t v) {
                for (int i = 0; i < 4; ++i) {
                    Bytes.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
                }
            }

            void WriteI32(int32_t v) { WriteU32(static_cast<uint32_t>(v)); }

            void WriteU64(uint64_t v) {
                for (int i = 0; i < 8; ++i) {
                    Bytes.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
                }
            }

            void WriteF32(float v) {
                uint32_t bits = 0;
                std::memcpy(&bits, &v, sizeof(bits));
                WriteU32(bits);
            }

            void WriteString(std::string_view s) {
                WriteU32(static_cast<uint32_t>(s.size()));
                Bytes.insert(Bytes.end(), s.begin(), s.end());
            }

            void WriteBytes(std::span<const uint8_t> data) {
                WriteU32(static_cast<uint32_t>(data.size()));
                Bytes.insert(Bytes.end(), data.begin(), data.end());
            }
        };

        class BinReader {
        public:
            explicit BinReader(std::span<const uint8_t> data) : m_Data(data) {}

            [[nodiscard]] size_t Remaining() const noexcept { return m_Data.size() - m_Cursor; }

            bool ReadU8(uint8_t& out) {
                if (Remaining() < 1u) return false;
                out = m_Data[m_Cursor++];
                return true;
            }

            bool ReadU32(uint32_t& out) {
                if (Remaining() < 4u) return false;
                out = static_cast<uint32_t>(m_Data[m_Cursor]) |
                      (static_cast<uint32_t>(m_Data[m_Cursor + 1]) << 8) |
                      (static_cast<uint32_t>(m_Data[m_Cursor + 2]) << 16) |
                      (static_cast<uint32_t>(m_Data[m_Cursor + 3]) << 24);
                m_Cursor += 4u;
                return true;
            }

            bool ReadI32(int32_t& out) {
                uint32_t raw = 0;
                if (!ReadU32(raw)) return false;
                out = static_cast<int32_t>(raw);
                return true;
            }

            bool ReadU64(uint64_t& out) {
                if (Remaining() < 8u) return false;
                uint64_t v = 0;
                for (int i = 0; i < 8; ++i) {
                    v |= (static_cast<uint64_t>(m_Data[m_Cursor + static_cast<size_t>(i)]) << (i * 8));
                }
                m_Cursor += 8u;
                out = v;
                return true;
            }

            bool ReadF32(float& out) {
                uint32_t bits = 0;
                if (!ReadU32(bits)) return false;
                std::memcpy(&out, &bits, sizeof(out));
                return true;
            }

            bool ReadString(std::string& out) {
                uint32_t len = 0;
                if (!ReadU32(len) || len > 65536u || Remaining() < len) return false;
                out.assign(reinterpret_cast<const char*>(m_Data.data() + m_Cursor), len);
                m_Cursor += len;
                return true;
            }

            bool ReadBytes(std::vector<uint8_t>& out) {
                uint32_t len = 0;
                if (!ReadU32(len) || len > 64u * 1024u * 1024u || Remaining() < len) return false;
                out.assign(m_Data.begin() + static_cast<ptrdiff_t>(m_Cursor),
                           m_Data.begin() + static_cast<ptrdiff_t>(m_Cursor + len));
                m_Cursor += len;
                return true;
            }

        private:
            std::span<const uint8_t> m_Data;
            size_t m_Cursor = 0;
        };

        [[nodiscard]] Kite::SHA256Digest ComputeProductKey(const NavMeshAssetData& asset) {
            Kite::SHA256Hasher h;
            h.UpdateU32(asset.Meta.FormatVersion);
            h.UpdateU32(asset.Meta.PolyRefBits);
            h.UpdateU32(asset.Meta.AgentLayerCount);
            h.UpdateU32(asset.Meta.Flags);
            h.UpdateU64(asset.Meta.SceneGeometryHash);
            h.UpdateU64(asset.Meta.ExternalProviderHash);
            h.UpdateU64(asset.Meta.ConfigAndLinksHash);
            return h.Finalize();
        }

        void WriteProfile(BinWriter& w, const NavAgentProfile& p) {
            w.WriteU32(p.AgentTypeId);
            w.WriteString(p.Name);
            w.WriteF32(p.Radius);
            w.WriteF32(p.Height);
            w.WriteF32(p.MaxClimb);
            w.WriteF32(p.MaxSlopeDeg);
            w.WriteF32(p.CellSize);
            w.WriteF32(p.CellHeight);
            w.WriteI32(p.TileSizeVoxels);
            w.WriteU32(p.MaxTiles);
            w.WriteU32(p.MaxPolysPerTile);
            w.WriteU32(p.MaxAgents);
            w.WriteU32(p.MaxLayersPerTile);
            w.WriteU32(p.MaxObstacles);
            w.WriteF32(p.MaxSimplificationError);
            w.WriteI32(p.MinRegionArea);
            w.WriteI32(p.MergeRegionArea);
            w.WriteF32(p.DetailSampleDist);
            w.WriteF32(p.DetailSampleMaxError);
        }

        bool ReadProfile(BinReader& r, NavAgentProfile& p) {
            return r.ReadU32(p.AgentTypeId) &&
                   r.ReadString(p.Name) &&
                   r.ReadF32(p.Radius) &&
                   r.ReadF32(p.Height) &&
                   r.ReadF32(p.MaxClimb) &&
                   r.ReadF32(p.MaxSlopeDeg) &&
                   r.ReadF32(p.CellSize) &&
                   r.ReadF32(p.CellHeight) &&
                   r.ReadI32(p.TileSizeVoxels) &&
                   r.ReadU32(p.MaxTiles) &&
                   r.ReadU32(p.MaxPolysPerTile) &&
                   r.ReadU32(p.MaxAgents) &&
                   r.ReadU32(p.MaxLayersPerTile) &&
                   r.ReadU32(p.MaxObstacles) &&
                   r.ReadF32(p.MaxSimplificationError) &&
                   r.ReadI32(p.MinRegionArea) &&
                   r.ReadI32(p.MergeRegionArea) &&
                   r.ReadF32(p.DetailSampleDist) &&
                   r.ReadF32(p.DetailSampleMaxError);
        }

        bool ParseMetaSection(std::span<const uint8_t> metaSpan,
                              NavMeshMetaV1& outMeta,
                              std::vector<NavAgentProfile>& outProfiles,
                              std::array<float, 64>& outCosts,
                              std::vector<SurfaceAreaRule>& outRules,
                              std::vector<NavOffMeshLinkInput>& outLinks,
                              std::string* outError) {
            auto fail = [outError](const char* msg) {
                if (outError) *outError = msg;
                return false;
            };

            BinReader r(metaSpan);
            if (!r.ReadU32(outMeta.FormatVersion) ||
                !r.ReadU32(outMeta.PolyRefBits) ||
                !r.ReadU32(outMeta.AgentLayerCount) ||
                !r.ReadU32(outMeta.Flags) ||
                !r.ReadU64(outMeta.SceneGeometryHash) ||
                !r.ReadU64(outMeta.ExternalProviderHash) ||
                !r.ReadU64(outMeta.ConfigAndLinksHash) ||
                !r.ReadF32(outMeta.BoundsMin[0]) ||
                !r.ReadF32(outMeta.BoundsMin[1]) ||
                !r.ReadF32(outMeta.BoundsMin[2]) ||
                !r.ReadF32(outMeta.BoundsMax[0]) ||
                !r.ReadF32(outMeta.BoundsMax[1]) ||
                !r.ReadF32(outMeta.BoundsMax[2])) {
                return fail("NAVM META header truncated");
            }

            if (outMeta.FormatVersion != 1u) {
                return fail("Unsupported NAVM FormatVersion");
            }
            if (outMeta.PolyRefBits != 64u) {
                return fail("NAVM PolyRefBits must be 64");
            }

            uint32_t profCount = 0;
            if (!r.ReadU32(profCount) || profCount > 1024u) {
                return fail("Invalid NAVM profile count");
            }
            outProfiles.resize(profCount);
            for (uint32_t i = 0; i < profCount; ++i) {
                if (!ReadProfile(r, outProfiles[i]) || !outProfiles[i].Validate(outError)) {
                    return false;
                }
            }

            for (size_t i = 0; i < 64u; ++i) {
                if (!r.ReadF32(outCosts[i])) {
                    return fail("NAVM area costs truncated");
                }
            }

            uint32_t ruleCount = 0;
            if (!r.ReadU32(ruleCount) || ruleCount > kMaxSerializedItems) {
                return fail("Invalid NAVM surface rule count");
            }
            outRules.resize(ruleCount);
            for (uint32_t i = 0; i < ruleCount; ++i) {
                uint8_t areaByte = 0;
                if (!r.ReadU32(outRules[i].SurfaceTagId) || !r.ReadU8(areaByte) || areaByte >= 64u) {
                    return fail("Invalid NAVM surface area rule");
                }
                outRules[i].AreaId = static_cast<NavAreaId>(areaByte);
            }

            uint32_t linkCount = 0;
            if (!r.ReadU32(linkCount) || linkCount > kMaxSerializedItems) {
                return fail("Invalid NAVM off-mesh link count");
            }
            outLinks.resize(linkCount);
            for (uint32_t i = 0; i < linkCount; ++i) {
                auto& l = outLinks[i];
                uint8_t bidir = 0;
                uint8_t areaByte = 0;
                if (!r.ReadF32(l.Start.x) || !r.ReadF32(l.Start.y) || !r.ReadF32(l.Start.z) ||
                    !r.ReadF32(l.End.x) || !r.ReadF32(l.End.y) || !r.ReadF32(l.End.z) ||
                    !r.ReadF32(l.Radius) || !r.ReadU8(bidir) || !r.ReadU8(areaByte) ||
                    !r.ReadU32(l.UserId) || !r.ReadU32(l.AgentTypeMask) || areaByte >= 64u) {
                    return fail("Invalid NAVM off-mesh link");
                }
                l.Bidirectional = (bidir != 0u);
                l.AreaId = static_cast<NavAreaId>(areaByte);
            }

            if (r.Remaining() != 0u) {
                return fail("Trailing unparsed bytes in NAVM META section");
            }
            return true;
        }

    } // namespace

    bool NavMeshSerializer::SerializeToKTDC(const NavMeshAssetData& asset,
                                            std::vector<uint8_t>& outBytes,
                                            std::string* outError,
                                            const Kite::SHA256Digest* explicitProductKey) {
        if (asset.Meta.FormatVersion != 1u || asset.Meta.PolyRefBits != 64u) {
            if (outError) *outError = "Unsupported NavMeshAssetData header version or PolyRefBits";
            return false;
        }
        if (asset.Meta.AgentLayerCount != asset.Layers.size()) {
            if (outError) *outError = "NavMeshAssetData AgentLayerCount mismatch";
            return false;
        }

        BinWriter metaWriter;
        metaWriter.WriteU32(asset.Meta.FormatVersion);
        metaWriter.WriteU32(asset.Meta.PolyRefBits);
        metaWriter.WriteU32(asset.Meta.AgentLayerCount);
        metaWriter.WriteU32(asset.Meta.Flags);
        metaWriter.WriteU64(asset.Meta.SceneGeometryHash);
        metaWriter.WriteU64(asset.Meta.ExternalProviderHash);
        metaWriter.WriteU64(asset.Meta.ConfigAndLinksHash);
        metaWriter.WriteF32(asset.Meta.BoundsMin[0]);
        metaWriter.WriteF32(asset.Meta.BoundsMin[1]);
        metaWriter.WriteF32(asset.Meta.BoundsMin[2]);
        metaWriter.WriteF32(asset.Meta.BoundsMax[0]);
        metaWriter.WriteF32(asset.Meta.BoundsMax[1]);
        metaWriter.WriteF32(asset.Meta.BoundsMax[2]);

        metaWriter.WriteU32(static_cast<uint32_t>(asset.Profiles.size()));
        for (const auto& prof : asset.Profiles) {
            WriteProfile(metaWriter, prof);
        }
        for (float cost : asset.DefaultAreaCosts) {
            metaWriter.WriteF32(cost);
        }
        metaWriter.WriteU32(static_cast<uint32_t>(asset.SurfaceRules.size()));
        for (const auto& rule : asset.SurfaceRules) {
            metaWriter.WriteU32(rule.SurfaceTagId);
            metaWriter.WriteU8(static_cast<uint8_t>(rule.AreaId));
        }
        metaWriter.WriteU32(static_cast<uint32_t>(asset.OffMeshLinks.size()));
        for (const auto& l : asset.OffMeshLinks) {
            metaWriter.WriteF32(l.Start.x);
            metaWriter.WriteF32(l.Start.y);
            metaWriter.WriteF32(l.Start.z);
            metaWriter.WriteF32(l.End.x);
            metaWriter.WriteF32(l.End.y);
            metaWriter.WriteF32(l.End.z);
            metaWriter.WriteF32(l.Radius);
            metaWriter.WriteU8(l.Bidirectional ? 1u : 0u);
            metaWriter.WriteU8(static_cast<uint8_t>(l.AreaId));
            metaWriter.WriteU32(l.UserId);
            metaWriter.WriteU32(l.AgentTypeMask);
        }

        BinWriter tileWriter;
        tileWriter.WriteU32(static_cast<uint32_t>(asset.Layers.size()));
        for (const auto& layer : asset.Layers) {
            tileWriter.WriteU32(layer.AgentTypeId);
            tileWriter.WriteU8(layer.IsTileCache ? 1u : 0u);
            tileWriter.WriteF32(layer.Origin[0]);
            tileWriter.WriteF32(layer.Origin[1]);
            tileWriter.WriteF32(layer.Origin[2]);
            tileWriter.WriteF32(layer.TileWidth);
            tileWriter.WriteF32(layer.TileHeight);
            tileWriter.WriteI32(layer.GridWidth);
            tileWriter.WriteI32(layer.GridHeight);
            tileWriter.WriteU32(layer.MaxTiles);
            tileWriter.WriteU32(layer.MaxPolysPerTile);
            tileWriter.WriteU32(layer.MaxLayersPerTile);
            tileWriter.WriteU32(layer.MaxObstacles);
            tileWriter.WriteF32(layer.CellSize);
            tileWriter.WriteF32(layer.CellHeight);
            tileWriter.WriteF32(layer.WalkableHeight);
            tileWriter.WriteF32(layer.WalkableRadius);
            tileWriter.WriteF32(layer.WalkableClimb);
            tileWriter.WriteF32(layer.MaxSimplificationError);
            tileWriter.WriteU32(static_cast<uint32_t>(layer.Tiles.size()));
            for (const auto& tile : layer.Tiles) {
                tileWriter.WriteI32(tile.Tx);
                tileWriter.WriteI32(tile.Ty);
                tileWriter.WriteI32(tile.TLayer);
                tileWriter.WriteBytes(tile.Data);
            }
        }

        std::vector<Kite::SectionedBinaryWriter::SectionInput> sections(2);
        std::memcpy(sections[0].FourCC, kMetaFourCC, 4);
        sections[0].SchemaVersion = 1u;
        sections[0].Flags = Kite::KTDC_SECTION_MANDATORY;
        sections[0].Data = std::move(metaWriter.Bytes);

        std::memcpy(sections[1].FourCC, kTileFourCC, 4);
        sections[1].SchemaVersion = 1u;
        sections[1].Flags = Kite::KTDC_SECTION_MANDATORY;
        sections[1].Data = std::move(tileWriter.Bytes);

        const Kite::SHA256Digest productKey = explicitProductKey ? *explicitProductKey : ComputeProductKey(asset);
        return Kite::SectionedBinaryWriter::Serialize(
            kNavmDomain, productKey, sections, outBytes, 0u, outError);
    }

    bool NavMeshSerializer::DeserializeFromKTDC(std::span<const uint8_t> bytes,
                                                NavMeshAssetData& outAsset,
                                                std::string* outError) {
        outAsset = {};

        Kite::SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kNavmDomain, outError)) {
            return false;
        }
        if (!reader.ValidateMandatorySections(outError)) {
            return false;
        }

        std::span<const uint8_t> metaSpan;
        if (reader.ReadSection(kMetaFourCC, 1u, metaSpan, outError) !=
            Kite::SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }
        std::span<const uint8_t> tileSpan;
        if (reader.ReadSection(kTileFourCC, 1u, tileSpan, outError) !=
            Kite::SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        if (!ParseMetaSection(metaSpan,
                              outAsset.Meta,
                              outAsset.Profiles,
                              outAsset.DefaultAreaCosts,
                              outAsset.SurfaceRules,
                              outAsset.OffMeshLinks,
                              outError)) {
            outAsset = {};
            return false;
        }

        BinReader tr(tileSpan);
        uint32_t layerCount = 0;
        if (!tr.ReadU32(layerCount) || layerCount != outAsset.Meta.AgentLayerCount || layerCount > 1024u) {
            if (outError) *outError = "NAVM TILE layer count mismatch";
            outAsset = {};
            return false;
        }

        outAsset.Layers.resize(layerCount);
        for (uint32_t li = 0; li < layerCount; ++li) {
            auto& layer = outAsset.Layers[li];
            uint8_t isTC = 0;
            uint32_t tileCount = 0;
            if (!tr.ReadU32(layer.AgentTypeId) ||
                !tr.ReadU8(isTC) ||
                !tr.ReadF32(layer.Origin[0]) ||
                !tr.ReadF32(layer.Origin[1]) ||
                !tr.ReadF32(layer.Origin[2]) ||
                !tr.ReadF32(layer.TileWidth) ||
                !tr.ReadF32(layer.TileHeight) ||
                !tr.ReadI32(layer.GridWidth) ||
                !tr.ReadI32(layer.GridHeight) ||
                !tr.ReadU32(layer.MaxTiles) ||
                !tr.ReadU32(layer.MaxPolysPerTile) ||
                !tr.ReadU32(layer.MaxLayersPerTile) ||
                !tr.ReadU32(layer.MaxObstacles) ||
                !tr.ReadF32(layer.CellSize) ||
                !tr.ReadF32(layer.CellHeight) ||
                !tr.ReadF32(layer.WalkableHeight) ||
                !tr.ReadF32(layer.WalkableRadius) ||
                !tr.ReadF32(layer.WalkableClimb) ||
                !tr.ReadF32(layer.MaxSimplificationError) ||
                !tr.ReadU32(tileCount) ||
                tileCount > kMaxSerializedItems) {
                if (outError) *outError = "NAVM TILE layer header corrupt or truncated";
                outAsset = {};
                return false;
            }
            layer.IsTileCache = (isTC != 0u);
            layer.Tiles.resize(tileCount);
            for (uint32_t ti = 0; ti < tileCount; ++ti) {
                auto& tile = layer.Tiles[ti];
                if (!tr.ReadI32(tile.Tx) ||
                    !tr.ReadI32(tile.Ty) ||
                    !tr.ReadI32(tile.TLayer) ||
                    !tr.ReadBytes(tile.Data)) {
                    if (outError) *outError = "NAVM TILE payload truncated";
                    outAsset = {};
                    return false;
                }
            }
        }

        if (tr.Remaining() != 0u) {
            if (outError) *outError = "Trailing unparsed bytes in NAVM TILE section";
            outAsset = {};
            return false;
        }
        return true;
    }

    bool NavMeshSerializer::PeekMetaFromKTDC(std::span<const uint8_t> bytes,
                                             NavMeshMetaV1& outMeta,
                                             std::vector<NavAgentProfile>* outProfiles,
                                             std::string* outError) {
        outMeta = {};
        Kite::SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kNavmDomain, outError)) {
            return false;
        }
        if (!reader.ValidateMandatorySections(outError)) {
            return false;
        }

        std::span<const uint8_t> metaSpan;
        if (reader.ReadSection(kMetaFourCC, 1u, metaSpan, outError) !=
            Kite::SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }

        std::vector<NavAgentProfile> profiles;
        std::array<float, 64> costs{};
        std::vector<SurfaceAreaRule> rules;
        std::vector<NavOffMeshLinkInput> links;
        if (!ParseMetaSection(metaSpan, outMeta, profiles, costs, rules, links, outError)) {
            return false;
        }
        if (outProfiles) {
            *outProfiles = std::move(profiles);
        }
        return true;
    }

} // namespace Kite::Navigation
