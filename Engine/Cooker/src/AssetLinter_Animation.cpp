#include <Kite/AssetLinter.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/PoseSearchDatabase.hpp>
#include <Kite/RuntimeRetargetTable.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/SkeletalMorphTargets.hpp>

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

    std::string TrimCopy(std::string_view sv) {
        const size_t first = sv.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos) return {};
        const size_t last = sv.find_last_not_of(" \t\r\n");
        return std::string(sv.substr(first, last - first + 1));
    }

    std::string StripQuotes(std::string_view sv) {
        std::string s = TrimCopy(sv);
        if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
            return s.substr(1, s.size() - 2);
        }
        return s;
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

    bool IsBoneAncestor(const Skeleton& skel, int potentialAncestor, int boneIdx) {
        if (potentialAncestor < 0 || boneIdx < 0) return false;
        const size_t count = skel.GetBoneCount();
        int curr = skel.GetBones()[static_cast<size_t>(boneIdx)].ParentID;
        int guard = static_cast<int>(count) + 1;
        while (curr >= 0 && static_cast<size_t>(curr) < count && guard-- > 0) {
            if (curr == potentialAncestor) return true;
            curr = skel.GetBones()[static_cast<size_t>(curr)].ParentID;
        }
        return false;
    }

    struct LintEntityRigInfo {
        std::string SourcePath;
        std::filesystem::path DirRel;
        std::string NodeLabel;
        std::vector<std::string> Provenance;
        std::string SkeletalMeshRef;
        std::string AnimatorRef;
        std::string SkinningModeStr = "LBS";
        uint32_t ActiveMorphCount = 0u;
        bool HasLookAt = false;
        std::vector<std::string> LookAtBones;
        bool HasHandIK = false;
        struct HandTuple { std::string Upper; std::string Forearm; std::string Hand; };
        std::vector<HandTuple> HandChains;
        bool HasChainIK = false;
        struct ChainTuple { std::string Root; std::string Tip; uint32_t Length = 0; float Tolerance = 0.001f; };
        std::vector<ChainTuple> ChainIKList;
        bool HasSpringBone = false;
        std::vector<std::pair<std::string, std::string>> SpringJoints; // bone, tip
        std::vector<std::string> SpringColliderBones;
        bool SpringParamsInvalid = false;
    };

    void ParseLookAtLines(const std::vector<std::string>& lines, LintEntityRigInfo& info) {
        info.HasLookAt = true;
        for (const auto& line : lines) {
            std::string k, v;
            if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
            k = TrimCopy(k);
            if (k.starts_with("Bones[") && k.ends_with(".BoneName")) {
                info.LookAtBones.push_back(StripQuotes(v));
            }
        }
    }

    void ParseHandIKLines(const std::vector<std::string>& lines, LintEntityRigInfo& info) {
        info.HasHandIK = true;
        std::unordered_map<size_t, LintEntityRigInfo::HandTuple> byIdx;
        for (const auto& line : lines) {
            std::string k, v;
            if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
            k = TrimCopy(k);
            if (!k.starts_with("Chains[")) continue;
            const size_t rb = k.find("].", 7);
            if (rb == std::string::npos) continue;
            size_t idx = 0;
            try { idx = std::stoul(k.substr(7, rb - 7)); } catch (...) { continue; }
            const std::string_view rem = std::string_view(k).substr(rb + 2);
            if (rem == "UpperArmBoneName") byIdx[idx].Upper = StripQuotes(v);
            else if (rem == "ForearmBoneName") byIdx[idx].Forearm = StripQuotes(v);
            else if (rem == "HandBoneName") byIdx[idx].Hand = StripQuotes(v);
        }
        for (const auto& [idx, t] : byIdx) {
            (void)idx;
            info.HandChains.push_back(t);
        }
    }

    void ParseChainIKLines(const std::vector<std::string>& lines, LintEntityRigInfo& info) {
        info.HasChainIK = true;
        std::unordered_map<size_t, LintEntityRigInfo::ChainTuple> byIdx;
        for (const auto& line : lines) {
            std::string k, v;
            if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
            k = TrimCopy(k);
            if (!k.starts_with("Chains[")) continue;
            const size_t rb = k.find("].", 7);
            if (rb == std::string::npos) continue;
            size_t idx = 0;
            try { idx = std::stoul(k.substr(7, rb - 7)); } catch (...) { continue; }
            const std::string_view rem = std::string_view(k).substr(rb + 2);
            const std::string clean = StripQuotes(v);
            if (rem == "RootBoneName") byIdx[idx].Root = clean;
            else if (rem == "TipBoneName") byIdx[idx].Tip = clean;
            else if (rem == "ChainLength") { try { byIdx[idx].Length = static_cast<uint32_t>(std::stoul(clean)); } catch (...) {} }
            else if (rem == "Tolerance") { try { byIdx[idx].Tolerance = std::stof(clean); } catch (...) {} }
        }
        for (const auto& [idx, t] : byIdx) {
            (void)idx;
            info.ChainIKList.push_back(t);
        }
    }

    void ParseSpringLines(const std::vector<std::string>& lines, LintEntityRigInfo& info) {
        info.HasSpringBone = true;
        std::unordered_map<size_t, std::pair<std::string, std::string>> jointsByIdx;
        for (const auto& line : lines) {
            std::string k, v;
            if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
            k = TrimCopy(k);
            const std::string clean = StripQuotes(v);
            if (k.starts_with("Joints[")) {
                const size_t rb = k.find("].", 7);
                if (rb == std::string::npos) continue;
                size_t idx = 0;
                try { idx = std::stoul(k.substr(7, rb - 7)); } catch (...) { continue; }
                const std::string_view rem = std::string_view(k).substr(rb + 2);
                if (rem == "BoneName") jointsByIdx[idx].first = clean;
                else if (rem == "ChildTipBoneName") jointsByIdx[idx].second = clean;
                else if (rem == "Stiffness" || rem == "Damping" || rem == "WindDrag" || rem == "ColliderRadius") {
                    try {
                        const float fv = std::stof(clean);
                        if (!std::isfinite(fv) || fv < 0.0f) info.SpringParamsInvalid = true;
                    } catch (...) { info.SpringParamsInvalid = true; }
                }
            } else if (k.starts_with("Colliders[") && k.ends_with(".BoneName")) {
                info.SpringColliderBones.push_back(clean);
            } else if (k.starts_with("Colliders[") && k.ends_with(".Radius")) {
                try {
                    const float r = std::stof(clean);
                    if (!std::isfinite(r) || r < 0.0f) info.SpringParamsInvalid = true;
                } catch (...) { info.SpringParamsInvalid = true; }
            }
        }
        for (const auto& [idx, pair] : jointsByIdx) {
            (void)idx;
            info.SpringJoints.push_back(pair);
        }
    }

} // namespace

