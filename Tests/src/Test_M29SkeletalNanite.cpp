#include <Kite/ClusterDAGData.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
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

} // namespace

int main() {
    bool ok = true;
    ok &= VerifyBackendComputeSkinning(Kite::RHI::RHIType::Direct3D12);
    ok &= VerifyBackendComputeSkinning(Kite::RHI::RHIType::Vulkan);
    if (!ok) {
        std::cerr << "KiteM29SkeletalNaniteTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29SkeletalNaniteTests PASSED\n";
    return 0;
}
