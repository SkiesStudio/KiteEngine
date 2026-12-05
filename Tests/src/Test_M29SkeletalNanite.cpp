#include <Kite/ClusterDAGData.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/gtc/matrix_transform.hpp>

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

    struct ProceduralDeformedRig {
        Kite::SkeletalMeshData MeshData;
        Kite::SkeletalClusterData ClusterData;
        std::vector<uint8_t> PackedSCLUBlob;
        std::shared_ptr<Kite::RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const Kite::RHI::RHISkinnedMeshView> NativeView;
    };

    bool BuildProceduralMultiBoneRig(uint32_t ringsY, uint32_t sectors, ProceduralDeformedRig& out) {
        using namespace Kite;
        out = {};
        const float height = 2.0f;
        const float radius = 0.25f;

        auto skel = std::make_shared<Skeleton>("M29ProcRigSkeleton");
        Bone rootBone{};
        rootBone.Name = "Root";
        rootBone.ParentID = -1;
        rootBone.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(rootBone);
        Bone upperBone{};
        upperBone.Name = "UpperLimb";
        upperBone.ParentID = 0;
        upperBone.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(upperBone);
        out.MeshData.Name = "M29ProcRig";
        out.MeshData.SkeletonRef = skel;

        for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
            const float y = ty * height;
            // Lower half anchored to bone 0, upper half blends strongly into bone 1.
            const float w1 = glm::clamp((ty - 0.35f) / 0.30f, 0.0f, 1.0f);
            const float w0 = 1.0f - w1;
            for (uint32_t is = 0u; is <= sectors; ++is) {
                const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                const float ang = ts * 6.28318530718f;
                const float nx = std::cos(ang);
                const float nz = std::sin(ang);

                SkeletalVertex v{};
                v.Position = glm::vec3(nx * radius, y, nz * radius);
                v.Normal = glm::vec3(nx, 0.0f, nz);
                v.Tangent = glm::vec4(-nz, 0.0f, nx, 1.0f);
                v.TexCoord = glm::vec2(ts, ty);
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u);
                v.JointWeights = glm::vec4(w0, w1, 0.0f, 0.0f);
                out.MeshData.Vertices.push_back(v);
            }
        }

        const uint32_t stride = sectors + 1u;
        for (uint32_t iy = 0u; iy < ringsY; ++iy) {
            for (uint32_t is = 0u; is < sectors; ++is) {
                const uint32_t a = iy * stride + is;
                const uint32_t b = a + 1u;
                const uint32_t c = (iy + 1u) * stride + is;
                const uint32_t d = c + 1u;
                out.MeshData.Indices.push_back(a);
                out.MeshData.Indices.push_back(c);
                out.MeshData.Indices.push_back(b);
                out.MeshData.Indices.push_back(b);
                out.MeshData.Indices.push_back(c);
                out.MeshData.Indices.push_back(d);
            }
        }

        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(out.MeshData.Indices.size());
        sm.MaterialSlot = 0u;
        out.MeshData.Submeshes.push_back(sm);
        out.MeshData.MaterialSlots.push_back({ "body_slot", "Body", "" });
        out.MeshData.BoundsMin = glm::vec3(1e30f);
        out.MeshData.BoundsMax = glm::vec3(-1e30f);
        for (const auto& v : out.MeshData.Vertices) {
            out.MeshData.BoundsMin = glm::min(out.MeshData.BoundsMin, v.Position);
            out.MeshData.BoundsMax = glm::max(out.MeshData.BoundsMax, v.Position);
        }

        const auto clusterRes = SkeletalClusterBuilder::Build(out.MeshData);
        if (!clusterRes.Success || clusterRes.Data.Clusters.size() < 4u) {
            std::cerr << "[WARN] SkeletalClusterBuilder::Build failed: " << clusterRes.ErrorMessage
                      << " clusters=" << clusterRes.Data.Clusters.size() << "\n";
            return false;
        }
        out.ClusterData = clusterRes.Data;

        std::string err;
        if (!SkeletalClusterBuilder::PackGPUBlob(out.ClusterData, out.PackedSCLUBlob, &err)) {
            return false;
        }

        std::vector<RHI::RHISkinnedVertex3D> rhiVerts(out.MeshData.Vertices.size());
        for (size_t i = 0u; i < out.MeshData.Vertices.size(); ++i) {
            rhiVerts[i].Position = out.MeshData.Vertices[i].Position;
            rhiVerts[i].Normal = out.MeshData.Vertices[i].Normal;
            rhiVerts[i].Tangent = out.MeshData.Vertices[i].Tangent;
            rhiVerts[i].TexCoord = out.MeshData.Vertices[i].TexCoord;
            rhiVerts[i].Color = out.MeshData.Vertices[i].Color;
            rhiVerts[i].JointIndices = out.MeshData.Vertices[i].JointIndices;
            rhiVerts[i].JointWeights = out.MeshData.Vertices[i].JointWeights;
        }
        std::vector<RHI::RHISkinnedSubmesh> rhiSubs(1);
        rhiSubs[0].Name = "Body";
        rhiSubs[0].MaterialSlotIndex = 0u;
        rhiSubs[0].IndexOffset = 0u;
        rhiSubs[0].IndexCount = sm.IndexCount;
        rhiSubs[0].VertexOffset = 0u;
        rhiSubs[0].VertexCount = static_cast<uint32_t>(rhiVerts.size());
        rhiSubs[0].BoundingMin = out.MeshData.BoundsMin;
        rhiSubs[0].BoundingMax = out.MeshData.BoundsMax;

        out.NativeMesh = std::make_shared<RHI::RHISkinnedMesh>();
        if (!out.NativeMesh->Init(rhiVerts, out.MeshData.Indices, rhiSubs, "M29ProcRig") ||
            !out.NativeMesh->InitClusterMetadata(out.PackedSCLUBlob, static_cast<uint32_t>(out.ClusterData.Clusters.size()))) {
            return false;
        }
        out.NativeView = out.NativeMesh->CaptureView();
        return out.NativeView && out.NativeView->IsValid() && out.NativeView->HasClusterMetadata();
    }

    bool VerifyBackendComputeSkinning(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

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
        {
            MemoryTelemetryRegistry::Get().ResetForTests();

            ProceduralDeformedRig rig{};
            ok &= Check(BuildProceduralMultiBoneRig(28u, 16u, rig),
                        std::string(tag) + ": failed building >= 896-tri multi-cluster rig");
            ok &= Check(rig.MeshData.Indices.size() / 3u >= 800u,
                        std::string(tag) + ": rig triangle count must be >= 800");

            // Pose t: Bone 0 = identity, Bone 1 = 90 deg bend around Z + non-uniform scale (2.5, 0.5, 1.5) around joint pivot y=1.0
            const glm::mat4 pivotTo = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat4 pivotFrom = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
            const glm::mat4 rot90 = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            const glm::mat4 scaleNonUni = glm::scale(glm::mat4(1.0f), glm::vec3(2.5f, 0.5f, 1.5f));
            const glm::mat4 currBone1 = pivotTo * rot90 * scaleNonUni * pivotFrom;

            // Pose t-1: slight 30 deg bend
            const glm::mat4 rot30 = glm::rotate(glm::mat4(1.0f), glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            const glm::mat4 prevBone1 = pivotTo * rot30 * pivotFrom;

            RenderWorld world{};
            RenderSkinInstance skin{};
            skin.EntityID = 101u;
            skin.StableUUID = 0xCAFEBABE0001ull;
            skin.Visible = true;
            skin.CastsShadows = true;
            skin.EnableNaniteDeformation = true;
            skin.NativeMesh = rig.NativeMesh;
            skin.NativeView = rig.NativeView;
            skin.CurrPalette = { PackMat3x4(glm::mat4(1.0f)), PackMat3x4(currBone1) };
            skin.PrevPalette = { PackMat3x4(glm::mat4(1.0f)), PackMat3x4(prevBone1) };
            skin.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, -2.0f));
            skin.PrevWorldTransform = skin.WorldTransform;
            skin.HasMotionHistory = true;
            world.Skins.push_back(skin);

            RHI::RHISkinningPalettePool palettePool;
            ok &= Check(palettePool.Init(), std::string(tag) + ": RHISkinningPalettePool::Init failed");
            ok &= Check(palettePool.BeginFrame(), std::string(tag) + ": RHISkinningPalettePool::BeginFrame failed");

            const std::span<const glm::vec4> currRows(&world.Skins[0].CurrPalette[0].Row0, world.Skins[0].CurrPalette.size() * 3u);
            const std::span<const glm::vec4> prevRows(&world.Skins[0].PrevPalette[0].Row0, world.Skins[0].PrevPalette.size() * 3u);
            std::string skinDiag;
            const auto palAlloc = palettePool.AppendActorPalette(currRows, prevRows, 2u, true, &skinDiag);
            ok &= Check(palAlloc.Valid && palettePool.FlushToGPU(),
                        std::string(tag) + ": AppendActorPalette / FlushToGPU failed: " + skinDiag);

            ComputeSkinningArena arena;
            ok &= Check(arena.Init(device, 32u) && arena.IsInitialized(),
                        std::string(tag) + ": ComputeSkinningArena::Init failed: " + arena.GetDiagnostic());

            const auto memBefore = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TransientDeformedArena);
            ok &= Check(memBefore.CurrentBytes > 0ull,
                        std::string(tag) + ": MemoryDomain::TransientDeformedArena must track allocated arena bytes");

            std::vector<RHI::RHISkinPaletteAllocation> allocs = { palAlloc };
            ComputeSkinningFrameSlice slice{};
            ok &= Check(arena.PrepareFrame(
                            world,
                            allocs,
                            palettePool.GetActivePaletteSRV(),
                            palettePool.GetActiveDrawConstantsCBV(),
                            32u,
                            slice,
                            nullptr),
                        std::string(tag) + ": ComputeSkinningArena::PrepareFrame failed");
            ok &= Check(slice.ActiveSkinCount == 1u && slice.SkinAllocations[0].Valid &&
                        slice.SkinAllocations[0].ClusterCount == rig.ClusterData.Clusters.size(),
                        std::string(tag) + ": DeformedSkinAllocation invalid");

            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin(), std::string(tag) + ": RHICommandBuffer begin failed");
            uint32_t dispCount = 0u;
            ok &= Check(arena.RecordComputeDispatches(cmd, &dispCount) && dispCount >= 4u,
                        std::string(tag) + ": RecordComputeDispatches failed");
            ok &= Check(cmd.End() && cmd.Submit(), std::string(tag) + ": ComputeSkinningArena submit failed");
            const auto completion = device.GetLastSubmittedToken();
            palettePool.EndFrame(completion);
            arena.MarkSlotSubmitted(completion);

            const auto& dAlloc = slice.SkinAllocations[0];
            std::vector<uint8_t> vertBytes, prevBytes, cbvhBytes;
            ok &= Check(arena.ReadbackDeformedSliceForTest(dAlloc.VertexByteOffset, dAlloc.VertexCount * 64ull, vertBytes) &&
                        arena.ReadbackDeformedSliceForTest(dAlloc.PrevPosByteOffset, dAlloc.VertexCount * 16ull, prevBytes) &&
                        arena.ReadbackDeformedSliceForTest(dAlloc.CBVHByteOffset, dAlloc.CBVHByteSize, cbvhBytes),
                        std::string(tag) + ": ReadbackDeformedSliceForTest failed");

            if (ok) {
                // 1. Verify deformed current positions & t-1 prev positions match analytic linear blend skinning
                std::vector<glm::vec3> gpuPos(dAlloc.VertexCount);
                float maxCurrErr = 0.0f;
                float maxPrevErr = 0.0f;
                for (uint32_t vi = 0u; vi < dAlloc.VertexCount; ++vi) {
                    const auto& sv = rig.MeshData.Vertices[vi];
                    const glm::vec4 p4(sv.Position, 1.0f);
                    const float w0 = sv.JointWeights.x;
                    const float w1 = sv.JointWeights.y;

                    const glm::vec3 expCurr = w0 * sv.Position + w1 * glm::vec3(currBone1 * p4);
                    const glm::vec3 expPrev = w0 * sv.Position + w1 * glm::vec3(prevBone1 * p4);

                    glm::vec3 gotCurr(0.0f);
                    std::memcpy(&gotCurr, vertBytes.data() + vi * 64u, sizeof(glm::vec3));
                    glm::vec4 gotPrev4(0.0f);
                    std::memcpy(&gotPrev4, prevBytes.data() + vi * 16u, sizeof(glm::vec4));

                    gpuPos[vi] = gotCurr;
                    maxCurrErr = std::max(maxCurrErr, glm::length(gotCurr - expCurr));
                    maxPrevErr = std::max(maxPrevErr, glm::length(glm::vec3(gotPrev4) - expPrev));
                }
                ok &= Check(maxCurrErr < 1e-3f && maxPrevErr < 1e-3f,
                            std::string(tag) + ": Deformed vertex t / t-1 error too high (curr=" +
                            std::to_string(maxCurrErr) + ", prev=" + std::to_string(maxPrevErr) + ")");

                // 2. Verify CBVH header, expanded indices, refitted cluster bounds, and maxActiveBoneScale error scaling
                GPUClusterBVHHeader bh{};
                std::memcpy(&bh, cbvhBytes.data(), sizeof(bh));
                ok &= Check(bh.Magic == kClusterDAGBVHMagic && bh.Version == kClusterDAGBVHVersion &&
                            bh.TotalDAGNodeCount == rig.ClusterData.Clusters.size(),
                            std::string(tag) + ": Refitted CBVH header mismatch");

                const auto* dagNodes = reinterpret_cast<const GPUClusterDAGNode*>(cbvhBytes.data() + bh.DAGNodesByteOffset);
                bool allContained = true;
                bool scaledErrorOk = false;
                for (uint32_t ci = 0u; ci < rig.ClusterData.Clusters.size(); ++ci) {
                    const auto& srcDesc = rig.ClusterData.Clusters[ci];
                    const auto& gpuNode = dagNodes[ci];
                    const glm::vec3 cCenter(gpuNode.SelfSphere);
                    const float cRadius = gpuNode.SelfSphere.w;

                    const uint32_t vOff = srcDesc.VertexAndTriRange.x;
                    const uint32_t vCnt = srcDesc.VertexAndTriRange.y;
                    for (uint32_t lv = 0u; lv < vCnt; ++lv) {
                        const uint32_t vIdx = rig.ClusterData.ClusterVertexIndices[vOff + lv];
                        const float dist = glm::length(gpuPos[vIdx] - cCenter);
                        if (dist > cRadius + 2e-3f) {
                            allContained = false;
                        }
                    }

                    // Check bone 1 influence clusters scale geometric error by >= 2.45x (non-uniform scale max axis = 2.5)
                    const uint32_t bOff = srcDesc.BoneAndMaterialRange.x;
                    const uint32_t bCnt = srcDesc.BoneAndMaterialRange.y;
                    bool hasBone1 = false;
                    for (uint32_t bi = 0u; bi < bCnt; ++bi) {
                        if (rig.ClusterData.ClusterBoneIndices[bOff + bi] == 1u) {
                            hasBone1 = true;
                            break;
                        }
                    }
                    const float bindErr = srcDesc.BindBoundsMinAndError.w;
                    const float gpuErr = gpuNode.ConeAxisAndError.w;
                    if (hasBone1 && gpuErr >= bindErr * 2.45f) {
                        scaledErrorOk = true;
                    }
                }
                ok &= Check(allContained,
                            std::string(tag) + ": Refitted cluster spheres must conservatively enclose all deformed vertices");
                ok &= Check(scaledErrorOk,
                            std::string(tag) + ": Dynamic maxActiveBoneScale must scale cluster geometric error under non-uniform bone scale");

                // 3. Verify root BVH node slots were refitted & stripped of READY bit cleanly
                const uint8_t* rootPtr = cbvhBytes.data() + bh.BVHNodesByteOffset + bh.RootBVHNodeIndex * sizeof(GPUClusterBVHNode);
                GPUClusterBVHNode rootNode{};
                std::memcpy(&rootNode, rootPtr, sizeof(rootNode));
                bool anyValidRootSlot = false;
                bool cleanFlags = true;
                glm::vec3 rootMin(1e30f), rootMax(-1e30f);
                for (const auto& s : rootNode.Children) {
                    if ((s.Flags & kClusterBVHSlotFlagValid) != 0u && s.ChildCount > 0u) {
                        anyValidRootSlot = true;
                        rootMin = glm::min(rootMin, glm::vec3(s.BoundsMinAndMaxParentError));
                        rootMax = glm::max(rootMax, glm::vec3(s.BoundsMaxAndMinSelfError));
                    }
                    if ((s.Flags & 0x80000000u) != 0u) {
                        cleanFlags = false;
                    }
                }
                bool rootEnclosesAll = true;
                for (const glm::vec3& p : gpuPos) {
                    if (glm::any(glm::lessThan(p, rootMin - glm::vec3(2e-3f))) ||
                        glm::any(glm::greaterThan(p, rootMax + glm::vec3(2e-3f)))) {
                        rootEnclosesAll = false;
                        break;
                    }
                }
                ok &= Check(anyValidRootSlot && cleanFlags && rootEnclosesAll,
                            std::string(tag) + ": Root CBVH bounds must be conservatively refitted with clean flags");
            }

            arena.Shutdown();
            palettePool.Shutdown();
            const auto memAfter = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TransientDeformedArena);
            ok &= Check(memAfter.CurrentBytes == 0ull,
                        std::string(tag) + ": TransientDeformedArena telemetry must return to 0 on Shutdown");
        }

        const uint64_t valErrorsDelta = RHI::GetRHIValidationErrorCount() - valErrorsBefore;
        ok &= Check(!device.GetFirstError().has_value() && valErrorsDelta == 0ull,
                    std::string(tag) + ": Expected 0 RHI validation errors, delta=" + std::to_string(valErrorsDelta));

        std::cout << "[INFO] " << tag << " Check1 ComputeSkinningArena: " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16u;
        const uint32_t exp = (static_cast<uint32_t>(h) >> 10u) & 0x1Fu;
        const uint32_t mant = static_cast<uint32_t>(h) & 0x03FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                uint32_t m = mant;
                int e = -14;
                while ((m & 0x0400u) == 0u) {
                    m <<= 1u;
                    --e;
                }
                m &= 0x03FFu;
                bits = sign | (static_cast<uint32_t>(e + 127) << 23u) | (m << 13u);
            }
        } else if (exp == 0x1Fu) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(out));
        return out;
    }

    glm::vec4 UnpackRGBA16F(uint64_t packed) {
        return {
            HalfToFloat(static_cast<uint16_t>(packed & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 16u) & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 32u) & 0xFFFFu)),
            HalfToFloat(static_cast<uint16_t>((packed >> 48u) & 0xFFFFu))
        };
    }

    glm::vec4 UnpackRGBA8(uint32_t p) {
        return {
            static_cast<float>(p & 0xFFu) / 255.0f,
            static_cast<float>((p >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 24u) & 0xFFu) / 255.0f
        };
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            default:                                    return RHIResourceLayout::ColorAttachment;
        }
    }

    template<typename PixelT>
    bool ReadbackTexture(Kite::RHI::RHIDevice& device,
                         const Kite::RHI::RHITexture& tex,
                         Kite::RHI::RHIResourceLayout fallbackLayout,
                         std::vector<PixelT>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) {
            return false;
        }
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t bytes = rowPitch * h;
        Kite::RHI::RHIBuffer rb;
        Kite::RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = Kite::RHI::RHIBufferUsage::None;
        bd.MemoryLocation = Kite::RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M29SkelTexReadback";
        if (!rb.Init(bd)) {
            return false;
        }

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value()
            ? FromNRILayout(state->layout)
            : fallbackLayout;

        Kite::RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != Kite::RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, Kite::RHI::RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != Kite::RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), Kite::RHI::RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const void* mapped = rb.Map();
        if (!mapped) {
            return false;
        }
        outPixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(outPixels.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary);
        f << content;
    }

    std::shared_ptr<Kite::RHI::RHIMaterial> MakeMat(const char* name,
                                                    const glm::vec4& color,
                                                    float rough = 0.5f,
                                                    float metal = 0.0f) {
        Kite::RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = Kite::RHI::RHIShadingModel::SolidColor;
        md.BaseColor = color;
        md.Roughness = rough;
        md.Metallic = metal;
        return std::make_shared<Kite::RHI::RHIMaterial>(md);
    }

    bool ProjectWorldToPixel(const Kite::PerspectiveCamera& cam,
                             const glm::vec3& wp,
                             uint32_t width,
                             uint32_t height,
                             int& outPx,
                             int& outPy) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) {
            return false;
        }
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        outPx = std::clamp(static_cast<int>((ndc.x * 0.5f + 0.5f) * static_cast<float>(width)),
                           1, static_cast<int>(width) - 2);
        outPy = std::clamp(static_cast<int>((0.5f - ndc.y * 0.5f) * static_cast<float>(height)),
                           1, static_cast<int>(height) - 2);
        return true;
    }

    float SamplePatchLuma(const std::vector<uint32_t>& colorPixels,
                          uint32_t width,
                          uint32_t height,
                          const Kite::PerspectiveCamera& probeCam,
                          const glm::vec3& wp,
                          int& outPx,
                          int& outPy) {
        if (!ProjectWorldToPixel(probeCam, wp, width, height, outPx, outPy) ||
            colorPixels.size() < static_cast<size_t>(width) * height) {
            return -1.0f;
        }
        float lumaSum = 0.0f;
        int count = 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const glm::vec4 rgba = UnpackRGBA8(
                    colorPixels[static_cast<size_t>(outPy + dy) * width + static_cast<size_t>(outPx + dx)]);
                lumaSum += 0.2126f * rgba.r + 0.7152f * rgba.g + 0.0722f * rgba.b;
                ++count;
            }
        }
        return count > 0 ? (lumaSum / static_cast<float>(count)) : -1.0f;
    }

    glm::mat4 BuildUpperBoneTransform(float angleDegreesZ) {
        const glm::mat4 pivotTo = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 pivotFrom = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
        const glm::mat4 rot = glm::rotate(glm::mat4(1.0f), glm::radians(angleDegreesZ), glm::vec3(0.0f, 0.0f, 1.0f));
        return pivotTo * rot * pivotFrom;
    }

    bool VerifyBackendEndToEndSkeletalNanite(Kite::RHI::RHIType backend, const std::filesystem::path& scratchDir) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping end-to-end Skeletal Nanite checks.\n";
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        bool ok = true;
        const uint64_t valErrorsBefore = RHI::GetRHIValidationErrorCount();

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev;
                RHISceneRenderer* R;
                ~RendererGuard() {
                    if (Dev) {
                        Dev->WaitIdle();
                    }
                    if (R) {
                        R->Shutdown();
                    }
                }
            } rGuard{ &device, &renderer };

            constexpr uint32_t kW = 256u;
            constexpr uint32_t kH = 256u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M29SkelEnd2EndCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29SkelEnd2EndDep"))) {
                return Check(false, std::string(tag) + ": Offscreen render target init failed");
            }

            auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
            RHI::RHIViewTargetDesc vtDesc{};
            vtDesc.Width = kW;
            vtDesc.Height = kH;
            vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            vtDesc.Samples = 1u;
            vtDesc.HistoryCount = 2u;
            vtDesc.OwnPrimary = false;
            vtDesc.EnableNormal = true;
            vtDesc.EnableVelocity = true;
            if (!viewTargets->Configure(vtDesc, &col, &dep)) {
                return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
            }

            ProceduralDeformedRig rig{};
            ok &= Check(BuildProceduralMultiBoneRig(28u, 16u, rig),
                        std::string(tag) + ": Failed building procedural multi-bone rig");

            auto cube = RHI::RHIMesh::CreateCube(1.0f);
            auto cubeView = cube ? cube->CaptureView() : nullptr;
            if (!cube || !cubeView) {
                return Check(false, std::string(tag) + ": Failed creating cube floor mesh");
            }

            auto floorMat = MakeMat("M29SkelFloor", { 0.70f, 0.70f, 0.70f, 1.0f }, 0.50f, 0.0f);
            auto rigMat = MakeMat("M29SkelBody", { 0.75f, 0.75f, 0.75f, 1.0f }, 0.45f, 0.0f);

            const std::filesystem::path decalMatPath = scratchDir / "m29_skel_decal_red.kitemat";
            WriteTextFile(decalMatPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.95, 0.10, 0.08, 1.0]\n"
                "  Roughness: 0.40\n"
                "  Metallic: 0.0\n");

            const glm::mat4 poseA = BuildUpperBoneTransform(-20.0f);
            const glm::mat4 poseB = BuildUpperBoneTransform(-75.0f);
            const glm::mat4 idBone(1.0f);

            RenderMaterialData floorMatData{};
            floorMatData.RHIMaterialAsset = floorMat;
            floorMatData.AlbedoColor = floorMat->GetDesc().BaseColor;
            floorMatData.Roughness = 0.50f;

            RenderMaterialData rigMatData{};
            rigMatData.RHIMaterialAsset = rigMat;
            rigMatData.AlbedoColor = rigMat->GetDesc().BaseColor;
            rigMatData.Roughness = 0.45f;

            RenderWorld world{};
            {
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.0f, 1.0f, -0.35f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 2.5f;
                sun.AmbientIntensity = 0.05f;
                sun.CastsShadows = true;
                sun.MaxShadowDistance = 120.0f;
                world.DirectionalLight = sun;

                RenderMeshInstance floor{};
                floor.EntityID = 100u;
                floor.StableUUID = 0xD290000ull;
                floor.NativeMesh = cube;
                floor.NativeView = cubeView;
                floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.25f, -2.0f }),
                                                  { 12.0f, 0.5f, 12.0f });
                floor.PrevWorldTransform = floor.WorldTransform;
                floor.DecalReceiverMask = 0x1u;
                floor.CastsShadows = false;
                floor.Material = floorMatData;
                world.Meshes.push_back(std::move(floor));

                RenderSkinInstance optInSkin{};
                optInSkin.EntityID = 201u;
                optInSkin.StableUUID = 0xD290001ull;
                optInSkin.Visible = true;
                optInSkin.CastsShadows = true;
                optInSkin.EnableNaniteDeformation = true;
                optInSkin.DecalReceiverMask = 0x4u;
                optInSkin.NativeMesh = rig.NativeMesh;
                optInSkin.NativeView = rig.NativeView;
                optInSkin.ActiveBoneCount = 2u;
                optInSkin.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.75f, 0.0f, -2.0f });
                optInSkin.PrevWorldTransform = optInSkin.WorldTransform;
                optInSkin.HasMotionHistory = true;
                optInSkin.BoneMatrices = { idBone, poseA };
                optInSkin.CurrPalette = { PackMat3x4(idBone), PackMat3x4(poseA) };
                optInSkin.PrevPalette = { PackMat3x4(idBone), PackMat3x4(poseA) };
                optInSkin.SubmeshMaterials = { rigMatData };
                world.Skins.push_back(std::move(optInSkin));

                RenderSkinInstance space6Skin{};
                space6Skin.EntityID = 202u;
                space6Skin.StableUUID = 0xD290002ull;
                space6Skin.Visible = true;
                space6Skin.CastsShadows = false;
                space6Skin.EnableNaniteDeformation = false;
                space6Skin.DecalReceiverMask = 0x2u;
                space6Skin.NativeMesh = rig.NativeMesh;
                space6Skin.NativeView = rig.NativeView;
                space6Skin.ActiveBoneCount = 2u;
                space6Skin.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.65f, 0.0f, -2.0f });
                space6Skin.PrevWorldTransform = space6Skin.WorldTransform;
                space6Skin.HasMotionHistory = false;
                space6Skin.BoneMatrices = { idBone, idBone };
                space6Skin.CurrPalette = { PackMat3x4(idBone), PackMat3x4(idBone) };
                space6Skin.PrevPalette = { PackMat3x4(idBone), PackMat3x4(idBone) };
                space6Skin.SubmeshMaterials = { rigMatData };
                world.Skins.push_back(std::move(space6Skin));

                RenderDecalVolume decal{};
                decal.EntityID = 301u;
                decal.StableUUID = 0xD290003ull;
                decal.MaterialPath = decalMatPath.generic_string();
                decal.LayerMask = 0x4u;
                decal.AffectStaticMeshes = false;
                decal.AffectSkeletalMeshes = true;
                decal.ChannelMask = DecalChannelMask::BaseColor;
                decal.Opacity = 1.0f;
                decal.AngleFadeStart = 0.0f;
                decal.AngleFadeEnd = 0.05f;
                decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 1.0f, -2.0f }) *
                                       glm::scale(glm::mat4(1.0f), { 4.5f, 3.5f, 2.5f });
                decal.WorldToLocal = glm::inverse(decal.WorldTransform);
                decal.BoundsCenter = { 0.0f, 1.0f, -2.0f };
                decal.BoundsRadius = 4.0f;
                world.Decals.push_back(std::move(decal));
            }

            PerspectiveCamera cam;
            cam.SetPerspective(50.0f, 1.0f, 0.1f, 100.0f);
            const glm::vec3 camEye{ 0.0f, 1.45f, 3.5f };
            const glm::vec3 camTarget{ 0.0f, 0.65f, -2.0f };
            cam.SetViewMatrix(glm::lookAt(camEye, camTarget, { 0.0f, 1.0f, 0.0f }), camEye);

            SceneRenderSettings settings{};
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
            settings.EnableClusteredLighting = true;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = true;
            settings.EnableVirtualShadowMaps = true;
            settings.VSMDirectionalClipmapCount = 4u;
            settings.VSMClipmap0WorldExtent = 16.0f;
            settings.VSMPhysicalPoolBudgetMB = 64u;
            settings.EnableDecals = true;
            settings.EnableSkybox = false;
            settings.EnableTAA = false;

            // Frame 0 (PoseA -> PoseA, cameraCut = true)
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Frame 0 (PoseA) render failed");

            // Frame 1 (PoseB curr, PoseA prev, cameraCut = false, static camera & WorldTransform)
            world.Skins[0].BoneMatrices = { idBone, poseB };
            world.Skins[0].CurrPalette = { PackMat3x4(idBone), PackMat3x4(poseB) };
            world.Skins[0].PrevPalette = { PackMat3x4(idBone), PackMat3x4(poseA) };
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Frame 1 (PoseB/MeshShader) render failed");

            const auto& routeMS = renderer.GetLastEffectiveViewRoute();
            const auto skinTele = renderer.GetComputeSkinningTelemetry();
            const auto surfStats = renderer.GetLastReceiverSurfaceStats();
            ok &= Check(routeMS.VisibilityBufferActive,
                        std::string(tag) + ": Check 2a VisibilityBuffer must be active");
            ok &= Check(skinTele.ActiveSkinCount == 1u,
                        std::string(tag) + ": Check 2a ComputeSkinningTelemetry ActiveSkinCount must be 1");
            ok &= Check(surfStats.SkeletalForwardDrawCount >= 1u,
                        std::string(tag) + ": Check 2a non-opt-in rig must draw on Skeletal space6 path");

            std::vector<uint32_t> colPx, visPx, layerPx;
            std::vector<uint64_t> nrmPx, decalPx, mvPx;
            const auto* visTex = renderer.GetLastVisBufferTexture();
            const auto* maskTex = renderer.GetLastStage1ReceiverLayerMaskTexture();
            const auto* nrmTex = renderer.GetLastStage1ReceiverNormalTexture();
            const auto* decalTex = renderer.GetLastDecalDBufferBaseColorTexture();
            const auto* mvTex = renderer.GetLastReceiverMotionValidityTexture();
            ok &= Check(visTex && maskTex && nrmTex && decalTex && mvTex,
                        std::string(tag) + ": Required VisBuffer/Stage1/Decal/Motion textures missing");
            if (visTex && maskTex && nrmTex && decalTex && mvTex) {
                ok &= Check(ReadbackTexture(device, col, RHI::RHIResourceLayout::ColorAttachment, colPx) &&
                            ReadbackTexture(device, *visTex, RHI::RHIResourceLayout::ShaderResource, visPx) &&
                            ReadbackTexture(device, *maskTex, RHI::RHIResourceLayout::ShaderResource, layerPx) &&
                            ReadbackTexture(device, *nrmTex, RHI::RHIResourceLayout::ShaderResource, nrmPx) &&
                            ReadbackTexture(device, *decalTex, renderer.GetLastDecalDBufferResourceLayout(), decalPx) &&
                            ReadbackTexture(device, *mvTex, RHI::RHIResourceLayout::ShaderResource, mvPx),
                            std::string(tag) + ": Frame 1 GPU texture readbacks failed");
            }

            uint32_t optInPixels = 0u;
            uint32_t optInVisPixels = 0u;
            uint32_t space6Pixels = 0u;
            double space6LumaSum = 0.0;
            uint32_t skelClassPixels = 0u;
            uint32_t unitNrmPixels = 0u;
            uint32_t decalHitPixels = 0u;
            float maxStaticDecalAlpha = 0.0f;
            uint32_t movingDeformedPixels = 0u;
            float maxDeformedMotion = 0.0f;

            const size_t nPix = static_cast<size_t>(kW) * kH;
            if (colPx.size() >= nPix && visPx.size() >= nPix && layerPx.size() >= nPix &&
                nrmPx.size() >= nPix && decalPx.size() >= nPix && mvPx.size() >= nPix) {
                for (size_t i = 0u; i < nPix; ++i) {
                    const uint32_t mask = layerPx[i];
                    if (mask == 0x4u) {
                        ++optInPixels;
                        if (visPx[i] != 0u) {
                            ++optInVisPixels;
                        }
                        const glm::vec4 n = UnpackRGBA16F(nrmPx[i]);
                        if (std::abs(n.w - 2.0f) < 0.1f) {
                            ++skelClassPixels;
                        }
                        const float nLen = glm::length(glm::vec3(n));
                        if (std::isfinite(nLen) && std::abs(nLen - 1.0f) < 0.15f) {
                            ++unitNrmPixels;
                        }
                        const glm::vec4 dc = UnpackRGBA16F(decalPx[i]);
                        if (dc.a > 0.5f && dc.r > 0.5f && dc.r > dc.b + 0.3f) {
                            ++decalHitPixels;
                        }
                        const glm::vec4 mv = UnpackRGBA16F(mvPx[i]);
                        if (std::isfinite(mv.x) && std::isfinite(mv.y)) {
                            const float mag = glm::length(glm::vec2(mv.x, mv.y));
                            maxDeformedMotion = std::max(maxDeformedMotion, mag);
                            if (mag > 0.01f) {
                                ++movingDeformedPixels;
                            }
                        }
                    } else if (mask == 0x2u) {
                        ++space6Pixels;
                        const glm::vec4 c = UnpackRGBA8(colPx[i]);
                        space6LumaSum += 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
                    } else if (mask == 0x1u) {
                        const glm::vec4 dc = UnpackRGBA16F(decalPx[i]);
                        maxStaticDecalAlpha = std::max(maxStaticDecalAlpha, dc.a);
                    }
                }
            }

            const float space6MeanLuma = (space6Pixels > 0u)
                ? static_cast<float>(space6LumaSum / static_cast<double>(space6Pixels))
                : 0.0f;

            // Check 2a: Coexistence & VisBuffer IDs
            ok &= Check(optInPixels >= 200u && optInVisPixels * 100u >= optInPixels * 98u,
                        std::string(tag) + ": Check 2a opt-in rig must populate >= 98% non-zero VisID pixels (" +
                        std::to_string(optInVisPixels) + "/" + std::to_string(optInPixels) + ")");
            ok &= Check(space6Pixels >= 100u && space6MeanLuma > 0.05f,
                        std::string(tag) + ": Check 2a non-opt-in space6 rig must render lit pixels (" +
                        std::to_string(space6Pixels) + ", luma=" + std::to_string(space6MeanLuma) + ")");

            // Check 3: Stage 1 Deformed Normals + Skeletal Class Tag + Red Decal Projection
            ok &= Check(optInPixels > 0u && skelClassPixels * 100u >= optInPixels * 95u,
                        std::string(tag) + ": Check 3 Stage1GeomNormal.w must tag >= 95% deformed pixels as skeletal (2.0)");
            ok &= Check(optInPixels > 0u && unitNrmPixels * 100u >= optInPixels * 90u,
                        std::string(tag) + ": Check 3 Stage1 deformed normals must be unit-length on >= 90% pixels");
            ok &= Check(decalHitPixels >= 40u && maxStaticDecalAlpha <= 0.05f,
                        std::string(tag) + ": Check 3 red decal must hit deformed rig (" +
                        std::to_string(decalHitPixels) + ") without hitting static floor (maxStaticA=" +
                        std::to_string(maxStaticDecalAlpha) + ")");

            // Check 4: Deformed t-1 Motion Vectors vs Static Floor
            int gPx = 0, gPy = 0;
            const bool gProjOk = ProjectWorldToPixel(cam, { -2.10f, 0.0f, -1.573f }, kW, kH, gPx, gPy);
            float staticFloorMotion = -1.0f;
            uint32_t staticFloorMask = 0u;
            if (gProjOk && mvPx.size() >= nPix && layerPx.size() >= nPix) {
                const size_t gi = static_cast<size_t>(gPy) * kW + static_cast<size_t>(gPx);
                staticFloorMask = layerPx[gi];
                const glm::vec4 gmv = UnpackRGBA16F(mvPx[gi]);
                staticFloorMotion = glm::length(glm::vec2(gmv.x, gmv.y));
            }
            ok &= Check(movingDeformedPixels >= 30u,
                        std::string(tag) + ": Check 4 deformed rig must emit >= 30 pixels with motion > 0.01 (got " +
                        std::to_string(movingDeformedPixels) + ", max=" + std::to_string(maxDeformedMotion) + ")");
            ok &= Check(gProjOk && staticFloorMask == 0x1u && staticFloorMotion >= 0.0f && staticFloorMotion < 1e-3f,
                        std::string(tag) + ": Check 4 static floor under static camera must have motion < 1e-3 (got " +
                        std::to_string(staticFloorMotion) + ", mask=" + std::to_string(staticFloorMask) + ")");

            // Check 5: VSM Shadow Following Deformed Upper Limb
            const auto vsmTele = renderer.GetVSMTelemetryForView(0ull);
            VSMCullTelemetry vsmCull{};
            const bool vsmCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(vsmCull);
            const glm::vec3 deformedLimbWorld =
                glm::vec3(-0.75f, 0.0f, -2.0f) + glm::vec3(poseB * glm::vec4(0.0f, 1.85f, 0.0f, 1.0f));
            const glm::vec3 shadowWorld =
                deformedLimbWorld - (deformedLimbWorld.y / world.DirectionalLight->Direction.y) * world.DirectionalLight->Direction;
            const glm::vec3 litWorld{ -2.10f, 0.0f, shadowWorld.z };
            int shPx = 0, shPy = 0, litPx = 0, litPy = 0;
            const float shadowedLuma = SamplePatchLuma(colPx, kW, kH, cam, shadowWorld, shPx, shPy);
            const float litLuma = SamplePatchLuma(colPx, kW, kH, cam, litWorld, litPx, litPy);

            std::cout << "[DIAG-M29-D2.1] " << tag
                      << " OptInVis=" << optInVisPixels << "/" << optInPixels
                      << " Space6=" << space6Pixels
                      << " DecalHits=" << decalHitPixels
                      << " MovingPx=" << movingDeformedPixels << "(max=" << maxDeformedMotion << ")"
                      << " VSMSurvived=" << vsmCull.SurvivedClusters
                      << " ShadowLuma(" << shPx << "," << shPy << ")=" << shadowedLuma
                      << " LitLuma(" << litPx << "," << litPy << ")=" << litLuma << "\n";

            ok &= Check(vsmTele.Active && vsmCullOk && vsmCull.SurvivedClusters > 0u,
                        std::string(tag) + ": Check 5 VSM must be active with SurvivedClusters > 0");
            ok &= Check(litLuma > 0.10f && shadowedLuma >= 0.0f && shadowedLuma < litLuma * 0.78f,
                        std::string(tag) + ": Check 5 VSM shadow must darken floor beneath deformed upper limb");

            // Check 2b: MeshShader vs IndexedIndirect deformed VisBuffer parity
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Check 2b IndexedIndirect render failed");
            const auto& routeIdx = renderer.GetLastEffectiveViewRoute();
            ok &= Check(routeIdx.VisibilityBufferActive &&
                        routeIdx.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                        std::string(tag) + ": Check 2b must resolve EffectiveGeometryRoute::VisibilityIndexedIndirect");

            std::vector<uint32_t> visPxIdx, layerPxIdx;
            const auto* visTexIdx = renderer.GetLastVisBufferTexture();
            const auto* maskTexIdx = renderer.GetLastStage1ReceiverLayerMaskTexture();
            uint32_t optInVisPixelsIndexed = 0u;
            if (visTexIdx && maskTexIdx &&
                ReadbackTexture(device, *visTexIdx, RHI::RHIResourceLayout::ShaderResource, visPxIdx) &&
                ReadbackTexture(device, *maskTexIdx, RHI::RHIResourceLayout::ShaderResource, layerPxIdx)) {
                for (size_t i = 0u; i < std::min(visPxIdx.size(), layerPxIdx.size()); ++i) {
                    if (layerPxIdx[i] == 0x4u && visPxIdx[i] != 0u) {
                        ++optInVisPixelsIndexed;
                    }
                }
            }
            const int pixelDiff = std::abs(static_cast<int>(optInVisPixels) - static_cast<int>(optInVisPixelsIndexed));
            const int maxAllowedDiff = std::max(16, static_cast<int>(static_cast<float>(optInVisPixels) * 0.05f));
            ok &= Check(optInVisPixelsIndexed >= 200u && pixelDiff <= maxAllowedDiff,
                        std::string(tag) + ": Check 2b MeshShader vs IndexedIndirect parity mismatch (MS=" +
                        std::to_string(optInVisPixels) + ", Idx=" + std::to_string(optInVisPixelsIndexed) + ")");
        }

        const uint64_t valErrorsDelta = RHI::GetRHIValidationErrorCount() - valErrorsBefore;
        ok &= Check(!device.GetFirstError().has_value() && valErrorsDelta == 0ull,
                    std::string(tag) + ": Expected 0 RHI validation errors across Check 2-5, delta=" +
                    std::to_string(valErrorsDelta));
        std::cout << "[INFO] " << tag << " Checks2-5 EndToEndSkeletalNanite: " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    std::error_code ec;
    const std::filesystem::path scratch =
        std::filesystem::temp_directory_path(ec) / "kite_m29_skel_nanite_tests";
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    bool ok = true;
    ok &= VerifyBackendComputeSkinning(Kite::RHI::RHIType::Direct3D12);
    ok &= VerifyBackendComputeSkinning(Kite::RHI::RHIType::Vulkan);
    ok &= VerifyBackendEndToEndSkeletalNanite(Kite::RHI::RHIType::Direct3D12, scratch);
    ok &= VerifyBackendEndToEndSkeletalNanite(Kite::RHI::RHIType::Vulkan, scratch);

    std::filesystem::remove_all(scratch, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM29SkeletalNaniteTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29SkeletalNaniteTests PASSED\n";
    return 0;
}
