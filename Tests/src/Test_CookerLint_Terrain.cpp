#include <Kite/AssetLinter.hpp>
#include <Kite/Compression.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TerrainCooker.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace Kite;

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

bool HasDiag(const AssetLintReport& r, CookGraphDiagnosticSeverity sev, const char* code) {
    for (const auto& d : r.Diagnostics) {
        if (d.Severity == sev && d.Code == code) return true;
    }
    return false;
}

struct ScopedTempDirTerrain {
    std::filesystem::path Root;
    explicit ScopedTempDirTerrain(const std::string& tag) {
        std::error_code ec;
        Root = std::filesystem::temp_directory_path(ec) / ("KiteM49Lint_" + tag);
        std::filesystem::remove_all(Root, ec);
        std::filesystem::create_directories(Root / "assets" / "terrain", ec);
    }
    ~ScopedTempDirTerrain() {
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
    }
};

std::string HexEncodeAscii(std::string_view src) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(src.size() * 2u);
    for (unsigned char c : src) {
        out.push_back(kHex[(c >> 4) & 0xF]);
        out.push_back(kHex[c & 0xF]);
    }
    return out;
}

std::string HexEncodeToken(std::string_view src) {
    if (src.empty()) return "-";
    return "h:" + HexEncodeAscii(src);
}

bool WriteProjectFile(const std::filesystem::path& projPath) {
    auto proj = std::make_shared<Project>();
    auto& cfg = proj->GetConfig();
    cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
    cfg.Name = "LintFixtureTerrainM49";
    cfg.StartScene = "Start.kitescene";
    cfg.AssetDirectory = "assets";
    cfg.DefaultCookProfile = "Shipping";
    cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
    cfg.RenderSettings.TerrainQuality = 2;
    ProjectSerializer ser(proj);
    return ser.Serialize(projPath);
}

bool WriteTerrainScene(const std::filesystem::path& scenePath, const std::string& extraEntitiesYaml) {
    std::ostringstream oss;
    oss << "Scene: TerrainM49LintScene\n"
        << "Entities:\n"
        << extraEntitiesYaml;
    std::string err;
    return FileSystem::WriteTextFileAtomically(scenePath, oss.str(), &err);
}

std::string MakeTerrainEntityYaml(uint64_t uuid, const std::string& name, const std::string& payloadText) {
    std::ostringstream oss;
    oss << "  - Entity: " << uuid << "\n"
        << "    TagComponent:\n"
        << "      Tag: \"" << name << "\"\n"
        << "    TransformComponent:\n"
        << "      Translation: [0.0, 0.0, 0.0]\n"
        << "      Rotation: [1.0, 0.0, 0.0, 0.0]\n"
        << "      Scale: [1.0, 1.0, 1.0]\n"
        << "    " << kTerrainPluginPassiveSection << ":\n"
        << "      Payload: " << HexEncodeAscii(payloadText) << "\n";
    return oss.str();
}

std::string BuildTerrainPayloadText(const std::string& dataRelPath,
                                    int clipmapEnabled,
                                    int heightFormat,
                                    uint32_t tileSize,
                                    uint32_t tilesPerSide,
                                    uint32_t rings,
                                    float baseCell,
                                    float clipRadius,
                                    uint32_t deformRes,
                                    float deformMeters,
                                    float collisionThreshold,
                                    uint32_t maxPatches,
                                    float rtProxyRadius) {
    std::ostringstream oss;
    oss << "terrain-native-v2 33 33 33 32 2.0 0.0 0.0 60.0 0.85 0.05 "
        << HexEncodeToken("Terrain") << " - " << HexEncodeToken(dataRelPath) << " - 1 "
        << HexEncodeToken("Ground") << " - - - " << HexEncodeToken("Terrain")
        << " 0.25 1.0 0.0 0.38 0.52 0.28 0.0 90.0 -10000.0 10000.0 "
        << "clipmap=" << clipmapEnabled << " " << heightFormat << " "
        << tileSize << " " << tilesPerSide << " " << rings << " "
        << baseCell << " " << clipRadius << " " << deformRes << " "
        << deformMeters << " " << collisionThreshold << " "
        << maxPatches << " " << rtProxyRadius;
    return oss.str();
}

template <typename T>
void AppendPod(std::vector<uint8_t>& dst, const T& pod) {
    const auto* p = reinterpret_cast<const uint8_t*>(&pod);
    dst.insert(dst.end(), p, p + sizeof(T));
}

