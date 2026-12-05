#include <Kite/QuantizedAnimationClip.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/AnimationClipCooker.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VertexPacking.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    Kite::RenderPackedBoneMatrix3x4 PackMat3x4(const glm::mat4& m) {
        Kite::RenderPackedBoneMatrix3x4 out{};
        out.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        return out;
    }

    std::shared_ptr<Kite::Skeleton> BuildDenseSkeleton(uint32_t boneCount) {
        auto rig = std::make_shared<Kite::Skeleton>("M29CBenchRig");
        for (uint32_t i = 0u; i < boneCount; ++i) {
            Kite::Bone b;
            b.Name = "Bone_" + std::to_string(i);
            b.ParentID = (i == 0u) ? -1 : static_cast<int>(i - 1u);
            const glm::vec3 t = (i == 0u) ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.08f, 0.0f);
            b.LocalTransform = glm::translate(glm::mat4(1.0f), t);
            b.HasExplicitBindTRS = true;
            b.BindTranslation = t;
            b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            b.BindScale = glm::vec3(1.0f);
            rig->AddBone(b);
        }
        for (uint32_t i = 0u; i < boneCount; ++i) {
            glm::mat4 g(1.0f);
            for (int cur = static_cast<int>(i); cur >= 0; cur = rig->GetBone(cur)->ParentID) {
                g = rig->GetBone(cur)->LocalTransform * g;
            }
            rig->GetBone(static_cast<int>(i))->InverseBindMatrix = glm::inverse(g);
        }
        rig->RebuildDerivedData();
        return rig;
    }

    Kite::AnimationClip BuildRealistic64BoneClip(const Kite::Skeleton& rig) {
        constexpr float kDuration = 5.0f;
        constexpr uint32_t kFrameCount = 151u; // 30 Hz * 5s + 1
        Kite::AnimationClip clip("HeroLocomotion64", kDuration, 30.0f);

        for (size_t b = 0; b < rig.GetBoneCount(); ++b) {
            Kite::AnimationChannel ch;
            ch.BoneName = rig.GetBones()[b].Name;
            ch.PositionsInterpolation = Kite::AnimationInterpolation::Linear;
            ch.RotationsInterpolation = Kite::AnimationInterpolation::Linear;
            ch.ScalesInterpolation = Kite::AnimationInterpolation::Linear;

            // Half of the joints are animated, half are constant fingers/twists.
            const bool animatedPos = (b < 8u);
            const bool animatedRot = (b < 32u);
            const glm::vec3 basePos = (b == 0u) ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.08f, 0.0f);

            for (uint32_t f = 0u; f < kFrameCount; ++f) {
                const float t = (static_cast<float>(f) / static_cast<float>(kFrameCount - 1u)) * kDuration;
                const float phase = t * 2.5f + static_cast<float>(b) * 0.23f;

                glm::vec3 pos = basePos;
                if (animatedPos) {
                    pos.x += 0.12f * std::sin(phase);
                    pos.y += 0.06f * std::cos(phase * 1.3f);
                    pos.z += 0.15f * std::sin(phase * 0.7f);
                }
                ch.Positions.push_back({ t, pos });

                glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
                if (animatedRot) {
                    const float ax = 0.65f * std::sin(phase);
                    const float ay = 0.45f * std::cos(phase * 0.8f);
                    const glm::vec3 axis = glm::normalize(glm::vec3(1.0f, 0.4f, 0.3f));
                    rot = glm::angleAxis(ax + ay, axis);
                } else {
                    rot = glm::normalize(glm::angleAxis(0.15f * static_cast<float>(b % 5u), glm::vec3(0.0f, 1.0f, 0.0f)));
                }
                ch.Rotations.push_back({ t, rot });

                ch.Scales.push_back({ t, glm::vec3(1.0f) });
            }
            clip.AddChannel(ch);
        }

        clip.SetEvents({
            { "ev_foot_l", "FootstepL", 1.25f, "Left", 1.0f, 1, "Bone_4" },
            { "ev_foot_r", "FootstepR", 3.75f, "Right", 1.0f, 2, "Bone_8" }
        });
        clip.SetSyncMarkers({
            { "mk_contact", "Contact", 0.5f }
        });
        clip.SetRootMotion({ Kite::RootMotionMode::RootBone, "", true, true, true });

        Kite::AnimationFloatCurve curve;
        curve.Id = "cv_weight";
        curve.Name = "FootIKWeight";
        curve.Interpolation = Kite::AnimationInterpolation::Linear;
        curve.Keys = { { 0.0f, 0.2f }, { 2.5f, 1.0f }, { 5.0f, 0.2f } };
        clip.SetCurves({ curve });
        return clip;
    }

    float QuatAngleErrorDeg(const glm::quat& aIn, const glm::quat& bIn) {
        const glm::dquat a = glm::normalize(glm::dquat(aIn.w, aIn.x, aIn.y, aIn.z));
        const glm::dquat b = glm::normalize(glm::dquat(bIn.w, bIn.x, bIn.y, bIn.z));
        const double d = std::clamp(std::abs(glm::dot(a, b)), 0.0, 1.0);
        return static_cast<float>(glm::degrees(2.0 * std::acos(d)));
    }

    bool TestKTDCAnimationCompressionAndTelemetry() {
        std::cout << "[Test 1] KTDC ANIM 64-bone compression ratio (>= 6.0x), accuracy (<=0.5mm, <=0.05deg), M24 telemetry...\n";
        bool ok = true;

        auto rig = BuildDenseSkeleton(64u);
        const std::string rigSig = Kite::SkeletonDefinition::ComputeSignature(rig->GetBones());
        const Kite::AnimationClip srcClip = BuildRealistic64BoneClip(*rig);

        const uint32_t animDomainId = Kite::QuantizedAnimationClip::GetMemoryTelemetryDomainId();
        const uint64_t baselineBytes = Kite::MemoryTelemetryRegistry::Get().GetDomainStats(animDomainId).CurrentBytes;

        Kite::QuantizedClipCompressionStats stats{};
        std::vector<uint8_t> ktdcBytes;
        double ratio = 0.0;

        {
            Kite::QuantizedAnimationClip compressed;
            std::string err;
            ok &= Check(Kite::QuantizedAnimationClip::CompressFromClip(srcClip, rigSig, compressed, &stats, &err),
                        "CompressFromClip succeeded: " + err);
            ok &= Check(compressed.SerializeToKTDC(Kite::SHA256Digest{}, ktdcBytes, &err),
                        "SerializeToKTDC succeeded: " + err);

            ratio = (ktdcBytes.empty()) ? 0.0 : (static_cast<double>(stats.UncompressedKeyBytes) / static_cast<double>(ktdcBytes.size()));
            std::cout << "  Uncompressed keys=" << stats.UncompressedKeyBytes
                      << " B, KTDC ANIM=" << ktdcBytes.size()
                      << " B, Ratio=" << ratio << "x"
                      << ", MaxPosErr=" << stats.MaxPositionErrorMeters << " m"
                      << ", MaxRotErr=" << glm::degrees(stats.MaxRotationErrorRadians) << " deg\n";

            ok &= Check(ratio >= 6.0, "KTDC ANIM compression ratio >= 6.0x");
            ok &= Check(ktdcBytes.size() >= 80u && std::memcmp(ktdcBytes.data(), "KTDC", 4) == 0,
                        "KTDC ANIM starts with KTDC magic");
            ok &= Check(stats.MaxPositionErrorMeters <= 0.0005f, "CompressFromClip pos error <= 0.5 mm");
            ok &= Check(glm::degrees(stats.MaxRotationErrorRadians) <= 0.05f, "CompressFromClip rot error <= 0.05 deg");
            ok &= Check(Kite::MemoryTelemetryRegistry::Get().GetDomainStats(animDomainId).CurrentBytes > baselineBytes,
                        "M24 AnimationClips telemetry increased while clip alive");
        }

        const uint64_t afterFreeBytes = Kite::MemoryTelemetryRegistry::Get().GetDomainStats(animDomainId).CurrentBytes;
        ok &= Check(afterFreeBytes == baselineBytes, "M24 AnimationClips telemetry returned cleanly to baseline on destroy");

        std::shared_ptr<Kite::QuantizedAnimationClip> loadedQuant;
        std::string decErr;
        ok &= Check(Kite::QuantizedAnimationClip::DeserializeFromKTDC(ktdcBytes, loadedQuant, &decErr) && loadedQuant != nullptr,
                    "DeserializeFromKTDC succeeded: " + decErr);
        if (loadedQuant) {
            auto runtimeClip = std::make_shared<Kite::AnimationClip>();
            runtimeClip->AttachQuantizedBacking(loadedQuant);

            std::vector<int> srcMap, dstMap;
            srcClip.BuildBoneChannelMap(*rig, srcMap);
            runtimeClip->BuildBoneChannelMap(*rig, dstMap);

            std::vector<Kite::BoneTransform> bindPose(rig->GetBoneCount());
            for (size_t i = 0; i < rig->GetBoneCount(); ++i) {
                rig->GetBone(static_cast<int>(i))->GetBindTransform(bindPose[i]);
            }

            std::vector<Kite::ChannelKeyCursor> srcCursors(srcClip.GetChannelCount());
            std::vector<Kite::ChannelKeyCursor> dstCursors(runtimeClip->GetChannelCount());
            Kite::AnimationPose srcPose, dstPose;

            float maxSamplePosErr = 0.0f;
            float maxSampleRotErrDeg = 0.0f;
            for (int s = 0; s <= 100; ++s) {
                const float t = (static_cast<float>(s) / 100.0f) * srcClip.GetDuration();
                ok &= Check(srcClip.SamplePosePrebound(t, *rig, srcMap, bindPose, srcPose, true, srcCursors.data()),
                            "Source SamplePosePrebound");
                ok &= Check(runtimeClip->SamplePosePrebound(t, *rig, dstMap, bindPose, dstPose, true, dstCursors.data()),
                            "Quantized SamplePosePrebound");

                for (size_t b = 0; b < rig->GetBoneCount(); ++b) {
                    maxSamplePosErr = std::max(maxSamplePosErr, glm::length(srcPose.Transforms[b].Translation - dstPose.Transforms[b].Translation));
                    maxSampleRotErrDeg = std::max(maxSampleRotErrDeg, QuatAngleErrorDeg(srcPose.Transforms[b].Rotation, dstPose.Transforms[b].Rotation));
                }
            }
            std::cout << "  100-timestamp cursor sample MaxPosErr=" << maxSamplePosErr
                      << " m, MaxRotErr=" << maxSampleRotErrDeg << " deg\n";
            ok &= Check(maxSamplePosErr <= 0.0005f, "100-timestamp cursor sample max position error <= 0.5 mm");
            ok &= Check(maxSampleRotErrDeg <= 0.05f, "100-timestamp cursor sample max rotation error <= 0.05 deg");
            ok &= Check(runtimeClip->GetEvents().size() == 2u && runtimeClip->GetSyncMarkers().size() == 1u &&
                        runtimeClip->GetRootMotion().Mode == Kite::RootMotionMode::RootBone,
                        "Events, sync markers, and RootMotion metadata preserved through KTDC ANIM");
        }

        return ok;
    }

    bool TestAnimationClipCookerAndStrictVFSLoader() {
        std::cout << "[Test 2] AnimationClipCooker & Strict VFS LoadAnimationClipResource KTDC path...\n";
        bool ok = true;

        const auto tempRoot = std::filesystem::temp_directory_path() / "KiteM29C_ClipCookerTest";
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot, ec);

        const auto prevAssetRoot = Kite::FileSystem::GetAssetDirectory();
        Kite::FileSystem::SetAssetDirectory(tempRoot);
        Kite::AnimationResourceCache::Get().Clear();

        auto rig = BuildDenseSkeleton(8u);
        Kite::SkeletonDefinition skelDef;
        skelDef.Id = Kite::GenerateAnimationId();
        skelDef.Name = "CookRig";
        skelDef.Bones = rig->GetBones();
        skelDef.CompatibilitySignature = Kite::SkeletonDefinition::ComputeSignature(skelDef.Bones);

        const std::filesystem::path skelPath = tempRoot / "CookRig.skeleton.kiteasset";
        ok &= Check(Kite::AnimationAssetCodec::SaveSkeleton(skelPath.string(), skelDef),
                    "SaveSkeleton test asset succeeded");

        Kite::AnimationClip src = BuildRealistic64BoneClip(*rig);
        Kite::AnimationClipDefinition clipDef;
        clipDef.Id = Kite::GenerateAnimationId();
        clipDef.Name = "CookedClip";
        clipDef.SkeletonRef = "CookRig.skeleton.kiteasset";
        clipDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        clipDef.Duration = src.GetDuration();
        clipDef.FrameRate = src.GetTicksPerSecond();
        clipDef.Channels = src.GetChannels();
        clipDef.Events = src.GetEvents();
        clipDef.SyncMarkers = src.GetSyncMarkers();
        clipDef.RootMotion = src.GetRootMotion();
        clipDef.Curves = src.GetCurves();

        const std::filesystem::path srcClipPath = tempRoot / "SrcClip.kiteasset";
        ok &= Check(Kite::AnimationAssetCodec::SaveAnimationClip(srcClipPath.string(), clipDef),
                    "SaveAnimationClip test asset succeeded");

        std::vector<uint8_t> cookedBytes;
        std::string cookErr;
        const Kite::SHA256Digest productKey = Kite::AnimationClipCooker::ComputeAnimationClipProductKey(
            12345ull, "assets/SrcClip.kiteasset", Kite::SHA256Hasher::ComputeFile(srcClipPath), Kite::SHA256Digest{});
        ok &= Check(Kite::AnimationClipCooker::CookAnimationClipBinary(srcClipPath, productKey, cookedBytes, cookErr),
                    "AnimationClipCooker::CookAnimationClipBinary succeeded: " + cookErr);
        ok &= Check(cookedBytes.size() >= 80u && std::memcmp(cookedBytes.data(), "KTDC", 4) == 0,
                    "Cooked clip starts with KTDC magic");

        const std::filesystem::path cookedClipPath = tempRoot / "CookedClip.kiteasset";
        {
            std::ofstream ofs(cookedClipPath, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(cookedBytes.data()), static_cast<std::streamsize>(cookedBytes.size()));
        }

        std::string loadDiag;
        auto loadedClip = Kite::LoadAnimationClipResource("CookedClip.kiteasset", rig, "", &loadDiag);
        ok &= Check(loadedClip != nullptr, "LoadAnimationClipResource decoded cooked KTDC ANIM clip: " + loadDiag);
        if (loadedClip) {
            ok &= Check(loadedClip->HasQuantizedBacking(), "Strict VFS clip uses zero-copy QuantizedAnimationClip backing");
            ok &= Check(loadedClip->GetChannelCount() == src.GetChannelCount(), "Loaded channel count matches cooked rig");
        }

        Kite::AnimationResourceCache::Get().Clear();
        Kite::FileSystem::SetAssetDirectory(prevAssetRoot);
        std::filesystem::remove_all(tempRoot, ec);
        return ok;
    }

    bool Test48BVertexPackingAndSkelGeomV4Upgrade() {
        std::cout << "[Test 3] 48B SkeletalVertex/RHISkinnedVertex3D packing, .skelgeom v4, and legacy v3 upgrade...\n";
        bool ok = true;

        static_assert(sizeof(Kite::SkeletalVertex) == 48, "SkeletalVertex must be 48 bytes");
        static_assert(sizeof(Kite::RHI::RHISkinnedVertex3D) == 48, "RHISkinnedVertex3D must be 48 bytes");

        // Zero-singularity tangent handedness sweep including equator oy=0 and poles oy=+/-1
        const glm::vec3 testDirs[] = {
            glm::vec3(0.0f, 1.0f, 0.0f),
            glm::vec3(0.0f, -1.0f, 0.0f),
            glm::vec3(1.0f, 0.0f, 0.0f),
            glm::vec3(-1.0f, 0.0f, 0.0f),
            glm::vec3(0.0f, 0.0f, 1.0f),
            glm::vec3(0.0f, 0.0f, -1.0f),
            glm::normalize(glm::vec3(0.577f, 0.577f, -0.577f)),
            glm::normalize(glm::vec3(-0.3f, 0.7f, -0.64f))
        };
        float maxNormalErrDeg = 0.0f;
        float maxTangentErrDeg = 0.0f;
        for (const auto& d : testDirs) {
            for (float h : { -1.0f, 1.0f }) {
                Kite::SkeletalVertex v{};
                v.SetNormal(d);
                v.SetTangent(glm::vec4(d, h));
                v.SetTexCoord(glm::vec2(0.375f, 0.625f));
                v.SetTexCoord1(glm::vec2(0.875f, 0.125f));
                v.SetColor(glm::vec4(0.25f, 0.50f, 0.75f, 1.0f));
                v.SetJointIndices(glm::uvec4(1u, 2u, 3u, 0u));
                v.SetJointWeights(glm::vec4(0.51f, 0.31f, 0.18f, 0.0f));
                v.MorphVertexIndexOrAux = 4242u;

                const glm::vec3 nDec = v.GetNormal();
                const glm::vec4 tDec = v.GetTangent();
                const float nDeg = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(d), nDec), -1.0f, 1.0f)));
                const float tDeg = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(d), glm::vec3(tDec)), -1.0f, 1.0f)));
                maxNormalErrDeg = std::max(maxNormalErrDeg, nDeg);
                maxTangentErrDeg = std::max(maxTangentErrDeg, tDeg);
                ok &= Check(v.TangentOct[1] != 0, "TangentOct[1] never hits 0 singularity");
                ok &= Check(std::abs(tDec.w - h) < 1e-4f, "Tangent handedness preserved across all directions/poles");
                ok &= Check(uint32_t(v.JointWeights[0]) + v.JointWeights[1] + v.JointWeights[2] + v.JointWeights[3] == 255u,
                            "Largest-remainder packed bone weights sum to exact 255");
                ok &= Check(glm::length(v.GetTexCoord1() - glm::vec2(0.875f, 0.125f)) < 1e-3f,
                            "M38 TexCoord1 round-trip exact");
                ok &= Check(v.MorphVertexIndexOrAux == 4242u, "M38 MorphVertexIndexOrAux round-trip exact");
            }
        }
        std::cout << "  MaxOctNormalErr=" << maxNormalErrDeg << " deg, MaxOctTangentErr=" << maxTangentErrDeg << " deg\n";
        ok &= Check(maxNormalErrDeg < 0.02f && maxTangentErrDeg < 0.04f, "Octahedral normal/tangent accuracy within spec");

        // Build mesh & test .skelgeom v4 + KTDC SKLG + ParticleMeshSampler + legacy v3 upgrade
        auto rig = BuildDenseSkeleton(2u);
        const std::string rigSig = Kite::SkeletonDefinition::ComputeSignature(rig->GetBones());
        Kite::SkeletalMeshData meshData;
        meshData.Name = "V4SkelBox";
        meshData.SkeletonRef = rig;
        meshData.MaterialSlots = { { "slot0", "Default", "" } };
        const glm::vec3 pos[3] = { {0,0,0}, {1,0,0}, {0,1,0} };
        for (int i = 0; i < 3; ++i) {
            Kite::SkeletalVertex v{};
            v.Position = pos[i];
            v.SetNormal({ 0, 0, 1 });
            v.SetTangent({ 1, 0, 0, 1 });
            v.SetTexCoord({ static_cast<float>(i) * 0.5f, 0.0f });
            meshData.Vertices.push_back(v);
        }
        meshData.Indices = { 0u, 1u, 2u };
        meshData.Submeshes = { { 0u, 3u, 0u } };

        std::vector<uint8_t> ksmbV4;
        std::string diag;
        ok &= Check(Kite::AnimationAssetCodec::EncodeGeometry(meshData, rigSig, ksmbV4, &diag),
                    "EncodeGeometry v4 succeeded: " + diag);

        uint32_t verOnWire = 0u;
        std::memcpy(&verOnWire, ksmbV4.data() + 4u, sizeof(verOnWire));
        ok &= Check(verOnWire == 4u, "Serialized .skelgeom wire version is v4");

        Kite::SkeletalMeshData decodedV4;
        std::string decodedSig;
        ok &= Check(Kite::AnimationAssetCodec::DecodeGeometry(ksmbV4, decodedV4, &decodedSig, &diag, rigSig),
                    "DecodeGeometry v4 succeeded: " + diag);

        Kite::ParticleMeshSampler sampler;
        ok &= Check(sampler.LoadFromSkelGeomV3Bytes(ksmbV4.data(), ksmbV4.size()) && sampler.GetTriangleCount() == 1u,
                    "ParticleMeshSampler loads .skelgeom v4 (48B stride): " + sampler.GetLastError());

        // Synthesize legacy .skelgeom v3 (96 B vertices) and verify auto-upgrade to 48 B SkeletalVertex
        std::vector<uint8_t> legacyV3;
        auto pushU32 = [&](uint32_t val) {
            for (int b = 0; b < 4; ++b) legacyV3.push_back(static_cast<uint8_t>((val >> (b * 8)) & 0xFFu));
        };
        auto pushF32 = [&](float f) {
            uint32_t bits = 0u;
            std::memcpy(&bits, &f, 4u);
            pushU32(bits);
        };
        auto pushStr = [&](const std::string& s) {
            pushU32(static_cast<uint32_t>(s.size()));
            legacyV3.insert(legacyV3.end(), s.begin(), s.end());
        };
        pushU32(0x424D534Bu); // 'KSMB'
        pushU32(3u);          // legacy v3
        pushStr(rigSig);
        pushStr("LegacyV3Tri");
        pushU32(3u); pushU32(3u); pushU32(1u); pushU32(1u);
        pushF32(0.0f); pushF32(0.0f); pushF32(0.0f);
        pushF32(1.0f); pushF32(1.0f); pushF32(0.0f);
        for (int i = 0; i < 3; ++i) {
            pushF32(pos[i].x); pushF32(pos[i].y); pushF32(pos[i].z);
            pushF32(0.0f); pushF32(0.0f); pushF32(1.0f);
            pushF32(1.0f); pushF32(0.0f); pushF32(0.0f); pushF32(1.0f);
            pushF32(static_cast<float>(i) * 0.5f); pushF32(0.0f);
            pushF32(1.0f); pushF32(1.0f); pushF32(1.0f); pushF32(1.0f);
            pushU32(0u); pushU32(0u); pushU32(0u); pushU32(0u);
            pushF32(1.0f); pushF32(0.0f); pushF32(0.0f); pushF32(0.0f);
        }
        pushU32(0u); pushU32(1u); pushU32(2u);
        pushU32(0u); pushU32(3u); pushU32(0u);
        pushStr("slot0"); pushStr("Default"); pushStr("");
        pushU32(0u); // joint bounds count

        Kite::SkeletalMeshData upgraded;
        ok &= Check(Kite::AnimationAssetCodec::DecodeGeometry(legacyV3, upgraded, nullptr, &diag, rigSig),
                    "DecodeGeometry auto-upgrades legacy v3 .skelgeom to 48B SkeletalVertex: " + diag);
        ok &= Check(upgraded.Vertices.size() == 3u && glm::length(upgraded.Vertices[0].GetNormal() - glm::vec3(0, 0, 1)) < 1e-3f,
                    "Upgraded legacy v3 normal matches");

        return ok;
    }

    double ComputeVectorPSNR(const std::vector<float>& refVals, const std::vector<float>& testVals, double peakValue) {
        if (refVals.empty() || refVals.size() != testVals.size()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0; i < refVals.size(); ++i) {
            const double diff = static_cast<double>(refVals[i]) - static_cast<double>(testVals[i]);
            mse += diff * diff;
        }
        mse /= static_cast<double>(refVals.size());
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((peakValue * peakValue) / mse);
    }

    bool VerifyBackendShadersAndSkinningPSNR(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        const RHI::RHIShaderFormat fmt = (backend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        const auto shaderRoot = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(shaderRoot);

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] " << tag << " device init skipped\n";
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        bool ok = true;
        const uint64_t valErrorsBefore = RHI::GetRHIValidationErrorCount();

        // 1. Compile all 6 skinned shaders with KITE_SKINNED_VERTEX / compute entrypoint
        {
            struct ShaderEntry {
                const char* File;
                const char* Entry;
                RHI::RHIShaderStage Stage;
                std::vector<RHI::RHIShaderMacro> Macros;
            };
            const ShaderEntry entries[] = {
                { "ForwardPBR.hlsl",           "VSMainSkinned",  RHI::RHIShaderStage::Vertex,  { { "KITE_SKINNED_VERTEX", "1" } } },
                { "MaterialSurface.hlsl",      "VSMainSkinned",  RHI::RHIShaderStage::Vertex,  { { "KITE_SKINNED_VERTEX", "1" } } },
                { "Velocity.hlsl",             "VSMeshSkinned",  RHI::RHIShaderStage::Vertex,  { { "KITE_SKINNED_VERTEX", "1" } } },
                { "CascadedShadowDepth.hlsl",  "VSMainSkinned",  RHI::RHIShaderStage::Vertex,  { { "KITE_SKINNED_VERTEX", "1" } } },
                { "ObjectID.hlsl",             "VSMainSkinned",  RHI::RHIShaderStage::Vertex,  { { "KITE_SKINNED_VERTEX", "1" } } },
                { "VisBufferSkeletalSkin.hlsl","CSSkinVertices", RHI::RHIShaderStage::Compute, {} }
            };
            auto& compiler = RHI::RHIShaderCompiler::Get();
            for (const auto& s : entries) {
                RHI::LoadedShaderSource loaded;
                std::string loadErr;
                ok &= Check(RHI::RHIShaderLibrary::Get().LoadShader(s.File, loaded, &loadErr),
                            std::string(tag) + ": LoadShader " + s.File + ": " + loadErr);
                RHI::RHIShaderCompileDesc desc;
                if (std::strcmp(s.File, "MaterialSurface.hlsl") == 0) {
                    desc.Source = Kite::AssembleMaterialSurfaceShader(
                        "",
                        "MaterialSurface KiteEvaluateMaterial(float2 uv) { "
                        "MaterialSurface s = (MaterialSurface)0; "
                        "s.BaseColor = float3(1.0, 1.0, 1.0); "
                        "s.Opacity = 1.0; s.Normal = float3(0.0, 0.0, 1.0); "
                        "s.Roughness = 0.5; s.Metallic = 0.0; s.AO = 1.0; return s; }");
                    desc.SourcePath = (shaderRoot / "MaterialSurface.hlsl").string();
                } else {
                    desc.Source = loaded.Source;
                    desc.SourcePath = loaded.ResolvedPath.string();
                }
                desc.EntryPoint = s.Entry;
                desc.Stage = s.Stage;
                desc.Format = fmt;
                desc.Macros = s.Macros;
                desc.IncludeDirs = loaded.IncludeDirs;
                const auto res = compiler.Compile(desc);
                ok &= Check(res.Success && res.Bytecode.IsValid(),
                            std::string(tag) + ": Compile " + s.File + "::" + s.Entry + " failed: " + res.ErrorMessage);
            }
        }

        // 2. Build 48B skinned cylinder, deform via VisBufferSkeletalSkin compute shader, compare PSNR vs unpacked float reference
        {
            auto rig = BuildDenseSkeleton(2u);
            constexpr uint32_t ringsY = 16u;
            constexpr uint32_t sectors = 16u;
            SkeletalMeshData meshData;
            meshData.Name = "PSNRSkelCylinder";
            meshData.SkeletonRef = rig;
            meshData.MaterialSlots = { { "slot0", "Body", "" } };

            std::vector<SkeletalVertexUnpacked> unpackedRef;
            for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
                const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
                const float w1 = glm::clamp((ty - 0.25f) / 0.50f, 0.0f, 1.0f);
                const float w0 = 1.0f - w1;
                for (uint32_t is = 0u; is <= sectors; ++is) {
                    const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                    const float ang = ts * 6.28318530718f;
                    const float nx = std::cos(ang);
                    const float nz = std::sin(ang);

                    SkeletalVertexUnpacked u;
                    u.Position = glm::vec3(nx * 0.28f, ty * 1.8f, nz * 0.28f);
                    u.Normal = glm::vec3(nx, 0.0f, nz);
                    u.Tangent = glm::vec4(-nz, 0.0f, nx, (iy % 2u == 0u) ? 1.0f : -1.0f);
                    u.TexCoord = glm::vec2(ts, ty);
                    u.Color = glm::vec4(0.2f + 0.6f * ts, 0.3f + 0.5f * ty, 0.7f, 1.0f);
                    u.JointIndices = glm::uvec4(0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u);
                    u.JointWeights = glm::vec4(w0, w1, 0.0f, 0.0f);
                    unpackedRef.push_back(u);
                    meshData.Vertices.push_back(SkeletalVertex::FromUnpacked(u));
                }
            }
            const uint32_t stride = sectors + 1u;
            for (uint32_t iy = 0u; iy < ringsY; ++iy) {
                for (uint32_t is = 0u; is < sectors; ++is) {
                    const uint32_t a = iy * stride + is;
                    const uint32_t b = a + 1u;
                    const uint32_t c = (iy + 1u) * stride + is;
                    const uint32_t d = c + 1u;
                    meshData.Indices.insert(meshData.Indices.end(), { a, c, b, b, c, d });
                }
            }
            meshData.Submeshes = { { 0u, static_cast<uint32_t>(meshData.Indices.size()), 0u } };

            const auto clusterRes = SkeletalClusterBuilder::Build(meshData);
            ok &= Check(clusterRes.Success, std::string(tag) + ": SkeletalClusterBuilder::Build failed");
            std::vector<uint8_t> scluBlob;
            std::string err;
            ok &= Check(SkeletalClusterBuilder::PackGPUBlob(clusterRes.Data, scluBlob, &err),
                        std::string(tag) + ": PackGPUBlob failed: " + err);

            std::vector<RHI::RHISkinnedVertex3D> rhiVerts(meshData.Vertices.size());
            std::memcpy(rhiVerts.data(), meshData.Vertices.data(), rhiVerts.size() * sizeof(RHI::RHISkinnedVertex3D));
            auto nativeMesh = std::make_shared<RHI::RHISkinnedMesh>();
            ok &= Check(nativeMesh->Init(rhiVerts, meshData.Indices, {}, "PSNRSkel") &&
                        nativeMesh->InitClusterMetadata(scluBlob, static_cast<uint32_t>(clusterRes.Data.Clusters.size())),
                        std::string(tag) + ": RHISkinnedMesh Init failed");

            const glm::mat4 bone1Mat = glm::rotate(glm::mat4(1.0f), glm::radians(55.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            RenderWorld world{};
            RenderSkinInstance skin{};
            skin.EntityID = 901u;
            skin.StableUUID = 0x48B0001ull;
            skin.Visible = true;
            skin.EnableNaniteDeformation = true;
            skin.NativeMesh = nativeMesh;
            skin.NativeView = nativeMesh->CaptureView();
            skin.ActiveBoneCount = 2u;
            skin.CurrPalette = { PackMat3x4(glm::mat4(1.0f)), PackMat3x4(bone1Mat) };
            skin.PrevPalette = skin.CurrPalette;
            world.Skins.push_back(skin);

            RHI::RHISkinningPalettePool palettePool;
            ok &= Check(palettePool.Init() && palettePool.BeginFrame(), std::string(tag) + ": PalettePool init");
            const std::span<const glm::vec4> currRows(&world.Skins[0].CurrPalette[0].Row0, 6u);
            const auto palAlloc = palettePool.AppendActorPalette(currRows, currRows, 2u, false, &err);
            ok &= Check(palAlloc.Valid && palettePool.FlushToGPU(), std::string(tag) + ": PalettePool flush: " + err);

            ComputeSkinningArena arena;
            ok &= Check(arena.Init(device, 32u) && arena.IsInitialized(), std::string(tag) + ": Arena init");

            std::vector<RHI::RHISkinPaletteAllocation> allocs = { palAlloc };
            ComputeSkinningFrameSlice slice{};
            ok &= Check(arena.PrepareFrame(world, allocs, palettePool.GetActivePaletteSRV(),
                                           palettePool.GetActiveDrawConstantsCBV(), 32u, slice, nullptr),
                        std::string(tag) + ": PrepareFrame");

            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin(), std::string(tag) + ": Cmd begin");
            uint32_t dispCount = 0u;
            ok &= Check(arena.RecordComputeDispatches(cmd, &dispCount), std::string(tag) + ": RecordComputeDispatches");
            ok &= Check(cmd.End() && cmd.Submit(), std::string(tag) + ": Submit");
            const auto tok = device.GetLastSubmittedToken();
            palettePool.EndFrame(tok);
            arena.MarkSlotSubmitted(tok);

            std::vector<uint8_t> deformedBytes;
            const auto& dAlloc = slice.SkinAllocations[0];
            ok &= Check(arena.ReadbackDeformedSliceForTest(dAlloc.VertexByteOffset, dAlloc.VertexCount * 64ull, deformedBytes),
                        std::string(tag) + ": Readback deformed vertices");

            if (ok && deformedBytes.size() == unpackedRef.size() * 64u) {
                std::vector<float> refAttr, gpuAttr;
                refAttr.reserve(unpackedRef.size() * 11u);
                gpuAttr.reserve(unpackedRef.size() * 11u);
                for (size_t vi = 0; vi < unpackedRef.size(); ++vi) {
                    const auto& u = unpackedRef[vi];
                    const glm::mat4 skinMat = glm::mat4(1.0f) * u.JointWeights.x + bone1Mat * u.JointWeights.y;
                    const glm::mat3 rotMat(skinMat);
                    const glm::vec3 refPos = glm::vec3(skinMat * glm::vec4(u.Position, 1.0f));
                    const glm::vec3 refNorm = glm::normalize(rotMat * u.Normal);
                    const glm::vec4 refTan = glm::vec4(glm::normalize(rotMat * glm::vec3(u.Tangent)), u.Tangent.w);

                    // Deformed output vertex layout is RHIVertex3D (64 B): pos(3), nrm(3), tan(4), uv(2), col(4)
                    const auto* f = reinterpret_cast<const float*>(deformedBytes.data() + vi * 64u);
                    refAttr.insert(refAttr.end(), { refPos.x, refPos.y, refPos.z, refNorm.x, refNorm.y, refNorm.z,
                                                    refTan.x, refTan.y, refTan.z, refTan.w, u.Color.r });
                    gpuAttr.insert(gpuAttr.end(), { f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[12] });
                }
                const double psnr = ComputeVectorPSNR(refAttr, gpuAttr, 2.0);
                std::cout << "  [" << tag << "] 48B GPU Skinned Attribute PSNR = " << psnr << " dB\n";
                ok &= Check(psnr >= 40.0, std::string(tag) + ": 48B GPU skinned attribute PSNR must be >= 40 dB");
            }
        }

        const uint64_t valErrorsAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(valErrorsAfter == valErrorsBefore,
                    std::string(tag) + ": Zero new [NRI Error] validation violations");
        return ok;
    }

} // namespace

int main() {
    bool allPassed = true;
    allPassed &= TestKTDCAnimationCompressionAndTelemetry();
    allPassed &= TestAnimationClipCookerAndStrictVFSLoader();
    allPassed &= Test48BVertexPackingAndSkelGeomV4Upgrade();
    allPassed &= VerifyBackendShadersAndSkinningPSNR(Kite::RHI::RHIType::Direct3D12);
    allPassed &= VerifyBackendShadersAndSkinningPSNR(Kite::RHI::RHIType::Vulkan);

    if (!allPassed) {
        std::cerr << "KiteM29CCompressionAndVertex48BTests: FAILED\n";
        return 1;
    }
    std::cout << "KiteM29CCompressionAndVertex48BTests: ALL PASSED\n";
    return 0;
}
