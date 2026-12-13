#include <Kite/CookGraph.hpp>

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialFunction.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialLayer.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Path.hpp>
#include <Kite/Plugin.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/FoliageCooker.hpp>
#include <Kite/FoliageSpeciesAsset.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/WorldRecords.hpp>
#include <Kite/SplineCooker.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/WaterCooker.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/VFXAssetCodec.hpp>

#include <algorithm>
#include <cctype>
#include <deque>
#include <fstream>
#include <functional>
#include <regex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {

        std::string ToLowerAscii(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        std::string Trim(std::string_view sv) {
            const size_t first = sv.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) return {};
            const size_t last = sv.find_last_not_of(" \t\r\n");
            return std::string(sv.substr(first, last - first + 1));
        }

        std::string StripQuotes(std::string s) {
            s = Trim(s);
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
                return s.substr(1, s.size() - 2);
            }
            return s;
        }

        bool IsVirtualOrBuiltinRef(const std::string& ref) {
            return ref.rfind("builtin://", 0) == 0 ||
                   ref.rfind("inline:", 0) == 0 ||
                   ref.rfind("package:", 0) == 0;
        }

        bool IsDynamicRuntimeTargetRef(const std::string& ref) {
            return ref.rfind("rt://", 0) == 0;
        }

        bool IsRawDCCExtension(const std::string& extLower) {
            return extLower == ".fbx" || extLower == ".gltf" || extLower == ".glb" ||
                   extLower == ".obj" || extLower == ".blend";
        }

        bool IsImageExtension(const std::string& extLower) {
            return extLower == ".png" || extLower == ".jpg" || extLower == ".jpeg" ||
                   extLower == ".tga" || extLower == ".bmp" || extLower == ".hdr" ||
                   extLower == ".exr" || extLower == ".dds" || extLower == ".ktx2";
        }

        bool IsAudioExtension(const std::string& extLower) {
            return extLower == ".wav" || extLower == ".ogg" || extLower == ".mp3" ||
                   extLower == ".flac";
        }

        bool NormalizeAssetPath(const std::string& raw,
                                const std::filesystem::path& ownerDirRelativeToAssets,
                                std::string& outRelPath,
                                std::string& outNormKey,
                                std::string& outError) {
            outRelPath.clear();
            outNormKey.clear();
            outError.clear();

            std::string clean = Trim(raw);
            if (clean.empty()) return false;
            for (char& ch : clean) {
                if (ch == '\\') ch = '/';
            }

            if (IsVirtualOrBuiltinRef(clean) || IsDynamicRuntimeTargetRef(clean)) {
                outError = "virtual reference";
                return false;
            }

            const std::filesystem::path rawPath = PathFromUtf8(clean);
            if (rawPath.is_absolute()) {
                outError = "Absolute path escapes project asset root: " + clean;
                return false;
            }

            std::string stripped = clean;
            while (stripped.rfind("./", 0) == 0) stripped.erase(0, 2);
            while (!stripped.empty() && stripped.front() == '/') {
                outError = "Leading '/' path escapes asset root: " + clean;
                return false;
            }

            const std::string lowerPrefix = ToLowerAscii(stripped);
            if (lowerPrefix.rfind("assets/", 0) == 0) {
                stripped.erase(0, 7);
            }

            std::filesystem::path combined;
            if (stripped.rfind("..", 0) == 0 && !ownerDirRelativeToAssets.empty()) {
                combined = (ownerDirRelativeToAssets / PathFromUtf8(stripped)).lexically_normal();
            } else {
                combined = PathFromUtf8(stripped).lexically_normal();
            }

            const std::string combinedGeneric = PathToUtf8(combined);
            if (combined.is_absolute() || combinedGeneric == ".." || combinedGeneric.rfind("../", 0) == 0) {
                outError = "Relative path escapes asset root: " + clean;
                return false;
            }

            outRelPath = combinedGeneric;
            outNormKey = ToLowerAscii(outRelPath);
            return !outNormKey.empty();
        }

        std::string StripCppComments(const std::string& src) {
            std::string out;
            out.reserve(src.size());
            bool inLine = false;
            bool inBlock = false;
            bool inString = false;
            for (size_t i = 0; i < src.size(); ++i) {
                const char c = src[i];
                const char next = (i + 1 < src.size()) ? src[i + 1] : '\0';
                if (inLine) {
                    if (c == '\n') {
                        inLine = false;
                        out.push_back(c);
                    }
                } else if (inBlock) {
                    if (c == '*' && next == '/') {
                        inBlock = false;
                        ++i;
                    } else if (c == '\n') {
                        out.push_back(c);
                    }
                } else if (inString) {
                    out.push_back(c);
                    if (c == '\\' && i + 1 < src.size()) {
                        out.push_back(src[++i]);
                    } else if (c == '"') {
                        inString = false;
                    }
                } else {
                    if (c == '/' && next == '/') {
                        inLine = true;
                        ++i;
                    } else if (c == '/' && next == '*') {
                        inBlock = true;
                        ++i;
                    } else {
                        if (c == '"') inString = true;
                        out.push_back(c);
                    }
                }
            }
            return out;
        }

        void ScanScriptSymbolsInDirectory(const std::filesystem::path& scriptDir, std::set<std::string>& outSymbols) {
            std::error_code ec;
            if (scriptDir.empty() || !std::filesystem::is_directory(scriptDir, ec)) return;
            static const std::regex regRegex(R"(KITE_REGISTER_SCRIPT\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\))");
            for (std::filesystem::recursive_directory_iterator it(scriptDir, ec), end; it != end && !ec; it.increment(ec)) {
                if (!it->is_regular_file()) continue;
                const std::string ext = ToLowerAscii(PathToUtf8(it->path().extension()));
                if (ext != ".h" && ext != ".hpp" && ext != ".cpp") continue;
                const std::string raw = FileSystem::ReadTextFile(it->path());
                if (raw.empty()) continue;
                const std::string clean = StripCppComments(raw);
                for (std::sregex_iterator sit(clean.begin(), clean.end(), regRegex), send; sit != send; ++sit) {
                    outSymbols.insert((*sit)[1].str());
                }
            }
        }

        CookTargetKind InferTargetKindFromSnapshotOrPath(const std::string& relPath, const CookSnapshot* snapshot) {
            const std::filesystem::path p = PathFromUtf8(relPath);
            const std::string ext = ToLowerAscii(PathToUtf8(p.extension()));
            if (ext == ".kitescene") return CookTargetKind::Scene;
            if (ext == ".kitebin") return CookTargetKind::Mesh;
            if (ext == ".kitephys") return CookTargetKind::CookedPhysicsShape;
            if (ext == ".kitenav") return CookTargetKind::NavMesh;
            if (ext == ".skelgeom") return CookTargetKind::SkeletalGeometry;
            if (ext == ".hlsl" || ext == ".hlsli") return CookTargetKind::Shader;
            if (ext == ".ttf" || ext == ".otf") return CookTargetKind::Font;
            if (ext == ".fga") return CookTargetKind::VectorField;
            if (IsRawDCCExtension(ext)) return CookTargetKind::RawImportSource;
            if (IsAudioExtension(ext)) return CookTargetKind::Audio;
            if (IsImageExtension(ext) || ext == ".ies" || ext == ".cube") return CookTargetKind::Texture;

            if (ext == ".kiteasset" && snapshot) {
                const std::string norm = ToLowerAscii(relPath);
                if (const auto it = snapshot->FileIndexByKey.find(norm); it != snapshot->FileIndexByKey.end()) {
                    const AssetKind k = AssetDSL::PeekAssetKindFromFile(snapshot->Files[it->second].AbsolutePath);
                    switch (k) {
                        case AssetKind::Prefab: return CookTargetKind::Prefab;
                        case AssetKind::Material: return CookTargetKind::Material;
                        case AssetKind::MaterialInstance: return CookTargetKind::MaterialInstance;
                        case AssetKind::MaterialFunction: return CookTargetKind::MaterialFunction;
                        case AssetKind::MaterialParameterCollection: return CookTargetKind::MaterialParameterCollection;
                        case AssetKind::MaterialLayer: return CookTargetKind::MaterialLayer;
                        case AssetKind::MaterialLayerBlend: return CookTargetKind::MaterialLayerBlend;
                        case AssetKind::Texture: return CookTargetKind::TextureDescriptor;
                        case AssetKind::Canvas: return CookTargetKind::Canvas;
                        case AssetKind::Skeleton: return CookTargetKind::Skeleton;
                        case AssetKind::SkeletalMesh: return CookTargetKind::SkeletalMesh;
                        case AssetKind::AnimationClip: return CookTargetKind::AnimationClip;
                        case AssetKind::AnimatorController: return CookTargetKind::AnimatorController;
                        case AssetKind::AnimationRetargetProfile: return CookTargetKind::AnimationRetargetProfile;
                        case AssetKind::PoseSearchDatabase: return CookTargetKind::PoseSearchDatabase;
                        case AssetKind::ParticleEmitter: return CookTargetKind::ParticleEmitter;
                        case AssetKind::VectorField: return CookTargetKind::VectorField;
                        case AssetKind::Mesh: return CookTargetKind::Mesh;
                        case AssetKind::PhysicsMaterial: return CookTargetKind::PhysicsMaterial;
                        case AssetKind::PhysicsRagdoll: return CookTargetKind::PhysicsRagdoll;
                        case AssetKind::NavMesh: return CookTargetKind::NavMesh;
                        default: break;
                    }
                }
            }
            return CookTargetKind::Unknown;
        }

        const char* UsageTagToString(TextureUsageTag tag) {
            switch (tag) {
                case TextureUsageTag::Color_sRGB: return "Color_sRGB";
                case TextureUsageTag::NormalMap: return "NormalMap";
                case TextureUsageTag::Data_Linear: return "Data_Linear";
                case TextureUsageTag::HDR: return "HDR";
                case TextureUsageTag::IES_LUT: return "IES_LUT";
                case TextureUsageTag::ColorLUT_3D: return "ColorLUT_3D";
                default: return "None";
            }
        }

        TextureUsageTag UsageFromDescriptorType(const std::string& typeStr) {
            if (typeStr == "NormalMap") return TextureUsageTag::NormalMap;
            if (typeStr == "Data") return TextureUsageTag::Data_Linear;
            if (typeStr == "CubemapHDR") return TextureUsageTag::HDR;
            return TextureUsageTag::Color_sRGB;
        }

        TextureUsageTag UsageFromMaterialColorSpace(const std::string& cs) {
            const std::string lower = ToLowerAscii(cs);
            if (lower == "normal") return TextureUsageTag::NormalMap;
            if (lower == "linear" || lower == "data") return TextureUsageTag::Data_Linear;
            if (lower == "hdr") return TextureUsageTag::HDR;
            return TextureUsageTag::Color_sRGB;
        }

        std::vector<std::string> ParseStringListValue(const std::string& val) {
            std::vector<std::string> out;
            std::string trimmed = Trim(val);
            if (trimmed.size() >= 2 && trimmed.front() == '[' && trimmed.back() == ']') {
                trimmed = trimmed.substr(1, trimmed.size() - 2);
            }
            std::stringstream ss(trimmed);
            std::string item;
            while (std::getline(ss, item, ',')) {
                item = StripQuotes(item);
                if (!item.empty()) out.push_back(std::move(item));
            }
            return out;
        }

        struct GraphBuildState {
            struct DecalMaterialUsage {
                std::string SourcePath;
                std::string FieldOrNode;
                std::string NormTargetKey;
            };
            struct CachedMaterialDecalCheck {
                bool ParsedValid = false;
                DecalMaterialEligibility Eligibility;
            };

            const CookSnapshot& Snapshot;
            const CookGraphBuildOptions& Options;
            CookGraph& Graph;

            std::unordered_set<std::string> RuntimeEnqueuedKeys;
            std::unordered_set<std::string> RuntimeVisitedKeys;
            std::unordered_set<std::string> EditorOnlySeenKeys;
            std::unordered_set<std::string> EditorOnlyEnqueuedKeys;
            std::unordered_set<std::string> EditorOnlyVisitedKeys;
            std::unordered_set<std::string> ReferencedScripts;
            std::deque<std::string> Queue;
            std::deque<std::string> EditorOnlyQueue;
            bool VisitingEditorOnly = false;
            std::vector<DecalMaterialUsage> DecalMaterialUsages;
            std::unordered_map<std::string, CachedMaterialDecalCheck> MaterialDecalChecks;

            void AddDiagnostic(CookGraphDiagnosticSeverity sev,
                               std::string code,
                               std::string srcPath,
                               std::string fieldOrNode,
                               std::string targetPath,
                               std::string message,
                               const std::vector<std::string>& provenance) {
                if (VisitingEditorOnly) return;
                CookGraphDiagnostic d;
                d.Severity = sev;
                d.Code = std::move(code);
                d.SourcePath = std::move(srcPath);
                d.FieldOrNode = std::move(fieldOrNode);
                d.TargetPath = std::move(targetPath);
                d.Message = std::move(message);
                d.ProvenanceChain = provenance;
                Graph.Diagnostics.push_back(std::move(d));
            }

            std::vector<std::string> GetProvenance(const std::string& normKey) const {
                if (const auto it = Graph.ProvenanceByAsset.find(normKey); it != Graph.ProvenanceByAsset.end()) {
                    return it->second;
                }
                return {};
            }

            void RecordTextureUsage(const std::string& rawTargetKey,
                                    TextureUsageTag tag,
                                    bool viaDescriptor,
                                    const std::string& descriptorPath,
                                    const std::string& srcPath,
                                    const std::string& fieldOrNode,
                                    const std::vector<std::string>& provenance) {
                if (rawTargetKey.empty() || tag == TextureUsageTag::None) return;
                TextureUsageRecord rec;
                rec.RawTextureKey = rawTargetKey;
                rec.Usage = tag;
                rec.ViaDescriptor = viaDescriptor;
                rec.DescriptorPath = descriptorPath;
                rec.SourcePath = srcPath;
                rec.FieldOrNode = fieldOrNode;
                rec.ProvenanceChain = provenance;
                Graph.TextureUsagesByRawPath[rawTargetKey].push_back(std::move(rec));
            }

            void RecordPhysicsShapeUsage(const std::string& rawMeshRef,
                                         const std::filesystem::path& sourceDirRel,
                                         const std::string& shapeKindTag,
                                         const std::string& srcPath,
                                         const std::string& entityLabel,
                                         bool isEditorOnly) {
                if (isEditorOnly || rawMeshRef.empty()) return;
                if (shapeKindTag != "Mesh" && shapeKindTag != "ConvexHull") return;
                const std::string trimmed = StripQuotes(rawMeshRef);
                if (trimmed.empty() || IsVirtualOrBuiltinRef(trimmed) || IsDynamicRuntimeTargetRef(trimmed)) return;
                std::string relPath, normKey, normErr;
                if (!NormalizeAssetPath(trimmed, sourceDirRel, relPath, normKey, normErr)) return;
                Graph.RuntimePhysicsShapeUsages.push_back(PhysicsShapeUsageRecord{
                    normKey, shapeKindTag, srcPath, entityLabel
                });
            }

            void EmitPhysicsMaterialUUIDValEdge(UUID sourceUUID,
                                                const std::string& sourcePath,
                                                const std::filesystem::path& sourceDirRel,
                                                const std::string& fieldOrNode,
                                                u64 idVal,
                                                AssetEdgeRequirement req) {
                if (idVal == 0ull) return;
                if (const auto* targetFile = FindSnapshotFileByUUID(UUID(idVal))) {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, fieldOrNode,
                                      targetFile->RelativePath, CookTargetKind::PhysicsMaterial, req);
                }
            }

            void EmitPhysicsMaterialUUIDEdge(UUID sourceUUID,
                                             const std::string& sourcePath,
                                             const std::filesystem::path& sourceDirRel,
                                             const std::string& fieldOrNode,
                                             const std::string& rawUUIDStr,
                                             AssetEdgeRequirement req) {
                const std::string trimmed = StripQuotes(rawUUIDStr);
                if (trimmed.empty()) return;
                u64 idVal = 0;
                try {
                    idVal = std::stoull(trimmed);
                } catch (...) {
                    return;
                }
                EmitPhysicsMaterialUUIDValEdge(sourceUUID, sourcePath, sourceDirRel, fieldOrNode, idVal, req);
            }

            const CookSnapshotFile* FindSnapshotFile(const std::string& normKey) const {
                const auto it = Snapshot.FileIndexByKey.find(normKey);
                if (it == Snapshot.FileIndexByKey.end()) return nullptr;
                return &Snapshot.Files[it->second];
            }

            const CookSnapshotFile* FindSnapshotFileByUUID(UUID id) const {
                const u64 raw = static_cast<u64>(id);
                if (raw == 0) return nullptr;
                const auto it = Snapshot.FileIndexByUUID.find(raw);
                if (it == Snapshot.FileIndexByUUID.end()) return nullptr;
                return &Snapshot.Files[it->second];
            }

            std::string EmitReferenceEdge(UUID sourceUUID,
                                          const std::string& sourcePath,
                                          const std::filesystem::path& sourceDirRel,
                                          const std::string& fieldOrNode,
                                          const std::string& rawTarget,
                                          CookTargetKind hintKind,
                                          AssetEdgeRequirement req,
                                          TextureUsageTag texUsage = TextureUsageTag::None,
                                          bool viaDescriptor = false,
                                          const std::string& descriptorPath = {}) {
                const std::string trimmed = StripQuotes(rawTarget);
                if (trimmed.empty() || IsVirtualOrBuiltinRef(trimmed)) return {};

                const auto srcProv = GetProvenance(ToLowerAscii(sourcePath));

                if (IsDynamicRuntimeTargetRef(trimmed)) {
                    TypedAssetEdge edge;
                    edge.SourceUUID = sourceUUID;
                    edge.SourcePath = sourcePath;
                    edge.SourceFieldOrNode = fieldOrNode;
                    edge.TargetPath = trimmed;
                    edge.TargetKind = hintKind;
                    edge.Requirement = AssetEdgeRequirement::DynamicRuntimeTarget;
                    edge.TextureUsage = texUsage;
                    edge.ViaDescriptor = viaDescriptor;
                    Graph.Edges.push_back(std::move(edge));
                    return {};
                }

                std::string relPath, normKey, normErr;
                if (!NormalizeAssetPath(trimmed, sourceDirRel, relPath, normKey, normErr)) {
                    if (!normErr.empty() && normErr != "virtual reference") {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                                      sourcePath, fieldOrNode, trimmed, normErr, srcProv);
                    }
                    return {};
                }

                if (VisitingEditorOnly) {
                    req = AssetEdgeRequirement::EditorOnly;
                }
                if (req == AssetEdgeRequirement::EditorOnly) {
                    EditorOnlySeenKeys.insert(normKey);
                    if (!RuntimeVisitedKeys.contains(normKey) && EditorOnlyEnqueuedKeys.insert(normKey).second) {
                        EditorOnlyQueue.push_back(normKey);
                    }
                    TypedAssetEdge edge;
                    edge.SourceUUID = sourceUUID;
                    edge.SourcePath = sourcePath;
                    edge.SourceFieldOrNode = fieldOrNode;
                    edge.TargetPath = relPath;
                    edge.TargetKind = (hintKind == CookTargetKind::Unknown)
                        ? InferTargetKindFromSnapshotOrPath(relPath, &Snapshot) : hintKind;
                    edge.Requirement = AssetEdgeRequirement::EditorOnly;
                    edge.TextureUsage = texUsage;
                    edge.ViaDescriptor = viaDescriptor;
                    if (const auto* f = FindSnapshotFile(normKey)) edge.TargetUUID = f->EmbeddedUUID;
                    Graph.Edges.push_back(std::move(edge));
                    return normKey;
                }

                const auto* targetFile = FindSnapshotFile(normKey);
                CookTargetKind actualKind = InferTargetKindFromSnapshotOrPath(relPath, &Snapshot);
                if (actualKind == CookTargetKind::Unknown) actualKind = hintKind;

                if (actualKind == CookTargetKind::RawImportSource ||
                    IsRawDCCExtension(ToLowerAscii(PathToUtf8(PathFromUtf8(relPath).extension())))) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_RAW_DCC_LEAK",
                                  sourcePath, fieldOrNode, relPath,
                                  "Runtime reference targets raw authoring DCC source '" + relPath + "'",
                                  srcProv);
                }
                if (actualKind == CookTargetKind::AnimationRetargetProfile) {
                    bool allowRuntime = false;
                    if (targetFile) {
                        AnimationRetargetProfileDefinition rtProf;
                        if (AnimationAssetCodec::LoadRetargetProfile(PathToUtf8(targetFile->AbsolutePath), rtProf)) {
                            allowRuntime = rtProf.AllowRuntimeRetarget;
                        }
                    }
                    if (!allowRuntime) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_EDITOR_ONLY_LEAK",
                                      sourcePath, fieldOrNode, relPath,
                                      "Runtime reference targets EditorOnly AnimationRetargetProfile '" + relPath + "'",
                                      srcProv);
                    }
                }

                TypedAssetEdge edge;
                edge.SourceUUID = sourceUUID;
                edge.SourcePath = sourcePath;
                edge.SourceFieldOrNode = fieldOrNode;
                edge.TargetUUID = targetFile ? targetFile->EmbeddedUUID : UUID(0);
                edge.TargetPath = targetFile ? targetFile->RelativePath : relPath;
                edge.TargetKind = actualKind;
                edge.Requirement = req;
                edge.TextureUsage = texUsage;
                edge.ViaDescriptor = viaDescriptor;
                Graph.Edges.push_back(std::move(edge));

                if (!targetFile) {
                    if (req == AssetEdgeRequirement::RequiredRuntime) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_MISSING_REQUIRED",
                                      sourcePath, fieldOrNode, relPath,
                                      "Missing required runtime asset '" + relPath + "'",
                                      srcProv);
                    }
                    return {};
                }

                if (texUsage != TextureUsageTag::None &&
                    (actualKind == CookTargetKind::Texture || actualKind == CookTargetKind::Unknown)) {
                    RecordTextureUsage(normKey, texUsage, viaDescriptor, descriptorPath, sourcePath, fieldOrNode, srcProv);
                }

                if (RuntimeEnqueuedKeys.insert(normKey).second) {
                    auto nextProv = srcProv;
                    nextProv.push_back(targetFile->RelativePath);
                    Graph.ProvenanceByAsset.emplace(normKey, std::move(nextProv));
                    Queue.push_back(normKey);
                }
                return normKey;
            }

            void EmitScriptSymbol(const std::string& sourcePath,
                                  const std::string& fieldOrNode,
                                  const std::string& symbol) {
                const std::string clean = Trim(symbol);
                if (clean.empty()) return;
                ReferencedScripts.insert(clean);

                TypedAssetEdge edge;
                edge.SourcePath = sourcePath;
                edge.SourceFieldOrNode = fieldOrNode;
                edge.TargetPath = clean;
                edge.TargetKind = CookTargetKind::ScriptSymbol;
                edge.Requirement = AssetEdgeRequirement::RequiredRuntime;
                Graph.Edges.push_back(std::move(edge));

                if (Options.ValidateScriptSymbols) {
                    const bool known = Snapshot.DiscoveredScriptSymbols.contains(clean) ||
                                       Options.KnownRuntimeScriptSymbols.contains(clean);
                    if (!known) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_MISSING_SCRIPT_SYMBOL",
                                      sourcePath, fieldOrNode, clean,
                                      "ScriptStackComponent references unregistered/missing script '" + clean + "'",
                                      GetProvenance(ToLowerAscii(sourcePath)));
                    }
                }
            }

            void TraverseInlineVFX(const std::string& sourcePath,
                                   const std::filesystem::path& sourceDirRel,
                                   const std::string& fieldOrNode,
                                   const std::string& dslText,
                                   bool isEditorOnlySubtree) {
                if (dslText.empty()) return;
                ParticleEffectDefinition def;
                std::vector<VFXDiagnostic> diags;
                if (!VFXAssetCodec::Deserialize(dslText, def, &diags)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_VFX_INLINE",
                                  sourcePath, fieldOrNode, sourcePath,
                                  diags.empty() ? "Invalid inline VFXComponent definition" : diags.front().Message,
                                  GetProvenance(ToLowerAscii(sourcePath)));
                    return;
                }
                for (const auto& dep : VFXAssetCodec::EnumerateVFXDependencies(def)) {
                    const bool depEditorOnly = isEditorOnlySubtree || (dep.Role == VFXDependencyRole::EditorOnly);
                    const AssetEdgeRequirement req = depEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime;
                    CookTargetKind k = CookTargetKind::Unknown;
                    TextureUsageTag tag = TextureUsageTag::None;
                    if (dep.Kind == VFXDependencyKind::Texture) { k = CookTargetKind::Texture; tag = TextureUsageTag::Color_sRGB; }
                    else if (dep.Kind == VFXDependencyKind::NormalMap) { k = CookTargetKind::Texture; tag = TextureUsageTag::NormalMap; }
                    else if (dep.Kind == VFXDependencyKind::FlowMap) { k = CookTargetKind::Texture; tag = TextureUsageTag::Data_Linear; }
                    else if (dep.Kind == VFXDependencyKind::Material) k = CookTargetKind::Material;
                    else if (dep.Kind == VFXDependencyKind::MeshSurfaceGeometry || dep.Kind == VFXDependencyKind::RenderedMesh) k = CookTargetKind::Mesh;
                    else if (dep.Kind == VFXDependencyKind::VectorField) k = CookTargetKind::VectorField;
                    else if (dep.Kind == VFXDependencyKind::ChildEffect) k = CookTargetKind::ParticleEmitter;
                    EmitReferenceEdge(UUID(0), sourcePath, sourceDirRel, fieldOrNode + "." + dep.EmitterId, dep.Path, k, req, tag);
                }
            }

            // Extracts dependencies from either a scene passive section lines or prefab component property tree
            void TraverseComponentSectionLines(UUID sourceUUID,
                                               const std::string& sourcePath,
                                               const std::filesystem::path& sourceDirRel,
                                               const std::string& entityLabel,
                                               const std::string& sectionName,
                                               const std::vector<std::string>& lines,
                                               bool isEditorOnly) {
                const AssetEdgeRequirement req = isEditorOnly
                    ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime;
                const std::string nodePrefix = entityLabel + "." + sectionName;

                auto getKV = [](const std::string& line, std::string& outKey, std::string& outVal) -> bool {
                    std::string trimmed = Trim(line);
                    if (trimmed.empty() || trimmed[0] == '#') return false;
                    if (trimmed.rfind("- ", 0) == 0) trimmed = Trim(trimmed.substr(2));
                    const size_t colon = trimmed.find(':');
                    if (colon == std::string::npos) return false;
                    outKey = Trim(trimmed.substr(0, colon));
                    outVal = StripQuotes(trimmed.substr(colon + 1));
                    return !outKey.empty();
                };

                if (sectionName == "MeshInstance3D") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && (k == "AssetPath" || k == "MeshPath") && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::Mesh, req);
                        }
                    }
                } else if (sectionName == "MaterialComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (!getKV(l, k, v) || v.empty()) continue;
                        if (k == "AssetPath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", v, CookTargetKind::Material, req);
                        } else if (k == "AlbedoPath" || k == "EmissivePath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::Texture, req, TextureUsageTag::Color_sRGB);
                        } else if (k == "NormalPath" || k == "DetailNormalPath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::Texture, req, TextureUsageTag::NormalMap);
                        } else if (k == "RoughnessPath" || k == "MetallicPath" || k == "AOPath" || k == "ORMPath" ||
                                   k == "ClearcoatPath" || k == "AnisotropyFlowPath" || k == "DetailMaskPath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::Texture, req, TextureUsageTag::Data_Linear);
                        } else if (k == "CustomShaderPath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".CustomShaderPath", v, CookTargetKind::Shader, req);
                        }
                    }
                } else if (sectionName == "SkyboxComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "HDRPath" && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".HDRPath", v, CookTargetKind::Texture, req, TextureUsageTag::HDR);
                        }
                    }
                } else if (sectionName == "DirectionalLightComponent" || sectionName == "PointLightComponent" ||
                           sectionName == "SpotLightComponent" || sectionName == "RectLightComponent") {
                    const AssetEdgeRequirement optLightReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (!getKV(l, k, v) || v.empty()) continue;
                        if (k == "IESProfilePath" && (sectionName == "PointLightComponent" || sectionName == "SpotLightComponent")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".IESProfilePath",
                                              v, CookTargetKind::Texture, optLightReq, TextureUsageTag::IES_LUT);
                        } else if (k == "CookieTexturePath" && (sectionName == "DirectionalLightComponent" ||
                                   sectionName == "SpotLightComponent" || sectionName == "RectLightComponent")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".CookieTexturePath",
                                              v, CookTargetKind::Texture, optLightReq, TextureUsageTag::Color_sRGB);
                        }
                    }
                } else if (sectionName == "ReflectionProbeComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "CubemapPath" && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".CubemapPath", v, CookTargetKind::Texture, req, TextureUsageTag::HDR);
                        }
                    }
                } else if (sectionName == "DecalVolumeComponent") {
                    bool decalEditorOnly = false;
                    std::string matPath;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (!getKV(l, k, v)) continue;
                        if (k == "EditorOnly") {
                            const std::string lower = ToLowerAscii(v);
                            decalEditorOnly = (lower == "true" || lower == "1");
                        } else if (k == "MaterialPath" && !v.empty()) {
                            matPath = v;
                        }
                    }
                    if (!matPath.empty()) {
                        const AssetEdgeRequirement decalReq = (isEditorOnly || decalEditorOnly || VisitingEditorOnly)
                            ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime;
                        const std::string normKey = EmitReferenceEdge(
                            sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".MaterialPath", matPath,
                            CookTargetKind::Material, decalReq);
                        if (decalReq == AssetEdgeRequirement::RequiredRuntime && !normKey.empty()) {
                            DecalMaterialUsages.push_back({ sourcePath, nodePrefix + ".MaterialPath", normKey });
                        }
                    }
                } else if (sectionName == "AudioSourceComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "AssetPath" && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", v, CookTargetKind::Audio, req);
                        }
                    }
                } else if (sectionName == "SkeletalMeshComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (!getKV(l, k, v) || v.empty()) continue;
                        if (k == "AssetPath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", v, CookTargetKind::SkeletalMesh, req);
                        } else if (k == "SkeletonPath") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".SkeletonPath", v, CookTargetKind::Skeleton, req);
                        } else if (k == "MaterialOverride") {
                            const size_t sep = v.find_first_of(" \t");
                            if (sep != std::string::npos) {
                                const std::string matRef = StripQuotes(v.substr(sep + 1));
                                EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".MaterialOverride", matRef, CookTargetKind::Material, req);
                            }
                        }
                    }
                } else if (sectionName == "AnimatorComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "ControllerPath" && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".ControllerPath", v, CookTargetKind::AnimatorController, req);
                        }
                    }
                } else if (sectionName == "UICanvasComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "AssetPath" && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", v, CookTargetKind::Canvas, req);
                        }
                    }
                } else if (sectionName == "ScriptStackComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "ScriptName" && !v.empty() && !isEditorOnly) {
                            EmitScriptSymbol(sourcePath, nodePrefix + ".ScriptName", v);
                        }
                    }
                } else if (sectionName == "CharacterVFXComponent") {
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && (k == "FootstepEffectRef" || k == "FootstepEffectPath" ||
                                                k == "LandingEffectRef" || k == "LandingEffectPath") && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::ParticleEmitter, req);
                        }
                    }
                } else if (sectionName == "VFXComponent") {
                    bool isInlineMode = false;
                    std::string inlineDsl;
                    bool capturingInline = false;
                    for (const auto& l : lines) {
                        if (capturingInline) {
                            inlineDsl += l + "\n";
                            continue;
                        }
                        std::string k, v;
                        if (!getKV(l, k, v)) continue;
                        if (k == "BindingMode") {
                            isInlineMode = (ToLowerAscii(v) == "inline");
                        } else if ((k == "EffectRef" || k == "AssetPath") && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::ParticleEmitter, req);
                        } else if (k == "MaterialOverride") {
                            const size_t sep = v.find_first_of(" \t");
                            if (sep != std::string::npos) {
                                const std::string matRef = StripQuotes(v.substr(sep + 1));
                                EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".MaterialOverride", matRef, CookTargetKind::Material, req);
                            }
                        } else if (k == "InlineDefinition" || k == "InlineEffectDSL") {
                            if (v == "|") {
                                capturingInline = true;
                            } else if (!v.empty()) {
                                inlineDsl = v;
                            }
                        }
                    }
                    if (isInlineMode && !inlineDsl.empty()) {
                        TraverseInlineVFX(sourcePath, sourceDirRel, nodePrefix + ".InlineDefinition", inlineDsl, isEditorOnly);
                    }
                } else if (sectionName == "CollisionShape3D" || sectionName == "CollisionShape" ||
                           sectionName == "CompoundCollider3D" || sectionName == "RagdollComponent") {
                    auto matchSuffix = [](const std::string& key, std::string_view suffix) {
                        if (key == suffix) return true;
                        if (key.size() > suffix.size()) {
                            const char sep = key[key.size() - suffix.size() - 1];
                            return (sep == '.' || sep == '_') &&
                                   key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0;
                        }
                        return false;
                    };
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (!getKV(l, k, v) || v.empty()) continue;
                        const AssetEdgeRequirement matReq = isEditorOnly
                            ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                        if (matchSuffix(k, "PhysicsMaterialPath")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::PhysicsMaterial, matReq);
                        } else if (matchSuffix(k, "PhysicsMaterialAsset")) {
                            EmitPhysicsMaterialUUIDEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, matReq);
                        } else if (matchSuffix(k, "CookedShapePath")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::CookedPhysicsShape, req);
                        } else if (sectionName == "RagdollComponent" && (k == "AssetPath" || k == "RagdollAssetPath")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v, CookTargetKind::PhysicsRagdoll, req);
                        }
                    }
                } else if (sectionName == "NavMeshVolumeComponent") {
                    const AssetEdgeRequirement navReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "BakedAssetPath" && !v.empty()) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".BakedAssetPath", v, CookTargetKind::NavMesh, navReq);
                        }
                    }
                } else if (sectionName == kTerrainPluginPassiveSection) {
                    const AssetEdgeRequirement terrainReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    std::string payloadText;
                    ParsedPassiveTerrainV2 parsed{};
                    if (!payloadHex.empty() &&
                        TerrainCooker::HexDecode(payloadHex, payloadText) &&
                        TerrainCooker::ParsePassiveTerrainV2Payload(payloadText, parsed) &&
                        !parsed.IsLegacyV1) {
                        std::string dataNormKey;
                        if (!parsed.DataPath.empty()) {
                            dataNormKey = EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".DataPath", parsed.DataPath,
                                CookTargetKind::Unknown, terrainReq);
                        }
                        if (!parsed.MaterialPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".MaterialPath", parsed.MaterialPath,
                                CookTargetKind::Material, terrainReq);
                        }
                        auto emitLayerEdges = [&](uint64_t ownerUUID,
                                                  const std::string& ownerPath,
                                                  const std::filesystem::path& ownerDir,
                                                  const std::vector<CookedTerrainLayerInfo>& layers,
                                                  const std::string& fieldBase) {
                            for (size_t li = 0; li < layers.size(); ++li) {
                                const auto& l = layers[li];
                                const std::string lp = fieldBase + ".Layers[" + std::to_string(li) + "]";
                                if (!l.MaterialPath.empty()) {
                                    EmitReferenceEdge(ownerUUID, ownerPath, ownerDir, lp + ".MaterialPath",
                                                      l.MaterialPath, CookTargetKind::Material, terrainReq);
                                }
                                if (!l.AlbedoPath.empty()) {
                                    EmitReferenceEdge(ownerUUID, ownerPath, ownerDir, lp + ".AlbedoPath",
                                                      l.AlbedoPath, CookTargetKind::Texture, terrainReq, TextureUsageTag::Color_sRGB);
                                }
                                if (!l.NormalPath.empty()) {
                                    EmitReferenceEdge(ownerUUID, ownerPath, ownerDir, lp + ".NormalPath",
                                                      l.NormalPath, CookTargetKind::Texture, terrainReq, TextureUsageTag::NormalMap);
                                }
                                if (!l.ORMPath.empty()) {
                                    EmitReferenceEdge(ownerUUID, ownerPath, ownerDir, lp + ".ORMPath",
                                                      l.ORMPath, CookTargetKind::Texture, terrainReq, TextureUsageTag::Data_Linear);
                                }
                                if (!l.HeightPath.empty()) {
                                    EmitReferenceEdge(ownerUUID, ownerPath, ownerDir, lp + ".HeightPath",
                                                      l.HeightPath, CookTargetKind::Texture, terrainReq, TextureUsageTag::Data_Linear);
                                }
                                if (!l.DetailNormalPath.empty()) {
                                    EmitReferenceEdge(ownerUUID, ownerPath, ownerDir, lp + ".DetailNormalPath",
                                                      l.DetailNormalPath, CookTargetKind::Texture, terrainReq, TextureUsageTag::NormalMap);
                                }
                            }
                        };
                        emitLayerEdges(sourceUUID, sourcePath, sourceDirRel, parsed.Layers, nodePrefix);
                        if (!dataNormKey.empty()) {
                            if (const auto* ktdcFile = FindSnapshotFile(dataNormKey)) {
                                const auto bytes = FileSystem::ReadBinaryFile(ktdcFile->AbsolutePath);
                                ParsedTerrainKtdc ktdc{};
                                if (!bytes.empty() && TerrainCooker::ParseKtdcTerrain(bytes, ktdc, nullptr)) {
                                    if (!ktdc.MaterialPath.empty()) {
                                        EmitReferenceEdge(
                                            ktdcFile->EmbeddedUUID, ktdcFile->RelativePath,
                                            PathFromUtf8(ktdcFile->RelativePath).parent_path(),
                                            "TerrainKTDC.MaterialPath", ktdc.MaterialPath,
                                            CookTargetKind::Material, terrainReq);
                                    }
                                    emitLayerEdges(
                                        ktdcFile->EmbeddedUUID, ktdcFile->RelativePath,
                                        PathFromUtf8(ktdcFile->RelativePath).parent_path(),
                                        ktdc.Layers, "TerrainKTDC");
                                }
                            }
                        }
                    }
                } else if (sectionName == kSplinePluginPassiveSection) {
                    const AssetEdgeRequirement splineReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    std::string payloadText;
                    ParsedPassiveSpline parsed{};
                    if (!payloadHex.empty() &&
                        TerrainCooker::HexDecode(payloadHex, payloadText) &&
                        SplineCooker::ParsePassiveSplinePayload(payloadText, parsed)) {
                        if (!parsed.MaterialPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".MaterialPath", parsed.MaterialPath,
                                CookTargetKind::Material, splineReq);
                        }
                        if (!parsed.DeformerMeshPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".DeformerMeshPath", parsed.DeformerMeshPath,
                                CookTargetKind::Mesh, splineReq);
                        }
                        if (!parsed.DeformerMaterialPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".DeformerMaterialPath", parsed.DeformerMaterialPath,
                                CookTargetKind::Material, splineReq);
                        }
                        if (!parsed.DeformerStartCapMeshPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".DeformerStartCapMeshPath", parsed.DeformerStartCapMeshPath,
                                CookTargetKind::Mesh, splineReq);
                        }
                        if (!parsed.DeformerEndCapMeshPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".DeformerEndCapMeshPath", parsed.DeformerEndCapMeshPath,
                                CookTargetKind::Mesh, splineReq);
                        }
                        for (size_t slotIdx = 0u; slotIdx < parsed.MaterialSlots.size(); ++slotIdx) {
                            if (!parsed.MaterialSlots[slotIdx].empty()) {
                                EmitReferenceEdge(
                                    sourceUUID, sourcePath, sourceDirRel,
                                    nodePrefix + ".MaterialSlots[" + std::to_string(slotIdx) + "]",
                                    parsed.MaterialSlots[slotIdx],
                                    CookTargetKind::Material, splineReq);
                            }
                        }
                    }
                } else if (sectionName == kSplineJunctionPassiveSection) {
                    const AssetEdgeRequirement juncReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex, payloadText;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    ParsedPassiveJunction parsedJ{};
                    if (!payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText) &&
                        SplineCooker::ParsePassiveJunctionPayload(payloadText, parsedJ) && !parsedJ.MaterialPath.empty()) {
                        EmitReferenceEdge(
                            sourceUUID, sourcePath, sourceDirRel,
                            nodePrefix + ".MaterialPath", parsedJ.MaterialPath,
                            CookTargetKind::Material, juncReq);
                    }
                } else if (sectionName == kSplineScatterPassiveSection) {
                    const AssetEdgeRequirement scReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex, payloadText;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    ParsedPassiveScatter parsedS{};
                    if (!payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText) &&
                        SplineCooker::ParsePassiveScatterPayload(payloadText, parsedS)) {
                        if (!parsedS.MeshPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".MeshPath", parsedS.MeshPath,
                                CookTargetKind::Mesh, scReq);
                        }
                        if (!parsedS.MaterialPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".MaterialPath", parsedS.MaterialPath,
                                CookTargetKind::Material, scReq);
                        }
                    }
                } else if (sectionName == kWaterOceanPassiveSection || sectionName == kWaterLakePassiveSection) {
                    const AssetEdgeRequirement waterReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    std::string payloadText;
                    if (!payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText)) {
                        std::string matPath;
                        if (sectionName == kWaterOceanPassiveSection) {
                            ParsedPassiveOceanWater parsedOcean{};
                            if (WaterCooker::ParsePassiveOceanPayload(payloadText, parsedOcean)) {
                                matPath = parsedOcean.MaterialPath;
                            }
                        } else {
                            ParsedPassiveLakeWater parsedLake{};
                            if (WaterCooker::ParsePassiveLakePayload(payloadText, parsedLake)) {
                                matPath = parsedLake.MaterialPath;
                            }
                        }
                        if (!matPath.empty()) {
                            EmitReferenceEdge(
                                sourceUUID, sourcePath, sourceDirRel,
                                nodePrefix + ".MaterialPath", matPath,
                                CookTargetKind::Material, waterReq);
                        }
                    }
                } else if (sectionName == "KitePlugin_6b6974652e73706c696e652f5761746572526962626f6e") {
                    const AssetEdgeRequirement waterReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    std::string payloadText;
                    if (!payloadHex.empty() && TerrainCooker::HexDecode(payloadHex, payloadText)) {
                        std::istringstream win(payloadText);
                        win.imbue(std::locale::classic());
                        std::string tag, tokMat;
                        uint64_t u64Skip = 0u;
                        float fSkip = 0.0f;
                        if ((win >> tag) && tag == "waterribbon-native-v1" &&
                            (win >> u64Skip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> fSkip >> tokMat)) {
                            std::string matPath;
                            if (TerrainCooker::DecodeHexToken(tokMat, matPath) && !matPath.empty()) {
                                EmitReferenceEdge(
                                    sourceUUID, sourcePath, sourceDirRel,
                                    nodePrefix + ".MaterialPath", matPath,
                                    CookTargetKind::Material, waterReq);
                            }
                        }
                    }
                } else if (sectionName == "KitePlugin_6b6974652e666f6c696167652f466f6c69616765566f6c756d65") {
                    const AssetEdgeRequirement foliageReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    std::string payloadHex;
                    for (const auto& l : lines) {
                        std::string k, v;
                        if (getKV(l, k, v) && k == "Payload" && !v.empty()) {
                            payloadHex = std::move(v);
                            break;
                        }
                    }
                    std::string payloadText;
                    ParsedPassiveFoliageVolume parsed{};
                    if (!payloadHex.empty() &&
                        TerrainCooker::HexDecode(payloadHex, payloadText) &&
                        FoliageCooker::ParsePassiveFoliageVolumePayload(payloadText, parsed) &&
                        !parsed.DataPath.empty()) {
                        const std::string dataNormKey = EmitReferenceEdge(
                            sourceUUID, sourcePath, sourceDirRel,
                            nodePrefix + ".DataPath", parsed.DataPath,
                            CookTargetKind::Unknown, foliageReq);
                        if (!dataNormKey.empty()) {
                            if (const auto* ktdcFile = FindSnapshotFile(dataNormKey)) {
                                const auto bytes = FileSystem::ReadBinaryFile(ktdcFile->AbsolutePath);
                                ParsedFoliageKtdc ktdc{};
                                if (!bytes.empty() && FoliageCooker::ParseFoliageKtdc(bytes, ktdc, nullptr)) {
                                    const std::filesystem::path ktdcDir = PathFromUtf8(ktdcFile->RelativePath).parent_path();
                                    for (size_t mi = 0; mi < ktdc.ReferencedMaterialPaths.size(); ++mi) {
                                        EmitReferenceEdge(
                                            ktdcFile->EmbeddedUUID, ktdcFile->RelativePath, ktdcDir,
                                            "FoliageKTDC.Material[" + std::to_string(mi) + "]",
                                            ktdc.ReferencedMaterialPaths[mi],
                                            CookTargetKind::Material, foliageReq);
                                    }
                                    for (size_t gi = 0; gi < ktdc.ReferencedMeshPaths.size(); ++gi) {
                                        EmitReferenceEdge(
                                            ktdcFile->EmbeddedUUID, ktdcFile->RelativePath, ktdcDir,
                                            "FoliageKTDC.Mesh[" + std::to_string(gi) + "]",
                                            ktdc.ReferencedMeshPaths[gi],
                                            CookTargetKind::Mesh, foliageReq);
                                    }
                                }
                            }
                        }
                    }
                }
            }

            void TraverseComponentPropertyTree(UUID sourceUUID,
                                               const std::string& sourcePath,
                                               const std::filesystem::path& sourceDirRel,
                                               const std::string& entityLabel,
                                               const std::string& compName,
                                               const ComponentPropertyTree& tree,
                                               bool isEditorOnly) {
                const AssetEdgeRequirement req = isEditorOnly
                    ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime;
                const std::string nodePrefix = entityLabel + "." + compName;

                auto strProp = [&](std::string_view key) -> std::string {
                    const auto it = tree.Properties.find(std::string(key));
                    return (it != tree.Properties.end()) ? it->second.AsString() : std::string{};
                };

                if (compName == "MeshInstance3D") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", strProp("AssetPath"), CookTargetKind::Mesh, req);
                } else if (compName == "MaterialComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", strProp("AssetPath"), CookTargetKind::Material, req);
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AlbedoPath", strProp("AlbedoPath"), CookTargetKind::Texture, req, TextureUsageTag::Color_sRGB);
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".EmissivePath", strProp("EmissivePath"), CookTargetKind::Texture, req, TextureUsageTag::Color_sRGB);
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".NormalPath", strProp("NormalPath"), CookTargetKind::Texture, req, TextureUsageTag::NormalMap);
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".DetailNormalPath", strProp("DetailNormalPath"), CookTargetKind::Texture, req, TextureUsageTag::NormalMap);
                    for (const auto* k : { "RoughnessPath", "MetallicPath", "AOPath", "ORMPath", "ClearcoatPath", "AnisotropyFlowPath", "DetailMaskPath" }) {
                        EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, strProp(k), CookTargetKind::Texture, req, TextureUsageTag::Data_Linear);
                    }
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".CustomShaderPath", strProp("CustomShaderPath"), CookTargetKind::Shader, req);
                } else if (compName == "SkyboxComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".HDRPath", strProp("HDRPath"), CookTargetKind::Texture, req, TextureUsageTag::HDR);
                } else if (compName == "DirectionalLightComponent" || compName == "PointLightComponent" ||
                           compName == "SpotLightComponent" || compName == "RectLightComponent") {
                    const AssetEdgeRequirement optLightReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    const std::string iesPath = strProp("IESProfilePath");
                    if (!iesPath.empty() && (compName == "PointLightComponent" || compName == "SpotLightComponent")) {
                        EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".IESProfilePath",
                                          iesPath, CookTargetKind::Texture, optLightReq, TextureUsageTag::IES_LUT);
                    }
                    const std::string cookiePath = strProp("CookieTexturePath");
                    if (!cookiePath.empty() && (compName == "DirectionalLightComponent" ||
                                                compName == "SpotLightComponent" || compName == "RectLightComponent")) {
                        EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".CookieTexturePath",
                                          cookiePath, CookTargetKind::Texture, optLightReq, TextureUsageTag::Color_sRGB);
                    }
                } else if (compName == "ReflectionProbeComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".CubemapPath", strProp("CubemapPath"), CookTargetKind::Texture, req, TextureUsageTag::HDR);
                } else if (compName == "DecalVolumeComponent") {
                    const std::string edLower = ToLowerAscii(strProp("EditorOnly"));
                    const bool decalEditorOnly = (edLower == "true" || edLower == "1");
                    const std::string matPath = strProp("MaterialPath");
                    if (!matPath.empty()) {
                        const AssetEdgeRequirement decalReq = (isEditorOnly || decalEditorOnly || VisitingEditorOnly)
                            ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime;
                        const std::string normKey = EmitReferenceEdge(
                            sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".MaterialPath", matPath,
                            CookTargetKind::Material, decalReq);
                        if (decalReq == AssetEdgeRequirement::RequiredRuntime && !normKey.empty()) {
                            DecalMaterialUsages.push_back({ sourcePath, nodePrefix + ".MaterialPath", normKey });
                        }
                    }
                } else if (compName == "AudioSourceComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", strProp("AssetPath"), CookTargetKind::Audio, req);
                } else if (compName == "SkeletalMeshComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", strProp("AssetPath"), CookTargetKind::SkeletalMesh, req);
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".SkeletonPath", strProp("SkeletonPath"), CookTargetKind::Skeleton, req);
                    for (const auto& [k, v] : tree.Properties) {
                        if (k.starts_with("MaterialOverrides.") && k != "MaterialOverrides.__Order") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v.AsString(), CookTargetKind::Material, req);
                        }
                    }
                } else if (compName == "AnimatorComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".ControllerPath", strProp("ControllerPath"), CookTargetKind::AnimatorController, req);
                } else if (compName == "UICanvasComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".AssetPath", strProp("AssetPath"), CookTargetKind::Canvas, req);
                } else if (compName == "ScriptStackComponent") {
                    if (!isEditorOnly) {
                        for (const auto& [k, v] : tree.Properties) {
                            if (k.ends_with(".ScriptName")) {
                                EmitScriptSymbol(sourcePath, nodePrefix + "." + k, v.AsString());
                            }
                        }
                    }
                } else if (compName == "CharacterVFXComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".FootstepEffectRef", strProp("FootstepEffectRef"), CookTargetKind::ParticleEmitter, req);
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".LandingEffectRef", strProp("LandingEffectRef"), CookTargetKind::ParticleEmitter, req);
                } else if (compName == "VFXComponent") {
                    EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".EffectRef", strProp("EffectRef"), CookTargetKind::ParticleEmitter, req);
                    for (const auto& [k, v] : tree.Properties) {
                        if (k.starts_with("MaterialOverrides.") && k != "MaterialOverrides.__Order") {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v.AsString(), CookTargetKind::Material, req);
                        }
                    }
                    if (ToLowerAscii(strProp("BindingMode")) == "inline") {
                        TraverseInlineVFX(sourcePath, sourceDirRel, nodePrefix + ".InlineEffectDSL", strProp("InlineEffectDSL"), isEditorOnly);
                    }
                } else if (compName == "CollisionShape3D" || compName == "CollisionShape" ||
                           compName == "CompoundCollider3D" || compName == "RagdollComponent") {
                    auto matchSuffix = [](const std::string& key, std::string_view suffix) {
                        if (key == suffix) return true;
                        if (key.size() > suffix.size()) {
                            const char sep = key[key.size() - suffix.size() - 1];
                            return (sep == '.' || sep == '_') &&
                                   key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0;
                        }
                        return false;
                    };
                    const AssetEdgeRequirement matReq = isEditorOnly
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                    for (const auto& [k, v] : tree.Properties) {
                        if (matchSuffix(k, "PhysicsMaterialAsset")) {
                            u64 idVal = v.AsUInt64(0);
                            if (idVal == 0 && !v.AsString().empty()) {
                                EmitPhysicsMaterialUUIDEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, v.AsString(), matReq);
                            } else {
                                EmitPhysicsMaterialUUIDValEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, idVal, matReq);
                            }
                            continue;
                        }
                        const std::string val = v.AsString();
                        if (val.empty()) continue;
                        if (matchSuffix(k, "PhysicsMaterialPath")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, val, CookTargetKind::PhysicsMaterial, matReq);
                        } else if (matchSuffix(k, "CookedShapePath")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, val, CookTargetKind::CookedPhysicsShape, req);
                        } else if (compName == "RagdollComponent" && (k == "AssetPath" || k == "RagdollAssetPath")) {
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + "." + k, val, CookTargetKind::PhysicsRagdoll, req);
                        } else if (compName == "NavMeshVolumeComponent" && k == "BakedAssetPath") {
                            const AssetEdgeRequirement navReq = isEditorOnly
                                ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::OptionalWithFallback;
                            EmitReferenceEdge(sourceUUID, sourcePath, sourceDirRel, nodePrefix + ".BakedAssetPath", val, CookTargetKind::NavMesh, navReq);
                        }
                    }
                }
            }

            void EmitPhysicsUsagesForHolder(const std::string& meshRef,
                                            bool hasRigidBody,
                                            const std::string& motionTypeStr,
                                            bool isDynamicLegacy,
                                            const std::vector<std::pair<std::string, std::string>>& colliderShapesAndCooked,
                                            const std::filesystem::path& dirRel,
                                            const std::string& filePath,
                                            const std::string& entityLabel,
                                            bool isEditorOnly) {
                if (isEditorOnly || meshRef.empty() || colliderShapesAndCooked.empty()) return;
                const std::string motionLower = ToLowerAscii(motionTypeStr);
                const bool isStatic = !hasRigidBody || motionLower == "static" || (motionLower.empty() && !isDynamicLegacy);
                for (const auto& [shapeType, cookedPath] : colliderShapesAndCooked) {
                    if (!cookedPath.empty()) continue;
                    if (shapeType == "ConvexHull") {
                        RecordPhysicsShapeUsage(meshRef, dirRel, "ConvexHull", filePath, entityLabel, false);
                    } else if (shapeType == "Mesh" && isStatic) {
                        RecordPhysicsShapeUsage(meshRef, dirRel, "Mesh", filePath, entityLabel, false);
                    }
                }
            }

            // Reads Level-0 PrefabDocument purely via AssetDSL without linking Engine::Scene.
            struct RawPrefabNode {
                UUID NodeUUID{ 0 };
                UUID ParentUUID{ 0 };
                UUID NestedPrefabUUID{ 0 };
                std::string NestedPrefabRef;
                bool EditorOnly = false;
                std::map<std::string, ComponentPropertyTree> Components;
                std::map<std::string, std::vector<std::string>> PassiveSections;
                std::vector<UUID> ChildOrder;
            };

            struct RawPrefabOverrideProp {
                UUID TargetNodeUUID{ 0 };
                std::string ComponentName;
                std::string PropertyPath;
                std::string ValueStr;
                bool Remove = false;
            };

            struct RawPrefabOverrideComp {
                UUID TargetNodeUUID{ 0 };
                std::string ComponentName;
                bool Added = true;
                ComponentPropertyTree InitialValues;
            };

            struct RawPrefabDoc {
                UUID AssetUUID{ 0 };
                UUID BasePrefabUUID{ 0 };
                std::string BasePrefabRef;
                UUID RootNodeUUID{ 0 };
                std::vector<RawPrefabNode> Nodes;
                std::vector<RawPrefabNode> AddedNodes;
                std::vector<UUID> RemovedNodeUUIDs;
                std::vector<RawPrefabOverrideComp> ComponentOverrides;
                std::vector<RawPrefabOverrideProp> PropertyOverrides;
                bool Valid = false;
            };

            RawPrefabNode ParseRawPrefabNodeBlock(const AssetBlock& block) {
                RawPrefabNode node;
                node.NodeUUID = UUID(block.GetUInt64("nodeUUID", 0));
                node.ParentUUID = UUID(block.GetUInt64("parentUUID", 0));
                node.NestedPrefabUUID = UUID(block.GetUInt64("nestedPrefabUUID", 0));
                node.NestedPrefabRef = block.GetString("nestedPrefabRef", "");

                for (const auto& child : block.Children) {
                    if (!child) continue;
                    if (child->Type == "Component") {
                        std::string compName = child->GetString("type", "");
                        if (compName.empty()) compName = child->GetString("name", "");
                        if (compName.empty()) continue;
                        ComponentPropertyTree tree;
                        tree.ComponentName = compName;
                        for (const auto& propBlock : child->Children) {
                            if (!propBlock || propBlock->Type != "Property") continue;
                            const std::string pPath = propBlock->GetString("path");
                            std::string pType = propBlock->GetString("kind", "");
                            if (pType.empty()) pType = propBlock->GetString("type", "string");
                            if (pPath.empty()) continue;
                            if (pType == "bool") {
                                tree.Properties[pPath] = PropertyValue::FromBool(propBlock->GetBool("value", false));
                            } else if (pType == "uint64") {
                                tree.Properties[pPath] = PropertyValue::FromUInt64(propBlock->GetUInt64("value", 0));
                            } else if (pType == "int64") {
                                tree.Properties[pPath] = PropertyValue::FromInt(propBlock->GetInt64("value", 0));
                            } else if (pType == "float") {
                                tree.Properties[pPath] = PropertyValue::FromFloat(propBlock->GetFloat("value", 0.0f));
                            } else {
                                tree.Properties[pPath] = PropertyValue::FromString(propBlock->GetString("value", ""));
                            }
                        }
                        if (compName == "EntityStateComponent") {
                            if (const auto it = tree.Properties.find("EditorOnly"); it != tree.Properties.end()) {
                                node.EditorOnly = it->second.AsBool(false);
                            }
                        }
                        node.Components[compName] = std::move(tree);
                    }
                }
                return node;
            }

            RawPrefabDoc ParseRawPrefabFile(const CookSnapshotFile& file) {
                RawPrefabDoc doc;
                doc.AssetUUID = file.EmbeddedUUID;
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                AssetDocument dsl;
                if (!AssetDSL::ParseSource(text, dsl) || !dsl.Root || dsl.Kind != AssetKind::Prefab) {
                    return doc;
                }
                doc.BasePrefabUUID = UUID(dsl.Root->GetUInt64("basePrefabUUID", 0));
                doc.BasePrefabRef = dsl.Root->GetString("basePrefabRef", "");
                doc.RootNodeUUID = UUID(dsl.Root->GetUInt64("rootNodeUUID", 0));

                for (const auto& child : dsl.Root->Children) {
                    if (!child) continue;
                    if (child->Type == "Node") {
                        doc.Nodes.push_back(ParseRawPrefabNodeBlock(*child));
                    } else if (child->Type == "AddedNode") {
                        doc.AddedNodes.push_back(ParseRawPrefabNodeBlock(*child));
                    } else if (child->Type == "RemovedNode") {
                        const UUID id(child->GetUInt64("nodeUUID", 0));
                        if (static_cast<u64>(id) != 0) doc.RemovedNodeUUIDs.push_back(id);
                    } else if (child->Type == "ComponentOverride") {
                        RawPrefabOverrideComp co;
                        co.TargetNodeUUID = UUID(child->GetUInt64("targetNodeUUID", 0));
                        co.ComponentName = child->GetString("component", "");
                        co.Added = (child->GetString("action", "add") != "remove");
                        co.InitialValues.ComponentName = co.ComponentName;
                        for (const auto& propBlock : child->Children) {
                            if (!propBlock || propBlock->Type != "Property") continue;
                            const std::string pPath = propBlock->GetString("path");
                            if (!pPath.empty()) {
                                co.InitialValues.Properties[pPath] = PropertyValue::FromString(propBlock->GetString("value", ""));
                            }
                        }
                        doc.ComponentOverrides.push_back(std::move(co));
                    } else if (child->Type == "PropertyOverride") {
                        RawPrefabOverrideProp po;
                        po.TargetNodeUUID = UUID(child->GetUInt64("targetNodeUUID", 0));
                        po.ComponentName = child->GetString("component", "");
                        po.PropertyPath = child->GetString("path", "");
                        po.ValueStr = child->GetString("value", "");
                        po.Remove = child->GetBool("remove", false);
                        doc.PropertyOverrides.push_back(std::move(po));
                    }
                }
                doc.Valid = true;
                return doc;
            }

            const CookSnapshotFile* ResolvePrefabRef(const CookSnapshotFile& owner,
                                                     UUID targetUUID,
                                                     const std::string& targetRef,
                                                     const std::string& fieldOrNode) {
                if (static_cast<u64>(targetUUID) != 0) {
                    if (const auto* byId = FindSnapshotFileByUUID(targetUUID)) {
                        return byId;
                    }
                }
                if (!targetRef.empty()) {
                    std::string relPath, normKey, normErr;
                    const auto dirRel = PathFromUtf8(owner.RelativePath).parent_path();
                    if (!NormalizeAssetPath(targetRef, dirRel, relPath, normKey, normErr)) {
                        if (!normErr.empty() && normErr != "virtual reference") {
                            AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                                          owner.RelativePath, fieldOrNode, targetRef, normErr,
                                          GetProvenance(owner.NormalizedPath));
                        }
                        return nullptr;
                    }
                    return FindSnapshotFile(normKey);
                }
                return nullptr;
            }

            bool ComposeAndInspectPrefab(const CookSnapshotFile& file,
                                         std::vector<u64>& activeStack,
                                         std::unordered_map<u64, RawPrefabNode>& outComposedNodes,
                                         UUID& outRootNodeUUID) {
                const u64 selfID = static_cast<u64>(file.EmbeddedUUID) != 0
                    ? static_cast<u64>(file.EmbeddedUUID)
                    : std::hash<std::string>{}(file.NormalizedPath);

                if (std::find(activeStack.begin(), activeStack.end(), selfID) != activeStack.end()) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_PREFAB_CYCLE",
                                  file.RelativePath, "basePrefabRef", file.RelativePath,
                                  "Cyclic prefab inheritance/nesting detected at '" + file.RelativePath + "'",
                                  GetProvenance(file.NormalizedPath));
                    return false;
                }
                if (activeStack.size() >= CookGraphBuilder::MaxPrefabInheritanceDepth) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_PREFAB_CYCLE",
                                  file.RelativePath, "basePrefabRef", file.RelativePath,
                                  "Prefab inheritance exceeds maximum depth of 16 at '" + file.RelativePath + "'",
                                  GetProvenance(file.NormalizedPath));
                    return false;
                }

                activeStack.push_back(selfID);
                struct PopGuard {
                    std::vector<u64>& S;
                    ~PopGuard() { S.pop_back(); }
                } guard{ activeStack };

                const RawPrefabDoc doc = ParseRawPrefabFile(file);
                if (!doc.Valid) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_PREFAB",
                                  file.RelativePath, "Prefab", file.RelativePath,
                                  "Failed to parse prefab file '" + file.RelativePath + "'",
                                  GetProvenance(file.NormalizedPath));
                    return false;
                }

                const bool isVariant = (static_cast<u64>(doc.BasePrefabUUID) != 0 || !doc.BasePrefabRef.empty());
                if (isVariant) {
                    const CookSnapshotFile* baseFile = ResolvePrefabRef(file, doc.BasePrefabUUID, doc.BasePrefabRef, "basePrefabRef");
                    const std::string basePathStr = doc.BasePrefabRef.empty()
                        ? std::to_string(static_cast<u64>(doc.BasePrefabUUID)) : doc.BasePrefabRef;
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath,
                                      PathFromUtf8(file.RelativePath).parent_path(),
                                      "basePrefabRef",
                                      baseFile ? baseFile->RelativePath : basePathStr,
                                      CookTargetKind::Prefab, AssetEdgeRequirement::RequiredRuntime);
                    if (!baseFile) {
                        return false;
                    }
                    if (!ComposeAndInspectPrefab(*baseFile, activeStack, outComposedNodes, outRootNodeUUID)) {
                        return false;
                    }
                } else {
                    outRootNodeUUID = doc.RootNodeUUID;
                }

                for (const auto& n : doc.Nodes) {
                    if (static_cast<u64>(n.NodeUUID) != 0) {
                        outComposedNodes[static_cast<u64>(n.NodeUUID)] = n;
                    }
                }
                for (const auto& an : doc.AddedNodes) {
                    if (static_cast<u64>(an.NodeUUID) != 0) {
                        outComposedNodes[static_cast<u64>(an.NodeUUID)] = an;
                    }
                }
                for (const UUID rem : doc.RemovedNodeUUIDs) {
                    outComposedNodes.erase(static_cast<u64>(rem));
                }

                // Expand nested mounts deterministically via CombinePrefabNodeUUID
                std::vector<u64> mountIDs;
                for (const auto& [nid, n] : outComposedNodes) {
                    if (static_cast<u64>(n.NestedPrefabUUID) != 0 || !n.NestedPrefabRef.empty()) {
                        mountIDs.push_back(nid);
                    }
                }
                for (const u64 mountID : mountIDs) {
                    const auto mountCopy = outComposedNodes.at(mountID);
                    const CookSnapshotFile* childPrefab = ResolvePrefabRef(
                        file, mountCopy.NestedPrefabUUID, mountCopy.NestedPrefabRef,
                        "Node[" + std::to_string(mountID) + "].nestedPrefabRef");
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath,
                                      PathFromUtf8(file.RelativePath).parent_path(),
                                      "Node[" + std::to_string(mountID) + "].nestedPrefabRef",
                                      childPrefab ? childPrefab->RelativePath : mountCopy.NestedPrefabRef,
                                      CookTargetKind::Prefab, AssetEdgeRequirement::RequiredRuntime);
                    if (!childPrefab) continue;

                    std::unordered_map<u64, RawPrefabNode> nestedNodes;
                    UUID nestedRoot{ 0 };
                    if (ComposeAndInspectPrefab(*childPrefab, activeStack, nestedNodes, nestedRoot)) {
                        for (const auto& [childKey, childNode] : nestedNodes) {
                            const UUID combinedUUID = CombinePrefabNodeUUID(UUID(mountID), UUID(childKey));
                            if (childKey == static_cast<u64>(nestedRoot)) {
                                // Mount node owns root components from child if not overridden
                                auto& target = outComposedNodes[mountID];
                                for (const auto& [cName, cTree] : childNode.Components) {
                                    if (!target.Components.contains(cName)) {
                                        target.Components[cName] = cTree;
                                    }
                                }
                                if (childNode.EditorOnly) target.EditorOnly = true;
                            } else {
                                RawPrefabNode mounted = childNode;
                                mounted.NodeUUID = combinedUUID;
                                mounted.ParentUUID = (childNode.ParentUUID == nestedRoot || static_cast<u64>(childNode.ParentUUID) == 0)
                                    ? UUID(mountID)
                                    : CombinePrefabNodeUUID(UUID(mountID), childNode.ParentUUID);
                                outComposedNodes[static_cast<u64>(combinedUUID)] = std::move(mounted);
                            }
                        }
                    }
                }

                // Apply component & property overrides + detect UnresolvedOverrides
                for (const auto& co : doc.ComponentOverrides) {
                    auto it = outComposedNodes.find(static_cast<u64>(co.TargetNodeUUID));
                    if (it == outComposedNodes.end()) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_UNRESOLVED_PREFAB_OVERRIDE",
                                      file.RelativePath,
                                      "ComponentOverride[" + co.ComponentName + "]",
                                      std::to_string(static_cast<u64>(co.TargetNodeUUID)),
                                      "Prefab component override targets deleted/missing base node " +
                                      std::to_string(static_cast<u64>(co.TargetNodeUUID)),
                                      GetProvenance(file.NormalizedPath));
                        continue;
                    }
                    if (co.Added) {
                        it->second.Components[co.ComponentName] = co.InitialValues;
                    } else {
                        it->second.Components.erase(co.ComponentName);
                    }
                }
                for (const auto& po : doc.PropertyOverrides) {
                    auto it = outComposedNodes.find(static_cast<u64>(po.TargetNodeUUID));
                    if (it == outComposedNodes.end()) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_UNRESOLVED_PREFAB_OVERRIDE",
                                      file.RelativePath,
                                      "PropertyOverride[" + po.ComponentName + "." + po.PropertyPath + "]",
                                      std::to_string(static_cast<u64>(po.TargetNodeUUID)),
                                      "Prefab property override targets deleted/missing base node " +
                                      std::to_string(static_cast<u64>(po.TargetNodeUUID)),
                                      GetProvenance(file.NormalizedPath));
                        continue;
                    }
                    auto compIt = it->second.Components.find(po.ComponentName);
                    if (compIt == it->second.Components.end()) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_UNRESOLVED_PREFAB_OVERRIDE",
                                      file.RelativePath,
                                      "PropertyOverride[" + po.ComponentName + "." + po.PropertyPath + "]",
                                      std::to_string(static_cast<u64>(po.TargetNodeUUID)),
                                      "Prefab property override targets missing component '" + po.ComponentName + "'",
                                      GetProvenance(file.NormalizedPath));
                        continue;
                    }
                    if (po.Remove) {
                        compIt->second.Properties.erase(po.PropertyPath);
                    } else {
                        compIt->second.Properties[po.PropertyPath] = PropertyValue::FromString(po.ValueStr);
                        if (po.ComponentName == "EntityStateComponent" && po.PropertyPath == "EditorOnly") {
                            it->second.EditorOnly = (po.ValueStr == "true" || po.ValueStr == "1");
                        }
                    }
                }
                return true;
            }

            void InspectSceneFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                SceneData sceneData;
                sceneData.SetPassiveOnlyDocument(true);
                WorldRecords partition;
                std::string partitionError;
                if (text.find("\nWorldPartition:") != std::string::npos && !partition.Parse(text, partitionError)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_WORLD",
                                  file.RelativePath, "WorldPartition", file.RelativePath, partitionError,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                if (!SceneDataDocument::Deserialize(text, sceneData)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_SCENE",
                                  file.RelativePath, "Scene", file.RelativePath,
                                  "Failed to deserialize scene '" + file.RelativePath + "'",
                                  GetProvenance(file.NormalizedPath));
                    return;
                }

                auto& registry = sceneData.GetRegistry();
                std::unordered_map<u64, bool> directEditorOnly;
                std::unordered_map<u64, u64> parentMap;
                std::vector<u64> allEntityUUIDs;

                for (auto entHandle : registry.view<IDComponent>()) {
                    const u64 eid = static_cast<u64>(registry.get<IDComponent>(entHandle).ID);
                    allEntityUUIDs.push_back(eid);
                    if (registry.all_of<HierarchyComponent>(entHandle)) {
                        const auto p = registry.get<HierarchyComponent>(entHandle).Parent;
                        if (p != entt::null && registry.valid(p) && registry.all_of<IDComponent>(p)) {
                            parentMap[eid] = static_cast<u64>(registry.get<IDComponent>(p).ID);
                        }
                    }
                    Entity ent{ entHandle, &sceneData };
                    bool edOnly = false;
                    if (const auto* passive = sceneData.GetPassiveSections(ent)) {
                        for (const auto& sec : *passive) {
                            if (sec.SectionName == "EntityStateComponent") {
                                for (const auto& line : sec.Lines) {
                                    std::string k, v;
                                    if (CodecYaml::TrySplitKeyValue(line, k, v) && k == "EditorOnly") {
                                        edOnly = (v == "true" || v == "1");
                                    }
                                }
                            }
                        }
                    }
                    directEditorOnly[eid] = edOnly;
                }

                // Propagate EditorOnly down hierarchy chains BEFORE following any outgoing references
                std::unordered_map<u64, bool> effectiveEditorOnly;
                std::function<bool(u64, int)> isEffectiveEditorOnly = [&](u64 eid, int depth) -> bool {
                    if (const auto it = effectiveEditorOnly.find(eid); it != effectiveEditorOnly.end()) return it->second;
                    if (depth > 256) return directEditorOnly[eid];
                    bool res = directEditorOnly[eid];
                    if (!res) {
                        if (const auto pIt = parentMap.find(eid); pIt != parentMap.end() && pIt->second != 0) {
                            res = isEffectiveEditorOnly(pIt->second, depth + 1);
                        }
                    }
                    effectiveEditorOnly[eid] = res;
                    return res;
                };

                const std::filesystem::path sceneDirRel = PathFromUtf8(file.RelativePath).parent_path();

                for (auto entHandle : registry.view<IDComponent>()) {
                    Entity ent{ entHandle, &sceneData };
                    const u64 eid = static_cast<u64>(ent.GetUUID());
                    const bool editorOnly = isEffectiveEditorOnly(eid, 0);
                    if (editorOnly) {
                        ++Graph.PrunedEditorOnlyEntityCount;
                    }
                    const std::string entLabel = "Entity[" + std::to_string(eid) + "]";
                    const auto* passive = sceneData.GetPassiveSections(ent);
                    if (!passive) continue;

                    std::string entMeshRef;
                    bool hasRigidBody = false;
                    std::string rbMotionType;
                    bool rbIsDynamic = true;
                    std::vector<std::pair<std::string, std::string>> entColliderShapes;

                    for (const auto& sec : *passive) {
                        if (sec.SectionName == "PrefabInstanceComponent") {
                            std::string srcPath;
                            UUID srcUUID{ 0 };
                            bool isRoot = false;
                            for (const auto& line : sec.Lines) {
                                std::string k, v;
                                if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                v = StripQuotes(v);
                                if (k == "SourceAssetPath") srcPath = v;
                                else if (k == "SourceUUID") { try { srcUUID = UUID(std::stoull(v)); } catch (...) {} }
                                else if (k == "IsRoot") isRoot = (v == "true" || v == "1");
                                else if (k == "UnresolvedOverrides" || line.find("UnresolvedOverrides:") != std::string::npos) {
                                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_UNRESOLVED_PREFAB_OVERRIDE",
                                                  file.RelativePath, entLabel + ".PrefabInstanceComponent",
                                                  srcPath, "Scene prefab instance contains UnresolvedOverrides",
                                                  GetProvenance(file.NormalizedPath));
                                }
                            }
                            // Only emit source prefab edge on Root (or legacy instances carrying SourceAssetPath)
                            if (!srcPath.empty() && (isRoot || static_cast<u64>(srcUUID) == 0)) {
                                EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, sceneDirRel,
                                                  entLabel + ".PrefabInstanceComponent.SourceAssetPath",
                                                  srcPath, CookTargetKind::Prefab,
                                                  editorOnly ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime);
                            }
                            if (const auto picCodec = ComponentCodecRegistry::Get().FindCodec("PrefabInstanceComponent");
                                picCodec && picCodec->Codec && !editorOnly) {
                                ComponentPropertyTree picTree;
                                if (picCodec->Codec->ReadYamlLines(sec.Lines, picTree)) {
                                    std::map<std::string, ComponentPropertyTree> synthComps;
                                    for (size_t i = 0; ; ++i) {
                                        const std::string p = "ComponentOverrides[" + std::to_string(i) + "].";
                                        const auto compIt = picTree.Properties.find(p + "ComponentName");
                                        if (compIt == picTree.Properties.end()) break;
                                        const std::string cName = compIt->second.AsString();
                                        const bool added = picTree.Properties.contains(p + "Added")
                                            ? picTree.Properties[p + "Added"].AsBool(true) : true;
                                        if (!added) continue;
                                        auto& dst = synthComps[cName];
                                        dst.ComponentName = cName;
                                        const std::string propP = p + "Prop.";
                                        for (const auto& [k, v] : picTree.Properties) {
                                            if (k.starts_with(propP)) dst.Properties[k.substr(propP.size())] = v;
                                        }
                                    }
                                    for (size_t i = 0; ; ++i) {
                                        const std::string p = "PropertyOverrides[" + std::to_string(i) + "].";
                                        const auto pathIt = picTree.Properties.find(p + "PropertyPath");
                                        if (pathIt == picTree.Properties.end()) break;
                                        const bool rm = picTree.Properties.contains(p + "Remove")
                                            ? picTree.Properties[p + "Remove"].AsBool(false) : false;
                                        if (rm) continue;
                                        const std::string cName = picTree.Properties.contains(p + "ComponentName")
                                            ? picTree.Properties[p + "ComponentName"].AsString() : std::string{};
                                        if (cName.empty()) continue;
                                        if (const auto vIt = picTree.Properties.find(p + "Value"); vIt != picTree.Properties.end()) {
                                            auto& dst = synthComps[cName];
                                            dst.ComponentName = cName;
                                            dst.Properties[pathIt->second.AsString()] = vIt->second;
                                        }
                                    }
                                    for (const auto& [cName, cTree] : synthComps) {
                                        TraverseComponentPropertyTree(file.EmbeddedUUID, file.RelativePath, sceneDirRel,
                                                                      entLabel + ".InstanceOverride", cName, cTree, false);
                                    }
                                }
                            }
                        } else {
                            TraverseComponentSectionLines(file.EmbeddedUUID, file.RelativePath, sceneDirRel,
                                                          entLabel, sec.SectionName, sec.Lines, editorOnly);
                            if (!editorOnly) {
                                if (sec.SectionName == "MeshInstance3D") {
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (CodecYaml::TrySplitKeyValue(line, k, v) && (k == "AssetPath" || k == "MeshPath") && !StripQuotes(v).empty()) {
                                            entMeshRef = StripQuotes(v);
                                        }
                                    }
                                } else if (sec.SectionName == "RigidBody3D") {
                                    hasRigidBody = true;
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                        v = StripQuotes(v);
                                        if (k == "MotionType") rbMotionType = v;
                                        else if (k == "IsDynamic") rbIsDynamic = (v == "true" || v == "1");
                                    }
                                } else if (sec.SectionName == "CollisionShape3D" || sec.SectionName == "CollisionShape") {
                                    std::string sType = "Box", sCooked;
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                        v = StripQuotes(v);
                                        if (k == "ShapeType") sType = v;
                                        else if (k == "CookedShapePath") sCooked = v;
                                    }
                                    entColliderShapes.emplace_back(std::move(sType), std::move(sCooked));
                                } else if (sec.SectionName == "CompoundCollider3D") {
                                    std::map<std::string, std::pair<std::string, std::string>> subByPrefix;
                                    for (const auto& line : sec.Lines) {
                                        std::string k, v;
                                        if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                                        v = StripQuotes(v);
                                        const size_t sep = k.find_last_of("._");
                                        if (sep == std::string::npos) continue;
                                        const std::string pfx = k.substr(0, sep);
                                        const std::string field = k.substr(sep + 1);
                                        if (field == "ShapeType") subByPrefix[pfx].first = v;
                                        else if (field == "CookedShapePath") subByPrefix[pfx].second = v;
                                    }
                                    for (const auto& [pfx, pairVal] : subByPrefix) {
                                        (void)pfx;
                                        if (!pairVal.first.empty()) entColliderShapes.push_back(pairVal);
                                    }
                                }
                            }
                        }
                    }
                    EmitPhysicsUsagesForHolder(entMeshRef, hasRigidBody, rbMotionType, rbIsDynamic,
                                               entColliderShapes, sceneDirRel, file.RelativePath, entLabel, editorOnly);
                }
            }

            void InspectPrefabFile(const CookSnapshotFile& file) {
                std::vector<u64> stack;
                std::unordered_map<u64, RawPrefabNode> composedNodes;
                UUID rootUUID{ 0 };
                if (!ComposeAndInspectPrefab(file, stack, composedNodes, rootUUID)) {
                    return;
                }

                // Propagate EditorOnly down composed prefab node hierarchy
                std::unordered_map<u64, bool> effectiveEdOnly;
                std::function<bool(u64, int)> isNodeEditorOnly = [&](u64 nid, int depth) -> bool {
                    if (const auto it = effectiveEdOnly.find(nid); it != effectiveEdOnly.end()) return it->second;
                    const auto nodeIt = composedNodes.find(nid);
                    if (nodeIt == composedNodes.end() || depth > 256) return false;
                    bool ed = nodeIt->second.EditorOnly;
                    const u64 pid = static_cast<u64>(nodeIt->second.ParentUUID);
                    if (!ed && pid != 0 && pid != nid) {
                        ed = isNodeEditorOnly(pid, depth + 1);
                    }
                    effectiveEdOnly[nid] = ed;
                    return ed;
                };

                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                for (const auto& [nid, node] : composedNodes) {
                    const bool editorOnly = isNodeEditorOnly(nid, 0);
                    if (editorOnly) {
                        ++Graph.PrunedEditorOnlyEntityCount;
                    }
                    const std::string label = "PrefabNode[" + std::to_string(nid) + "]";
                    std::string nodeMeshRef;
                    bool hasRigidBody = false;
                    std::string rbMotionType;
                    bool rbIsDynamic = true;
                    std::vector<std::pair<std::string, std::string>> nodeColliderShapes;

                    for (const auto& [compName, compTree] : node.Components) {
                        TraverseComponentPropertyTree(file.EmbeddedUUID, file.RelativePath, dirRel,
                                                      label, compName, compTree, editorOnly);
                        if (editorOnly) continue;
                        auto propStr = [&](std::string_view key) -> std::string {
                            const auto it = compTree.Properties.find(std::string(key));
                            return (it != compTree.Properties.end()) ? it->second.AsString() : std::string{};
                        };
                        if (compName == "MeshInstance3D") {
                            std::string ap = propStr("AssetPath");
                            if (ap.empty()) ap = propStr("MeshPath");
                            if (!ap.empty()) nodeMeshRef = std::move(ap);
                        } else if (compName == "RigidBody3D") {
                            hasRigidBody = true;
                            rbMotionType = propStr("MotionType");
                            if (const auto it = compTree.Properties.find("IsDynamic"); it != compTree.Properties.end()) {
                                rbIsDynamic = it->second.AsBool(true);
                            }
                        } else if (compName == "CollisionShape3D" || compName == "CollisionShape") {
                            std::string sType = propStr("ShapeType");
                            if (sType.empty()) sType = "Box";
                            nodeColliderShapes.emplace_back(std::move(sType), propStr("CookedShapePath"));
                        } else if (compName == "CompoundCollider3D") {
                            std::map<std::string, std::pair<std::string, std::string>> subByPrefix;
                            for (const auto& [k, v] : compTree.Properties) {
                                const size_t sep = k.find_last_of("._");
                                if (sep == std::string::npos) continue;
                                const std::string pfx = k.substr(0, sep);
                                const std::string field = k.substr(sep + 1);
                                if (field == "ShapeType") subByPrefix[pfx].first = v.AsString();
                                else if (field == "CookedShapePath") subByPrefix[pfx].second = v.AsString();
                            }
                            for (const auto& [pfx, pairVal] : subByPrefix) {
                                (void)pfx;
                                if (!pairVal.first.empty()) nodeColliderShapes.push_back(pairVal);
                            }
                        }
                    }
                    EmitPhysicsUsagesForHolder(nodeMeshRef, hasRigidBody, rbMotionType, rbIsDynamic,
                                               nodeColliderShapes, dirRel, file.RelativePath, label, editorOnly);
                }
            }

            void InspectMaterialFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();

                AssetDocument doc;
                std::string parseErr;
                if (!AssetDSL::ParseSource(text, doc, &parseErr) || !doc.Root || doc.Kind != AssetKind::Material) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_MATERIAL",
                                  file.RelativePath, "Material", file.RelativePath,
                                  parseErr.empty() ? "Invalid Material asset" : parseErr,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }

                const std::string matType = doc.Root->GetString("type", "");
                if (ToLowerAscii(matType) == "graph") {
                    MaterialGraphDocument graphDoc;
                    MaterialGraphDiagnostic mgErr;
                    if (!MaterialGraph::Parse(text, graphDoc, &mgErr)) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_MATERIAL_GRAPH",
                                      file.RelativePath, mgErr.Field.empty() ? "Graph" : mgErr.Field,
                                      file.RelativePath, mgErr.Message,
                                      GetProvenance(file.NormalizedPath));
                        return;
                    }
                    auto fnLookup = [this, &dirRel](std::string_view fnPath,
                                                    MaterialFunctionDocument& outFnDoc,
                                                    MaterialGraphDiagnostic* outErr) -> bool {
                        if (MaterialFunctionRegistry::IsBuiltinPath(fnPath)) {
                            return MaterialFunctionRegistry::DefaultLookup(fnPath, outFnDoc, outErr);
                        }
                        std::string relPath, normKey, normErr;
                        if (NormalizeAssetPath(std::string(fnPath), dirRel, relPath, normKey, normErr)) {
                            if (const auto it = Snapshot.FileIndexByKey.find(normKey); it != Snapshot.FileIndexByKey.end()) {
                                return MaterialFunctionCodec::Load(Snapshot.Files[it->second].AbsolutePath, outFnDoc, outErr);
                            }
                        }
                        return MaterialFunctionRegistry::DefaultLookup(fnPath, outFnDoc, outErr);
                    };
                    MaterialGraphDocument expandedDoc;
                    std::vector<std::string> referencedFunctions;
                    if (!MaterialGraphFunctionInliner::ExpandDocument(
                            graphDoc, expandedDoc, referencedFunctions, fnLookup, &mgErr)) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "M001",
                                      file.RelativePath, mgErr.Field.empty() ? "MaterialFunction" : mgErr.Field,
                                      file.RelativePath, mgErr.Message,
                                      GetProvenance(file.NormalizedPath));
                    } else {
                        for (const auto& fnRef : referencedFunctions) {
                            if (MaterialFunctionRegistry::IsBuiltinPath(fnRef)) {
                                continue;
                            }
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "MaterialFunctionCall", fnRef,
                                              CookTargetKind::MaterialFunction,
                                              AssetEdgeRequirement::RequiredRuntime);
                        }
                    }
                    MaterialHLSLSource hlsl;
                    const MaterialGraphDocument& loweredDoc = expandedDoc.Nodes.empty() ? graphDoc : expandedDoc;
                    for (const auto& node : loweredDoc.Nodes) {
                        if (node.Type != "CollectionParameter") continue;
                        for (const auto& prop : node.Properties) {
                            if (ToLowerAscii(prop.Name) == "collectionpath") {
                                if (const auto* s = std::get_if<std::string>(&prop.Value); s && !s->empty()) {
                                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                                      "CollectionParameter", *s,
                                                      CookTargetKind::MaterialParameterCollection,
                                                      AssetEdgeRequirement::RequiredRuntime);
                                }
                            }
                        }
                    }
                    if (!MaterialGraphHLSL::Lower(loweredDoc, hlsl, &mgErr)) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_MATERIAL_GRAPH",
                                      file.RelativePath, mgErr.Field.empty() ? "Graph" : mgErr.Field,
                                      file.RelativePath, mgErr.Message,
                                      GetProvenance(file.NormalizedPath));
                        return;
                    }
                    for (const auto& tex : hlsl.Textures) {
                        const bool hasFallback = (!tex.Fallback.empty() && tex.Fallback != "Error");
                        const AssetEdgeRequirement req = hasFallback
                            ? AssetEdgeRequirement::OptionalWithFallback : AssetEdgeRequirement::RequiredRuntime;
                        EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                          "Node[" + std::to_string(tex.NodeID) + "].path",
                                          tex.Path, CookTargetKind::Texture, req,
                                          UsageFromMaterialColorSpace(tex.ColorSpace));
                    }
                    CachedMaterialDecalCheck& check = MaterialDecalChecks[file.NormalizedPath];
                    check.ParsedValid = true;
                    MaterialGraphHLSL::ValidateDecalMaterialEligibility(graphDoc, check.Eligibility);
                    return;
                }

                {
                    CachedMaterialDecalCheck& check = MaterialDecalChecks[file.NormalizedPath];
                    check.ParsedValid = true;
                    MaterialGraphHLSL::ValidateDecalMaterialEligibility(text, check.Eligibility);
                }

                auto scanMatBlock = [&](auto& self, const AssetBlock& blk) -> void {
                    for (const auto& prop : blk.Properties) {
                        const std::string keyLower = ToLowerAscii(prop.Key);
                        const std::string val = StripQuotes(prop.AsString());
                        if (val.empty()) continue;
                        if (keyLower == "albedomap" || keyLower == "albedopath" ||
                            keyLower == "emissivemap" || keyLower == "emissivepath") {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel, prop.Key, val,
                                              CookTargetKind::Texture, AssetEdgeRequirement::RequiredRuntime,
                                              TextureUsageTag::Color_sRGB);
                        } else if (keyLower == "normalmap" || keyLower == "normalpath" || keyLower == "detailnormalpath") {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel, prop.Key, val,
                                              CookTargetKind::Texture, AssetEdgeRequirement::RequiredRuntime,
                                              TextureUsageTag::NormalMap);
                        } else if (keyLower == "roughnessmap" || keyLower == "roughnesspath" ||
                                   keyLower == "metallicmap" || keyLower == "metallicpath" ||
                                   keyLower == "aomap" || keyLower == "aopath" ||
                                   keyLower == "ormmap" || keyLower == "ormpath" ||
                                   keyLower == "heightmap" || keyLower == "heightpath" ||
                                   keyLower == "clearcoatpath" || keyLower == "anisotropyflowpath" ||
                                   keyLower == "detailmaskpath") {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel, prop.Key, val,
                                              CookTargetKind::Texture, AssetEdgeRequirement::RequiredRuntime,
                                              TextureUsageTag::Data_Linear);
                        } else if (keyLower == "customshader" || keyLower == "shaderpath" || keyLower == "customshaderpath") {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel, prop.Key, val,
                                              CookTargetKind::Shader, AssetEdgeRequirement::RequiredRuntime);
                        }
                    }
                    for (const auto& c : blk.Children) {
                        if (c) self(self, *c);
                    }
                };
                scanMatBlock(scanMatBlock, *doc.Root);
            }

            void InspectMaterialInstanceFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();

                MaterialInstanceDocument inst;
                MaterialGraphDiagnostic mgErr;
                if (!MaterialInstanceCodec::Parse(text, inst, &mgErr)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "M001",
                                  file.RelativePath, mgErr.Field.empty() ? "MaterialInstance" : mgErr.Field,
                                  file.RelativePath, mgErr.Message,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }

                if (!inst.ParentMaterialPath.empty() && !BuiltinMasterMaterials::IsBuiltinPath(inst.ParentMaterialPath)) {
                    const CookTargetKind parentKind = InferTargetKindFromSnapshotOrPath(inst.ParentMaterialPath, &Snapshot);
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                      "ParentMaterial", inst.ParentMaterialPath,
                                      parentKind == CookTargetKind::Unknown ? CookTargetKind::Material : parentKind,
                                      AssetEdgeRequirement::RequiredRuntime);
                }

                auto emitTextureParamEdge = [&](const std::string& fieldName, const std::string& paramName,
                                                const std::string& texPath) {
                    if (texPath.empty()) {
                        return;
                    }
                    const std::string paramLower = ToLowerAscii(paramName);
                    TextureUsageTag tag = TextureUsageTag::Color_sRGB;
                    if (paramLower.find("normal") != std::string::npos) {
                        tag = TextureUsageTag::NormalMap;
                    } else if (paramLower.find("rough") != std::string::npos ||
                               paramLower.find("metal") != std::string::npos ||
                               paramLower.find("ao") != std::string::npos ||
                               paramLower.find("orm") != std::string::npos ||
                               paramLower.find("mask") != std::string::npos ||
                               paramLower.find("height") != std::string::npos) {
                        tag = TextureUsageTag::Data_Linear;
                    }
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                      fieldName, texPath,
                                      CookTargetKind::Texture, AssetEdgeRequirement::RequiredRuntime, tag);
                };

                for (const auto& [paramName, texPath] : inst.TextureOverrides) {
                    emitTextureParamEdge("TextureOverride." + paramName, paramName, texPath);
                }

                auto emitLayerEntryEdges = [&](const std::vector<MaterialLayerStackEntry>& entries,
                                               std::string_view prefix) {
                    for (size_t li = 0; li < entries.size(); ++li) {
                        const auto& entry = entries[li];
                        if (!entry.Enabled) continue;
                        const std::string fieldPrefix = std::string(prefix) + "[" + std::to_string(li) + "]";
                        if (!entry.LayerAssetPath.empty() && !MaterialLayerRegistry::IsBuiltinLayerPath(entry.LayerAssetPath)) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              fieldPrefix + ".layerAsset", entry.LayerAssetPath,
                                              CookTargetKind::MaterialLayer, AssetEdgeRequirement::RequiredRuntime);
                        }
                        if (!entry.BlendAssetPath.empty() && !MaterialLayerRegistry::IsBuiltinBlendPath(entry.BlendAssetPath)) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              fieldPrefix + ".blendAsset", entry.BlendAssetPath,
                                              CookTargetKind::MaterialLayerBlend, AssetEdgeRequirement::RequiredRuntime);
                        }
                        if (!entry.MaskTexturePath.empty() && entry.MaskTexturePath.rfind("builtin://", 0) != 0) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              fieldPrefix + ".maskTexture", entry.MaskTexturePath,
                                              CookTargetKind::Texture, AssetEdgeRequirement::RequiredRuntime,
                                              TextureUsageTag::Data_Linear);
                        }
                        for (const auto& [paramName, texPath] : entry.LayerTextureOverrides) {
                            emitTextureParamEdge(fieldPrefix + ".TextureOverrides." + paramName, paramName, texPath);
                        }
                        for (const auto& [paramName, texPath] : entry.BlendTextureOverrides) {
                            emitTextureParamEdge(fieldPrefix + ".BlendTextureOverrides." + paramName, paramName, texPath);
                        }
                    }
                };
                emitLayerEntryEdges(inst.LayerStack, "LayerStack");

                auto instLookup = [this, &dirRel](std::string_view assetPath, UUID assetUUID) -> MaterialInstanceLoadedAsset {
                    MaterialInstanceLoadedAsset loaded;
                    if (const auto* builtin = BuiltinMasterMaterials::FindBuiltin(assetPath)) {
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                        loaded.CanonicalPath = std::string(assetPath);
                        loaded.IdentityUUID = builtin->Identity;
                        loaded.Graph = *builtin;
                        return loaded;
                    }
                    const CookSnapshotFile* foundFile = nullptr;
                    {
                        if (!assetPath.empty()) {
                            std::string relPath, normKey, normErr;
                            if (NormalizeAssetPath(std::string(assetPath), dirRel, relPath, normKey, normErr)) {
                                if (const auto it = Snapshot.FileIndexByKey.find(normKey); it != Snapshot.FileIndexByKey.end()) {
                                    foundFile = &Snapshot.Files[it->second];
                                }
                            }
                        }
                        if (!foundFile && assetUUID != 0) {
                            for (const auto& candidate : Snapshot.Files) {
                                if (candidate.EmbeddedUUID == assetUUID) {
                                    foundFile = &candidate;
                                    break;
                                }
                            }
                        }
                    }
                    if (!foundFile) {
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Missing;
                        return loaded;
                    }
                    const AssetKind ak = AssetDSL::PeekAssetKindFromFile(foundFile->AbsolutePath);
                    const std::string src = FileSystem::ReadTextFile(foundFile->AbsolutePath);
                    loaded.CanonicalPath = foundFile->RelativePath;
                    loaded.IdentityUUID = foundFile->EmbeddedUUID;
                    if (ak == AssetKind::MaterialInstance) {
                        if (MaterialInstanceCodec::Parse(src, loaded.Instance, nullptr)) {
                            loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Instance;
                        } else {
                            loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                        }
                    } else if (ak == AssetKind::Material) {
                        if (MaterialGraph::Parse(src, loaded.Graph, nullptr)) {
                            loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Graph;
                        } else {
                            loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                        }
                    } else {
                        loaded.AssetKind = MaterialInstanceLoadedAsset::Kind::Invalid;
                    }
                    return loaded;
                };

                ResolvedMaterialInstance resolved;
                bool resolvedOk = false;
                {
                    struct ScopedAssetDir {
                        std::filesystem::path Prev;
                        explicit ScopedAssetDir(const std::filesystem::path& next) : Prev(FileSystem::GetAssetDirectory()) {
                            if (!next.empty()) FileSystem::SetAssetDirectory(next);
                        }
                        ~ScopedAssetDir() { FileSystem::SetAssetDirectory(Prev); }
                    } assetDirGuard(Snapshot.AssetDirectory);
                    resolvedOk = MaterialInstanceResolver::Resolve(inst, file.RelativePath, instLookup, resolved, &mgErr);
                }
                if (resolvedOk) {
                    emitLayerEntryEdges(resolved.EffectiveLayerStack, "EffectiveLayerStack");
                    for (const auto& depPath : resolved.DependencyPaths) {
                        if (depPath.empty() || BuiltinMasterMaterials::IsBuiltinPath(depPath) || depPath == file.RelativePath) {
                            continue;
                        }
                        const CookTargetKind depKind = InferTargetKindFromSnapshotOrPath(depPath, &Snapshot);
                        EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                          "TransitiveParent", depPath,
                                          depKind == CookTargetKind::Unknown ? CookTargetKind::Material : depKind,
                                          AssetEdgeRequirement::RequiredRuntime);
                    }
                    MaterialGraphDocument expandedDoc;
                    std::vector<std::string> refFuncs;
                    auto fnLookup = [this, &dirRel](std::string_view fnPath,
                                                    MaterialFunctionDocument& outFnDoc,
                                                    MaterialGraphDiagnostic* outErr) -> bool {
                        if (MaterialFunctionRegistry::IsBuiltinPath(fnPath)) {
                            return MaterialFunctionRegistry::DefaultLookup(fnPath, outFnDoc, outErr);
                        }
                        std::string relPath, normKey, normErr;
                        if (NormalizeAssetPath(std::string(fnPath), dirRel, relPath, normKey, normErr)) {
                            if (const auto it = Snapshot.FileIndexByKey.find(normKey); it != Snapshot.FileIndexByKey.end()) {
                                return MaterialFunctionCodec::Load(Snapshot.Files[it->second].AbsolutePath, outFnDoc, outErr);
                            }
                        }
                        return MaterialFunctionRegistry::DefaultLookup(fnPath, outFnDoc, outErr);
                    };
                    if (MaterialGraphFunctionInliner::ExpandDocument(
                            resolved.EffectiveMasterGraph, expandedDoc, refFuncs, fnLookup, nullptr)) {
                        for (const auto& fnRef : refFuncs) {
                            if (!MaterialFunctionRegistry::IsBuiltinPath(fnRef)) {
                                EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                                  "TransitiveFunction", fnRef,
                                                  CookTargetKind::MaterialFunction,
                                                  AssetEdgeRequirement::RequiredRuntime);
                            }
                        }
                    }
                    const MaterialGraphDocument& effectiveDoc =
                        expandedDoc.Nodes.empty() ? resolved.EffectiveMasterGraph : expandedDoc;
                    for (const auto& node : effectiveDoc.Nodes) {
                        if (node.Type != "CollectionParameter") continue;
                        for (const auto& prop : node.Properties) {
                            if (ToLowerAscii(prop.Name) == "collectionpath") {
                                if (const auto* s = std::get_if<std::string>(&prop.Value); s && !s->empty()) {
                                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                                      "CollectionParameter", *s,
                                                      CookTargetKind::MaterialParameterCollection,
                                                      AssetEdgeRequirement::RequiredRuntime);
                                }
                            }
                        }
                    }
                }
            }

            void EmitMaterialGraphNodeEdges(const CookSnapshotFile& file,
                                            const std::filesystem::path& dirRel,
                                            const std::vector<MaterialGraphNode>& nodes) {
                auto findNodePropStrCI = [](const MaterialGraphNode& n, std::string_view propLowerA,
                                             std::string_view propLowerB = {}) -> std::string {
                    for (const auto& p : n.Properties) {
                        const std::string k = ToLowerAscii(p.Name);
                        if (k == propLowerA || (!propLowerB.empty() && k == propLowerB)) {
                            if (const auto* s = std::get_if<std::string>(&p.Value)) {
                                return *s;
                            }
                        }
                    }
                    return {};
                };
                for (const auto& node : nodes) {
                    if (node.Type == "CollectionParameter") {
                        const std::string collPath = findNodePropStrCI(node, "collectionpath");
                        if (!collPath.empty()) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "CollectionParameter", collPath,
                                              CookTargetKind::MaterialParameterCollection,
                                              AssetEdgeRequirement::RequiredRuntime);
                        }
                    } else if (node.Type == "MaterialFunctionCall") {
                        const std::string fnPath = findNodePropStrCI(node, "functionpath");
                        if (!fnPath.empty() && !MaterialFunctionRegistry::IsBuiltinPath(fnPath)) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "Node[" + std::to_string(node.ID) + "].FunctionPath",
                                              fnPath, CookTargetKind::MaterialFunction,
                                              AssetEdgeRequirement::RequiredRuntime);
                        }
                    } else if (node.Type == "TextureSample" || node.Type == "TextureParameter2D" || node.Type == "TriplanarSample") {
                        const std::string texPath = findNodePropStrCI(node, "texturepath", "path");
                        if (!texPath.empty()) {
                            std::string cs = findNodePropStrCI(node, "colorspace");
                            if (cs.empty()) {
                                cs = "sRGB";
                            }
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "Node[" + std::to_string(node.ID) + "].Path",
                                              texPath, CookTargetKind::Texture,
                                              AssetEdgeRequirement::OptionalWithFallback,
                                              UsageFromMaterialColorSpace(cs));
                        }
                    }
                }
            }

            void InspectMaterialFunctionFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();

                MaterialFunctionDocument fnDoc;
                MaterialGraphDiagnostic mgErr;
                if (!MaterialFunctionCodec::Parse(text, fnDoc, &mgErr)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "M001",
                                  file.RelativePath, mgErr.Field.empty() ? "MaterialFunction" : mgErr.Field,
                                  file.RelativePath, mgErr.Message,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                EmitMaterialGraphNodeEdges(file, dirRel, fnDoc.Nodes);
            }

            void InspectMaterialLayerFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();

                MaterialLayerDocument layerDoc{};
                MaterialGraphDiagnostic mgErr{};
                if (!MaterialLayerCodec::Parse(text, layerDoc, &mgErr)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "M013",
                                  file.RelativePath, mgErr.Field.empty() ? "MaterialLayer" : mgErr.Field,
                                  file.RelativePath, mgErr.Message,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                EmitMaterialGraphNodeEdges(file, dirRel, layerDoc.Nodes);
            }

            void InspectMaterialLayerBlendFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();

                MaterialLayerBlendDocument blendDoc{};
                MaterialGraphDiagnostic mgErr{};
                if (!MaterialLayerBlendCodec::Parse(text, blendDoc, &mgErr)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "M013",
                                  file.RelativePath, mgErr.Field.empty() ? "MaterialLayerBlend" : mgErr.Field,
                                  file.RelativePath, mgErr.Message,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                EmitMaterialGraphNodeEdges(file, dirRel, blendDoc.Nodes);
            }

            void InspectTextureDescriptorFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                TextureDescriptor desc;
                if (!TextureDescriptor::Deserialize(text, desc)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_TEXTURE_DESCRIPTOR",
                                  file.RelativePath, "TextureDescriptor", file.RelativePath,
                                  "Failed to deserialize TextureDescriptor '" + file.RelativePath + "'",
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                if (desc.Source.empty()) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_MISSING_REQUIRED",
                                  file.RelativePath, "source", "",
                                  "TextureDescriptor '" + file.RelativePath + "' has empty source image path",
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                  "source", desc.Source, CookTargetKind::Texture,
                                  AssetEdgeRequirement::RequiredRuntime,
                                  UsageFromDescriptorType(desc.Type),
                                  /*viaDescriptor=*/true, file.RelativePath);
            }

            void InspectCanvasFile(const CookSnapshotFile& file) {
                const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                AssetDocument doc;
                std::string parseErr;
                if (!AssetDSL::ParseSource(text, doc, &parseErr) || !doc.Root || doc.Kind != AssetKind::Canvas) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_CANVAS",
                                  file.RelativePath, "Canvas", file.RelativePath,
                                  parseErr.empty() ? "Invalid Canvas asset" : parseErr,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }

                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                auto isBinding = [](const std::string& val) {
                    return val.size() >= 2 && val.front() == '{' && val.back() == '}';
                };
                auto walkUI = [&](auto& self, const AssetBlock& blk) -> void {
                    const std::string idLabel = blk.GetString("id", blk.Type);
                    const bool commonOptional = blk.GetBool("optional", false);
                    if (blk.Type == "Image") {
                        const std::string tex = blk.GetString("texture");
                        const bool opt = commonOptional || blk.GetBool("imageOptional", false);
                        if (!tex.empty() && !isBinding(tex)) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "UI[" + idLabel + "].texture", tex, CookTargetKind::Texture,
                                              opt ? AssetEdgeRequirement::OptionalWithFallback : AssetEdgeRequirement::RequiredRuntime,
                                              TextureUsageTag::Color_sRGB);
                        }
                    } else if (blk.Type == "Text") {
                        const std::string font = blk.GetString("font");
                        const bool opt = commonOptional || blk.GetBool("fontOptional", false);
                        if (!font.empty() && !isBinding(font)) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "UI[" + idLabel + "].font", font, CookTargetKind::Font,
                                              opt ? AssetEdgeRequirement::OptionalWithFallback : AssetEdgeRequirement::RequiredRuntime);
                        }
                    } else if (blk.Type == "CanvasTemplate") {
                        const std::string tpl = blk.GetString("source");
                        if (!tpl.empty() && !isBinding(tpl)) {
                            EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                              "UI[" + idLabel + "].source", tpl, CookTargetKind::Canvas,
                                              commonOptional ? AssetEdgeRequirement::OptionalWithFallback : AssetEdgeRequirement::RequiredRuntime);
                        }
                    }
                    for (const auto& c : blk.Children) {
                        if (c) self(self, *c);
                    }
                };
                walkUI(walkUI, *doc.Root);
            }

            void InspectAnimationFile(const CookSnapshotFile& file) {
                std::vector<AnimationDependencyEdge> deps;
                std::string err;
                if (!AnimationAssetCodec::EnumerateAnimationDependenciesFromFile(file.AbsolutePath, deps, &err)) {
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_ANIMATION",
                                  file.RelativePath, "Animation", file.RelativePath,
                                  err.empty() ? "Invalid animation asset" : err,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                for (const auto& dep : deps) {
                    const AssetEdgeRequirement req = dep.RequiredForRuntime
                        ? AssetEdgeRequirement::RequiredRuntime : AssetEdgeRequirement::EditorOnly;
                    CookTargetKind k = CookTargetKind::Unknown;
                    switch (dep.TargetKind) {
                        case AnimationDependencyKind::Skeleton: k = CookTargetKind::Skeleton; break;
                        case AnimationDependencyKind::SkeletalGeometry: k = CookTargetKind::SkeletalGeometry; break;
                        case AnimationDependencyKind::Material: k = CookTargetKind::Material; break;
                        case AnimationDependencyKind::AnimationClip: k = CookTargetKind::AnimationClip; break;
                        case AnimationDependencyKind::AnimatorController: k = CookTargetKind::AnimatorController; break;
                        case AnimationDependencyKind::SkeletalMesh: k = CookTargetKind::SkeletalMesh; break;
                        case AnimationDependencyKind::RetargetProfile: k = CookTargetKind::AnimationRetargetProfile; break;
                        case AnimationDependencyKind::PoseSearchDatabase: k = CookTargetKind::PoseSearchDatabase; break;
                        case AnimationDependencyKind::SourceImport: k = CookTargetKind::RawImportSource; break;
                        default: break;
                    }
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel, dep.OwnerField, dep.TargetReference, k, req);
                }
            }

            void InspectVFXFile(const CookSnapshotFile& file) {
                ParticleEffectDefinition def;
                uint64_t idUUID = 0;
                std::vector<VFXDiagnostic> diags;
                if (!VFXAssetCodec::LoadFromFile(PathToUtf8(file.AbsolutePath), def, &idUUID, &diags, false)) {
                    std::string msg = diags.empty() ? "Failed loading VFX asset" : diags.front().Message;
                    AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_INVALID_VFX",
                                  file.RelativePath, "ParticleEmitter", file.RelativePath, msg,
                                  GetProvenance(file.NormalizedPath));
                    return;
                }
                const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                for (const auto& dep : VFXAssetCodec::EnumerateVFXDependencies(def)) {
                    const AssetEdgeRequirement req = (dep.Role == VFXDependencyRole::EditorOnly)
                        ? AssetEdgeRequirement::EditorOnly : AssetEdgeRequirement::RequiredRuntime;
                    CookTargetKind k = CookTargetKind::Unknown;
                    TextureUsageTag tag = TextureUsageTag::None;
                    if (dep.Kind == VFXDependencyKind::Texture) { k = CookTargetKind::Texture; tag = TextureUsageTag::Color_sRGB; }
                    else if (dep.Kind == VFXDependencyKind::NormalMap) { k = CookTargetKind::Texture; tag = TextureUsageTag::NormalMap; }
                    else if (dep.Kind == VFXDependencyKind::FlowMap) { k = CookTargetKind::Texture; tag = TextureUsageTag::Data_Linear; }
                    else if (dep.Kind == VFXDependencyKind::Material) k = CookTargetKind::Material;
                    else if (dep.Kind == VFXDependencyKind::MeshSurfaceGeometry || dep.Kind == VFXDependencyKind::RenderedMesh) k = CookTargetKind::Mesh;
                    else if (dep.Kind == VFXDependencyKind::VectorField) k = CookTargetKind::VectorField;
                    else if (dep.Kind == VFXDependencyKind::ChildEffect) k = CookTargetKind::ParticleEmitter;
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                      dep.EmitterId.empty() ? "EditorLayout.editorOnlyRefs" : ("Emitter[" + dep.EmitterId + "]"),
                                      dep.Path, k, req, tag);
                }
            }

            void InspectVectorFieldFile(const CookSnapshotFile& file) {
                AssetDocument doc;
                std::string err;
                if (!AssetDSL::ParseFile(file.AbsolutePath, doc, &err) || !doc.Root) {
                    return;
                }
                std::string src = doc.Root->GetString("source", "");
                if (src.empty()) src = doc.Root->GetString("sourcePath", "");
                if (src.empty()) src = doc.Root->GetString("fgaPath", "");
                if (src.empty()) src = doc.Root->GetString("file", "");
                if (!src.empty()) {
                    const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
                    EmitReferenceEdge(file.EmbeddedUUID, file.RelativePath, dirRel,
                                      "VectorField.source", src,
                                      CookTargetKind::VectorField, AssetEdgeRequirement::RequiredRuntime);
                }
            }

            void VisitAsset(const std::string& normKey) {
                if (!RuntimeVisitedKeys.insert(normKey).second) return;
                const auto* file = FindSnapshotFile(normKey);
                if (!file) return;
                VisitAssetFile(*file);
            }

            void VisitEditorOnlyAsset(const std::string& normKey) {
                if (RuntimeVisitedKeys.contains(normKey) || !EditorOnlyVisitedKeys.insert(normKey).second) return;
                const auto* file = FindSnapshotFile(normKey);
                if (!file) return;
                VisitAssetFile(*file);
            }

            void VisitAssetFile(const CookSnapshotFile& fileRef) {
                const auto* file = &fileRef;

                const std::string ext = ToLowerAscii(PathToUtf8(PathFromUtf8(file->RelativePath).extension()));
                if (ext == ".kitescene") {
                    InspectSceneFile(*file);
                    return;
                }
                if (ext != ".kiteasset") {
                    return;
                }

                const AssetKind kind = AssetDSL::PeekAssetKindFromFile(file->AbsolutePath);
                switch (kind) {
                    case AssetKind::FoliageSpecies: {
                        FoliageSpeciesAsset sp{};
                        if (FoliageSpeciesAsset::Load(file->AbsolutePath, sp)) {
                            const std::filesystem::path dirRel = PathFromUtf8(file->RelativePath).parent_path();
                            if (!sp.MaterialPath.empty()) {
                                EmitReferenceEdge(file->EmbeddedUUID, file->RelativePath, dirRel,
                                                  "FoliageSpecies.MaterialPath", sp.MaterialPath,
                                                  CookTargetKind::Material, AssetEdgeRequirement::RequiredRuntime);
                            }
                            const uint32_t lodCount = (std::min)(sp.LODCount, 4u);
                            for (uint32_t li = 0u; li < lodCount; ++li) {
                                if (!sp.MeshPaths[li].empty()) {
                                    EmitReferenceEdge(file->EmbeddedUUID, file->RelativePath, dirRel,
                                                      "FoliageSpecies.MeshPaths[" + std::to_string(li) + "]",
                                                      sp.MeshPaths[li], CookTargetKind::Mesh,
                                                      li == 0u ? AssetEdgeRequirement::RequiredRuntime
                                                               : AssetEdgeRequirement::OptionalWithFallback);
                                }
                            }
                            if (!sp.ImpostorAlbedoPath.empty()) {
                                EmitReferenceEdge(file->EmbeddedUUID, file->RelativePath, dirRel,
                                                  "FoliageSpecies.ImpostorAlbedoPath", sp.ImpostorAlbedoPath,
                                                  CookTargetKind::Texture, AssetEdgeRequirement::OptionalWithFallback,
                                                  TextureUsageTag::Color_sRGB);
                            }
                            if (!sp.ImpostorNormalPath.empty()) {
                                EmitReferenceEdge(file->EmbeddedUUID, file->RelativePath, dirRel,
                                                  "FoliageSpecies.ImpostorNormalPath", sp.ImpostorNormalPath,
                                                  CookTargetKind::Texture, AssetEdgeRequirement::OptionalWithFallback,
                                                  TextureUsageTag::NormalMap);
                            }
                            if (!sp.ImpostorDepthPath.empty()) {
                                EmitReferenceEdge(file->EmbeddedUUID, file->RelativePath, dirRel,
                                                  "FoliageSpecies.ImpostorDepthPath", sp.ImpostorDepthPath,
                                                  CookTargetKind::Texture, AssetEdgeRequirement::OptionalWithFallback,
                                                  TextureUsageTag::Data_Linear);
                            }
                            if (!sp.DynamicFellingPrefabPath.empty()) {
                                EmitReferenceEdge(file->EmbeddedUUID, file->RelativePath, dirRel,
                                                  "FoliageSpecies.DynamicFellingPrefabPath", sp.DynamicFellingPrefabPath,
                                                  CookTargetKind::Prefab, AssetEdgeRequirement::OptionalWithFallback);
                            }
                        }
                        break;
                    }
                    case AssetKind::Prefab:
                        InspectPrefabFile(*file);
                        break;
                    case AssetKind::Material:
                        InspectMaterialFile(*file);
                        break;
                    case AssetKind::MaterialInstance:
                        InspectMaterialInstanceFile(*file);
                        break;
                    case AssetKind::MaterialFunction:
                        InspectMaterialFunctionFile(*file);
                        break;
                    case AssetKind::MaterialParameterCollection: {
                        const std::string text = FileSystem::ReadTextFile(file->AbsolutePath);
                        MaterialParameterCollectionDocument collDoc{};
                        std::string parseErr;
                        if (!MaterialParameterCollectionCodec::Parse(text, collDoc, &parseErr)) {
                            AddDiagnostic(CookGraphDiagnosticSeverity::Error, "M012",
                                          file->RelativePath, "MaterialParameterCollection",
                                          file->RelativePath,
                                          parseErr.empty() ? "Invalid MaterialParameterCollection asset" : parseErr,
                                          GetProvenance(file->NormalizedPath));
                        }
                        break;
                    }
                    case AssetKind::MaterialLayer:
                        InspectMaterialLayerFile(*file);
                        break;
                    case AssetKind::MaterialLayerBlend:
                        InspectMaterialLayerBlendFile(*file);
                        break;
                    case AssetKind::Texture:
                        InspectTextureDescriptorFile(*file);
                        break;
                    case AssetKind::Canvas:
                        InspectCanvasFile(*file);
                        break;
                    case AssetKind::ParticleEmitter:
                        InspectVFXFile(*file);
                        break;
                    case AssetKind::VectorField:
                        InspectVectorFieldFile(*file);
                        break;
                    case AssetKind::Skeleton:
                    case AssetKind::SkeletalMesh:
                    case AssetKind::AnimationClip:
                    case AssetKind::PoseSearchDatabase:
                        InspectAnimationFile(*file);
                        break;
                    case AssetKind::AnimatorController:
                        InspectAnimationFile(*file);
                        break;
                    case AssetKind::AnimationRetargetProfile: {
                        AnimationRetargetProfileDefinition rtProf;
                        if (AnimationAssetCodec::LoadRetargetProfile(PathToUtf8(file->AbsolutePath), rtProf) &&
                            rtProf.AllowRuntimeRetarget) {
                            InspectAnimationFile(*file);
                        } else {
                            AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_EDITOR_ONLY_LEAK",
                                          file->RelativePath, "AssetKind", file->RelativePath,
                                          "EditorOnly AnimationRetargetProfile reached runtime cook closure",
                                          GetProvenance(file->NormalizedPath));
                        }
                        break;
                    }
                    default:
                        break;
                }
            }

            void DetectTextureUsageConflicts() {
                for (const auto& [rawKey, records] : Graph.TextureUsagesByRawPath) {
                    bool hasDirectSRGB = false;
                    bool hasDirectNormal = false;
                    bool hasDirectLinearData = false;
                    bool hasDirectHDR = false;
                    const TextureUsageRecord* firstDirect = nullptr;
                    const TextureUsageRecord* conflictingDirect = nullptr;

                    for (const auto& rec : records) {
                        if (rec.ViaDescriptor) continue;
                        if (!firstDirect) firstDirect = &rec;
                        if (rec.Usage == TextureUsageTag::Color_sRGB) hasDirectSRGB = true;
                        else if (rec.Usage == TextureUsageTag::NormalMap) hasDirectNormal = true;
                        else if (rec.Usage == TextureUsageTag::Data_Linear) hasDirectLinearData = true;
                        else if (rec.Usage == TextureUsageTag::HDR) hasDirectHDR = true;

                        if (firstDirect && rec.Usage != firstDirect->Usage && !conflictingDirect) {
                            conflictingDirect = &rec;
                        }
                    }

                    const int distinctDirectModes =
                        (hasDirectSRGB ? 1 : 0) +
                        (hasDirectNormal ? 1 : 0) +
                        (hasDirectLinearData ? 1 : 0) +
                        (hasDirectHDR ? 1 : 0);

                    if (distinctDirectModes > 1 && firstDirect && conflictingDirect) {
                        AddDiagnostic(
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_CONFLICTING_TEXTURE_USAGE",
                            conflictingDirect->SourcePath,
                            conflictingDirect->FieldOrNode,
                            rawKey,
                            "Raw image '" + rawKey + "' is bound with conflicting color-space/usage tags (" +
                            std::string(UsageTagToString(firstDirect->Usage)) + " in '" + firstDirect->SourcePath + "' vs " +
                            std::string(UsageTagToString(conflictingDirect->Usage)) + " in '" + conflictingDirect->SourcePath +
                            "'); wrap distinct usages in separate TextureDescriptor .kiteasset files",
                            conflictingDirect->ProvenanceChain);
                    }
                }
            }

            void ValidateDecalMaterialUsages() {
                std::unordered_set<std::string> seen;
                for (const auto& usage : DecalMaterialUsages) {
                    const std::string dedupKey = usage.SourcePath + "|" + usage.FieldOrNode + "|" + usage.NormTargetKey;
                    if (!seen.insert(dedupKey).second) continue;

                    const auto* f = FindSnapshotFile(usage.NormTargetKey);
                    if (!f) continue; // Missing target already reported by LINT_MISSING_REQUIRED

                    const auto it = MaterialDecalChecks.find(usage.NormTargetKey);
                    if (it == MaterialDecalChecks.end() || !it->second.ParsedValid) {
                        continue; // Non-material or broken material already reported by LINT_INVALID_MATERIAL*
                    }
                    if (!it->second.Eligibility.Eligible) {
                        AddDiagnostic(CookGraphDiagnosticSeverity::Error,
                                      "LINT_INELIGIBLE_DECAL_MATERIAL",
                                      usage.SourcePath,
                                      usage.FieldOrNode,
                                      f->RelativePath,
                                      "Decal references ineligible material '" + f->RelativePath + "' [" +
                                          it->second.Eligibility.DiagnosticCode + "]: " + it->second.Eligibility.Reason,
                                      GetProvenance(ToLowerAscii(usage.SourcePath)));
                    }
                }
            }
        };

    } // namespace

    bool CookGraphBuilder::CaptureSnapshot(const std::filesystem::path& projectPath,
                                           CookSnapshot& outSnapshot,
                                           const CookGraphBuildOptions& options) {
        outSnapshot = CookSnapshot{};
        std::error_code ec;
        if (projectPath.empty() || !std::filesystem::is_regular_file(projectPath, ec)) {
            outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "LINT_MISSING_REQUIRED",
                PathToUtf8(projectPath), "Project", PathToUtf8(projectPath),
                "Project file does not exist: " + PathToUtf8(projectPath), {}
            });
            return false;
        }

        const auto canonProj = std::filesystem::weakly_canonical(projectPath, ec);
        outSnapshot.ProjectPath = (!ec && !canonProj.empty()) ? canonProj : std::filesystem::absolute(projectPath);
        outSnapshot.ProjectDirectory = outSnapshot.ProjectPath.parent_path();

        auto project = std::make_shared<Project>();
        ProjectSerializer serializer(project);
        if (!serializer.Deserialize(outSnapshot.ProjectPath)) {
            outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "LINT_INVALID_PROJECT",
                PathToUtf8(outSnapshot.ProjectPath), "Project", PathToUtf8(outSnapshot.ProjectPath),
                "Failed to deserialize ProjectConfig v2: " + PathToUtf8(outSnapshot.ProjectPath), {}
            });
            return false;
        }

        outSnapshot.Config = project->GetConfig();
        const auto& assetCfg = outSnapshot.Config.AssetDirectory.empty()
            ? std::filesystem::path("assets") : outSnapshot.Config.AssetDirectory;
        outSnapshot.AssetDirectory = assetCfg.is_absolute()
            ? assetCfg : (outSnapshot.ProjectDirectory / assetCfg).lexically_normal();

        const auto& scriptCfg = outSnapshot.Config.ScriptDirectory.empty()
            ? std::filesystem::path("Scripts") : outSnapshot.Config.ScriptDirectory;
        outSnapshot.ScriptDirectory = scriptCfg.is_absolute()
            ? scriptCfg : (outSnapshot.ProjectDirectory / scriptCfg).lexically_normal();
        outSnapshot.EnginePluginRoot = options.EnginePluginRoot;

        if (!std::filesystem::is_directory(outSnapshot.AssetDirectory, ec)) {
            outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "LINT_MISSING_REQUIRED",
                PathToUtf8(outSnapshot.ProjectPath), "AssetDirectory", PathToUtf8(outSnapshot.AssetDirectory),
                "Configured AssetDirectory does not exist: " + PathToUtf8(outSnapshot.AssetDirectory), {}
            });
            return false;
        }

        const auto addSnapshotFile = [&](CookSnapshotFile file) {
            const auto dupKey = outSnapshot.FileIndexByKey.find(file.NormalizedPath);
            if (dupKey != outSnapshot.FileIndexByKey.end()) {
                const auto& existing = outSnapshot.Files[dupKey->second];
                const std::string code = (file.IsPluginOverlay || existing.IsPluginOverlay)
                    ? "LINT_OVERLAY_COLLISION" : "LINT_DUPLICATE_NORMALIZED_KEY";
                outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    code,
                    file.RelativePath,
                    file.IsPluginOverlay ? ("Plugin:" + file.PluginId) : "AssetDirectory",
                    existing.RelativePath,
                    "Normalized path collision between '" + file.RelativePath + "' and '" + existing.RelativePath + "'",
                    { file.RelativePath }
                });
                return;
            }
            const size_t idx = outSnapshot.Files.size();
            outSnapshot.FileIndexByKey.emplace(file.NormalizedPath, idx);
            if (static_cast<u64>(file.EmbeddedUUID) != 0) {
                outSnapshot.FileIndexByUUID.emplace(static_cast<u64>(file.EmbeddedUUID), idx);
            }
            outSnapshot.Files.push_back(std::move(file));
        };

        std::vector<CookSnapshotFile> collected;
        for (std::filesystem::recursive_directory_iterator it(outSnapshot.AssetDirectory, ec), end;
             it != end && !ec;
             it.increment(ec)) {
            if (it->is_symlink()) {
                outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                    PathToUtf8(it->path()), "AssetDirectory", PathToUtf8(it->path()),
                    "Symlink rejected inside asset root: " + PathToUtf8(it->path()), {}
                });
                continue;
            }
            if (it->is_directory() && it->path().filename() == ".cache") {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file()) continue;

            const auto rel = std::filesystem::relative(it->path(), outSnapshot.AssetDirectory, ec);
            if (ec) continue;
            const std::string relStr = PathToUtf8(rel);
            const std::string normKey = ToLowerAscii(relStr);

            u64 embeddedId = 0;
            FileSystem::ReadFileIdentity(it->path(), embeddedId);

            CookSnapshotFile f;
            f.NormalizedPath = normKey;
            f.RelativePath = relStr;
            f.AbsolutePath = it->path();
            f.EmbeddedUUID = UUID(embeddedId);
            f.ByteSize = it->file_size(ec);
            collected.push_back(std::move(f));
        }

        // Plugin content overlays (`Plugins/<plugin-id>/...`)
        if (!outSnapshot.Config.SelectedPlugins.empty()) {
            const std::filesystem::path projectPlugins = outSnapshot.ProjectDirectory / "Plugins";
            std::filesystem::path enginePlugins = options.EnginePluginRoot;
            if (enginePlugins.empty() && std::filesystem::is_directory("Plugins", ec)) {
                enginePlugins = std::filesystem::weakly_canonical("Plugins", ec);
            }
            Plugin::DiscoveryOptions discOpts;
            if (!enginePlugins.empty()) discOpts.Roots.push_back(enginePlugins);
            if (std::filesystem::is_directory(projectPlugins, ec)) {
                discOpts.Roots.push_back(projectPlugins);
                discOpts.ProjectRoots.push_back(projectPlugins);
            }
            const auto catalog = Plugin::Discover(discOpts);
            const auto resolution = Plugin::Resolve(catalog, outSnapshot.Config.SelectedPlugins, Plugin::ProductKind::Editor);
            if (!resolution.IsValid()) {
                for (const auto& d : resolution.Diagnostics) {
                    outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "LINT_INVALID_PLUGIN",
                        PathToUtf8(d.Path), "Plugins", PathToUtf8(d.Path), d.Message, {}
                    });
                }
            } else {
                for (const auto& plugin : resolution.Plugins) {
                    std::vector<std::filesystem::path> overlayDirs;
                    bool hadExplicitContent = false;
                    for (const auto& mod : plugin.Modules) {
                        if (mod.Kind == Plugin::ModuleKind::Content) {
                            hadExplicitContent = true;
                            const auto srcRoot = mod.SourceRoot.empty()
                                ? plugin.Root : (plugin.Root / mod.SourceRoot);
                            const auto canonPluginRoot = std::filesystem::weakly_canonical(plugin.Root, ec);
                            const auto canonSrcRoot = std::filesystem::weakly_canonical(srcRoot, ec);
                            const auto relCheck = canonSrcRoot.lexically_relative(canonPluginRoot);
                            if (relCheck.empty() || relCheck.is_absolute() || *relCheck.begin() == "..") {
                                outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                                    PathToUtf8(plugin.ManifestPath), "Plugin:" + plugin.Id, PathToUtf8(srcRoot),
                                    "Plugin content sourceRoot escapes plugin root: " + PathToUtf8(srcRoot), {}
                                });
                                continue;
                            }
                            overlayDirs.push_back(srcRoot);
                        }
                    }
                    if (!hadExplicitContent && std::filesystem::is_directory(plugin.Root / "Content", ec)) {
                        overlayDirs.push_back(plugin.Root / "Content");
                    }

                    for (const auto& srcDir : overlayDirs) {
                        if (!std::filesystem::is_directory(srcDir, ec)) continue;
                        for (std::filesystem::recursive_directory_iterator it(srcDir, ec), end;
                             it != end && !ec;
                             it.increment(ec)) {
                            if (it->is_symlink()) {
                                outSnapshot.CaptureDiagnostics.push_back(CookGraphDiagnostic{
                                    CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                                    PathToUtf8(it->path()), "Plugin:" + plugin.Id, PathToUtf8(it->path()),
                                    "Plugin overlay contains forbidden symlink: " + PathToUtf8(it->path()), {}
                                });
                                continue;
                            }
                            if (!it->is_regular_file()) continue;
                            const auto rel = std::filesystem::relative(it->path(), srcDir, ec);
                            if (ec) continue;
                            const std::string mountRel = "Plugins/" + plugin.Id + "/" + PathToUtf8(rel);
                            u64 embeddedId = 0;
                            FileSystem::ReadFileIdentity(it->path(), embeddedId);
                            CookSnapshotFile f;
                            f.NormalizedPath = ToLowerAscii(mountRel);
                            f.RelativePath = mountRel;
                            f.AbsolutePath = it->path();
                            f.EmbeddedUUID = UUID(embeddedId);
                            f.IsPluginOverlay = true;
                            f.PluginId = plugin.Id;
                            f.ByteSize = it->file_size(ec);
                            collected.push_back(std::move(f));
                        }
                    }
                }
            }
        }

        // Deterministic sort before registering (authored non-overlay before overlays so collisions blame overlay deterministically)
        std::sort(collected.begin(), collected.end(), [](const CookSnapshotFile& a, const CookSnapshotFile& b) {
            if (a.IsPluginOverlay != b.IsPluginOverlay) return !a.IsPluginOverlay;
            if (a.NormalizedPath != b.NormalizedPath) return a.NormalizedPath < b.NormalizedPath;
            return a.PluginId < b.PluginId;
        });

        for (auto& f : collected) {
            addSnapshotFile(std::move(f));
        }

        ScanScriptSymbolsInDirectory(outSnapshot.ScriptDirectory, outSnapshot.DiscoveredScriptSymbols);
        return true;
    }

    bool CookGraphBuilder::BuildGraph(const CookSnapshot& snapshot,
                                      CookGraph& outGraph,
                                      const CookGraphBuildOptions& options) {
        struct ScopedBuildAssetDir {
            std::filesystem::path Prev;
            bool Active = false;
            explicit ScopedBuildAssetDir(const std::filesystem::path& next) : Prev(FileSystem::GetAssetDirectory()) {
                if (!next.empty()) {
                    FileSystem::SetAssetDirectory(next);
                    Active = true;
                }
            }
            ~ScopedBuildAssetDir() {
                if (Active) FileSystem::SetAssetDirectory(Prev);
            }
        } assetDirGuard(snapshot.AssetDirectory);

        outGraph = CookGraph{};
        outGraph.Diagnostics = snapshot.CaptureDiagnostics;

        GraphBuildState state{ snapshot, options, outGraph };

        auto seedFile = [&](const std::string& rawPath, const std::string& rootField, CookTargetKind hintKind) {
            std::string relPath, normKey, normErr;
            if (!NormalizeAssetPath(rawPath, {}, relPath, normKey, normErr)) {
                if (!normErr.empty() && normErr != "virtual reference") {
                    state.AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                                        PathToUtf8(snapshot.ProjectPath), rootField, rawPath, normErr,
                                        { PathToUtf8(snapshot.ProjectPath) });
                }
                return;
            }
            const auto* f = state.FindSnapshotFile(normKey);
            if (!f) {
                state.AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_MISSING_REQUIRED",
                                    PathToUtf8(snapshot.ProjectPath), rootField, relPath,
                                    "Configured entry root does not exist: '" + relPath + "'",
                                    { PathToUtf8(snapshot.ProjectPath) });
                return;
            }
            outGraph.EntryRoots.push_back(f->RelativePath);
            if (state.RuntimeEnqueuedKeys.insert(normKey).second) {
                outGraph.ProvenanceByAsset.emplace(normKey, std::vector<std::string>{ f->RelativePath });
                state.Queue.push_back(normKey);
            }
            TypedAssetEdge edge;
            edge.SourcePath = PathToUtf8(snapshot.ProjectPath.filename());
            edge.SourceFieldOrNode = rootField;
            edge.TargetUUID = f->EmbeddedUUID;
            edge.TargetPath = f->RelativePath;
            edge.TargetKind = hintKind;
            edge.Requirement = AssetEdgeRequirement::RequiredRuntime;
            outGraph.Edges.push_back(std::move(edge));
        };

        if (!snapshot.Config.StartScene.empty()) {
            seedFile(PathToUtf8(snapshot.Config.StartScene), "StartScene", CookTargetKind::Scene);
        }
        for (size_t i = 0; i < snapshot.Config.IncludedScenes.size(); ++i) {
            seedFile(PathToUtf8(snapshot.Config.IncludedScenes[i]),
                     "IncludedScenes[" + std::to_string(i) + "]", CookTargetKind::Scene);
        }
        for (size_t i = 0; i < snapshot.Config.DynamicAssetRoots.size(); ++i) {
            const std::string rawRoot = PathToUtf8(snapshot.Config.DynamicAssetRoots[i]);
            std::string relPath, normKey, normErr;
            const std::string field = "DynamicAssetRoots[" + std::to_string(i) + "]";
            if (!NormalizeAssetPath(rawRoot, {}, relPath, normKey, normErr)) {
                if (!normErr.empty()) {
                    state.AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_PATH_ESCAPE",
                                        PathToUtf8(snapshot.ProjectPath), field, rawRoot, normErr,
                                        { PathToUtf8(snapshot.ProjectPath) });
                }
                continue;
            }
            if (const auto* exact = state.FindSnapshotFile(normKey)) {
                seedFile(exact->RelativePath, field, InferTargetKindFromSnapshotOrPath(exact->RelativePath, &snapshot));
                continue;
            }
            // Directory dynamic root: seed every non-raw/non-retarget asset inside the subtree deterministically
            const std::string dirPrefix = normKey + "/";
            bool matchedAny = false;
            for (const auto& f : snapshot.Files) {
                if (f.NormalizedPath.rfind(dirPrefix, 0) == 0) {
                    const std::string ext = ToLowerAscii(PathToUtf8(PathFromUtf8(f.RelativePath).extension()));
                    if (IsRawDCCExtension(ext)) continue;
                    if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(f.AbsolutePath) == AssetKind::AnimationRetargetProfile) {
                        AnimationRetargetProfileDefinition rtProf;
                        if (!AnimationAssetCodec::LoadRetargetProfile(PathToUtf8(f.AbsolutePath), rtProf) || !rtProf.AllowRuntimeRetarget) {
                            continue;
                        }
                    }
                    seedFile(f.RelativePath, field, InferTargetKindFromSnapshotOrPath(f.RelativePath, &snapshot));
                    matchedAny = true;
                }
            }
            std::error_code ec;
            if (!matchedAny && !std::filesystem::exists(snapshot.AssetDirectory / PathFromUtf8(relPath), ec)) {
                state.AddDiagnostic(CookGraphDiagnosticSeverity::Error, "LINT_MISSING_REQUIRED",
                                    PathToUtf8(snapshot.ProjectPath), field, relPath,
                                    "Configured DynamicAssetRoot does not exist: '" + relPath + "'",
                                    { PathToUtf8(snapshot.ProjectPath) });
            }
        }

        if (!snapshot.Config.RenderSettings.ColorLUTPath.empty()) {
            state.EmitReferenceEdge(
                UUID(0),
                PathToUtf8(snapshot.ProjectPath.filename()),
                {},
                "RenderSettings.ColorLUTPath",
                snapshot.Config.RenderSettings.ColorLUTPath,
                CookTargetKind::Texture,
                AssetEdgeRequirement::OptionalWithFallback,
                TextureUsageTag::ColorLUT_3D);
        }

        while (!state.Queue.empty()) {
            const std::string nextKey = std::move(state.Queue.front());
            state.Queue.pop_front();
            state.VisitAsset(nextKey);
        }

        // Transitively collect assets referenced exclusively through EditorOnly edges
        // so unshared EditorOnly material textures are pruned cleanly from Data.kitepak.
        state.VisitingEditorOnly = true;
        while (!state.EditorOnlyQueue.empty()) {
            const std::string nextEdKey = std::move(state.EditorOnlyQueue.front());
            state.EditorOnlyQueue.pop_front();
            state.VisitEditorOnlyAsset(nextEdKey);
        }
        state.VisitingEditorOnly = false;

        state.DetectTextureUsageConflicts();
        state.ValidateDecalMaterialUsages();

        for (const auto& normKey : state.RuntimeVisitedKeys) {
            if (const auto* f = state.FindSnapshotFile(normKey)) {
                outGraph.ReachableRuntimeAssets.push_back(f->RelativePath);
            }
        }
        for (const auto& edKey : state.EditorOnlySeenKeys) {
            if (!state.RuntimeVisitedKeys.contains(edKey)) {
                if (const auto* f = state.FindSnapshotFile(edKey)) {
                    outGraph.EditorOnlyExcludedAssets.push_back(f->RelativePath);
                } else {
                    outGraph.EditorOnlyExcludedAssets.push_back(edKey);
                }
            }
        }
        for (const auto& sym : state.ReferencedScripts) {
            outGraph.ReferencedScriptSymbols.push_back(sym);
        }

        std::sort(outGraph.EntryRoots.begin(), outGraph.EntryRoots.end());
        outGraph.EntryRoots.erase(std::unique(outGraph.EntryRoots.begin(), outGraph.EntryRoots.end()), outGraph.EntryRoots.end());
        std::sort(outGraph.ReachableRuntimeAssets.begin(), outGraph.ReachableRuntimeAssets.end());
        std::sort(outGraph.EditorOnlyExcludedAssets.begin(), outGraph.EditorOnlyExcludedAssets.end());
        std::sort(outGraph.ReferencedScriptSymbols.begin(), outGraph.ReferencedScriptSymbols.end());

        std::sort(outGraph.RuntimePhysicsShapeUsages.begin(), outGraph.RuntimePhysicsShapeUsages.end(),
                  [](const PhysicsShapeUsageRecord& a, const PhysicsShapeUsageRecord& b) {
                      return std::tie(a.RawMeshRef, a.ShapeKindTag, a.SourcePath, a.EntityLabel) <
                             std::tie(b.RawMeshRef, b.ShapeKindTag, b.SourcePath, b.EntityLabel);
                  });
        outGraph.RuntimePhysicsShapeUsages.erase(
            std::unique(outGraph.RuntimePhysicsShapeUsages.begin(), outGraph.RuntimePhysicsShapeUsages.end(),
                        [](const PhysicsShapeUsageRecord& a, const PhysicsShapeUsageRecord& b) {
                            return a.RawMeshRef == b.RawMeshRef && a.ShapeKindTag == b.ShapeKindTag;
                        }),
            outGraph.RuntimePhysicsShapeUsages.end());

        std::sort(outGraph.Diagnostics.begin(), outGraph.Diagnostics.end(),
                  [](const CookGraphDiagnostic& a, const CookGraphDiagnostic& b) {
                      if (a.Severity != b.Severity) return static_cast<int>(a.Severity) > static_cast<int>(b.Severity);
                      if (a.SourcePath != b.SourcePath) return a.SourcePath < b.SourcePath;
                      if (a.FieldOrNode != b.FieldOrNode) return a.FieldOrNode < b.FieldOrNode;
                      if (a.Code != b.Code) return a.Code < b.Code;
                      return a.TargetPath < b.TargetPath;
                  });

        return !outGraph.HasErrors();
    }

    bool CookGraphBuilder::BuildFromProject(const std::filesystem::path& projectPath,
                                            CookSnapshot& outSnapshot,
                                            CookGraph& outGraph,
                                            const CookGraphBuildOptions& options) {
        CaptureSnapshot(projectPath, outSnapshot, options);
        return BuildGraph(outSnapshot, outGraph, options);
    }

} // namespace Kite