void AppendStr(std::vector<uint8_t>& dst, std::string_view s) {
    const uint32_t len = static_cast<uint32_t>(s.size());
    AppendPod(dst, len);
    dst.insert(dst.end(), reinterpret_cast<const uint8_t*>(s.data()), reinterpret_cast<const uint8_t*>(s.data()) + len);
}

bool BuildSampleKtdcV3(bool includeV3Sections, bool corruptHpgs, std::vector<uint8_t>& outBytes) {
    struct ChunkDirPOD {
        uint32_t HeightOffset = 0u, HeightStoredSize = 0u, HeightUncompressedSize = 0u;
        uint8_t HeightCompressed = 0u, HasHoles = 0u, Reserved[2]{};
        uint32_t HoleOffset = 0u, HoleByteSize = 0u;
        uint32_t Splat0Offset = 0u, Splat0StoredSize = 0u, Splat0UncompressedSize = 0u;
        uint32_t Splat1Offset = 0u, Splat1StoredSize = 0u, Splat1UncompressedSize = 0u;
        uint8_t Splat0Compressed = 0u, Splat1Compressed = 0u, Pad2[2]{};
        float ChunkMinY = 0.0f, ChunkMaxY = 10.0f;
    };
    struct MetaPOD {
        uint32_t Magic = 0x54455231u;
        uint32_t Width = 33u, Depth = 33u, ChunkSize = 33u, ChunksX = 1u, ChunksZ = 1u, LayerCount = 1u, SplatRes = 32u;
        float Spacing = 2.0f, Elevation = 0.0f, MinHeight = 0.0f, MaxHeight = 60.0f, Friction = 0.85f, Restitution = 0.05f;
        uint32_t SurfaceTagLen = 0u, MaterialPathLen = 0u;
    };
    struct HpgsHdrPOD {
        uint32_t Magic = 0x53475048u, FormatVersion = 3u, PixelFormat = 1u, TileSize = 128u;
        uint32_t TilesX = 1u, TilesZ = 1u, PageCount = 1u, Width = 33u, Depth = 33u;
        float MinHeight = 0.0f, MaxHeight = 60.0f;
    };
    struct HpgsEntryPOD {
        uint32_t DataOffset = 0u, StoredSize = 0u, UncompressedSize = 0u;
        uint16_t PixelWidth = 33u, PixelHeight = 33u;
        uint8_t Compressed = 0u, Pad[3]{};
        float MinY = 0.0f, MaxY = 10.0f;
    };
    struct ClipHdrPOD {
        uint32_t Magic = 0x50494C43u, FormatVersion = 3u;
        uint8_t RenderMode = 1u, ClipmapEnabled = 1u, HeightFormat = 0u, Reserved = 0u;
        uint32_t AtlasTileSize = 256u, AtlasTilesPerSide = 8u, ClipmapRings = 8u, DeformResolution = 1024u, MaxPatches = 4u;
        float BaseCellMeters = 1.0f, ClipmapRadiusMeters = 16384.0f, DeformGridMeters = 256.0f, Threshold = 0.15f, RTProxyRadius = 128.0f;
    };

    std::vector<uint16_t> chunkU16(33u * 33u, 1000u);
    std::vector<uint8_t> chkh(chunkU16.size() * sizeof(uint16_t));
    std::memcpy(chkh.data(), chunkU16.data(), chkh.size());
    std::vector<uint8_t> hole(32u * 32u / 8u, 0u);
    std::vector<uint8_t> splat(32u * 32u * 4u, 0u);
    for (size_t i = 0; i < splat.size(); i += 4u) splat[i] = 255u;
    std::vector<uint8_t> spla;
    spla.insert(spla.end(), splat.begin(), splat.end());
    spla.insert(spla.end(), splat.begin(), splat.end());

    ChunkDirPOD dir{};
    dir.HeightOffset = 0u;
    dir.HeightStoredSize = static_cast<uint32_t>(chkh.size());
    dir.HeightUncompressedSize = static_cast<uint32_t>(chkh.size());
    dir.HoleOffset = 0u;
    dir.HoleByteSize = static_cast<uint32_t>(hole.size());
    dir.Splat0Offset = 0u;
    dir.Splat0StoredSize = static_cast<uint32_t>(splat.size());
    dir.Splat0UncompressedSize = static_cast<uint32_t>(splat.size());
    dir.Splat1Offset = static_cast<uint32_t>(splat.size());
    dir.Splat1StoredSize = static_cast<uint32_t>(splat.size());
    dir.Splat1UncompressedSize = static_cast<uint32_t>(splat.size());

    std::vector<uint8_t> meta;
    MetaPOD m{};
    AppendPod(meta, m);
    AppendStr(meta, "Terrain");
    AppendStr(meta, "");
    AppendPod(meta, dir);
    AppendStr(meta, "Ground");
    AppendStr(meta, "");
    AppendStr(meta, "");
    AppendStr(meta, "");
    AppendStr(meta, "Terrain");
    const float fOne = 1.0f, fZero = 0.0f, fTiling = 0.25f, fSlopeMax = 90.0f, fHMin = -10000.0f, fHMax = 10000.0f;
    const float rgb[3]{0.38f, 0.52f, 0.28f};
    AppendPod(meta, fTiling); AppendPod(meta, fOne); AppendPod(meta, fZero);
    meta.insert(meta.end(), reinterpret_cast<const uint8_t*>(rgb), reinterpret_cast<const uint8_t*>(rgb) + sizeof(rgb));
    AppendPod(meta, fZero); AppendPod(meta, fSlopeMax); AppendPod(meta, fHMin); AppendPod(meta, fHMax);

    std::vector<SectionedBinaryWriter::SectionInput> secs;
    secs.push_back({ {'M','E','T','A'}, 1u, KTDC_SECTION_MANDATORY, std::move(meta), 0u });
    secs.push_back({ {'C','H','K','H'}, 1u, KTDC_SECTION_MANDATORY, chkh, 0u });
    secs.push_back({ {'H','O','L','E'}, 1u, KTDC_SECTION_MANDATORY, std::move(hole), 0u });
    secs.push_back({ {'S','P','L','A'}, 1u, KTDC_SECTION_MANDATORY, std::move(spla), 0u });

    if (includeV3Sections) {
        std::vector<uint8_t> hpgs;
        HpgsHdrPOD hh{};
        HpgsEntryPOD he{};
        he.StoredSize = corruptHpgs ? 8u : static_cast<uint32_t>(chkh.size());
        he.UncompressedSize = static_cast<uint32_t>(chkh.size());
        AppendPod(hpgs, hh);
        AppendPod(hpgs, he);
        if (corruptHpgs) {
            hpgs.resize(hpgs.size() + 4u, 0u);
        } else {
            hpgs.insert(hpgs.end(), chkh.begin(), chkh.end());
        }
        secs.push_back({ {'H','P','G','S'}, 3u, 0u, std::move(hpgs), 0u });

        std::vector<uint8_t> clip;
        ClipHdrPOD ch{};
        AppendPod(clip, ch);
        secs.push_back({ {'C','L','I','P'}, 3u, 0u, std::move(clip), 0u });
    }

    return SectionedBinaryWriter::Serialize("TERR", SHA256Digest{}, secs, outBytes, 0u, nullptr);
}

} // namespace