void ValidateM38AnimationAssets(const CookSnapshot& snapshot,
                                const CookGraph& graph,
                                bool isShippingProfile,
                                std::vector<CookGraphDiagnostic>& outDiagnostics) {
    (void)isShippingProfile;

    auto findProv = [&](const std::string& normKey, const std::string& fallbackPath) -> std::vector<std::string> {
        if (const auto it = graph.ProvenanceByAsset.find(normKey); it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
            return it->second;
        }
        return { fallbackPath };
    };

    std::unordered_map<std::string, std::shared_ptr<const Skeleton>> skelCache;
    auto loadSkelFromFile = [&](const CookSnapshotFile* f) -> std::shared_ptr<const Skeleton> {
        if (!f) return nullptr;
        const std::string key = NormKey(f->RelativePath);
        if (auto it = skelCache.find(key); it != skelCache.end()) return it->second;
        SkeletonDefinition def;
        std::shared_ptr<const Skeleton> rig;
        if (AnimationAssetCodec::LoadSkeleton(PathToUtf8(f->AbsolutePath), def)) {
            rig = BuildAnimationSkeleton(def);
        }
        skelCache[key] = rig;
        return rig;
    };

    // A001: Validate reachable .skelgeom MRPH sections.
    struct GeomValidationInfo {
        bool HasMorphFailure = false;
        std::string MorphError;
        bool HasZeroWeightVertex = false;
    };
    std::unordered_map<std::string, GeomValidationInfo> geomCache;

    auto checkGeomFile = [&](const CookSnapshotFile* geomFile,
                             const std::string& fieldOrNode,
                             const std::string& targetRef,
                             const std::vector<std::string>& prov) -> const GeomValidationInfo& {
        const std::string gKey = NormKey(geomFile->RelativePath);
        auto [it, inserted] = geomCache.try_emplace(gKey);
        if (inserted) {
            const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(geomFile->AbsolutePath);
            const bool hasMRPH = SectionedBinaryReader::HasSectionInBuffer(bytes, kSkeletalMorphSectionFourCC, "SKLG");
            SkeletalMeshData geom;
            std::string sig, diag;
            if (!AnimationAssetCodec::DecodeGeometry(bytes, geom, &sig, &diag)) {
                if (hasMRPH) {
                    it->second.HasMorphFailure = true;
                    it->second.MorphError = diag.empty() ? "Failed decoding SKLG/MRPH payload" : diag;
                }
            } else {
                if (hasMRPH && !geom.MorphData) {
                    it->second.HasMorphFailure = true;
                    it->second.MorphError = geom.MorphDiagnostic.empty() ? "MRPH section failed decoding" : geom.MorphDiagnostic;
                } else if (geom.MorphData) {
                    std::string mDiag;
                    if (!geom.MorphData->Validate(static_cast<uint32_t>(geom.Vertices.size()), geom.Vertices, &mDiag)) {
                        it->second.HasMorphFailure = true;
                        it->second.MorphError = mDiag.empty() ? "MRPH validation failed" : mDiag;
                    }
                }
                for (const auto& v : geom.Vertices) {
                    const uint32_t wSum = static_cast<uint32_t>(v.JointWeights[0]) +
                                          static_cast<uint32_t>(v.JointWeights[1]) +
                                          static_cast<uint32_t>(v.JointWeights[2]) +
                                          static_cast<uint32_t>(v.JointWeights[3]);
                    if (wSum == 0u) {
                        it->second.HasZeroWeightVertex = true;
                        break;
                    }
                }
            }
            if (it->second.HasMorphFailure) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "A001",
                    geomFile->RelativePath, fieldOrNode, targetRef,
                    "Corrupt or mismatched MRPH morph target payload: " + it->second.MorphError,
                    prov
                });
            }
        }
        return it->second;
    };

    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        const std::string extLower = LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);
        const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();

        if (extLower == ".skelgeom") {
            checkGeomFile(&file, "SkeletalGeometry.MRPH", file.RelativePath, prov);
            continue;
        }
        if (extLower != ".kiteasset") continue;
        const AssetKind kind = AssetDSL::PeekAssetKindFromFile(file.AbsolutePath);

        if (kind == AssetKind::PoseSearchDatabase) {
            // A003: Validate PoseSearchDatabase schema, skeleton, clips, and bone references.
            PoseSearchDatabaseDefinition dbDef;
            std::string loadErr;
            if (!AnimationAssetCodec::LoadPoseSearchDatabase(PathToUtf8(file.AbsolutePath), dbDef, &loadErr)) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "A003",
                    file.RelativePath, "PoseSearchDatabase", file.RelativePath,
                    loadErr.empty() ? "Invalid PoseSearchDatabase definition" : loadErr,
                    prov
                });
                continue;
            }
            const CookSnapshotFile* skelFile = ResolveSnapshotFile(snapshot, dbDef.SkeletonRef, dirRel);
            const auto rig = loadSkelFromFile(skelFile);
            if (!rig) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "A003",
                    file.RelativePath, "PoseSearchDatabase.skeletonRef", dbDef.SkeletonRef,
                    "PoseSearchDatabase references missing or invalid skeleton '" + dbDef.SkeletonRef + "'",
                    prov
                });
                continue;
            }
            const std::string rigSig = SkeletonDefinition::ComputeSignature(rig->GetBones());
            if (!dbDef.CompatibilitySignature.empty() && dbDef.CompatibilitySignature != rigSig) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error, "A003",
                    file.RelativePath, "PoseSearchDatabase.compatibilitySignature", dbDef.CompatibilitySignature,
                    "PoseSearchDatabase CompatibilitySignature does not match referenced skeleton",
                    prov
                });
            }
            auto checkOptBone = [&](const std::string& boneName, const char* field) {
                if (!boneName.empty() && rig->FindBoneIndex(boneName) < 0) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "A003",
                        file.RelativePath, field, boneName,
                        "PoseSearchDatabase bone '" + boneName + "' not found in skeleton",
                        prov
                    });
                }
            };
            checkOptBone(dbDef.PelvisBoneName, "PoseSearchDatabase.pelvisBone");
            checkOptBone(dbDef.LeftFootBoneName, "PoseSearchDatabase.leftFootBone");
            checkOptBone(dbDef.RightFootBoneName, "PoseSearchDatabase.rightFootBone");

            for (size_t i = 0; i < dbDef.ClipRefs.size(); ++i) {
                const CookSnapshotFile* clipFile = ResolveSnapshotFile(snapshot, dbDef.ClipRefs[i], dirRel);
                if (!clipFile) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "A003",
                        file.RelativePath, "PoseSearchDatabase.clips[" + std::to_string(i) + "]", dbDef.ClipRefs[i],
                        "PoseSearchDatabase references missing clip '" + dbDef.ClipRefs[i] + "'",
                        prov
                    });
                    continue;
                }
                AnimationClipDefinition clipDef;
                std::string clipErr;
                if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(clipFile->AbsolutePath), clipDef, &clipErr)) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "A003",
                        file.RelativePath, "PoseSearchDatabase.clips[" + std::to_string(i) + "]", dbDef.ClipRefs[i],
                        "Failed loading PoseSearch clip: " + clipErr,
                        prov
                    });
                    continue;
                }
                if (!clipDef.CompatibilitySignature.empty() && clipDef.CompatibilitySignature != rigSig) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "A003",
                        file.RelativePath, "PoseSearchDatabase.clips[" + std::to_string(i) + "]", dbDef.ClipRefs[i],
                        "PoseSearch clip CompatibilitySignature does not match database skeleton",
                        prov
                    });
                }
            }
        } else if (kind == AssetKind::AnimationRetargetProfile) {
            // A002: Validate runtime retarget profile rigs, topology, and core Root/Spine roles.
            AnimationRetargetProfileDefinition prof;
            std::string err;
            if (AnimationAssetCodec::LoadRetargetProfile(PathToUtf8(file.AbsolutePath), prof, &err) &&
                prof.AllowRuntimeRetarget) {
                const auto srcRig = loadSkelFromFile(ResolveSnapshotFile(snapshot, prof.SourceSkeletonRef, dirRel));
                const auto tgtRig = loadSkelFromFile(ResolveSnapshotFile(snapshot, prof.TargetSkeletonRef, dirRel));
                if (!srcRig || !tgtRig) {
                    outDiagnostics.push_back(CookGraphDiagnostic{
                        CookGraphDiagnosticSeverity::Error, "A002",
                        file.RelativePath, "AnimationRetargetProfile", file.RelativePath,
                        "Runtime retarget profile references missing/invalid source or target skeleton",
                        prov
                    });
                } else {
                    std::string rtDiag;
                    std::vector<std::string> rtWarns;
                    const auto table = RuntimeRetargetTable::Compile(prof, srcRig, tgtRig, &rtDiag, &rtWarns);
                    if (!table) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error, "A002",
                            file.RelativePath, "AnimationRetargetProfile", file.RelativePath,
                            "Runtime retarget profile validation failed: " + rtDiag,
                            prov
                        });
                    } else if (table->HasMissingCoreChainWarning()) {
                        outDiagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Warning, "A002",
                            file.RelativePath, "AnimationRetargetProfile.JointMappings", file.RelativePath,
                            "Runtime retarget profile lacks mapped Root or Spine chain role",
                            prov
                        });
                    }
                }
            }
        }
    }

    // Collect scene/prefab entities for A002 (IK/Spring chains) and A004 (Morph slot budget / DQS scale warning).
    std::vector<LintEntityRigInfo> entities;
    for (const auto& relPath : graph.ReachableRuntimeAssets) {
        const std::string normKey = NormKey(relPath);
        const auto idxIt = snapshot.FileIndexByKey.find(normKey);
        if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) continue;
        const CookSnapshotFile& file = snapshot.Files[idxIt->second];
        const std::string extLower = LowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
        const std::filesystem::path dirRel = PathFromUtf8(file.RelativePath).parent_path();
        const std::vector<std::string> prov = findProv(normKey, file.RelativePath);

        if (extLower == ".kitescene") {
            const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
            SceneData sceneData;
            sceneData.SetPassiveOnlyDocument(true);
            if (!SceneDataDocument::Deserialize(text, sceneData)) continue;
            auto& registry = sceneData.GetRegistry();
            for (auto entHandle : registry.view<IDComponent>()) {
                Entity ent{ entHandle, &sceneData };
                const auto* passive = sceneData.GetPassiveSections(ent);
                if (!passive) continue;
                bool edOnly = false;
                LintEntityRigInfo info;
                info.SourcePath = file.RelativePath;
                info.DirRel = dirRel;
                info.NodeLabel = "Entity[" + std::to_string(static_cast<uint64_t>(ent.GetUUID())) + "]";
                info.Provenance = prov;
                for (const auto& sec : *passive) {
                    if (sec.SectionName == "EntityStateComponent") {
                        for (const auto& line : sec.Lines) {
                            std::string k, v;
                            if (CodecYaml::TrySplitKeyValue(line, k, v) && TrimCopy(k) == "EditorOnly") {
                                const std::string clean = LowerAscii(StripQuotes(v));
                                edOnly = (clean == "true" || clean == "1");
                            }
                        }
                    } else if (sec.SectionName == "SkeletalMeshComponent") {
                        for (const auto& line : sec.Lines) {
                            std::string k, v;
                            if (!CodecYaml::TrySplitKeyValue(line, k, v)) continue;
                            k = TrimCopy(k);
                            const std::string clean = StripQuotes(v);
                            if (k == "AssetPath") info.SkeletalMeshRef = clean;
                            else if (k == "SkinningMode") info.SkinningModeStr = clean;
                            else if (k == "MorphWeightOverride") {
                                const size_t sp = clean.find_last_of(" \t");
                                if (sp != std::string::npos) {
                                    try {
                                        const float w = std::stof(clean.substr(sp + 1));
                                        if (std::isfinite(w) && std::abs(w) > 1e-4f) ++info.ActiveMorphCount;
                                    } catch (...) {}
                                }
                            }
                        }
                    } else if (sec.SectionName == "AnimatorComponent") {
                        for (const auto& line : sec.Lines) {
                            std::string k, v;
                            if (CodecYaml::TrySplitKeyValue(line, k, v) && TrimCopy(k) == "ControllerPath") {
                                info.AnimatorRef = StripQuotes(v);
                            }
                        }
                    } else if (sec.SectionName == "LookAtIKComponent") {
                        ParseLookAtLines(sec.Lines, info);
                    } else if (sec.SectionName == "HandIKComponent") {
                        ParseHandIKLines(sec.Lines, info);
                    } else if (sec.SectionName == "ChainIKComponent") {
                        ParseChainIKLines(sec.Lines, info);
                    } else if (sec.SectionName == "SpringBoneComponent") {
                        ParseSpringLines(sec.Lines, info);
                    }
                }
                if (!edOnly && (!info.SkeletalMeshRef.empty() || info.HasLookAt || info.HasHandIK || info.HasChainIK || info.HasSpringBone)) {
                    entities.push_back(std::move(info));
                }
            }
        } else if (extLower == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) == AssetKind::Prefab) {
            const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
            AssetDocument dsl;
            if (!AssetDSL::ParseSource(text, dsl) || !dsl.Root || dsl.Kind != AssetKind::Prefab) continue;
            for (const auto& child : dsl.Root->Children) {
                if (!child || (child->Type != "Node" && child->Type != "AddedNode")) continue;
                LintEntityRigInfo info;
                info.SourcePath = file.RelativePath;
                info.DirRel = dirRel;
                info.NodeLabel = "PrefabNode[" + std::to_string(child->GetUInt64("nodeUUID", 0)) + "]";
                info.Provenance = prov;
                bool edOnly = false;
                for (const auto& cBlk : child->Children) {
                    if (!cBlk || cBlk->Type != "Component") continue;
                    std::string cName = cBlk->GetString("type", "");
                    if (cName.empty()) cName = cBlk->GetString("name", "");
                    if (cName == "EntityStateComponent") {
                        for (const auto& pBlk : cBlk->Children) {
                            if (pBlk && pBlk->Type == "Property" && pBlk->GetString("path") == "EditorOnly") {
                                edOnly = pBlk->GetBool("value", false);
                            }
                        }
                    } else if (cName == "SkeletalMeshComponent") {
                        for (const auto& pBlk : cBlk->Children) {
                            if (!pBlk || pBlk->Type != "Property") continue;
                            const std::string pName = pBlk->GetString("path");
                            if (pName == "AssetPath") info.SkeletalMeshRef = pBlk->GetString("value", "");
                            else if (pName == "SkinningMode") info.SkinningModeStr = pBlk->GetString("value", "LBS");
                            else if (pName.starts_with("MorphWeightOverrides.")) {
                                const float w = pBlk->GetFloat("value", 0.0f);
                                if (std::isfinite(w) && std::abs(w) > 1e-4f) ++info.ActiveMorphCount;
                            }
                        }
                    } else if (cName == "LookAtIKComponent" || cName == "HandIKComponent" ||
                               cName == "ChainIKComponent" || cName == "SpringBoneComponent") {
                        std::vector<std::string> synthLines;
                        for (const auto& pBlk : cBlk->Children) {
                            if (pBlk && pBlk->Type == "Property") {
                                synthLines.push_back(pBlk->GetString("path") + ": " + pBlk->GetString("value"));
                            }
                        }
                        if (cName == "LookAtIKComponent") ParseLookAtLines(synthLines, info);
                        else if (cName == "HandIKComponent") ParseHandIKLines(synthLines, info);
                        else if (cName == "ChainIKComponent") ParseChainIKLines(synthLines, info);
                        else ParseSpringLines(synthLines, info);
                    }
                }
                if (!edOnly && (!info.SkeletalMeshRef.empty() || info.HasLookAt || info.HasHandIK || info.HasChainIK || info.HasSpringBone)) {
                    entities.push_back(std::move(info));
                }
            }
        }
    }

    for (const auto& ent : entities) {
        if (ent.ActiveMorphCount > kMaxActiveMorphTargetsPerDraw) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Warning, "A004",
                ent.SourcePath, ent.NodeLabel + ".SkeletalMeshComponent.MorphWeightOverrides",
                std::to_string(ent.ActiveMorphCount),
                "Active morph target override count (" + std::to_string(ent.ActiveMorphCount) +
                    ") exceeds per-draw limit of " + std::to_string(kMaxActiveMorphTargetsPerDraw),
                ent.Provenance
            });
        }

        const CookSnapshotFile* skelFile = nullptr;
        const CookSnapshotFile* geomFile = nullptr;
        if (!ent.SkeletalMeshRef.empty()) {
            if (const CookSnapshotFile* meshAsset = ResolveSnapshotFile(snapshot, ent.SkeletalMeshRef, ent.DirRel)) {
                SkeletalMeshDefinition smDef;
                if (AnimationAssetCodec::LoadSkeletalMesh(PathToUtf8(meshAsset->AbsolutePath), smDef)) {
                    const std::filesystem::path mDir = PathFromUtf8(meshAsset->RelativePath).parent_path();
                    skelFile = ResolveSnapshotFile(snapshot, smDef.SkeletonRef, mDir);
                    geomFile = ResolveSnapshotFile(snapshot, smDef.GeometryRef, mDir);
                }
            }
        }
        const auto rig = loadSkelFromFile(skelFile);

        const bool isDQS = (ent.SkinningModeStr == "DualQuaternion" || ent.SkinningModeStr == "1" ||
                            ent.SkinningModeStr == "HybridLBSDQS" || ent.SkinningModeStr == "2");
        if (isDQS) {
            bool hasNonUniformScale = false;
            if (rig) {
                for (const auto& b : rig->GetBones()) {
                    BoneTransform bind;
                    if (b.GetBindTransform(bind)) {
                        const float minS = std::min({ bind.Scale.x, bind.Scale.y, bind.Scale.z });
                        const float maxS = std::max({ bind.Scale.x, bind.Scale.y, bind.Scale.z });
                        if ((maxS - minS) > 1e-3f) {
                            hasNonUniformScale = true;
                            break;
                        }
                    }
                }
            }
            bool hasZeroWeights = false;
            if (geomFile) {
                hasZeroWeights = checkGeomFile(geomFile, ent.NodeLabel + ".SkeletalMeshComponent", ent.SkeletalMeshRef, ent.Provenance).HasZeroWeightVertex;
            }
            if (hasNonUniformScale || hasZeroWeights) {
                outDiagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning, "A004",
                    ent.SourcePath, ent.NodeLabel + ".SkeletalMeshComponent.SkinningMode",
                    ent.SkinningModeStr,
                    hasNonUniformScale
                        ? "DualQuaternion/Hybrid skinning used with non-uniform bind bone scale; consider LBS or uniform scaling"
                        : "DualQuaternion/Hybrid skinning mesh contains zero-weight vertices; normalized fallback will apply",
                    ent.Provenance
                });
            }
        }

        if (!rig) continue;

        auto emitA002Error = [&](const std::string& field, const std::string& target, const std::string& msg) {
            outDiagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error, "A002",
                ent.SourcePath, ent.NodeLabel + "." + field, target, msg, ent.Provenance
            });
        };

        for (const auto& bName : ent.LookAtBones) {
            if (bName.empty() || rig->FindBoneIndex(bName) < 0) {
                emitA002Error("LookAtIKComponent.Bones", bName, "LookAtIK references unknown bone '" + bName + "'");
            }
        }
        for (const auto& hc : ent.HandChains) {
            const int u = hc.Upper.empty() ? -1 : rig->FindBoneIndex(hc.Upper);
            const int f = hc.Forearm.empty() ? -1 : rig->FindBoneIndex(hc.Forearm);
            const int h = hc.Hand.empty() ? -1 : rig->FindBoneIndex(hc.Hand);
            if (u < 0 || f < 0 || h < 0 || !IsBoneAncestor(*rig, u, f) || !IsBoneAncestor(*rig, f, h)) {
                emitA002Error("HandIKComponent.Chains", hc.Hand,
                              "HandIK chain ('" + hc.Upper + "' -> '" + hc.Forearm + "' -> '" + hc.Hand + "') is missing bones or not strictly descendant");
            }
        }
        for (const auto& cc : ent.ChainIKList) {
            const int r = cc.Root.empty() ? -1 : rig->FindBoneIndex(cc.Root);
            const int t = cc.Tip.empty() ? -1 : rig->FindBoneIndex(cc.Tip);
            const bool validChain = (r >= 0 && t >= 0) && ((r == t && cc.Length == 1u) || IsBoneAncestor(*rig, r, t));
            if (!validChain || cc.Length == 0u || !std::isfinite(cc.Tolerance) || cc.Tolerance <= 0.0f) {
                emitA002Error("ChainIKComponent.Chains", cc.Tip,
                              "ChainIK chain ('" + cc.Root + "' -> '" + cc.Tip + "') has invalid bones, cyclic/non-descendant order, or invalid parameters");
            }
        }
        if (ent.HasSpringBone) {
            if (ent.SpringParamsInvalid) {
                emitA002Error("SpringBoneComponent", "", "SpringBoneComponent contains negative or non-finite physical parameters");
            }
            std::unordered_set<std::string> springBones;
            for (const auto& [bName, tipName] : ent.SpringJoints) {
                const int bIdx = bName.empty() ? -1 : rig->FindBoneIndex(bName);
                if (bIdx < 0) {
                    emitA002Error("SpringBoneComponent.Joints", bName, "SpringBone references unknown bone '" + bName + "'");
                } else if (!springBones.insert(bName).second) {
                    emitA002Error("SpringBoneComponent.Joints", bName, "Duplicate/cyclic SpringBone joint '" + bName + "'");
                } else if (!tipName.empty()) {
                    const int tIdx = rig->FindBoneIndex(tipName);
                    if (tIdx < 0 || tIdx == bIdx || !IsBoneAncestor(*rig, bIdx, tIdx)) {
                        emitA002Error("SpringBoneComponent.Joints", tipName,
                                      "SpringBone ChildTipBoneName '" + tipName + "' is not a strict descendant of '" + bName + "'");
                    }
                }
            }
            for (const auto& colBone : ent.SpringColliderBones) {
                if (colBone.empty() || rig->FindBoneIndex(colBone) < 0) {
                    emitA002Error("SpringBoneComponent.Colliders", colBone, "SpringBone collider references unknown bone '" + colBone + "'");
                }
            }
        }
    }
}

} // namespace Kite::Detail
