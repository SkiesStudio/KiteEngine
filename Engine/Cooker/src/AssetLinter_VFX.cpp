#include <Kite/AssetLinter.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleVectorField.hpp>
#include <Kite/Path.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXRoutePolicy.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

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

    const CookSnapshotFile* ResolveSnapshotFile(const CookSnapshot& snapshot,
                                                const std::string& rawRef,
                                                const std::filesystem::path& ownerDirRel) {
        if (rawRef.empty()) return nullptr;
        if (!ownerDirRel.empty()) {
            const std::string relNorm = NormKey(PathToUtf8((ownerDirRel / PathFromUtf8(rawRef)).lexically_normal()));
            if (const auto it = snapshot.FileIndexByKey.find(relNorm);
                it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
                return &snapshot.Files[it->second];
            }
        }
        const std::string directNorm = NormKey(rawRef);
        if (const auto it = snapshot.FileIndexByKey.find(directNorm);
            it != snapshot.FileIndexByKey.end() && it->second < snapshot.Files.size()) {
            return &snapshot.Files[it->second];
        }
        return nullptr;
    }

    bool IsValidLocalBounds(const glm::vec3& minB, const glm::vec3& maxB) {
        return std::isfinite(minB.x) && std::isfinite(minB.y) && std::isfinite(minB.z) &&
               std::isfinite(maxB.x) && std::isfinite(maxB.y) && std::isfinite(maxB.z) &&
               minB.x <= maxB.x && minB.y <= maxB.y && minB.z <= maxB.z;
    }

    VFXValueType ExpectedBindableValueType(VFXBindableTarget target) {
        switch (target) {
            case VFXBindableTarget::LightingEnabled:      return VFXValueType::Bool;
            case VFXBindableTarget::BurstCount:           return VFXValueType::Int;
            case VFXBindableTarget::StartColor:           return VFXValueType::Color;
            case VFXBindableTarget::ConstantAcceleration:
            case VFXBindableTarget::Wind:                 return VFXValueType::Vec3;
            default:                                      return VFXValueType::Float;
        }
    }

} // namespace

