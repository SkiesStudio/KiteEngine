#include <Kite/AnimationPose.hpp>
#include <Kite/AnimationPoseSIMD.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "FAIL: " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedSIMDPathReset {
        ~ScopedSIMDPathReset() { Kite::SetForcedPoseSIMDPathForTests(-1); }
    };

    Kite::Skeleton Build64BoneTopologicalRig() {
        Kite::Skeleton skel("M29C_64BoneRig");
        // Bone 0: Root/Hips
        for (int i = 0; i < 64; ++i) {
            Kite::Bone b;
            b.Name = "Bone_" + std::to_string(i);
            if (i == 0) {
                b.ParentID = -1;
            } else if (i < 8) {
                b.ParentID = i - 1; // Spine chain 0..7
            } else if (i < 36) {
                // Two 14-bone limbs (left & right arms / fingers) rooted along spine
                b.ParentID = (i == 8 || i == 22) ? 5 : (i - 1);
            } else {
                // Two 14-bone legs/chains rooted from hips/pelvis
                b.ParentID = (i == 36 || i == 50) ? 0 : (i - 1);
            }
            const float angle = 0.03f * static_cast<float>((i % 7) - 3);
            const glm::vec3 t(0.02f * static_cast<float>(i % 3), (i == 0 ? 1.0f : 0.08f), -0.01f * static_cast<float>(i % 5));
            const glm::quat r = glm::normalize(glm::angleAxis(angle, glm::normalize(glm::vec3(1.0f, 0.5f, 0.25f))));
            const glm::vec3 s(1.0f + 0.01f * static_cast<float>(i % 4),
                              1.0f - 0.01f * static_cast<float>(i % 3),
                              1.0f + 0.005f * static_cast<float>(i % 5));
            b.BindTranslation = t;
            b.BindRotation = r;
            b.BindScale = s;
            b.HasExplicitBindTRS = true;
            b.LocalTransform = glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s);
            skel.AddBone(b);
        }
        skel.RebuildDerivedData();
        skel.ComputeInverseBindMatrices();
        return skel;
    }

    void FillRichPoses(size_t boneCount, float seedPhase, Kite::AnimationPose& outA, Kite::AnimationPose& outB) {
        outA.Transforms.resize(boneCount);
        outB.Transforms.resize(boneCount);
        for (size_t i = 0; i < boneCount; ++i) {
            const float fi = static_cast<float>(i) + seedPhase;
            const glm::vec3 axisA = glm::normalize(glm::vec3(std::sin(fi * 0.7f) + 0.2f, std::cos(fi * 0.4f) + 0.5f, 0.35f));
            const glm::vec3 axisB = glm::normalize(glm::vec3(-0.4f, std::sin(fi * 0.9f) + 0.3f, std::cos(fi * 0.6f) + 0.2f));

            // Cover small angles (nlerp path dot > 0.9995), medium angles, large angles up to 179 deg, and antipodal signs.
            const float angleA = (i % 11 == 0) ? 0.01f : (0.25f + 0.04f * static_cast<float>(i % 40));
            const float angleB = (i % 11 == 0) ? 0.012f : (0.15f + 0.047f * static_cast<float>((i * 3) % 64));

            glm::quat qA = glm::normalize(glm::angleAxis(angleA, axisA));
            glm::quat qB = glm::normalize(glm::angleAxis(angleB, axisB));
            if (i % 5 == 0) {
                qB = -qB; // Force shortest-arc hemisphere flip test
            }

            outA.Transforms[i] = Kite::BoneTransform(
                glm::vec3(0.05f * std::sin(fi), 0.1f + 0.02f * static_cast<float>(i % 8), -0.04f * std::cos(fi)),
                qA,
                glm::vec3(1.0f + 0.05f * std::sin(fi), 1.0f + 0.03f * std::cos(fi), 1.0f - 0.02f * std::sin(fi * 0.5f)));
            outB.Transforms[i] = Kite::BoneTransform(
                glm::vec3(-0.04f * std::cos(fi), 0.12f - 0.015f * static_cast<float>(i % 6), 0.06f * std::sin(fi)),
                qB,
                glm::vec3(1.0f - 0.03f * std::cos(fi), 1.0f + 0.04f * std::sin(fi), 1.0f + 0.02f * std::cos(fi * 0.3f)));
        }
    }

    float MaxMat4Diff(const std::vector<glm::mat4>& ref, const std::vector<glm::mat4>& test) {
        float worst = 0.0f;
        for (size_t i = 0; i < ref.size(); ++i) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    const float refVal = ref[i][c][r];
                    const float scale = std::max(1.0f, std::abs(refVal));
                    const float err = std::abs(refVal - test[i][c][r]) / scale;
                    worst = std::max(worst, err);
                }
            }
        }
        return worst;
    }

    float MaxPacked3x4Diff(const std::vector<Kite::PackedBoneMatrix3x4>& ref,
                           const std::vector<Kite::PackedBoneMatrix3x4>& test) {
        float worst = 0.0f;
        for (size_t i = 0; i < ref.size(); ++i) {
            const glm::vec4 rowsRef[3] = { ref[i].Row0, ref[i].Row1, ref[i].Row2 };
            const glm::vec4 rowsTest[3] = { test[i].Row0, test[i].Row1, test[i].Row2 };
            for (int r = 0; r < 3; ++r) {
                for (int k = 0; k < 4; ++k) {
                    const float refVal = rowsRef[r][k];
                    const float scale = std::max(1.0f, std::abs(refVal));
                    const float err = std::abs(refVal - rowsTest[r][k]) / scale;
                    worst = std::max(worst, err);
                }
            }
        }
        return worst;
    }

    float MaxQuatDiff(const glm::quat& a, const glm::quat& b) {
        const float dPos = std::max({ std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z), std::abs(a.w - b.w) });
        const float dNeg = std::max({ std::abs(a.x + b.x), std::abs(a.y + b.y), std::abs(a.z + b.z), std::abs(a.w + b.w) });
        return std::min(dPos, dNeg);
    }

    bool TestSIMDParity() {
        std::cout << "[Test 1] Scalar vs SSE2 vs AVX2 differential parity (< 1e-5f)...\n";
        ScopedSIMDPathReset resetGuard;
        bool ok = true;

        const Kite::Skeleton rig = Build64BoneTopologicalRig();
        ok &= Check(rig.GetBoneCount() == 64 && rig.IsTopologicallyOrdered(), "64-bone topological skeleton built");

        Kite::AnimationPose poseA, poseB;
        poseA.BindSkeleton(rig);
        poseB.BindSkeleton(rig);
        FillRichPoses(rig.GetBoneCount(), 0.5f, poseA, poseB);

        Kite::AnimationPoseSoA soaA, soaB;
        soaA.PackFromAoS(poseA.Transforms);
        soaB.PackFromAoS(poseB.Transforms);

        Kite::BoneLODPlan prefixLod;
        ok &= Check(rig.BuildPrefixBoneLODPlan(32u, {}, prefixLod), "Prefix 32-bone LOD plan valid");
        Kite::BoneLODPlan fullLod;
        std::vector<uint32_t> allBones(64u);
        for (uint32_t i = 0; i < 64u; ++i) allBones[i] = i;
        ok &= Check(rig.BuildBoneLODPlan(allBones, fullLod) && fullLod.IsFullSkeleton(), "Full-skeleton LOD plan valid");

        const float weights[] = { 0.0f, 0.25f, 0.5f, 0.73f, 1.0f };
        const int modes[] = { 1, 2 }; // SSE2, AVX2 (clamped to host if AVX2 unavailable)
        float worstBlendPos = 0.0f;
        float worstBlendRot = 0.0f;
        float worstGlobal = 0.0f;
        float worstPacked = 0.0f;

        for (float w : weights) {
            Kite::SetForcedPoseSIMDPathForTests(0); // Scalar reference
            Kite::AnimationPose scalarAoS;
            ok &= Check(Kite::AnimationPose::BlendInPlace(poseA, poseB, w, scalarAoS), "Scalar BlendInPlace succeeds");

            Kite::AnimationPoseSoA scalarSoA;
            scalarSoA.Resize(64u);
            Kite::BlendPosesSoA(soaA, soaB, w, scalarSoA);

            std::vector<glm::mat4> refGlobalsFull(64u), refGlobalsHalf(64u);
            std::vector<Kite::PackedBoneMatrix3x4> refPackedFull(64u), refPackedHalf(32u);
            ok &= Check(scalarAoS.ComputePackedSkinningMatrices(rig, 0u, refGlobalsFull, refPackedFull),
                        "Scalar ComputePackedSkinningMatrices succeeds");
            ok &= Check(scalarAoS.ComputePackedSkinningMatrices(rig, 32u, refGlobalsHalf, refPackedHalf),
                        "Scalar half ComputePackedSkinningMatrices succeeds");

            std::vector<glm::mat4> refLodGlobals;
            std::vector<Kite::PackedBoneMatrix3x4> refLodPacked;
            ok &= Check(scalarAoS.ComputePackedSkinningMatricesWithLOD(rig, prefixLod, refLodGlobals, refLodPacked),
                        "Scalar prefix LOD skinning succeeds");

            for (int mode : modes) {
                if (mode == 2 && !Kite::IsAVX2SupportedByHost()) {
                    continue;
                }
                Kite::SetForcedPoseSIMDPathForTests(mode);

                // 1. BlendPosesAoS & BlendPosesSoA
                Kite::AnimationPose simdAoS;
                ok &= Check(Kite::AnimationPose::BlendInPlace(poseA, poseB, w, simdAoS), "SIMD BlendInPlace succeeds");

                Kite::AnimationPoseSoA simdSoA;
                simdSoA.Resize(64u);
                Kite::BlendPosesSoA(soaA, soaB, w, simdSoA);
                std::vector<Kite::BoneTransform> unpackedSoA(64u);
                simdSoA.UnpackToAoS(unpackedSoA);

                for (size_t i = 0; i < 64u; ++i) {
                    const auto checkTransform = [&](const Kite::BoneTransform& bt) {
                        worstBlendPos = std::max(worstBlendPos, std::max({
                            std::abs(bt.Translation.x - scalarAoS.Transforms[i].Translation.x),
                            std::abs(bt.Translation.y - scalarAoS.Transforms[i].Translation.y),
                            std::abs(bt.Translation.z - scalarAoS.Transforms[i].Translation.z),
                            std::abs(bt.Scale.x - scalarAoS.Transforms[i].Scale.x),
                            std::abs(bt.Scale.y - scalarAoS.Transforms[i].Scale.y),
                            std::abs(bt.Scale.z - scalarAoS.Transforms[i].Scale.z) }));
                        worstBlendRot = std::max(worstBlendRot, MaxQuatDiff(bt.Rotation, scalarAoS.Transforms[i].Rotation));
                    };
                    checkTransform(simdAoS.Transforms[i]);
                    checkTransform(unpackedSoA[i]);
                }

                // 2. Direct FK + Packed 3x4 via AoS, SoA, and AnimationPose methods
                std::vector<glm::mat4> simdGlobalsFull(64u), simdGlobalsHalf(64u);
                std::vector<Kite::PackedBoneMatrix3x4> simdPackedFull(64u), simdPackedHalf(32u);
                Kite::ComputeLinearFKAndSkinningPackedSIMD(
                    scalarAoS.Transforms.data(),
                    rig.GetFlatParentIndices().data(),
                    rig.GetFlatInverseBindMatrices().data(),
                    64u, 64u,
                    rig.GetFlatBindLocalMatrices().data(),
                    simdGlobalsFull.data(),
                    simdPackedFull.data());
                worstGlobal = std::max(worstGlobal, MaxMat4Diff(refGlobalsFull, simdGlobalsFull));
                worstPacked = std::max(worstPacked, MaxPacked3x4Diff(refPackedFull, simdPackedFull));

                Kite::ComputeLinearFKSoAAndSkinningPackedSIMD(
                    scalarSoA,
                    rig.GetFlatParentIndices().data(),
                    rig.GetFlatInverseBindMatrices().data(),
                    64u, 64u,
                    rig.GetFlatBindLocalMatrices().data(),
                    simdGlobalsFull.data(),
                    simdPackedFull.data());
                worstGlobal = std::max(worstGlobal, MaxMat4Diff(refGlobalsFull, simdGlobalsFull));
                worstPacked = std::max(worstPacked, MaxPacked3x4Diff(refPackedFull, simdPackedFull));

                Kite::ComputeLinearFKSoAAndSkinningPackedSIMD(
                    scalarSoA,
                    rig.GetFlatParentIndices().data(),
                    rig.GetFlatInverseBindMatrices().data(),
                    64u, 32u,
                    rig.GetFlatBindLocalMatrices().data(),
                    simdGlobalsHalf.data(),
                    simdPackedHalf.data());
                worstGlobal = std::max(worstGlobal, MaxMat4Diff(refGlobalsHalf, simdGlobalsHalf));
                worstPacked = std::max(worstPacked, MaxPacked3x4Diff(refPackedHalf, simdPackedHalf));

                std::vector<glm::mat4> poseGlobals;
                std::vector<Kite::PackedBoneMatrix3x4> posePacked;
                ok &= Check(scalarAoS.ComputePackedSkinningMatricesWithLOD(rig, fullLod, poseGlobals, posePacked),
                            "SIMD Full-LOD ComputePackedSkinningMatricesWithLOD succeeds");
                worstPacked = std::max(worstPacked, MaxPacked3x4Diff(refPackedFull, posePacked));

                ok &= Check(scalarAoS.ComputePackedSkinningMatricesWithLOD(rig, prefixLod, poseGlobals, posePacked),
                            "SIMD Prefix-LOD ComputePackedSkinningMatricesWithLOD succeeds");
                worstPacked = std::max(worstPacked, MaxPacked3x4Diff(refLodPacked, posePacked));
            }
        }

        std::cout << "  MaxBlendPosScaleErr=" << worstBlendPos
                  << ", MaxBlendQuatErr=" << worstBlendRot
                  << ", MaxGlobalMatErr=" << worstGlobal
                  << ", MaxPacked3x4Err=" << worstPacked << "\n";
        ok &= Check(worstBlendPos < 1e-5f, "Blend Pos/Scale diff < 1e-5f");
        ok &= Check(worstBlendRot < 1e-5f, "Blend Quat diff < 1e-5f");
        ok &= Check(worstGlobal < 1e-5f, "FK GlobalMat4 diff < 1e-5f");
        ok &= Check(worstPacked < 1e-5f, "PackedBoneMatrix3x4 diff < 1e-5f");
        return ok;
    }

    struct CohortBenchResult {
        double ScalarSTMsPerTick = 0.0;
        double SimdAosSTMsPerTick = 0.0;
        double SimdSoaSTMsPerTick = 0.0;
        double ScalarMTMsPerTick = 0.0;
        double SimdSoaMTMsPerTick = 0.0;
        double ChecksumScalar = 0.0;
        double ChecksumSimdSoA = 0.0;
    };

    CohortBenchResult RunCrowdBenchmark(size_t actorCount, int ticks, const Kite::Skeleton& rig) {
        const size_t boneCount = rig.GetBoneCount();
        std::vector<Kite::AnimationPose> posesA(actorCount), posesB(actorCount);
        std::vector<Kite::AnimationPoseSoA> soaPosesA(actorCount), soaPosesB(actorCount);
        for (size_t a = 0; a < actorCount; ++a) {
            posesA[a].BindSkeleton(rig);
            posesB[a].BindSkeleton(rig);
            FillRichPoses(boneCount, 0.01f * static_cast<float>(a), posesA[a], posesB[a]);
            soaPosesA[a].PackFromAoS(posesA[a].Transforms);
            soaPosesB[a].PackFromAoS(posesB[a].Transforms);
        }

        const auto* parentIds = rig.GetFlatParentIndices().data();
        const auto* invBind = rig.GetFlatInverseBindMatrices().data();
        const auto* bindLocals = rig.GetFlatBindLocalMatrices().data();

        const auto runAoSST = [&](int mode, double& outChecksum) -> double {
            Kite::SetForcedPoseSIMDPathForTests(mode);
            Kite::AnimationPose outPose;
            outPose.Transforms.resize(boneCount);
            std::vector<glm::mat4> scratchGlobals(boneCount);
            std::vector<Kite::PackedBoneMatrix3x4> outPacked(boneCount);

            // Warmup
            for (size_t a = 0; a < std::min<size_t>(actorCount, 8u); ++a) {
                Kite::AnimationPose::BlendInPlace(posesA[a], posesB[a], 0.37f, outPose);
                outPose.ComputePackedSkinningMatrices(rig, 0u, scratchGlobals, outPacked);
            }

            volatile double sink = 0.0;
            const auto t0 = std::chrono::steady_clock::now();
            for (int t = 0; t < ticks; ++t) {
                const float w = 0.1f + 0.8f * (static_cast<float>(t % 17) / 16.0f);
                for (size_t a = 0; a < actorCount; ++a) {
                    Kite::AnimationPose::BlendInPlace(posesA[a], posesB[a], w, outPose);
                    outPose.ComputePackedSkinningMatrices(rig, 0u, scratchGlobals, outPacked);
                    sink += static_cast<double>(outPacked[boneCount - 1u].Row0.x + outPacked[boneCount - 1u].Row1.y);
                }
            }
            const auto t1 = std::chrono::steady_clock::now();
            outChecksum = sink;
            return std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(ticks);
        };

        const auto runSoAST = [&](int mode, double& outChecksum) -> double {
            Kite::SetForcedPoseSIMDPathForTests(mode);
            Kite::AnimationPoseSoA outSoA;
            outSoA.Resize(boneCount);
            std::vector<glm::mat4> scratchGlobals(boneCount);
            std::vector<Kite::PackedBoneMatrix3x4> outPacked(boneCount);

            for (size_t a = 0; a < std::min<size_t>(actorCount, 8u); ++a) {
                Kite::BlendPosesSoA(soaPosesA[a], soaPosesB[a], 0.37f, outSoA);
                Kite::ComputeLinearFKSoAAndSkinningPackedSIMD(
                    outSoA, parentIds, invBind, boneCount, boneCount, bindLocals, scratchGlobals.data(), outPacked.data());
            }

            volatile double sink = 0.0;
            const auto t0 = std::chrono::steady_clock::now();
            for (int t = 0; t < ticks; ++t) {
                const float w = 0.1f + 0.8f * (static_cast<float>(t % 17) / 16.0f);
                for (size_t a = 0; a < actorCount; ++a) {
                    Kite::BlendPosesSoA(soaPosesA[a], soaPosesB[a], w, outSoA);
                    Kite::ComputeLinearFKSoAAndSkinningPackedSIMD(
                        outSoA, parentIds, invBind, boneCount, boneCount, bindLocals, scratchGlobals.data(), outPacked.data());
                    sink += static_cast<double>(outPacked[boneCount - 1u].Row0.x + outPacked[boneCount - 1u].Row1.y);
                }
            }
            const auto t1 = std::chrono::steady_clock::now();
            outChecksum = sink;
            return std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(ticks);
        };

        const auto runMT = [&](int mode, bool useSoA, double& outChecksum) -> double {
            Kite::SetForcedPoseSIMDPathForTests(mode);
            const Kite::u32 numWorkers = std::max<Kite::u32>(1u, Kite::JobSystem::GetDedicatedWorkerThreadCount());
            const Kite::u32 batchCount = std::min<Kite::u32>(
                numWorkers,
                std::max<Kite::u32>(1u, static_cast<Kite::u32>((actorCount + 63u) / 64u)));
            struct WorkerScratch {
                Kite::AnimationPose AoSPose;
                Kite::AnimationPoseSoA SoAPose;
                std::vector<glm::mat4> Globals;
                std::vector<Kite::PackedBoneMatrix3x4> Packed;
                double Sum = 0.0;
            };
            std::vector<WorkerScratch> workers(batchCount);
            for (auto& ws : workers) {
                ws.AoSPose.Transforms.resize(boneCount);
                ws.SoAPose.Resize(boneCount);
                ws.Globals.resize(boneCount);
                ws.Packed.resize(boneCount);
            }

            std::vector<Kite::JobHandle> handles;
            handles.reserve(batchCount);
            auto dispatchTick = [&](float w) {
                handles.clear();
                for (Kite::u32 chunk = 0; chunk < batchCount; ++chunk) {
                    const size_t begin = (actorCount * chunk) / batchCount;
                    const size_t end = (actorCount * (chunk + 1u)) / batchCount;
                    handles.push_back(Kite::JobSystem::Dispatch([&, chunk, begin, end, w]() {
                        WorkerScratch& ws = workers[chunk];
                        for (size_t idx = begin; idx < end; ++idx) {
                            if (useSoA) {
                                Kite::BlendPosesSoA(soaPosesA[idx], soaPosesB[idx], w, ws.SoAPose);
                                Kite::ComputeLinearFKSoAAndSkinningPackedSIMD(
                                    ws.SoAPose, parentIds, invBind, boneCount, boneCount, bindLocals, ws.Globals.data(), ws.Packed.data());
                            } else {
                                Kite::AnimationPose::BlendInPlace(posesA[idx], posesB[idx], w, ws.AoSPose);
                                ws.AoSPose.ComputePackedSkinningMatrices(rig, 0u, ws.Globals, ws.Packed);
                            }
                            ws.Sum += static_cast<double>(ws.Packed[boneCount - 1u].Row0.x + ws.Packed[boneCount - 1u].Row1.y);
                        }
                    }));
                }
                for (auto& h : handles) {
                    h.Wait();
                }
            };
            dispatchTick(0.37f);
            for (auto& ws : workers) ws.Sum = 0.0;

            volatile double sink = 0.0;
            const auto t0 = std::chrono::steady_clock::now();
            for (int t = 0; t < ticks; ++t) {
                const float w = 0.1f + 0.8f * (static_cast<float>(t % 17) / 16.0f);
                dispatchTick(w);
            }
            const auto t1 = std::chrono::steady_clock::now();
            for (const auto& ws : workers) sink += ws.Sum;
            outChecksum = sink;
            return std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(ticks);
        };

        CohortBenchResult res;
        double chkAosSimd = 0.0, chkMT = 0.0, chkMTScalar = 0.0;
        res.ScalarSTMsPerTick = runAoSST(0, res.ChecksumScalar);
        res.SimdAosSTMsPerTick = runAoSST(-1, chkAosSimd);
        res.SimdSoaSTMsPerTick = runSoAST(-1, res.ChecksumSimdSoA);
        res.ScalarMTMsPerTick = runMT(0, false, chkMTScalar);
        res.SimdSoaMTMsPerTick = runMT(-1, true, chkMT);
        return res;
    }

    bool TestCrowdBenchmark(size_t customActors, int customTicks) {
        std::cout << "[Test 2] 128- & 500-actor 64-bone SIMD SoA benchmark & checksum parity...\n";
        ScopedSIMDPathReset resetGuard;
        bool ok = true;

        const bool initHere = !Kite::JobSystem::IsInitialized();
        if (initHere) {
            Kite::JobSystem::Init();
        }
        const Kite::PoseSIMDPath activePath = Kite::GetActivePoseSIMDPath();
        std::cout << "  Host AVX2=" << (Kite::IsAVX2SupportedByHost() ? "YES" : "NO")
                  << ", ActivePath=" << (activePath == Kite::PoseSIMDPath::AVX2 ? "AVX2"
                                        : (activePath == Kite::PoseSIMDPath::SSE2 ? "SSE2" : "Scalar"))
                  << ", Threads=" << Kite::JobSystem::GetTotalThreadCount() << "\n";

#ifdef NDEBUG
        const int ticks = customTicks > 0 ? customTicks : 120;
#else
        const int ticks = customTicks > 0 ? customTicks : 8;
#endif
        const Kite::Skeleton rig = Build64BoneTopologicalRig();

        std::vector<size_t> cohorts = { 128u, 500u };
        if (customActors > 0u && customActors != 128u && customActors != 500u) {
            cohorts.push_back(customActors);
        }

        for (size_t actorCount : cohorts) {
            const CohortBenchResult r = RunCrowdBenchmark(actorCount, ticks, rig);
            const double speedupST = r.ScalarSTMsPerTick / std::max(1e-9, r.SimdSoaSTMsPerTick);
            const double speedupAosST = r.ScalarSTMsPerTick / std::max(1e-9, r.SimdAosSTMsPerTick);
            const double speedupMT = r.ScalarMTMsPerTick / std::max(1e-9, r.SimdSoaMTMsPerTick);
            const double bestScalar = std::min(r.ScalarSTMsPerTick, r.ScalarMTMsPerTick);
            const double bestSimd = std::min(r.SimdSoaSTMsPerTick, r.SimdSoaMTMsPerTick);
            const double speedupBest = bestScalar / std::max(1e-9, bestSimd);
            const double chkErr = std::abs(r.ChecksumScalar - r.ChecksumSimdSoA) /
                                  std::max(1.0, std::abs(r.ChecksumScalar));

            std::cout << "  [" << actorCount << " actors x 64 bones, " << ticks << " ticks] "
                      << "Scalar_ST=" << r.ScalarSTMsPerTick << " ms, "
                      << "SIMD_AoS_ST=" << r.SimdAosSTMsPerTick << " ms (" << speedupAosST << "x), "
                      << "SIMD_SoA_ST=" << r.SimdSoaSTMsPerTick << " ms (" << speedupST << "x), "
                      << "Scalar_MT=" << r.ScalarMTMsPerTick << " ms, "
                      << "SIMD_SoA_MT=" << r.SimdSoaMTMsPerTick << " ms (" << speedupMT << "x), "
                      << "BestRatio=" << speedupBest << "x, "
                      << "RelChkErr=" << chkErr << "\n";

            ok &= Check(chkErr < 1e-4, "Scalar vs SIMD SoA crowd checksum matches within 1e-4");
#ifdef NDEBUG
            ok &= Check(speedupST >= 3.0, "Release SIMD SoA single-thread speedup >= 3.0x vs Scalar");
            ok &= Check(speedupBest >= 3.0, "Release SIMD SoA best CPU speedup >= 3.0x vs best Scalar");
            if (actorCount >= 500u) {
                ok &= Check(speedupMT >= 3.0, "Release SIMD SoA multi-thread speedup >= 3.0x at 500+ actors");
            }
#else
            ok &= Check(r.SimdSoaSTMsPerTick > 0.0 && r.SimdSoaMTMsPerTick > 0.0,
                        "Debug SIMD SoA crowd timings are positive");
#endif
        }

        if (initHere) {
            Kite::JobSystem::Shutdown();
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    size_t customActors = 0u;
    int customTicks = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--actors" && i + 1 < argc) {
            customActors = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (std::string(argv[i]) == "--ticks" && i + 1 < argc) {
            customTicks = std::atoi(argv[++i]);
        }
    }

    bool allPassed = true;
    allPassed &= TestSIMDParity();
    allPassed &= TestCrowdBenchmark(customActors, customTicks);

    if (!allPassed) {
        std::cerr << "KiteM29CSIMDPoseAndCrowdTests: FAILED\n";
        return 1;
    }
    std::cout << "KiteM29CSIMDPoseAndCrowdTests: ALL PASSED\n";
    return 0;
}
