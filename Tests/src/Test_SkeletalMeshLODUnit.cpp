#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/Animator.hpp>
#include <Kite/Components.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/SkeletalGeometryCooker.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

    int g_Failures = 0;

    void Check(bool condition, const std::string& label) {
        if (!condition) {
            std::cerr << "[FAIL] " << label << "\n";
            ++g_Failures;
        } else {
            std::cout << "[PASS] " << label << "\n";
        }
    }

    struct ScopedTempDir {
        std::filesystem::path Path;
        explicit ScopedTempDir(const std::string& name) {
            std::error_code ec;
            Path = std::filesystem::temp_directory_path(ec) / ("kite_m23_b2_" + name);
            std::filesystem::remove_all(Path, ec);
            std::filesystem::create_directories(Path, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    std::shared_ptr<Kite::Skeleton> BuildChainRig6() {
        auto rig = std::make_shared<Kite::Skeleton>("ChainRig6");
        for (int b = 0; b < 6; ++b) {
            Kite::Bone bone;
            bone.Name = "B" + std::to_string(b);
            bone.ParentID = b - 1;
            bone.HasExplicitBindTRS = true;
            bone.BindTranslation = (b == 0) ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.5f, 0.0f);
            bone.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            bone.BindScale = glm::vec3(1.0f);
            bone.LocalTransform = glm::translate(glm::mat4(1.0f), bone.BindTranslation);
            rig->AddBone(bone);
        }
        rig->RebuildDerivedData();
        rig->ComputeInverseBindMatrices();
        return rig;
    }

    Kite::SkeletalMeshData BuildTessellatedTwoSlotRiggedCylinder(
        const std::shared_ptr<Kite::Skeleton>& rig,
        uint32_t radialSegments = 24u,
        uint32_t heightRings = 32u) {
        Kite::SkeletalMeshData mesh;
        mesh.Name = "RiggedTwoSlotCylinder";
        mesh.SkeletonRef = rig;
        mesh.MaterialSlots = {
            { "slot_lower", "LowerArmor", "" },
            { "slot_upper", "UpperLimb", "" }
        };

        const uint32_t halfRings = heightRings / 2u;
        const float radius = 0.45f;
        const float totalHeight = 2.5f;
        constexpr float kTwoPi = 6.28318530717958647692f;

        auto makeRingVertex = [&](uint32_t r, uint32_t s) -> Kite::SkeletalVertex {
            const float v = static_cast<float>(r) / static_cast<float>(heightRings);
            const float u = static_cast<float>(s) / static_cast<float>(radialSegments);
            const float angle = u * kTwoPi;
            const float cx = std::cos(angle);
            const float sz = std::sin(angle);
            const float y = v * totalHeight;

            Kite::SkeletalVertex vert{};
            vert.Position = glm::vec3(cx * radius, y, sz * radius);
            vert.Normal = glm::normalize(glm::vec3(cx, 0.0f, sz));
            vert.Tangent = glm::vec4(glm::normalize(glm::vec3(-sz, 0.0f, cx)), 1.0f);
            vert.TexCoord = glm::vec2(u, v);
            vert.Color = (r <= halfRings) ? glm::vec4(0.9f, 0.2f, 0.2f, 1.0f)
                                          : glm::vec4(0.2f, 0.9f, 0.2f, 1.0f);

            const float boneCoord = v * 5.0f;
            const int b0 = std::clamp(static_cast<int>(std::floor(boneCoord)), 0, 5);
            const int b1 = std::min(5, b0 + 1);
            const float frac = boneCoord - static_cast<float>(b0);
            if (b0 == b1) {
                vert.AddBoneData(b0, 1.0f);
            } else {
                vert.AddBoneData(b0, 1.0f - frac);
                vert.AddBoneData(b1, frac);
                if (b1 >= 3 && b0 >= 2) {
                    vert.AddBoneData(1, 0.15f);
                }
            }
            vert.NormalizeWeights(0);
            return vert;
        };

        const uint32_t stride = radialSegments + 1u;
        mesh.Vertices.reserve(static_cast<size_t>(heightRings + 1u) * stride);
        for (uint32_t r = 0; r <= heightRings; ++r) {
            for (uint32_t s = 0; s <= radialSegments; ++s) {
                mesh.Vertices.push_back(makeRingVertex(r, s));
            }
        }

        const uint32_t sub0Start = 0u;
        for (uint32_t r = 0; r < halfRings; ++r) {
            for (uint32_t s = 0; s < radialSegments; ++s) {
                const uint32_t i0 = r * stride + s;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * stride + s;
                const uint32_t i3 = i2 + 1u;
                mesh.Indices.push_back(i0); mesh.Indices.push_back(i2); mesh.Indices.push_back(i1);
                mesh.Indices.push_back(i1); mesh.Indices.push_back(i2); mesh.Indices.push_back(i3);
            }
        }
        const uint32_t sub0Count = static_cast<uint32_t>(mesh.Indices.size()) - sub0Start;

        const uint32_t sub1Start = static_cast<uint32_t>(mesh.Indices.size());
        for (uint32_t r = halfRings; r < heightRings; ++r) {
            for (uint32_t s = 0; s < radialSegments; ++s) {
                const uint32_t i0 = r * stride + s;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * stride + s;
                const uint32_t i3 = i2 + 1u;
                mesh.Indices.push_back(i0); mesh.Indices.push_back(i2); mesh.Indices.push_back(i1);
                mesh.Indices.push_back(i1); mesh.Indices.push_back(i2); mesh.Indices.push_back(i3);
            }
        }
        const uint32_t sub1Count = static_cast<uint32_t>(mesh.Indices.size()) - sub1Start;

        mesh.Submeshes = {
            { sub0Start, sub0Count, 0u },
            { sub1Start, sub1Count, 1u }
        };
        mesh.ComputeJointInfluenceBounds();
        mesh.BoundsMin = mesh.BoundsMax = mesh.Vertices.front().Position;
        for (const auto& v : mesh.Vertices) {
            mesh.BoundsMin = glm::min(mesh.BoundsMin, v.Position);
            mesh.BoundsMax = glm::max(mesh.BoundsMax, v.Position);
        }
        return mesh;
    }

    float ComputeMaterialSeamMaxGap(const Kite::SkeletalMeshLODLevel& level, float seamY) {
        std::vector<glm::vec3> sub0Seam, sub1Seam;
        for (const auto& sub : level.Submeshes) {
            const uint32_t end = sub.FirstIndex + sub.IndexCount;
            for (uint32_t k = sub.FirstIndex; k < end; ++k) {
                const glm::vec3& p = level.Vertices[level.Indices[k]].Position;
                if (std::abs(p.y - seamY) < 1e-3f) {
                    if (sub.MaterialSlot == 0u) sub0Seam.push_back(p);
                    else if (sub.MaterialSlot == 1u) sub1Seam.push_back(p);
                }
            }
        }
        if (sub0Seam.empty() || sub1Seam.empty()) return 999.0f;
        float maxGap = 0.0f;
        for (const auto& p0 : sub0Seam) {
            float best = 999.0f;
            for (const auto& p1 : sub1Seam) {
                best = std::min(best, glm::length(p0 - p1));
            }
            maxGap = std::max(maxGap, best);
        }
        return maxGap;
    }

    void Test1_DecimationContractAndDeterminism() {
        std::cout << "\n--- Test 1: Skeletal Decimation, Contract, Seams & Determinism ---\n";
        auto rig = BuildChainRig6();
        auto src = BuildTessellatedTwoSlotRiggedCylinder(rig, 24u, 32u);
        std::string err;
        Check(src.Validate(&err), "Base rigged 2-slot cylinder validates cleanly");

        Kite::SkeletalMeshLODProfile profile;
        profile.LevelCount = 4u;
        profile.TargetRatios = { 1.0f, 0.50f, 0.25f, 0.10f };
        profile.MaxRelativeErrors = { 0.0f, 0.05f, 0.12f, 0.25f };
        profile.ActiveBoneCountTargets = { 0u, 0u, 0u, 0u };
        profile.LockMaterialSeams = true;

        auto resA = Kite::SkeletalMeshLODBuilder::Build(src, profile);
        auto resB = Kite::SkeletalMeshLODBuilder::Build(src, profile);
        Check(resA.Success && resB.Success, "SkeletalMeshLODBuilder::Build succeeded deterministically");
        Check(resA.Chain.Levels.size() == 4u, "Built 4 skeletal LOD levels");

        const uint32_t t0 = resA.Chain.Levels[0].TriangleCount();
        const uint32_t t1 = resA.Chain.Levels[1].TriangleCount();
        const uint32_t t2 = resA.Chain.Levels[2].TriangleCount();
        const uint32_t t3 = resA.Chain.Levels[3].TriangleCount();
        Check(t0 == src.Indices.size() / 3u, "LOD0 preserves exact source triangle count");
        Check(t1 < t0 && t2 < t1 && t3 < t2,
              "Skeletal LOD triangle counts decrease strictly (" + std::to_string(t0) + " -> " +
              std::to_string(t1) + " -> " + std::to_string(t2) + " -> " + std::to_string(t3) + ")");
        Check(t1 <= static_cast<uint32_t>(t0 * 0.65f) &&
              t2 <= static_cast<uint32_t>(t0 * 0.40f) &&
              t3 <= static_cast<uint32_t>(t0 * 0.25f),
              "Skeletal LOD1/2/3 approach 50/25/10% reduction targets");

        for (size_t i = 0; i < resA.Chain.Levels.size(); ++i) {
            const auto& lvl = resA.Chain.Levels[i];
            std::string valErr;
            Check(Kite::SkeletalMeshLODBuilder::ValidateLevel(lvl, rig.get(), src.MaterialSlots.size(), &valErr),
                  "LOD" + std::to_string(i) + " passes strict SkeletalVertex & submesh validation");
            Check(lvl.Submeshes.size() == 2u &&
                  lvl.Submeshes[0].MaterialSlot == 0u &&
                  lvl.Submeshes[1].MaterialSlot == 1u,
                  "LOD" + std::to_string(i) + " preserves exact 2 material slots");
            const float seamGap = ComputeMaterialSeamMaxGap(lvl, 1.25f);
            Check(seamGap <= 1e-4f,
                  "LOD" + std::to_string(i) + " locked material seam gap <= 1e-4 (" + std::to_string(seamGap) + ")");
        }

        std::vector<uint8_t> bytesA, bytesB;
        Check(Kite::SkeletalMeshLODBuilder::SerializeLODSection(resA.Chain, bytesA, &err) &&
              Kite::SkeletalMeshLODBuilder::SerializeLODSection(resB.Chain, bytesB, &err) &&
              bytesA == bytesB,
              "Repeated SkeletalMeshLODBuilder builds serialize identically byte-for-byte");
    }

    void Test2_CompactPrefixBoneLODPlanRemapping() {
        std::cout << "\n--- Test 2: M22 BoneLODPlan Compact Prefix Remapping & Guards ---\n";
        auto rig = BuildChainRig6();
        auto src = BuildTessellatedTwoSlotRiggedCylinder(rig, 20u, 24u);

        Kite::SkeletalMeshLODProfile profile;
        profile.LevelCount = 4u;
        profile.MaxRelativeErrors = { 0.0f, 0.05f, 0.12f, 0.25f };
        profile.ActiveBoneCountTargets = { 0u, 4u, 3u, 2u };

        auto res = Kite::SkeletalMeshLODBuilder::Build(src, profile);
        Check(res.Success && res.Chain.Levels.size() == 4u, "Built compact-prefix skeletal LOD chain");
        Check(!res.Chain.Levels[0].CompactPrefixPalette && res.Chain.Levels[0].ActiveBoneCount == 6u,
              "LOD0 remains unremapped full 6-bone skeleton");

        const uint32_t expectedActive[4] = { 6u, 4u, 3u, 2u };
        for (uint32_t l = 1u; l < 4u; ++l) {
            const auto& lvl = res.Chain.Levels[l];
            Kite::BoneLODPlan refPlan;
            Check(rig->BuildPrefixBoneLODPlan(expectedActive[l], {}, refPlan),
                  "Reference BuildPrefixBoneLODPlan succeeded for LOD" + std::to_string(l));
            Check(lvl.CompactPrefixPalette &&
                  lvl.ActiveBoneCount == expectedActive[l] &&
                  lvl.MaxReferencedJoint < expectedActive[l] &&
                  lvl.BoneLODLayoutHash == refPlan.LayoutHash,
                  "LOD" + std::to_string(l) + " explicitly remapped to compact prefix ActiveBoneCount=" +
                  std::to_string(expectedActive[l]) + " (maxJoint=" + std::to_string(lvl.MaxReferencedJoint) + ")");

            bool prunedEmpty = true;
            for (size_t b = expectedActive[l]; b < lvl.JointBounds.size(); ++b) {
                if (lvl.JointBounds[b].Valid) prunedEmpty = false;
            }
            Check(lvl.JointBounds.size() == 6u && prunedEmpty && lvl.JointBounds[expectedActive[l] - 1u].Valid,
                  "LOD" + std::to_string(l) + " recomputed conservative JointBounds onto retained prefix");
        }

        // Guard 1: Non-contiguous RequiredBones on a branched rig rejects compact prefix remap cleanly.
        auto branchedRig = std::make_shared<Kite::Skeleton>("BranchedRig");
        auto addBone = [&](const std::string& name, int parent, const glm::vec3& t) {
            Kite::Bone bn;
            bn.Name = name; bn.ParentID = parent; bn.HasExplicitBindTRS = true;
            bn.BindTranslation = t; bn.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); bn.BindScale = glm::vec3(1.0f);
            bn.LocalTransform = glm::translate(glm::mat4(1.0f), t);
            branchedRig->AddBone(bn);
        };
        addBone("Root", -1, {0,0,0});       // 0
        addBone("BranchA", 0, {-1,1,0});    // 1
        addBone("BranchA1", 1, {-1,2,0});   // 2
        addBone("BranchB", 0, {1,1,0});     // 3
        addBone("BranchB1", 3, {1,2,0});    // 4
        branchedRig->RebuildDerivedData();
        branchedRig->ComputeInverseBindMatrices();
        Kite::BoneLODPlan nonContigPlan;
        const uint32_t reqB[1] = { 4u };
        Check(branchedRig->BuildPrefixBoneLODPlan(2u, reqB, nonContigPlan) &&
              !Kite::SkeletalMeshLODBuilder::IsContiguousPrefixPlan(nonContigPlan),
              "Branched rig prefix=2 + required={4} yields non-contiguous BoneLODPlan ({0,1,3,4})");
        std::vector<Kite::SkeletalVertex> dummyOut;
        std::string remapDiag;
        Check(!Kite::SkeletalMeshLODBuilder::RemapVerticesToPrefixBoneLODPlan(
                  *branchedRig, nonContigPlan, src.Vertices, dummyOut, &remapDiag) && !remapDiag.empty(),
              "RemapVerticesToPrefixBoneLODPlan rejects non-contiguous BoneLODPlan with diagnostic");

        // Guard 2: Non-DirectAncestorSkinning IBM rejects unsafe vertex index remap.
        auto weirdRig = std::make_shared<Kite::Skeleton>(*rig);
        weirdRig->GetBones()[5].InverseBindMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(9.0f, 0.0f, 0.0f));
        Kite::BoneLODPlan weirdPlan;
        Check(weirdRig->BuildPrefixBoneLODPlan(3u, {}, weirdPlan) && weirdPlan.DirectAncestorSkinning[5] == 0u,
              "Non-standard IBM triggers DirectAncestorSkinning == 0");
        remapDiag.clear();
        Check(!Kite::SkeletalMeshLODBuilder::RemapVerticesToPrefixBoneLODPlan(
                  *weirdRig, weirdPlan, src.Vertices, dummyOut, &remapDiag) && !remapDiag.empty(),
              "RemapVerticesToPrefixBoneLODPlan rejects non-DirectAncestorSkinning pruned joint");
    }

    void Test3_UnsupportedDeformationAndIncompatibleFallback() {
        std::cout << "\n--- Test 3 & 4: Unsupported Deformation & Incompatible Derived LOD Fallback ---\n";
        auto rig = BuildChainRig6();
        auto src = BuildTessellatedTwoSlotRiggedCylinder(rig, 16u, 16u);
        src.DeformationSupport = Kite::SkeletalDeformationSupport::UnsupportedMorphTargets;
        src.DeformationDiagnostic = "Morph targets present";

        Kite::SkeletalMeshLODProfile profile;
        profile.ActiveBoneCountTargets = { 0u, 4u, 3u, 2u };
        auto unsupRes = Kite::SkeletalMeshLODBuilder::Build(src, profile);
        Check(unsupRes.Success &&
              unsupRes.Chain.Levels.size() == 1u &&
              unsupRes.Chain.DeformationSupport == Kite::SkeletalDeformationSupport::UnsupportedMorphTargets &&
              unsupRes.Chain.Levels[0].StopReason == Kite::SkeletalMeshLODStopReason::UnsupportedDeformation &&
              !unsupRes.Diagnostics.empty(),
              "Unsupported morph deformation retains valid base LOD0 only with diagnostic");

        src.LODChain = std::make_shared<Kite::SkeletalMeshLODChain>(unsupRes.Chain);
        auto unsupMesh = Kite::SkeletalMesh::Create(src);
        Check(unsupMesh != nullptr, "Published SkeletalMesh with unsupported deformation stays valid");
        auto unsupView = unsupMesh->ResolveLODLevel(2u);
        Check(unsupView.SelectedLOD == 0u && unsupView.FellBackToBase &&
              unsupView.Diagnostic.find("SKELETAL_LOD_FALLBACK_UNSUPPORTED_DEFORMATION") != std::string::npos,
              "ResolveLODLevel(2) on unsupported deformation falls back to base LOD0 with diagnostic");

        src.DeformationSupport = Kite::SkeletalDeformationSupport::RigidOrLinearBlendSkinning;
        src.DeformationDiagnostic.clear();
        src.LODChain.reset();
        auto validRes = Kite::SkeletalMeshLODBuilder::Build(src, profile);
        Check(validRes.Success && validRes.Chain.Levels.size() == 4u, "Built valid 4-level skeletal LOD chain");

        auto tamperedData = src;
        tamperedData.LODChain = std::make_shared<Kite::SkeletalMeshLODChain>(validRes.Chain);
        tamperedData.LODChain->Levels[1].BoneLODLayoutHash ^= 0xDEADBEEFull;
        tamperedData.LODChain->Levels[2].Vertices[0].JointIndices[0] = 5u;
        tamperedData.LODChain->Levels[3].Submeshes[0].MaterialSlot = 99u;

        auto tamperedMesh = Kite::SkeletalMesh::Create(tamperedData);
        Check(tamperedMesh != nullptr, "Published SkeletalMesh stays valid despite tampered derived LODs");

        auto r1 = tamperedMesh->ResolveLODLevel(1u);
        auto r2 = tamperedMesh->ResolveLODLevel(2u);
        auto r3 = tamperedMesh->ResolveLODLevel(3u);
        auto r9 = tamperedMesh->ResolveLODLevel(9u);
        Check(r1.SelectedLOD == 0u && r1.FellBackToBase &&
              r1.Diagnostic.find("SKELETAL_LOD_FALLBACK_INCOMPATIBLE") != std::string::npos,
              "Mismatched BoneLODLayoutHash falls back to valid base LOD0 with diagnostic");
        Check(r2.SelectedLOD == 0u && r2.FellBackToBase &&
              r2.Diagnostic.find("SKELETAL_LOD_FALLBACK_INCOMPATIBLE") != std::string::npos,
              "Compact prefix OOB joint index falls back to valid base LOD0 with diagnostic");
        Check(r3.SelectedLOD == 0u && r3.FellBackToBase &&
              r3.Diagnostic.find("SKELETAL_LOD_FALLBACK_INCOMPATIBLE") != std::string::npos,
              "Invalid derived material slot falls back to valid base LOD0 with diagnostic");
        Check(r9.SelectedLOD == 0u && r9.FellBackToBase &&
              r9.Diagnostic.find("SKELETAL_LOD_FALLBACK_UNAVAILABLE") != std::string::npos,
              "Out-of-range LOD request falls back to valid base LOD0 with diagnostic");
    }

    void Test5_KTDCv3CodecCorruptRecoveryAndLegacyKSMB() {
        std::cout << "\n--- Test 5: KTDC v3 SKLG Codec, Corrupt LODS Recovery & Legacy KSMB v3 ---\n";
        auto rig = BuildChainRig6();
        auto src = BuildTessellatedTwoSlotRiggedCylinder(rig, 16u, 16u);
        const std::string rigSig = Kite::SkeletonDefinition::ComputeSignature(rig->GetBones());

        Kite::SkeletalMeshLODProfile profile;
        profile.ActiveBoneCountTargets = { 0u, 4u, 3u, 2u };
        const Kite::SHA256Digest key = Kite::SHA256Hasher::ComputeString("test5-key");

        std::vector<uint8_t> ktdcBytes;
        std::string err;
        Kite::SkeletalMeshLODChain builtChain;
        Check(Kite::AnimationAssetCodec::EncodeGeometryWithLODs(
                  src, rigSig, key, profile, true, ktdcBytes, &err, &builtChain),
              "EncodeGeometryWithLODs emitted KTDC v3 SKLG binary");
        Check(ktdcBytes.size() > 80u && std::memcmp(ktdcBytes.data(), "KTDC", 4) == 0,
              "Encoded payload starts with KTDC magic");

        Kite::SkeletalMeshData decoded;
        std::string decodedSig;
        Check(Kite::AnimationAssetCodec::DecodeGeometry(ktdcBytes, decoded, &decodedSig, &err, rigSig) &&
              decodedSig == rigSig &&
              decoded.LODChain != nullptr &&
              decoded.LODChain->Levels.size() == 4u &&
              decoded.LODDiagnostic.empty(),
              "DecodeGeometry round-trips KTDC v3 SKLG with full 4-level LOD chain");
        Check(decoded.LODChain->Levels[2].CompactPrefixPalette &&
              decoded.LODChain->Levels[2].ActiveBoneCount == 3u,
              "Decoded LOD2 preserves compact prefix ActiveBoneCount=3 metadata");

        Kite::SectionedBinaryReader reader;
        Check(reader.Parse(ktdcBytes, Kite::kSkeletalGeometryKTDCDomain), "SectionedBinaryReader parsed SKLG");
        const auto* lodSec = reader.FindSection("LODS");
        Check(lodSec != nullptr && (lodSec->SectionFlags & Kite::KTDC_SECTION_OPTIONAL_FALLBACK) != 0u,
              "LODS section carries KTDC_SECTION_OPTIONAL_FALLBACK flag");
        if (lodSec != nullptr && lodSec->Size64 > 8u) {
            std::vector<uint8_t> corruptBytes = ktdcBytes;
            corruptBytes[static_cast<size_t>(lodSec->Offset64) + 8u] ^= 0xFFu;
            Kite::SkeletalMeshData recovered;
            Check(Kite::AnimationAssetCodec::DecodeGeometry(corruptBytes, recovered, nullptr, &err, rigSig) &&
                  recovered.Vertices.size() == src.Vertices.size() &&
                  recovered.LODChain != nullptr &&
                  recovered.LODChain->Levels.size() == 1u &&
                  recovered.LODDiagnostic.find("SKELETAL_LODS_FALLBACK_TO_LOD0") != std::string::npos,
                  "Corrupt optional LODS section recovers valid base LOD0 with explicit diagnostic");
        }

        std::vector<uint8_t> rawBytes;
        Check(Kite::AnimationAssetCodec::EncodeGeometry(src, rigSig, rawBytes, &err) &&
              rawBytes.size() >= 8u && rawBytes[4] == 3u,
              "Legacy EncodeGeometry still emits raw KSMB v3 header");
        Kite::SkeletalMeshData rawDecoded;
        Check(Kite::AnimationAssetCodec::DecodeGeometry(rawBytes, rawDecoded, nullptr, &err, rigSig) &&
              rawDecoded.Vertices.size() == src.Vertices.size(),
              "DecodeGeometry still decodes raw KSMB v3 cleanly");
    }

    void Test6_DerivedCacheInvalidationAndProjectCookerKTPKv2() {
        std::cout << "\n--- Test 6: DerivedCacheStore Invalidation & ProjectCooker KTPK v2 Parity ---\n";
        auto rig = BuildChainRig6();
        auto src = BuildTessellatedTwoSlotRiggedCylinder(rig, 16u, 16u);
        const std::string rigSig = Kite::SkeletonDefinition::ComputeSignature(rig->GetBones());

        Kite::ProjectCookProfileConfig profDev{};
        profDev.Name = "Development";
        profDev.GenerateMeshLODs = true;
        profDev.MaxMeshLODLevels = 4u;
        Kite::ProjectCookProfileConfig profLow = profDev;
        profLow.MaxMeshLODLevels = 2u;

        const auto devHash = Kite::DerivedCacheStore::ComputeCookProfileHash(profDev);
        const auto lowHash = Kite::DerivedCacheStore::ComputeCookProfileHash(profLow);
        const auto lodProf = Kite::SkeletalGeometryCooker::MakeSkeletalLODProfileForCookProfile(profDev, rig->GetBoneCount());
        auto lodProfAlt = lodProf;
        lodProfAlt.ActiveBoneCountTargets[2] = 2u;

        const auto srcHashA = Kite::SHA256Hasher::ComputeString("geom-v1");
        const auto srcHashB = Kite::SHA256Hasher::ComputeString("geom-v2");
        const auto skelHashA = Kite::SHA256Hasher::ComputeString("skel-v1");
        const auto skelHashB = Kite::SHA256Hasher::ComputeString("skel-v2");

        const auto kBase = Kite::SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(101ull, "anim/Hero.skelgeom", srcHashA, skelHashA, devHash, lodProf, true);
        const auto kSame = Kite::SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(101ull, "anim/Hero.skelgeom", srcHashA, skelHashA, devHash, lodProf, true);
        const auto kSrcChg = Kite::SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(101ull, "anim/Hero.skelgeom", srcHashB, skelHashA, devHash, lodProf, true);
        const auto kSkelChg = Kite::SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(101ull, "anim/Hero.skelgeom", srcHashA, skelHashB, devHash, lodProf, true);
        const auto kProfChg = Kite::SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(101ull, "anim/Hero.skelgeom", srcHashA, skelHashA, lowHash, lodProf, true);
        const auto kLodChg = Kite::SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(101ull, "anim/Hero.skelgeom", srcHashA, skelHashA, devHash, lodProfAlt, true);
        Check(kBase == kSame, "ComputeSkeletalMeshProductKey is deterministic for identical inputs");
        Check(kBase != kSrcChg && kBase != kSkelChg && kBase != kProfChg && kBase != kLodChg,
              "ComputeSkeletalMeshProductKey invalidates on source, skeleton, cook profile, and LOD profile edits");

        ScopedTempDir temp("cook_ktpk");
        const auto projRoot = temp.Path / "Project";
        const auto assetsDir = projRoot / "Assets";
        const auto animDir = assetsDir / "anim";
        const auto outDir = temp.Path / "CookedOut";
        std::filesystem::create_directories(animDir);
        std::filesystem::create_directories(outDir);

        auto proj = std::make_shared<Kite::Project>();
        proj->GetConfig().Name = "SkelLODCookTest";
        proj->GetConfig().AssetDirectory = "Assets";
        proj->GetConfig().StartScene = "scenes/Empty.kitescene";
        proj->GetConfig().CookProfiles = { profDev };
        std::filesystem::create_directories(assetsDir / "scenes");
        Kite::FileSystem::WriteTextFileAtomically(
            assetsDir / "scenes/Empty.kitescene",
            "Scene {\n  version = 3\n  name = \"Empty\"\n}\n");
        const auto projFile = projRoot / "SkelLODCookTest.kiteproj";
        Kite::ProjectSerializer serializer(proj);
        Check(serializer.Serialize(projFile), "Saved test project config");

        Kite::SkeletonDefinition skelDef;
        skelDef.Id = "skel-test6";
        skelDef.Name = "Hero_Skeleton";
        skelDef.Bones = rig->GetBones();
        skelDef.CompatibilitySignature = rigSig;
        Check(Kite::AnimationAssetCodec::SaveSkeleton(Kite::PathToUtf8(animDir / "Hero_Skeleton.kiteasset"), skelDef),
              "Saved skeleton asset");
        Check(Kite::AnimationAssetCodec::BakeSkeletalMeshGeometry(
                  Kite::PathToUtf8(animDir / "Hero_Geo.skelgeom"), src, rigSig),
              "Baked source raw .skelgeom");

        Kite::SkeletalMeshDefinition meshDef;
        meshDef.Id = "mesh-test6";
        meshDef.Name = "Hero_Mesh";
        meshDef.SkeletonRef = "Hero_Skeleton.kiteasset";
        meshDef.GeometryRef = "Hero_Geo.skelgeom";
        meshDef.MaterialSlots = src.MaterialSlots;
        Check(Kite::AnimationAssetCodec::SaveSkeletalMesh(Kite::PathToUtf8(animDir / "Hero_Mesh.kiteasset"), meshDef),
              "Saved SkeletalMesh asset");

        Kite::CookSettings cookSettings;
        cookSettings.ProjectPath = projFile;
        cookSettings.AssetDirectory = assetsDir;
        cookSettings.OutputDirectory = outDir;
        cookSettings.BakeMeshesToBinary = true;
        cookSettings.CookTextures = false;
        cookSettings.IncludeShaders = false;
        cookSettings.PrewarmShaders = false;
        cookSettings.CopyExecutables = false;
        cookSettings.RunAssetLintPreflight = false;
        cookSettings.VerifyStagedRuntimeContent = false;
        cookSettings.Profile = Kite::CookProfile::Development;

        const auto cookRes = Kite::ProjectCooker::CookProject(cookSettings);
        Check(cookRes.Success, "ProjectCooker cooked project with skeletal LODs: " + cookRes.ErrorMessage);

        const auto pkgPath = outDir / "Data.kitepak";
        Kite::Package pkg;
        Check(pkg.Open(pkgPath) && pkg.HasEntry("anim/Hero_Geo.skelgeom"),
              "KTPK v2 contains cooked anim/Hero_Geo.skelgeom");

        std::vector<uint8_t> pkgGeomBytes;
        Check(pkg.TryReadEntry("anim/Hero_Geo.skelgeom", pkgGeomBytes) &&
              pkgGeomBytes.size() > 80u && std::memcmp(pkgGeomBytes.data(), "KTDC", 4) == 0,
              "Packaged anim/Hero_Geo.skelgeom is KTDC v3 container");

        const auto prevAssetDir = Kite::FileSystem::GetAssetDirectory();
        Kite::AnimationResourceCache::Get().Clear();
        Check(Kite::FileSystem::MountPackage(pkgPath), "Mounted KTPK v2 read-only");
        Check(Kite::FileSystem::HasMountedPackage(), "FileSystem reports active read-only mounted package");

        std::string loadDiag;
        auto packagedMesh = Kite::LoadAnimationMesh("anim/Hero_Mesh.kiteasset", "", &loadDiag);
        Kite::FileSystem::UnmountPackage();
        if (!prevAssetDir.empty()) {
            Kite::FileSystem::SetAssetDirectory(prevAssetDir);
        }

        Check(packagedMesh != nullptr && packagedMesh->GetLODCount() == 4u,
              "LoadAnimationMesh from mounted KTPK v2 loaded 4-level skeletal LOD mesh: " + loadDiag);
        if (packagedMesh) {
            const auto v0 = packagedMesh->ResolveLODLevel(0u);
            const auto v2 = packagedMesh->ResolveLODLevel(2u);
            Check(!v0.CompactPrefixPalette && v2.SelectedLOD == 2u &&
                  v2.CompactPrefixPalette && v2.ActiveBoneCount == 3u &&
                  v2.Indices.size() < v0.Indices.size(),
                  "Packaged KTPK v2 LOD2 has reduced triangles and compact prefix ActiveBoneCount=3");
        }
    }

    void Test7_SceneAnimationAndExtractionCompactPrefixBinding() {
        std::cout << "\n--- Test 7: SceneAnimationSystem & SceneExtraction Compact Prefix Palette ---\n";
        auto rig = BuildChainRig6();
        auto src = BuildTessellatedTwoSlotRiggedCylinder(rig, 16u, 16u);
        Kite::SkeletalMeshLODProfile profile;
        profile.ActiveBoneCountTargets = { 0u, 4u, 3u, 2u };
        auto buildRes = Kite::SkeletalMeshLODBuilder::Build(src, profile);
        Check(buildRes.Success, "Built skeletal LOD chain for scene extraction test");
        src.LODChain = std::make_shared<Kite::SkeletalMeshLODChain>(buildRes.Chain);
        auto skelMesh = Kite::SkeletalMesh::Create(src);
        Check(skelMesh != nullptr, "Created published SkeletalMesh with 4 LODs");

        Kite::AnimationClipDefinition clipDef;
        clipDef.Id = "clip-t7";
        clipDef.Name = "ShiftPose";
        clipDef.Duration = 1.0f;
        clipDef.FrameRate = 60.0f;
        {
            Kite::AnimationChannel ch1;
            ch1.BoneName = "B1";
            ch1.Positions = { {0.0f, {0.5f, 0.5f, 0.0f}}, {1.0f, {1.5f, 0.5f, 0.0f}} };
            clipDef.Channels.push_back(ch1);
            Kite::AnimationChannel ch5;
            ch5.BoneName = "B5";
            ch5.Positions = { {0.0f, {0.0f, 0.5f, 0.0f}}, {1.0f, {2.0f, 0.5f, 0.0f}} };
            clipDef.Channels.push_back(ch5);
        }
        Kite::AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "ctrl-t7";
        ctrlDef.Name = "CtrlT7";
        ctrlDef.EntryStateId = "s0";
        ctrlDef.States = { { "s0", "Shift", Kite::AnimationNodeType::Clip, "inline:t7", 1.0f, true } };
        std::unordered_map<std::string, std::shared_ptr<const Kite::AnimationClip>> clips{
            { "inline:t7", [&]() {
                auto c = std::make_shared<Kite::AnimationClip>(clipDef.Name, clipDef.Duration, clipDef.FrameRate);
                c->ReplaceChannels(clipDef.Channels, rig.get());
                return c;
            }() }
        };
        auto sm = Kite::AnimationAssetCodec::CompileStateMachineFromDefinition(ctrlDef, rig, "", nullptr, &clips);
        Check(sm != nullptr, "Compiled state machine for extraction test");

        auto scene = std::make_shared<Kite::Scene>();
        auto actor = scene->CreateEntity("CompactLODActor");
        auto animator = std::make_shared<Kite::Animator>(rig);
        animator->SetStateMachine(sm);
        auto& smComp = actor.AddComponent<Kite::SkeletalMeshComponent>(skelMesh);
        auto& acComp = actor.AddComponent<Kite::AnimatorComponent>(animator);
        acComp.AllowSceneEventDispatch = false;
        smComp.ForcedLOD = 2;

        scene->OnRuntimeStart(nullptr);
        scene->ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), nullptr);
        scene->ExecuteFixedTick(Kite::Timestep(1.0f / 60.0f), nullptr);

        Check(acComp.ResolvedActiveBoneCount == 3u && acComp.ActiveLODPlan.RetainedBoneCount == 3u,
              "SceneAnimationSystem adopted LOD2 compact prefix ActiveBoneCount=3 for Pose VM");

        Kite::SceneExtractionOptions extOpts;
        extOpts.UpdateTransforms = false;
        extOpts.PresentationAlphaOverride = 1.0f;
        const Kite::RenderWorld rwLod2 = Kite::ExtractRenderWorld(*scene, extOpts);
        Check(rwLod2.Skins.size() == 1u &&
              rwLod2.Skins[0].SelectedLOD == 2u &&
              rwLod2.Skins[0].CompactPrefixPalette &&
              rwLod2.Skins[0].ActiveBoneCount == 3u &&
              rwLod2.Skins[0].CurrPalette.size() == 3u &&
              rwLod2.Skins[0].PrevPalette.size() == 3u &&
              rwLod2.Skins[0].BoneMatrices.size() == 3u &&
              rwLod2.Skins[0].HasMotionHistory &&
              !rwLod2.Skins[0].UsedLODFallback,
              "ExtractRenderWorld emits compact 3-bone prefix palette & motion history for LOD2");

        extOpts.SkeletalLODOverride = 0u;
        const Kite::RenderWorld rwLod0 = Kite::ExtractRenderWorld(*scene, extOpts);
        Check(rwLod0.Skins.size() == 1u &&
              rwLod0.Skins[0].SelectedLOD == 0u &&
              !rwLod0.Skins[0].CompactPrefixPalette &&
              rwLod0.Skins[0].CurrPalette.size() == 6u &&
              rwLod0.Skins[0].BoneMatrices.size() == 6u,
              "ExtractRenderWorld emits full 6-bone palette for LOD0");

        extOpts.SkeletalLODOverride = 7u;
        const Kite::RenderWorld rwFallback = Kite::ExtractRenderWorld(*scene, extOpts);
        Check(rwFallback.Skins.size() == 1u &&
              rwFallback.Skins[0].SelectedLOD == 0u &&
              rwFallback.Skins[0].UsedLODFallback &&
              !rwFallback.Skins[0].LODDiagnostic.empty() &&
              rwFallback.Skins[0].CurrPalette.size() == 6u,
              "Incompatible LOD override falls back to LOD0 with full palette & diagnostic");

        scene->OnRuntimeStop(nullptr);
    }

} // namespace

int main() {
    Kite::Log::Init();
    Test1_DecimationContractAndDeterminism();
    Test2_CompactPrefixBoneLODPlanRemapping();
    Test3_UnsupportedDeformationAndIncompatibleFallback();
    Test5_KTDCv3CodecCorruptRecoveryAndLegacyKSMB();
    Test6_DerivedCacheInvalidationAndProjectCookerKTPKv2();
    Test7_SceneAnimationAndExtractionCompactPrefixBinding();

    if (g_Failures != 0) {
        std::cerr << "\n[SkeletalMeshLODUnitTests] FAILED (" << g_Failures << " failure(s))\n";
        return 1;
    }
    std::cout << "\n[SkeletalMeshLODUnitTests] ALL TESTS PASSED\n";
    return 0;
}