void ValidateM39VFXAssets(const CookSnapshot& snapshot,
                          const CookGraph& graph,
                          bool isShippingProfile,
                          std::vector<CookGraphDiagnostic>& outDiagnostics) {
    static constexpr uint64_t kVFXGpuPoolBudgetBytes = 64ull * 1024ull * 1024ull;
    static constexpr uint32_t kVFXGpuParticleCapacityCap = 1000000u;

    auto findProv = [&](const std::string& normKey, const std::string& fallbackPath) -> std::vector<std::string> {
        const auto it = graph.ProvenanceByAsset.find(normKey);
        if (it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
            return it->second;
        }
        if (!fallbackPath.empty()) return { fallbackPath };
        return {};
    };

    std::vector<size_t> candidateFileIndices;
    std::unordered_set<size_t> seenIndices;
    if (!graph.ReachableRuntimeAssets.empty()) {
        for (const auto& relPath : graph.ReachableRuntimeAssets) {
            const auto idxIt = snapshot.FileIndexByKey.find(NormKey(relPath));
            if (idxIt != snapshot.FileIndexByKey.end() && idxIt->second < snapshot.Files.size()) {
                if (seenIndices.insert(idxIt->second).second) {
                    candidateFileIndices.push_back(idxIt->second);
                }
            }
        }
    } else {
        candidateFileIndices.reserve(snapshot.Files.size());
        for (size_t i = 0; i < snapshot.Files.size(); ++i) {
            candidateFileIndices.push_back(i);
        }
    }

    std::unordered_map<size_t, bool> validatedVectorFields;
    auto validateVectorFieldFile = [&](const CookSnapshotFile& vfFile,
                                       const std::string& sourcePath,
                                       const std::string& fieldOrNode,
                                       const std::vector<std::string>& prov) -> bool {
        const auto fileKey = static_cast<size_t>(&vfFile - snapshot.Files.data());
        if (const auto it = validatedVectorFields.find(fileKey); it != validatedVectorFields.end()) {
            return it->second;
        }
        ParticleVectorFieldData vfData;
        std::string vfErr;
        const bool loaded = ParticleVectorFieldData::LoadFromFile(PathToUtf8(vfFile.AbsolutePath), vfData, &vfErr);
        bool valid = loaded && vfData.IsValid();
        if (valid && (vfData.SizeX > 128u || vfData.SizeY > 128u || vfData.SizeZ > 128u)) {
            valid = false;
            vfErr = "Vector field dimensions (" + std::to_string(vfData.SizeX) + "x" +
                    std::to_string(vfData.SizeY) + "x" + std::to_string(vfData.SizeZ) +
                    ") exceed 128^3 runtime budget";
        }
        if (valid) {
            for (const auto& v : vfData.Vectors) {
                if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                    valid = false;
                    vfErr = "Vector field contains non-finite sample values";
                    break;
                }
            }
        }
        validatedVectorFields[fileKey] = valid;
        if (!valid) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "V003",
                sourcePath, fieldOrNode, vfFile.RelativePath,
                vfErr.empty() ? ("Invalid VectorField payload '" + vfFile.RelativePath + "'") : vfErr,
                prov
            });
        }
        return valid;
    };

    for (const size_t fileIdx : candidateFileIndices) {
        const CookSnapshotFile& file = snapshot.Files[fileIdx];
        const std::string extLower = LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
        const std::string normKey = NormKey(file.RelativePath);
        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);
        const std::filesystem::path ownerDirRel = PathFromUtf8(file.RelativePath).parent_path();

        if (extLower == ".fga" || extLower == ".kitevfield") {
            (void)validateVectorFieldFile(file, file.RelativePath, "VectorField", prov);
            continue;
        }

        const bool isExplicitVfxExt = (extLower == ".vfx" || extLower == ".kitevfx");
        if (!isExplicitVfxExt && extLower != ".kiteasset") {
            continue;
        }

        const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
        if (text.empty()) continue;

        if (!isExplicitVfxExt) {
            const AssetKind kind = AssetDSL::PeekAssetKind(text);
            if (kind == AssetKind::VectorField) {
                (void)validateVectorFieldFile(file, file.RelativePath, "VectorField", prov);
                continue;
            }
            if (kind != AssetKind::ParticleEmitter) {
                continue;
            }
        }

        ParticleEffectDefinition def;
        std::vector<VFXDiagnostic> parseDiags;
        if (!VFXAssetCodec::Deserialize(text, def, &parseDiags)) {
            std::string msg = "Failed parsing VFX asset";
            if (!parseDiags.empty()) msg += ": " + parseDiags.front().Message;
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "V001",
                file.RelativePath, "VFX.Asset", file.RelativePath,
                std::move(msg), prov
            });
            continue;
        }

        // V001: Conservative bounds + aggregate GPU simulation pool VRAM cap
        const bool validBounds = IsValidLocalBounds(def.BoundsMin, def.BoundsMax);
        const glm::vec3 boundsExt = def.BoundsMax - def.BoundsMin;
        if (!validBounds || boundsExt.x <= 1e-5f || boundsExt.y <= 1e-5f || boundsExt.z <= 1e-5f) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "V001",
                file.RelativePath, "Effect.Bounds", file.RelativePath,
                "VFX asset has invalid, inverted, or zero-extent conservative local bounds",
                prov
            });
        }

        uint64_t totalGpuPoolBytes = 0ull;
        uint64_t totalGpuCapacity = 0ull;
        VFXRouteContext routeCtx{};
        routeCtx.GpuSimulationAvailable = true;
        for (const auto& em : def.Emitters) {
            if (!em.Enabled) continue;
            const auto res = VFXRoutePolicy::ResolveEmitter(em, &def, routeCtx);
            if (res.ResolvedRoute == VFXExecutionRoute::GPU) {
                const uint32_t cap = VFXRoutePolicy::ComputeGpuPoolCapacity(em.Config.MaxParticles);
                totalGpuCapacity += cap;
                totalGpuPoolBytes += static_cast<uint64_t>(cap) * 160ull;
                if (em.OutputKind == VFXOutputKind::Ribbon) {
                    const uint32_t nodes = std::clamp(em.Config.Ribbon.MaxNodesPerTrail, 2u, 64u);
                    totalGpuPoolBytes += static_cast<uint64_t>(cap) * static_cast<uint64_t>(nodes) * 48ull;
                }
            }
        }
        if (totalGpuPoolBytes > kVFXGpuPoolBudgetBytes || totalGpuCapacity > kVFXGpuParticleCapacityCap) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                isShippingProfile ? CookGraphDiagnosticSeverity::Error : CookGraphDiagnosticSeverity::Warning,
                "V001",
                file.RelativePath,
                "Effect.GpuPoolBudget",
                file.RelativePath,
                "GPU VFX pool requirement (" + std::to_string(totalGpuPoolBytes / (1024ull * 1024ull)) +
                    " MB, " + std::to_string(totalGpuCapacity) + " particles) exceeds project cap (64 MB / 1M particles)",
                prov
            });
        }

        // V002: SampleCurve / SampleGradient / ExposedParam missing or type-mismatched blackboard bindings
        std::unordered_map<std::string, VFXValueType> paramTypes;
        for (const auto& p : def.ExposedParameters) {
            if (!p.ParamId.empty()) {
                paramTypes[p.ParamId] = p.Type;
            }
        }
        for (const auto& b : def.ParameterBindings) {
            const auto it = paramTypes.find(b.ParamId);
            if (it == paramTypes.end()) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "V002",
                    file.RelativePath, "ParameterBindings." + b.ParamId, b.ParamId,
                    "ParameterBinding references missing ExposedParam '" + b.ParamId + "'",
                    prov
                });
            } else {
                const VFXValueType expected = ExpectedBindableValueType(b.Target);
                if (it->second != expected) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "V002",
                        file.RelativePath, "ParameterBindings." + b.ParamId, b.ParamId,
                        "ExposedParam '" + b.ParamId + "' type mismatches bound target property",
                        prov
                    });
                }
            }
        }
        for (const auto& em : def.Emitters) {
            for (const auto& node : em.VisualGraph.Nodes) {
                const std::string fieldLoc = "Emitter[" + em.Id + "].VisualGraph." + node.NodeId;
                if (node.Kind == VFXGraphNodeKind::ExposedParam) {
                    if (node.ParamId.empty() || paramTypes.find(node.ParamId) == paramTypes.end()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "V002",
                            file.RelativePath, fieldLoc, node.ParamId,
                            "VisualGraph ExposedParam node references missing blackboard ID '" + node.ParamId + "'",
                            prov
                        });
                    }
                } else if (node.Kind == VFXGraphNodeKind::SampleCurve) {
                    if (!node.ParamId.empty()) {
                        const auto it = paramTypes.find(node.ParamId);
                        if (it == paramTypes.end() || it->second != VFXValueType::Curve) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error, "V002",
                                file.RelativePath, fieldLoc, node.ParamId,
                                "SampleCurve references missing or non-Curve blackboard parameter '" + node.ParamId + "'",
                                prov
                            });
                        }
                    } else if (node.CurveValue.Keys.empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "V002",
                            file.RelativePath, fieldLoc, node.NodeId,
                            "SampleCurve node has neither an ExposedParam Curve reference nor curve keys",
                            prov
                        });
                    }
                } else if (node.Kind == VFXGraphNodeKind::SampleGradient) {
                    if (!node.ParamId.empty()) {
                        const auto it = paramTypes.find(node.ParamId);
                        if (it == paramTypes.end() || it->second != VFXValueType::Gradient) {
                            outDiagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error, "V002",
                                file.RelativePath, fieldLoc, node.ParamId,
                                "SampleGradient references missing or non-Gradient blackboard parameter '" + node.ParamId + "'",
                                prov
                            });
                        }
                    } else if (node.GradientValue.ColorStops.empty()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "V002",
                            file.RelativePath, fieldLoc, node.NodeId,
                            "SampleGradient node has neither an ExposedParam Gradient reference nor color stops",
                            prov
                        });
                    }
                }
            }
        }

        // V003 & V004 per-emitter checks
        uint32_t totalParticleLightsBudget = 0u;
        for (const auto& em : def.Emitters) {
            if (!em.Enabled) continue;
            const std::string emPrefix = "Emitter[" + em.Id + "]";

            // V003: VectorField ref & payload validation
            if (em.Config.VectorField.Enabled) {
                if (em.Config.VectorField.VectorFieldPath.empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "V003",
                        file.RelativePath, emPrefix + ".VectorField", "",
                        "Enabled VectorField emitter has empty VectorFieldPath",
                        prov
                    });
                } else {
                    const CookSnapshotFile* vfFile = ResolveSnapshotFile(
                        snapshot, em.Config.VectorField.VectorFieldPath, ownerDirRel);
                    if (!vfFile) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "V003",
                            file.RelativePath, emPrefix + ".VectorField", em.Config.VectorField.VectorFieldPath,
                            "Referenced VectorField asset not found: '" + em.Config.VectorField.VectorFieldPath + "'",
                            prov
                        });
                    } else {
                        (void)validateVectorFieldFile(
                            *vfFile, file.RelativePath, emPrefix + ".VectorField", prov);
                    }
                }
            }

            // V003: MeshSurface reference check
            if (em.Config.Modules.Shape && em.Config.Shape.Type == ParticleEmitterShapeType::MeshSurface) {
                const std::string& meshRef = !em.ShapeMeshRef.empty() ? em.ShapeMeshRef : em.Config.Shape.MeshPath;
                if (meshRef.empty()) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning, "V003",
                        file.RelativePath, emPrefix + ".Shape.MeshPath", "",
                        "MeshSurface emitter has no authored Shape.MeshPath (relies on parent SkeletalMeshComponent or falls back to origin)",
                        prov
                    });
                } else if (!ResolveSnapshotFile(snapshot, meshRef, ownerDirRel)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "V003",
                        file.RelativePath, emPrefix + ".Shape.MeshPath", meshRef,
                        "MeshSurface emitter references missing mesh asset: '" + meshRef + "'",
                        prov
                    });
                }
            }

            // V003: Half/Quarter-Res premultiplied / softness safety
            if (em.Config.OffscreenResolution != VFXOffscreenResolution::Full) {
                const bool unsafeBlend = (em.Config.BlendMode == ParticleBlendMode::Cutout ||
                                          em.Config.BlendMode == ParticleBlendMode::Multiply);
                const bool noSoftnessAlpha = (em.Config.BlendMode == ParticleBlendMode::AlphaBlend &&
                                              em.Config.SoftnessDistance <= 0.0f);
                if (unsafeBlend || noSoftnessAlpha) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning, "V003",
                        file.RelativePath, emPrefix + ".OffscreenResolution", em.Id,
                        "Half/Quarter-Res offscreen compositing requires PremultipliedAlpha/Additive blending or positive SoftnessDistance",
                        prov
                    });
                }
            }

            // V004: ParticleLight budget check
            if (em.Config.ParticleLight.Enabled) {
                if (em.Config.ParticleLight.MaxLightsPerEmitter > kVFXMaxParticleLightsPerEmitter) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Warning, "V004",
                        file.RelativePath, emPrefix + ".ParticleLight.MaxLightsPerEmitter", em.Id,
                        "Emitter MaxLightsPerEmitter (" + std::to_string(em.Config.ParticleLight.MaxLightsPerEmitter) +
                            ") exceeds per-emitter cap (" + std::to_string(kVFXMaxParticleLightsPerEmitter) + ")",
                        prov
                    });
                }
                totalParticleLightsBudget += em.Config.ParticleLight.MaxLightsPerEmitter;
            }
        }

        if (totalParticleLightsBudget > kVFXMaxParticleLightsPerFrame) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "V004",
                file.RelativePath, "Effect.ParticleLightBudget", file.RelativePath,
                "Aggregate ParticleLight cap (" + std::to_string(totalParticleLightsBudget) +
                    ") exceeds per-frame GPU light limit (" + std::to_string(kVFXMaxParticleLightsPerFrame) + ")",
                prov
            });
        }

        // V004: Sub-emitter missing target / cycle detection
        std::vector<std::string> subErrors;
        if (!ValidateSubEmitterGraph(def, subErrors)) {
            for (const auto& err : subErrors) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "V004",
                    file.RelativePath, "Effect.SubEmitters", file.RelativePath,
                    err, prov
                });
            }
        }
    }
}

} // namespace Kite::Detail
