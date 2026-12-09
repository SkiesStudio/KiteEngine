#include <Kite/AssetLinter.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/Path.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticRTFallbackProxy.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/VirtualGeometryPage.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace Kite::Detail {
namespace {

std::string LowerAscii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string NormKey(std::string_view raw) {
    std::string s(raw);
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (s.rfind("./", 0) == 0) s.erase(0, 2);
    while (!s.empty() && s.front() == '/') s.erase(0, 1);
    s = LowerAscii(s);
    if (s.rfind("assets/", 0) == 0) s.erase(0, 7);
    return s;
}

bool IsPowerOfTwo(uint32_t v) noexcept {
    return v > 0u && (v & (v - 1u)) == 0u;
}

} // namespace

void ValidateNaniteLandscapeAndSplatAssets(
    const CookSnapshot& snapshot,
    const CookGraph& graph,
    const ProjectCookProfileConfig& profile,
    bool isShippingProfile,
    std::vector<CookGraphDiagnostic>& outDiagnostics) {
    (void)profile;

    auto findProv = [&](const std::string& normKey, const std::string& fallbackPath) -> std::vector<std::string> {
        if (const auto it = graph.ProvenanceByAsset.find(normKey); it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
            return it->second;
        }
        return { fallbackPath };
    };

    bool hasCookedShiftRef = false;
    int32_t refQuantizeShift = kStaticClusterDAGDefaultQuantizeStepShift;
    std::string refQuantizePath;

    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
            continue;
        }
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        const std::string extLower = LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);

        if (extLower == ".kiteterrain") {
            const auto bytes = FileSystem::ReadBinaryFile(file.AbsolutePath);
            ParsedTerrainKtdc parsed{};
            std::string parseErr;
            if (bytes.empty() || !TerrainCooker::ParseKtdcTerrain(bytes, parsed, &parseErr)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G007",
                    file.RelativePath,
                    "TerrainAsset",
                    file.RelativePath,
                    "Nanite Landscape source terrain failed KTDC TERR validation: " + parseErr,
                    prov
                });
                continue;
            }
            if (parsed.ChunkSize != 33u && parsed.ChunkSize != 65u) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G007",
                    file.RelativePath,
                    "ChunkSize",
                    std::to_string(parsed.ChunkSize),
                    "Nanite Landscape tile ChunkSize (" + std::to_string(parsed.ChunkSize) +
                        ") must be 33 or 65 for border-locked ClusterDAG cooking",
                    prov
                });
            }
            if (!std::isfinite(parsed.Spacing) || parsed.Spacing < 0.05f) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G007",
                    file.RelativePath,
                    "Spacing",
                    std::to_string(parsed.Spacing),
                    "Nanite Landscape terrain spacing must be finite and >= 0.05m",
                    prov
                });
            }
            if (parsed.Layers.empty() || parsed.Layers.size() > 8u) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G008",
                    file.RelativePath,
                    "Layers",
                    std::to_string(parsed.Layers.size()),
                    "TerrainVirtualSplatBlend requires 1..8 layers (got " + std::to_string(parsed.Layers.size()) + ")",
                    prov
                });
            }
            if (parsed.SplatResolutionPerChunk == 0u || parsed.SplatResolutionPerChunk > 512u) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "G008",
                    file.RelativePath,
                    "SplatResolutionPerChunk",
                    std::to_string(parsed.SplatResolutionPerChunk),
                    "VirtualSplatPagePool page resolution must be in [1..512]",
                    prov
                });
            } else if (!IsPowerOfTwo(parsed.SplatResolutionPerChunk)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "G008",
                    file.RelativePath,
                    "SplatResolutionPerChunk",
                    std::to_string(parsed.SplatResolutionPerChunk),
                    "SplatResolutionPerChunk should be power-of-two for distortion-free VirtualSplatPagePool atlas packing",
                    prov
                });
            }
        } else if (extLower == ".kitebin") {
            const bool isNaniteTerrainTile =
                LowerAscii(file.RelativePath).find("derived/nanite/terrain_") != std::string::npos;
            if (isNaniteTerrainTile) {
                VirtualGeometryOpenedStream stream{};
                std::string openErr;
                if (!VirtualGeometryPageBuilder::OpenStreamFromFile(file.AbsolutePath, stream, &openErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G007",
                        file.RelativePath,
                        "VPAG",
                        file.RelativePath,
                        "Cooked Nanite Landscape tile missing valid VPAG stream: " + openErr,
                        prov
                    });
                    continue;
                }
                if (stream.Directory.RootPageCount == 0u ||
                    stream.Directory.MaxPageUncompressedBytes > kVirtualGeometryPhysicalSlotBytes) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G007",
                        file.RelativePath,
                        "VPAGPageBudget",
                        std::to_string(stream.Directory.MaxPageUncompressedBytes),
                        "Cooked Nanite Landscape tile violates VPAG physical slot contract (RootPageCount >= 1, MaxPage <= 128 KB)",
                        prov
                    });
                }
                if (!hasCookedShiftRef) {
                    hasCookedShiftRef = true;
                    refQuantizeShift = stream.Directory.QuantizeStepShift;
                    refQuantizePath = file.RelativePath;
                } else if (stream.Directory.QuantizeStepShift != refQuantizeShift) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G007",
                        file.RelativePath,
                        "QuantizeStepShift",
                        std::to_string(stream.Directory.QuantizeStepShift),
                        "Cooked Nanite Landscape tile QuantizeStepShift (" +
                            std::to_string(stream.Directory.QuantizeStepShift) +
                            ") mismatches sibling tile '" + refQuantizePath + "' (" +
                            std::to_string(refQuantizeShift) + "), risking inter-tile cracks",
                        prov
                    });
                }
            }

            // G010: Validate VPAG & optional RTPR fallback proxy sections across reachable .kitebin MESH containers.
            const auto binBytes = FileSystem::ReadBinaryFile(file.AbsolutePath);
            SectionedBinaryReader reader;
            std::string binErr;
            if (binBytes.empty() || !reader.Parse(binBytes, "MESH", &binErr)) {
                continue;
            }
            bool validVpag = false;
            uint32_t vpagClusterCount = 0u;
            if (reader.FindSection("VPAG") != nullptr) {
                std::span<const uint8_t> vpagPayload;
                std::string secErr;
                const auto st = reader.ReadSection("VPAG", kVirtualGeometryPageSchemaVersion, vpagPayload, &secErr);
                VirtualGeometryPageDirectory dir{};
                if (st != SectionedBinaryReader::SectionReadStatus::Ok ||
                    !VirtualGeometryPageBuilder::ParseVPAGDirectory(vpagPayload, dir, &secErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G010",
                        file.RelativePath,
                        "VPAG",
                        file.RelativePath,
                        "Mesh VPAG section is corrupt or failed header validation: " + secErr,
                        prov
                    });
                } else if (dir.RootPageCount == 0u ||
                           dir.MaxPageUncompressedBytes > kVirtualGeometryPhysicalSlotBytes) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G010",
                        file.RelativePath,
                        "VPAGPageBudget",
                        std::to_string(dir.MaxPageUncompressedBytes),
                        "Mesh VPAG section violates physical slot contract (RootPageCount >= 1, MaxPage <= 128 KB)",
                        prov
                    });
                } else {
                    validVpag = true;
                    vpagClusterCount = dir.TotalClusterCount;
                }
            }
            if (reader.FindSection("RTPR") != nullptr) {
                std::span<const uint8_t> rtprPayload;
                std::string secErr;
                const auto st = reader.ReadSection("RTPR", kStaticRTFallbackProxySchemaVersion, rtprPayload, &secErr);
                StaticRTFallbackProxyData proxy{};
                if (st != SectionedBinaryReader::SectionReadStatus::Ok ||
                    !StaticRTFallbackProxyBuilder::DeserializeRTProxySection(rtprPayload, proxy, &secErr) ||
                    !StaticRTFallbackProxyBuilder::Validate(proxy, nullptr, &secErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G010",
                        file.RelativePath,
                        "RTPR",
                        file.RelativePath,
                        "Mesh RTPR coarse RT fallback proxy section is corrupt or invalid: " + secErr,
                        prov
                    });
                }
            } else if (isShippingProfile && validVpag && vpagClusterCount > 128u) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "G010",
                    file.RelativePath,
                    "RTPR",
                    file.RelativePath,
                    "High-density streaming Nanite mesh (" + std::to_string(vpagClusterCount) +
                        " clusters) has no cooked RTPR coarse RT fallback proxy",
                    prov
                });
            }
        } else if (extLower == ".kiteasset" &&
                   AssetDSL::PeekAssetKindFromFile(PathToUtf8(file.AbsolutePath)) == AssetKind::Material) {
            const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
            MaterialGraphDocument doc;
            MaterialGraphDiagnostic parseDiag;
            if (!MaterialGraph::Parse(text, doc, &parseDiag)) {
                continue;
            }
            bool usesVirtualSplat = false;
            bool usesDisplacement = false;
            for (const auto& node : doc.Nodes) {
                if (node.Type == "TerrainVirtualSplatBlend") {
                    usesVirtualSplat = true;
                }
            }
            for (const auto& conn : doc.Connections) {
                if (conn.To.Pin == "Displacement") {
                    for (const auto& node : doc.Nodes) {
                        if (node.ID == conn.To.NodeID &&
                            (node.Type == "PBRMasterOutput" ||
                             node.Type.find("MasterOutput") != std::string::npos ||
                             node.Type.find("SurfaceOutput") != std::string::npos)) {
                            usesDisplacement = true;
                            break;
                        }
                    }
                }
                if (usesDisplacement) {
                    break;
                }
            }
            if (usesVirtualSplat) {
                MaterialGraphBindlessEligibility elig{};
                MaterialGraphDiagnostic eligDiag{};
                if (!MaterialGraphHLSL::EvaluateBindlessComputeEligibility(doc, elig, &eligDiag) || !elig.Eligible) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G008",
                        file.RelativePath,
                        "TerrainVirtualSplatBlend",
                        file.RelativePath,
                        "MaterialGraph with TerrainVirtualSplatBlend is ineligible for space9 bindless compute VisBuffer: " +
                            (elig.Reason.empty() ? eligDiag.Message : elig.Reason),
                        prov
                    });
                }
            }
            if (usesDisplacement) {
                MaterialHLSLSource lowered{};
                MaterialGraphBindlessEligibility elig{};
                MaterialGraphDiagnostic lowerDiag{};
                if (!MaterialGraphHLSL::LowerBindlessCompute(doc, lowered, &elig, &lowerDiag) || !elig.Eligible) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error,
                        "G009",
                        file.RelativePath,
                        "Displacement",
                        file.RelativePath,
                        "MaterialGraph Displacement subgraph is ineligible for compute VisBuffer tessellation (use SampleTexture2DLOD without pixel/particle-only nodes): " +
                            (!elig.Reason.empty() ? elig.Reason : lowerDiag.Message),
                        prov
                    });
                } else if (lowered.UsesDisplacement && lowered.DisplacementMagnitudeHint > 2.0f) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning,
                        "G009",
                        file.RelativePath,
                        "DisplacementMagnitude",
                        std::to_string(lowered.DisplacementMagnitudeHint),
                        "DisplacementMagnitude (" + std::to_string(lowered.DisplacementMagnitudeHint) +
                            "m) exceeds 2.0m; conservative BVH bounds inflation and SW dicing cost will increase",
                        prov
                    });
                }
            }
        }
    }
}

} // namespace Kite::Detail
