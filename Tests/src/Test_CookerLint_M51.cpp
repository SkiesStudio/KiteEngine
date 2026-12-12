#include <Kite/AssetLinter.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TerrainCooker.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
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

bool GraphHasReachable(const CookGraph& g, const std::string& relLower) {
    for (const auto& r : g.ReachableRuntimeAssets) {
        std::string s = r;
        std::replace(s.begin(), s.end(), '\\', '/');
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (s == relLower) return true;
    }
    return false;
}

struct ScopedTempDirM51 {
    std::filesystem::path Root;
    explicit ScopedTempDirM51(const std::string& tag) {
        std::error_code ec;
        Root = std::filesystem::temp_directory_path(ec) / ("KiteM51Lint_" + tag);
        std::filesystem::remove_all(Root, ec);
        std::filesystem::create_directories(Root / "assets" / "materials", ec);
        std::filesystem::create_directories(Root / "assets" / "textures", ec);
        std::filesystem::create_directories(Root / "assets" / "terrain", ec);
    }
    ~ScopedTempDirM51() {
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

bool WriteValidTga4x4(const std::filesystem::path& p) {
    std::array<uint8_t, 18 + 4 * 4 * 4> tga{};
    tga[2] = 2;
    tga[12] = 4;
    tga[14] = 4;
    tga[16] = 32;
    tga[17] = 8;
    for (size_t i = 18; i < tga.size(); i += 4) {
        tga[i + 0] = 128;
        tga[i + 1] = 128;
        tga[i + 2] = 128;
        tga[i + 3] = 255;
    }
    return FileSystem::WriteBinaryFileAtomically(p, tga.data(), tga.size());
}

bool WriteProjectAndScene(const std::filesystem::path& root,
                          const std::filesystem::path& projPath,
                          const std::string& extraEntities = "") {
    auto proj = std::make_shared<Project>();
    auto& cfg = proj->GetConfig();
    cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
    cfg.Name = "M51LintTest";
    cfg.AssetDirectory = "assets";
    cfg.StartScene = "Start.kitescene";
    cfg.DefaultCookProfile = "Shipping";
    cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
    for (auto& prof : cfg.CookProfiles) {
        prof.TextureCompressionPolicy = "Uncompressed";
    }
    ProjectSerializer ser(proj);
    if (!ser.Serialize(projPath)) return false;

    std::ostringstream ss;
    ss << "Scene: M51LintMain\n"
       << "Entities:\n"
       << "  - Entity: 900001\n"
       << "    TagComponent:\n"
       << "      Tag: \"MeshProp\"\n"
       << "    TransformComponent:\n"
       << "      Translation: [0.0, 0.0, 0.0]\n"
       << "      Rotation: [1.0, 0.0, 0.0, 0.0]\n"
       << "      Scale: [1.0, 1.0, 1.0]\n"
       << "    MeshInstance3D:\n"
       << "      AssetPath: \"builtin://cube\"\n"
       << "    MaterialComponent:\n"
       << "      AssetPath: \"materials/Ground.kiteasset\"\n"
       << extraEntities;
    std::string err;
    return FileSystem::WriteTextFileAtomically(root / "assets/Start.kitescene", ss.str(), &err);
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

bool WriteTerrainKtdcWithM51L(const std::filesystem::path& outPath,
                              const std::string& matAssetPath,
                              const std::string& heightPath,
                              uint32_t reliefMode,
                              float dispMag) {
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
    AppendStr(meta, "textures/albedo.tga");
    AppendStr(meta, "textures/normal.tga");
    AppendStr(meta, "");
    AppendStr(meta, "Terrain");
    const float fOne = 1.0f, fZero = 0.0f, fTiling = 0.25f, fSlopeMax = 90.0f, fHMin = -10000.0f, fHMax = 10000.0f;
    const float rgb[3]{0.38f, 0.52f, 0.28f};
    AppendPod(meta, fTiling); AppendPod(meta, fOne); AppendPod(meta, fZero);
    meta.insert(meta.end(), reinterpret_cast<const uint8_t*>(rgb), reinterpret_cast<const uint8_t*>(rgb) + sizeof(rgb));
    AppendPod(meta, fZero); AppendPod(meta, fSlopeMax); AppendPod(meta, fHMin); AppendPod(meta, fHMax);

    std::vector<uint8_t> m51l;
    const uint32_t lc = 1u;
    const uint8_t syncByte = 1u;
    const float nStr = 1.0f, hScale = 0.04f, dCtr = 0.5f;
    AppendPod(m51l, lc);
    AppendStr(m51l, matAssetPath);
    AppendStr(m51l, heightPath);
    AppendStr(m51l, "");
    AppendPod(m51l, syncByte);
    AppendPod(m51l, nStr);
    AppendPod(m51l, hScale);
    AppendPod(m51l, dispMag);
    AppendPod(m51l, dCtr);
    AppendPod(m51l, reliefMode);

    std::vector<SectionedBinaryWriter::SectionInput> secs;
    secs.push_back({ {'M','E','T','A'}, 1u, KTDC_SECTION_MANDATORY, std::move(meta), 0u });
    secs.push_back({ {'C','H','K','H'}, 1u, KTDC_SECTION_MANDATORY, chkh, 0u });
    secs.push_back({ {'H','O','L','E'}, 1u, KTDC_SECTION_MANDATORY, std::move(hole), 0u });
    secs.push_back({ {'S','P','L','A'}, 1u, KTDC_SECTION_MANDATORY, std::move(spla), 0u });
    secs.push_back({ {'M','5','1','L'}, 1u, 0u, std::move(m51l), 0u });

    std::vector<uint8_t> outBytes;
    if (!SectionedBinaryWriter::Serialize("TERR", SHA256Digest{}, secs, outBytes, 0u, nullptr)) return false;
    return FileSystem::WriteBinaryFileAtomically(outPath, outBytes.data(), outBytes.size());
}

std::string BuildTerrainEntityText(const std::string& ktdcPath) {
    std::ostringstream pay;
    pay << "terrain-native-v2 33 33 33 32 2.0 0.0 0.0 60.0 0.85 0.05 "
        << HexEncodeToken("Terrain") << " - " << HexEncodeToken(ktdcPath) << " - 1 "
        << HexEncodeToken("Ground") << " " << HexEncodeToken("textures/albedo.tga") << " "
        << HexEncodeToken("textures/normal.tga") << " - " << HexEncodeToken("Terrain")
        << " 0.25 1.0 0.0 0.38 0.52 0.28 0.0 90.0 -10000.0 10000.0";
    std::ostringstream ss;
    ss << "  - Entity: 900002\n"
       << "    TagComponent:\n"
       << "      Tag: \"TerrainBody\"\n"
       << "    TransformComponent:\n"
       << "      Translation: [0.0, 0.0, 0.0]\n"
       << "      Rotation: [1.0, 0.0, 0.0, 0.0]\n"
       << "      Scale: [1.0, 1.0, 1.0]\n"
       << "    " << kTerrainPluginPassiveSection << ":\n"
       << "      Payload: " << HexEncodeAscii(pay.str()) << "\n";
    return ss.str();
}

} // namespace

bool RunM51CookerAndLintTests() {
    bool ok = true;

    // 1. Clean M51 Material + Terrain transitive CookGraph dependency (Terrain -> MaterialPath -> HeightMap)
    {
        ScopedTempDirM51 tmp("CleanTransitive");
        const auto projPath = tmp.Root / "m51_clean.kiteproj";
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/albedo.tga"), "Write albedo.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/normal.tga"), "Write normal.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/rock_height.tga"), "Write rock_height.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/terrain_only_height.tga"), "Write terrain_only_height.tga");
        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/Ground.kiteasset",
                        "Material {\n"
                        "  type: \"PBR\"\n"
                        "  albedoMap: \"textures/albedo.tga\"\n"
                        "  normalMap: \"textures/normal.tga\"\n"
                        "  heightMap: \"textures/rock_height.tga\"\n"
                        "  useHeightMap: true\n"
                        "  reliefMode: \"ParallaxOcclusion\"\n"
                        "  heightScale: 0.05\n"
                        "  parallaxMinSteps: 8\n"
                        "  parallaxMaxSteps: 24\n"
                        "}\n"),
                    "Write Ground.kiteasset");
        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/TerrainLinked.kiteasset",
                        "Material {\n"
                        "  type: \"PBR\"\n"
                        "  albedoMap: \"textures/albedo.tga\"\n"
                        "  normalMap: \"textures/normal.tga\"\n"
                        "  heightMap: \"textures/terrain_only_height.tga\"\n"
                        "  useHeightMap: true\n"
                        "  reliefMode: \"ParallaxOcclusion\"\n"
                        "  heightScale: 0.04\n"
                        "}\n"),
                    "Write TerrainLinked.kiteasset");
        ok &= Check(WriteTerrainKtdcWithM51L(
                        tmp.Root / "assets/terrain/world.kiteterrain",
                        "materials/TerrainLinked.kiteasset",
                        "textures/terrain_only_height.tga",
                        1u, 0.0f),
                    "Write M51L terrain container");
        ok &= Check(WriteProjectAndScene(tmp.Root, projPath, BuildTerrainEntityText("terrain/world.kiteterrain")),
                    "Write M51 clean scene");

        CookSnapshot snap;
        CookGraph graph;
        AssetLintOptions opts{};
        opts.ProfileName = "Development";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts, &snap, &graph);
        ok &= Check(rep.Passed() &&
                        !HasDiag(rep, CookGraphDiagnosticSeverity::Error, "M005") &&
                        !HasDiag(rep, CookGraphDiagnosticSeverity::Error, "M006") &&
                        !HasDiag(rep, CookGraphDiagnosticSeverity::Error, "M007"),
                    "Clean M51 project must pass lint with 0 M005-M007 errors: " + rep.FormatText());
        ok &= Check(GraphHasReachable(graph, "materials/terrainlinked.kiteasset") &&
                        GraphHasReachable(graph, "textures/terrain_only_height.tga"),
                    "CookGraph must trace transitive Terrain -> MaterialPath -> HeightMap edges");
    }

    // 2. M005 & M007 Material Relief & Displacement violations
    {
        ScopedTempDirM51 tmp("M005_M007");
        const auto projPath = tmp.Root / "m51_bad_mat.kiteproj";
        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/Ground.kiteasset",
                        "Material {\n"
                        "  surfaceType: \"Transparent\"\n"
                        "  reliefMode: \"NaniteTessellation\"\n"
                        "  useHeightMap: false\n"
                        "  heightScale: 0.90\n"
                        "  parallaxMinSteps: 32\n"
                        "  parallaxMaxSteps: 8\n"
                        "  displacementMagnitude: 4.5\n"
                        "}\n"),
                    "Write invalid M51 material");
        ok &= Check(WriteProjectAndScene(tmp.Root, projPath), "Write M51 bad mat project");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!rep.Passed() &&
                        HasDiag(rep, CookGraphDiagnosticSeverity::Error, "M005") &&
                        HasDiag(rep, CookGraphDiagnosticSeverity::Error, "M007") &&
                        HasDiag(rep, CookGraphDiagnosticSeverity::Warning, "M007"),
                    "M005 + M007 diagnostics must fire on invalid relief bounds / missing height / Transparent tessellation: " + rep.FormatText());
    }

    // 3. M006 Terrain Material Link missing asset & metadata drift
    {
        ScopedTempDirM51 tmp("M006");
        const auto projPath = tmp.Root / "m51_m006.kiteproj";
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/albedo.tga"), "Write albedo.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/normal.tga"), "Write normal.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/rock_height.tga"), "Write rock_height.tga");
        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/Ground.kiteasset",
                        "Material {\n  albedoMap: \"textures/albedo.tga\"\n  heightMap: \"textures/rock_height.tga\"\n  useHeightMap: true\n  reliefMode: \"ParallaxOcclusion\"\n}\n"),
                    "Write Ground.kiteasset");
        ok &= Check(WriteTerrainKtdcWithM51L(
                        tmp.Root / "assets/terrain/world.kiteterrain",
                        "materials/MissingTerrainMat.kiteasset",
                        "textures/rock_height.tga",
                        1u, 0.0f),
                    "Write terrain KTDC pointing to missing MaterialPath");
        ok &= Check(WriteProjectAndScene(tmp.Root, projPath, BuildTerrainEntityText("terrain/world.kiteterrain")),
                    "Write M006 project");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "M006"),
                    "Terrain referencing missing MaterialPath must emit Error M006: " + rep.FormatText());

        ok &= Check(WriteTerrainKtdcWithM51L(
                        tmp.Root / "assets/terrain/world.kiteterrain",
                        "materials/Ground.kiteasset",
                        "textures/rock_height.tga",
                        0u, 0.0f),
                    "Write drifted terrain KTDC");
        const AssetLintReport driftRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(HasDiag(driftRep, CookGraphDiagnosticSeverity::Warning, "M006"),
                    "Drifted Terrain linked Material relief metadata must emit Warning M006: " + driftRep.FormatText());
    }

    // 4. M008 Shipping Material 3.0 ShaderPrewarmer Audit (DXIL + SPIR-V <= 64 DWORDs + missing artifact check)
    {
        ScopedTempDirM51 tmp("M008");
        const auto projPath = tmp.Root / "m51_m008.kiteproj";
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/albedo.tga"), "Write albedo.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/normal.tga"), "Write normal.tga");
        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/Ground.kiteasset",
                        "Material {\n  albedoMap: \"textures/albedo.tga\"\n  normalMap: \"textures/normal.tga\"\n}\n"),
                    "Write Ground.kiteasset");
        ok &= Check(WriteProjectAndScene(tmp.Root, projPath), "Write M008 project");

        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        std::vector<M37ShaderAuditIssue> auditIssues;
        ok &= Check(ShaderPrewarmer::AuditM51MaterialShaders(shaderDir, auditIssues, nullptr) && auditIssues.empty(),
                    "ShaderPrewarmer::AuditM51MaterialShaders must compile DXIL+SPIRV+RayQuery with <= 64 DWORD root sigs");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ShaderDirectory = shaderDir;
        opts.ValidateM37ShaderPrewarm = true;
        opts.PrewarmedShaderVirtualPaths.insert("shaders/compiled/dummy_missing.kiteshader");
        const AssetLintReport failRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!failRep.Passed() && HasDiag(failRep, CookGraphDiagnosticSeverity::Error, "M008"),
                    "Unprewarmed Shipping M51 shaders must emit Error M008");

        opts.PrewarmedShaderVirtualPaths.clear();
        const AssetLintReport passRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(passRep.Passed() && !HasDiag(passRep, CookGraphDiagnosticSeverity::Error, "M008"),
                    "Clean Shipping M51 live shader audit must pass with 0 M008 errors: " + passRep.FormatText());
    }

    // 5. M009 (Normal-Y convention) + M011 (Displacement unit-scale > 0.5m)
    {
        ScopedTempDirM51 tmp("M009_M011");
        const auto projPath = tmp.Root / "m51_m009_m011.kiteproj";
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/albedo.tga"), "Write albedo.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/rock_normal_dx.tga"), "Write rock_normal_dx.tga");
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/rock_height.tga"), "Write rock_height.tga");
        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/Ground.kiteasset",
                        "Material {\n"
                        "  albedoMap: \"textures/albedo.tga\"\n"
                        "  normalMap: \"textures/rock_normal_dx.tga\"\n"
                        "  flipNormalY: false\n"
                        "  heightMap: \"textures/rock_height.tga\"\n"
                        "  useHeightMap: true\n"
                        "  reliefMode: \"NaniteTessellation\"\n"
                        "  displacementMagnitude: 0.75\n"
                        "}\n"),
                    "Write M009/M011 material");
        ok &= Check(WriteProjectAndScene(tmp.Root, projPath), "Write M009/M011 project");

        AssetLintOptions opts{};
        opts.ProfileName = "Development";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport warnRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(HasDiag(warnRep, CookGraphDiagnosticSeverity::Warning, "M009") &&
                        HasDiag(warnRep, CookGraphDiagnosticSeverity::Warning, "M011"),
                    "DX normal with flipNormalY=false and >0.5m disp must emit Warnings M009 & M011: " + warnRep.FormatText());

        ok &= Check(FileSystem::WriteTextFileAtomically(
                        tmp.Root / "assets/materials/Ground.kiteasset",
                        "Material {\n"
                        "  albedoMap: \"textures/albedo.tga\"\n"
                        "  normalMap: \"textures/rock_normal_dx.tga\"\n"
                        "  flipNormalY: true\n"
                        "  heightMap: \"textures/rock_height.tga\"\n"
                        "  useHeightMap: true\n"
                        "  reliefMode: \"NaniteTessellation\"\n"
                        "  displacementMagnitude: 0.05\n"
                        "}\n"),
                    "Write calibrated DX normal material");
        const AssetLintReport cleanRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!HasDiag(cleanRep, CookGraphDiagnosticSeverity::Warning, "M009") &&
                        !HasDiag(cleanRep, CookGraphDiagnosticSeverity::Warning, "M011"),
                    "Calibrated DX normal (flipNormalY=true) + 0.05m disp must emit 0 M009/M011 warnings: " + cleanRep.FormatText());
    }

    // 6. M010 MaterialInstance parent/override validation + M012 MPC slot & ref validation
    {
        ScopedTempDirM51 tmp("M010_M012");
        const auto projPath = tmp.Root / "m51_m010_m012.kiteproj";
        ok &= Check(WriteValidTga4x4(tmp.Root / "assets/textures/albedo.tga"), "Write albedo.tga");
        {
            std::error_code ec;
            std::filesystem::create_directories(tmp.Root / "assets/collections", ec);
            ok &= Check(!ec, "Create collections dir");
        }

        MaterialParameterCollectionDocument mpc = MaterialParameterCollectionCodec::Create("GlobalWeather", 4u); // invalid slot >= 4
        mpc.Scalars.push_back({"GlobalWetness", 0.5f});
        ok &= Check(MaterialParameterCollectionCodec::Save(tmp.Root / "assets/collections/BadSlot.kiteasset", mpc),
                    "Save BadSlot MPC");

        MaterialGraphDocument g = MaterialGraph::Create("M_MPCUser");
        g.Nodes.clear();
        {
            MaterialGraphNode master;
            master.ID = 1u;
            master.Type = "PBRMasterOutput";
            auto makePin = [](std::string n, MaterialValueType t, std::vector<float> v = {}) {
                MaterialGraphPin p; p.Name = std::move(n); p.Type = t;
                if (!v.empty()) p.Default = MaterialValue{t, std::move(v)};
                return p;
            };
            master.Inputs = {
                makePin("BaseColor", MaterialValueType::Float3, {0.5f, 0.5f, 0.5f}),
                makePin("Metallic", MaterialValueType::Float, {0.0f}),
                makePin("Roughness", MaterialValueType::Float, {0.5f}),
                makePin("Normal", MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}),
                makePin("Emission", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
                makePin("AO", MaterialValueType::Float, {1.0f})
            };
            g.Nodes.push_back(master);
        }
        {
            MaterialGraphNode cp;
            cp.ID = 2u;
            cp.Type = "CollectionParameter";
            cp.Properties = {
                {"collectionPath", std::string("collections/BadSlot.kiteasset")},
                {"parameterName", std::string("MissingScalar")},
                {"parameterKind", std::string("Scalar")},
                {"slotIndex", MaterialValue{MaterialValueType::Float, {0.0f}}},
                {"parameterIndex", MaterialValue{MaterialValueType::Float, {0.0f}}}
            };
            cp.Outputs = {
                {"value", MaterialValueType::Float, {}},
                {"rgb", MaterialValueType::Float3, {}},
                {"rgba", MaterialValueType::Float4, {}}
            };
            g.Nodes.push_back(cp);
        }
        g.Connections = {{{2u, "value"}, {1u, "Roughness"}, {}}};
        ok &= Check(MaterialGraph::Save(tmp.Root / "assets/materials/Ground.kiteasset", g), "Save M_MPCUser graph");

        MaterialInstanceDocument inst = MaterialInstanceCodec::Create("MI_BadTest", BuiltinMasterMaterials::kStandardPBR, 0u);
        inst.StaticSwitchOverrides["UseAlbedoMap"] = true;
        inst.ScalarOverrides["NoSuchMasterParam"] = MaterialValue{MaterialValueType::Float, {1.0f}};
        inst.TextureOverrides["AlbedoMap"] = "textures/missing_override.tga";
        ok &= Check(MaterialInstanceCodec::Save(tmp.Root / "assets/materials/InstTest.kiteasset", inst), "Save InstTest");

        const std::string extraEnt =
            "  - Entity: 900003\n"
            "    TagComponent:\n"
            "      Tag: \"InstProp\"\n"
            "    TransformComponent:\n"
            "      Translation: [2.0, 0.0, 0.0]\n"
            "      Rotation: [1.0, 0.0, 0.0, 0.0]\n"
            "      Scale: [1.0, 1.0, 1.0]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: \"builtin://cube\"\n"
            "    MaterialComponent:\n"
            "      AssetPath: \"materials/InstTest.kiteasset\"\n";
        ok &= Check(WriteProjectAndScene(tmp.Root, projPath, extraEnt), "Write M010/M012 project");

        AssetLintOptions opts{};
        opts.ProfileName = "Development";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport badRep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!badRep.Passed() &&
                        HasDiag(badRep, CookGraphDiagnosticSeverity::Warning, "M010") &&
                        HasDiag(badRep, CookGraphDiagnosticSeverity::Error, "M010") &&
                        HasDiag(badRep, CookGraphDiagnosticSeverity::Error, "M012"),
                    "Bad MaterialInstance overrides and MPC slot/param errors must emit M010 & M012: " + badRep.FormatText());
    }

    std::cout << (ok ? "[PASS]" : "[FAIL]") << " M51-J1.1 ShaderPrewarmer::AuditM51MaterialShaders & AssetLinter M005-M012 checks finished.\n";
    return ok;
}