bool RunM49CookerAndLintTests() {
    bool ok = true;

    // 1. ShaderPrewarmer DXIL + SPIR-V + <= 64 DWORD audit across all M49 shaders
    {
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        std::vector<M37ShaderAuditIssue> issues;
        const bool clean = ShaderPrewarmer::AuditM49TerrainShaders(shaderDir, issues, nullptr);
        for (const auto& iss : issues) {
            std::cerr << "[FAIL] AuditM49TerrainShaders: " << iss.Filename << ":" << iss.EntryPoint
                      << " [" << iss.ReasonCode << "] " << iss.Message << " (" << iss.RootSignatureDwords << " DWORDs)\n";
        }
        ok &= Check(clean && issues.empty(),
                    "M49-D1.2: ShaderPrewarmer::AuditM49TerrainShaders must pass DXIL + SPIRV <= 64 DWORDs");
    }

    // 2. TERR v3 HPGS + CLIP container round-trip and corrupt-page rejection
    {
        std::vector<uint8_t> v3Bytes;
        ok &= Check(BuildSampleKtdcV3(true, false, v3Bytes), "Build valid TERR v3 container");
        ParsedTerrainKtdc parsed{};
        std::string err;
        ok &= Check(TerrainCooker::ParseKtdcTerrain(v3Bytes, parsed, &err),
                    "M49-D1.2: TerrainCooker::ParseKtdcTerrain must parse TERR v3 HPGS+CLIP: " + err);
        ok &= Check(parsed.IsTerrV3 && parsed.HasCompactHeightPages && parsed.HasClipmapSection &&
                    parsed.CompactHeightPageCount == 1u && parsed.CompactHeightPageTileSize == 128u &&
                    parsed.ClipmapEnabled && parsed.DeformResolution == 1024u,
                    "M49-D1.2: ParsedTerrainKtdc must expose TERR v3 HPGS page count and CLIP settings");

        std::vector<uint8_t> corruptBytes;
        ok &= Check(BuildSampleKtdcV3(true, true, corruptBytes), "Build corrupt HPGS TERR v3 container");
        ParsedTerrainKtdc badParsed{};
        std::string badErr;
        ok &= Check(!TerrainCooker::ParseKtdcTerrain(corruptBytes, badParsed, &badErr),
                    "M49-D1.2: TerrainCooker must reject corrupt TERR v3 HPGS page payload");
    }

    // 3. AssetLinter T005 + T006 invalid clipmap & deform config bounds
    {
        ScopedTempDirTerrain tmp("T005_T006");
        const auto projPath = tmp.Root / "terrain_t005.kiteproj";
        ok &= Check(WriteProjectFile(projPath), "Write T005 project");
        std::vector<uint8_t> v3Bytes;
        ok &= Check(BuildSampleKtdcV3(true, false, v3Bytes), "Build v3 binary");
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/terrain/t.kiteterrain", v3Bytes.data(), v3Bytes.size()), "Write .kiteterrain");

        const std::string badPayload = BuildTerrainPayloadText(
            "terrain/t.kiteterrain", 1, 0, 256, 8, 24, 0.01f, 32.0f, 1500u, 8.0f, -0.5f, 128u, 128.0f);
        ok &= Check(WriteTerrainScene(tmp.Root / "assets/Start.kitescene",
                                      MakeTerrainEntityYaml(2001ull, "BadClipTerrain", badPayload)),
                    "Write T005/T006 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!rep.Passed() &&
                    HasDiag(rep, CookGraphDiagnosticSeverity::Error, "T005") &&
                    HasDiag(rep, CookGraphDiagnosticSeverity::Error, "T006"),
                    "M49-D1.2: Out-of-range Clipmap/Deform config must emit Errors T005 and T006");
    }

    // 4. AssetLinter T007 (legacy container warning) & T008 (shader prewarm audit) + clean TERR v3 pass
    {
        ScopedTempDirTerrain tmp("T007_T008");
        const auto projPath = tmp.Root / "terrain_t008.kiteproj";
        ok &= Check(WriteProjectFile(projPath), "Write T008 project");
        std::vector<uint8_t> legacyBytes;
        ok &= Check(BuildSampleKtdcV3(false, false, legacyBytes), "Build legacy TERR container");
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/terrain/t.kiteterrain", legacyBytes.data(), legacyBytes.size()), "Write legacy .kiteterrain");

        const std::string validPayload = BuildTerrainPayloadText(
            "terrain/t.kiteterrain", 1, 0, 256, 8, 8, 1.0f, 16384.0f, 1024u, 256.0f, 0.15f, 4u, 128.0f);
        ok &= Check(WriteTerrainScene(tmp.Root / "assets/Start.kitescene",
                                      MakeTerrainEntityYaml(2002ull, "ClipTerrain", validPayload)),
                    "Write T008 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ShaderDirectory = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        opts.ValidateM37ShaderPrewarm = true;
        opts.PrewarmedShaderVirtualPaths.insert("shaders/compiled/dummy_missing.kiteshader");
        const AssetLintReport failRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!failRep.Passed() &&
                    HasDiag(failRep, CookGraphDiagnosticSeverity::Warning, "T007") &&
                    HasDiag(failRep, CookGraphDiagnosticSeverity::Error, "T008"),
                    "M49-D1.2: Legacy container + unprewarmed Shipping M49 shaders must emit Warning T007 & Error T008");

        std::vector<uint8_t> v3Bytes;
        ok &= Check(BuildSampleKtdcV3(true, false, v3Bytes), "Build clean v3 container");
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/terrain/t.kiteterrain", v3Bytes.data(), v3Bytes.size()), "Overwrite v3 .kiteterrain");
        opts.PrewarmedShaderVirtualPaths.clear();
        const AssetLintReport cleanRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(cleanRep.Passed() &&
                    !HasDiag(cleanRep, CookGraphDiagnosticSeverity::Error, "T005") &&
                    !HasDiag(cleanRep, CookGraphDiagnosticSeverity::Error, "T006") &&
                    !HasDiag(cleanRep, CookGraphDiagnosticSeverity::Warning, "T007") &&
                    !HasDiag(cleanRep, CookGraphDiagnosticSeverity::Error, "T007") &&
                    !HasDiag(cleanRep, CookGraphDiagnosticSeverity::Error, "T008"),
                    "M49-D1.2: Valid TERR v3 clipmap project + live shader audit must pass with 0 T005-T008 diagnostics");
    }

    std::cout << (ok ? "[PASS]" : "[FAIL]") << " M49-D1.2 TERR v3, ShaderPrewarmer & AssetLinter T005-T008 checks finished.\n";
    return ok;
}
