#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <KiteSpline/SplineMeshDeformer.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedJobSystemGuard {
        bool ShutdownOnExit = false;
        ~ScopedJobSystemGuard() {
            if (ShutdownOnExit && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    };

    struct ScopedSceneRenderer {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer Ren;
        ~ScopedSceneRenderer() {
            if (Dev && Dev->IsInitialized()) {
                Dev->WaitIdle();
            }
            Ren.Shutdown();
        }
    };

    RenderPackedBoneMatrix3x4 PackMat3x4(const glm::mat4& m) {
        RenderPackedBoneMatrix3x4 out{};
        out.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        return out;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using RHI::RHIResourceLayout;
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
    bool ReadbackTexture(RHI::RHIDevice& device,
                         const RHI::RHITexture& tex,
                         RHI::RHIResourceLayout fallbackLayout,
                         std::vector<PixelT>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t bytes = rowPitch * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = RHI::RHIBufferUsage::None;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M44FoliageTexReadback";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : fallbackLayout;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(outPixels.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    KiteMeshSource MakeFoliageCanopySource(uint32_t quadCount, float radiusM, float cardHalfSize, const char* name) {
        KiteMeshSource src{};
        src.Name = name;
        src.Vertices.reserve(static_cast<size_t>(quadCount) * 4ull);
        src.Normals.reserve(static_cast<size_t>(quadCount) * 4ull);
        src.UVs.reserve(static_cast<size_t>(quadCount) * 4ull);
        src.Indices.reserve(static_cast<size_t>(quadCount) * 6ull);

        const float goldenAngle = 2.3999632297f;
        glm::vec3 bMin(1e9f), bMax(-1e9f);
        for (uint32_t q = 0u; q < quadCount; ++q) {
            const float t = (static_cast<float>(q) + 0.5f) / static_cast<float>(std::max(1u, quadCount));
            const float y = (1.0f - 2.0f * t) * radiusM * 0.55f;
            const float r = std::sqrt(std::max(0.0f, 1.0f - (y / std::max(0.1f, radiusM * 0.6f)) * (y / std::max(0.1f, radiusM * 0.6f)))) * radiusM;
            const float theta = static_cast<float>(q) * goldenAngle;
            const glm::vec3 center(r * std::cos(theta), y, r * std::sin(theta));
            const glm::vec3 tangent = glm::normalize(glm::vec3(-std::sin(theta), 0.35f, std::cos(theta)));
            const glm::vec3 bitangent = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.25f), tangent));
            const glm::vec3 nrm = glm::normalize(glm::cross(tangent, bitangent));

            const uint32_t base = static_cast<uint32_t>(src.Vertices.size());
            const glm::vec3 p0 = center - tangent * cardHalfSize - bitangent * cardHalfSize;
            const glm::vec3 p1 = center + tangent * cardHalfSize - bitangent * cardHalfSize;
            const glm::vec3 p2 = center + tangent * cardHalfSize + bitangent * cardHalfSize;
            const glm::vec3 p3 = center - tangent * cardHalfSize + bitangent * cardHalfSize;
            src.Vertices.push_back(p0); src.Vertices.push_back(p1); src.Vertices.push_back(p2); src.Vertices.push_back(p3);
            for (int k = 0; k < 4; ++k) src.Normals.push_back(nrm);
            src.UVs.push_back({ 0.0f, 0.0f }); src.UVs.push_back({ 1.0f, 0.0f });
            src.UVs.push_back({ 1.0f, 1.0f }); src.UVs.push_back({ 0.0f, 1.0f });
            src.Indices.insert(src.Indices.end(), { base, base + 1u, base + 2u, base, base + 2u, base + 3u });

            bMin = glm::min(bMin, glm::min(glm::min(p0, p1), glm::min(p2, p3)));
            bMax = glm::max(bMax, glm::max(glm::max(p0, p1), glm::max(p2, p3)));
        }
        src.BoundingSize = glm::max(glm::vec3(0.05f), bMax - bMin);
        src.HalfExtent = src.BoundingSize * 0.5f;
        return src;
    }

    KiteMeshSource MakeStraightBeamZSource(uint32_t segZ, uint32_t segX, float lengthZ, float widthX, const char* name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = segX + 1u;
        src.Vertices.resize(static_cast<size_t>(segZ + 1u) * stride);
        src.Normals.resize(src.Vertices.size());
        src.UVs.resize(src.Vertices.size());
        for (uint32_t j = 0u; j <= segZ; ++j) {
            const float v = static_cast<float>(j) / static_cast<float>(segZ);
            const float z = v * lengthZ;
            for (uint32_t i = 0u; i <= segX; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(segX);
                const float x = (u - 0.5f) * widthX;
                const size_t idx = static_cast<size_t>(j) * stride + i;
                src.Vertices[idx] = { x, 0.0f, z };
                src.Normals[idx] = { 0.0f, 1.0f, 0.0f };
                src.UVs[idx] = { u, v * 4.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(segZ) * segX * 6ull);
        for (uint32_t j = 0u; j < segZ; ++j) {
            for (uint32_t i = 0u; i < segX; ++i) {
                const uint32_t a = j * stride + i;
                const uint32_t b = a + 1u;
                const uint32_t c = a + stride;
                const uint32_t d = c + 1u;
                src.Indices.insert(src.Indices.end(), { a, b, d, a, d, c });
            }
        }
        src.BoundingSize = { std::max(widthX, 0.1f), 0.1f, std::max(lengthZ, 0.1f) };
        src.HalfExtent = src.BoundingSize * 0.5f;
        return src;
    }

    struct CookedMeshBundle {
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        std::vector<uint8_t> CBVHBlob;
    };

    bool CookStaticClusterBundle(const KiteMeshSource& src,
                                 bool preserveArea,
                                 CookedMeshBundle& out) {
        out = {};
        out.Source = src;
        StaticClusterDAGProfile prof{};
        prof.PreserveArea = preserveArea;
        prof.PreserveAreaScale = 1.0f;
        prof.SimplifyTargetRatio = preserveArea ? 0.45f : 0.35f;
        prof.MaxRelativeError = 0.45f;

        std::vector<uint8_t> dummy;
        if (!AssetSerializer::SerializeKiteBinaryWithDerived(
                out.Source, dummy, SHA256Digest{},
                StaticMeshLODProfile{}, true,
                StaticMeshletProfile{}, true,
                {}, &out.LODChain, &out.Meshlets,
                prof, true, &out.ClusterDAG)) {
            return false;
        }
        std::string err;
        return StaticClusterDAGBuilder::PackGPUBVHBlob(out.ClusterDAG, out.CBVHBlob, &err, true);
    }

    std::shared_ptr<RHI::RHIMesh> UploadAndAdmitMesh(UnifiedGeometryArena& arena,
                                                     const CookedMeshBundle& cooked,
                                                     uint64_t assetKey,
                                                     const std::string& debugName,
                                                     bool& outAdmitted) {
        std::vector<RHI::RHIRawMeshLODInput> lods;
        for (const auto& lvl : cooked.LODChain.Levels) {
            RHI::RHIRawMeshLODInput r{};
            r.Positions = lvl.Positions;
            r.Normals = lvl.Normals;
            r.UVs = lvl.UVs;
            r.Indices = lvl.Indices;
            r.RelativeError = lvl.RelativeError;
            r.ObjectSpaceError = lvl.ObjectSpaceError;
            lods.push_back(std::move(r));
        }
        auto mesh = RHI::RHIMesh::CreateFromRawWithLODs(lods, glm::vec4(1.0f), debugName, 45.0f);
        if (!mesh || !mesh->IsValid()) {
            outAdmitted = false;
            return nullptr;
        }
        AssetGeometryAdmissionRequest req{};
        req.AssetKey = assetKey;
        req.AssetName = debugName;
        req.FallbackMeshView = mesh->CaptureView();
        req.OptionalMeshlets = &cooked.Meshlets;
        req.OptionalHierarchyData = cooked.CBVHBlob.data();
        req.OptionalHierarchyBytes = cooked.CBVHBlob.size();
        AssetAdmissionReport rep{};
        const auto h = arena.AdmitAssetGeneration(req, nullptr, &rep);
        outAdmitted = h.Valid && (rep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets);
        return mesh;
    }

    std::shared_ptr<RHI::RHITexture> CreateCutoutLeafMaskTexture(RHI::RHIDevice& device,
                                                                 uint32_t texSize,
                                                                 const char* name) {
        auto tex = std::make_shared<RHI::RHITexture>();
        RHI::RHITextureDesc desc{};
        desc.Width = texSize;
        desc.Height = texSize;
        desc.MipLevels = 1u;
        desc.Format = RHI::RHITextureFormat::RGBA8_UNORM;
        desc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::HostTransfer | RHI::RHITextureUsage::CopyDest;
        desc.DebugName = name;
        if (!tex->Init(desc)) return nullptr;

        std::vector<uint8_t> pixels(static_cast<size_t>(texSize) * texSize * 4ull, 0u);
        const float half = static_cast<float>(texSize) * 0.5f;
        for (uint32_t y = 0u; y < texSize; ++y) {
            for (uint32_t x = 0u; x < texSize; ++x) {
                const float nx = std::abs((static_cast<float>(x) + 0.5f - half) / half);
                const float ny = std::abs((static_cast<float>(y) + 0.5f - half) / half);
                const bool opaque = (nx + ny) <= 0.85f;
                const size_t off = (static_cast<size_t>(y) * texSize + x) * 4ull;
                pixels[off + 0u] = opaque ? 52u : 0u;
                pixels[off + 1u] = opaque ? 196u : 0u;
                pixels[off + 2u] = opaque ? 64u : 0u;
                pixels[off + 3u] = opaque ? 255u : 0u;
            }
        }

        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = pixels.data();
        sub.sliceNum = 1u;
        sub.rowPitch = texSize * 4u;
        sub.slicePitch = texSize * texSize * 4u;
        nri::TextureUploadDesc upload{};
        upload.subresources = &sub;
        upload.texture = tex->GetNative();
        upload.planes = nri::PlaneBits::COLOR;
        upload.after.access = nri::AccessBits::SHADER_RESOURCE;
        upload.after.layout = nri::Layout::SHADER_RESOURCE;
        upload.after.stages = nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER;
        if (device.UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            return nullptr;
        }
        return tex;
    }

    struct ProceduralRigBundle {
        SkeletalMeshData MeshData;
        SkeletalClusterData ClusterData;
        std::vector<uint8_t> PackedSCLUBlob;
        std::shared_ptr<RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> NativeView;
    };

    bool BuildCutoutSkeletalRig(uint32_t ringsY, uint32_t sectors, ProceduralRigBundle& out) {
        out = {};
        auto skel = std::make_shared<Skeleton>("M44SkelCutoutRig");
        Bone root{};
        root.Name = "Root";
        root.ParentID = -1;
        root.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(root);
        Bone upper{};
        upper.Name = "Upper";
        upper.ParentID = 0;
        upper.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(upper);
        out.MeshData.Name = "M44SkelCutoutCyl";
        out.MeshData.SkeletonRef = skel;

        const float height = 1.8f;
        const float radius = 0.35f;
        for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
            const float y = ty * height;
            const float w1 = glm::clamp((ty - 0.35f) / 0.30f, 0.0f, 1.0f);
            const float w0 = 1.0f - w1;
            for (uint32_t is = 0u; is <= sectors; ++is) {
                const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                const float ang = ts * 6.28318530718f;
                const float nx = std::cos(ang);
                const float nz = std::sin(ang);
                SkeletalVertex v{};
                v.Position = { nx * radius, y, nz * radius };
                v.SetNormal({ nx, 0.0f, nz });
                v.SetTangent({ -nz, 0.0f, nx, 1.0f });
                v.SetTexCoord({ ts, ty });
                v.SetColor({ 1.0f, 1.0f, 1.0f, 1.0f });
                v.SetJointIndices({ 0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u });
                v.SetJointWeights({ w0, w1, 0.0f, 0.0f });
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
                out.MeshData.Indices.insert(out.MeshData.Indices.end(), { a, c, b, b, c, d });
            }
        }
        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(out.MeshData.Indices.size());
        sm.MaterialSlot = 0u;
        out.MeshData.Submeshes.push_back(sm);
        out.MeshData.MaterialSlots.push_back({ "cutout_body", "Body", "" });
        out.MeshData.BoundsMin = { -radius, 0.0f, -radius };
        out.MeshData.BoundsMax = { radius, height, radius };

        const auto clusterRes = SkeletalClusterBuilder::Build(out.MeshData);
        if (!clusterRes.Success || clusterRes.Data.Clusters.size() < 2u) return false;
        out.ClusterData = clusterRes.Data;

        std::string err;
        if (!SkeletalClusterBuilder::PackGPUBlob(out.ClusterData, out.PackedSCLUBlob, &err)) return false;

        std::vector<RHI::RHISkinnedVertex3D> rhiVerts(out.MeshData.Vertices.size());
        std::memcpy(rhiVerts.data(), out.MeshData.Vertices.data(), rhiVerts.size() * sizeof(RHI::RHISkinnedVertex3D));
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
        if (!out.NativeMesh->Init(rhiVerts, out.MeshData.Indices, rhiSubs, "M44SkelCutoutRig") ||
            !out.NativeMesh->InitClusterMetadata(out.PackedSCLUBlob, static_cast<uint32_t>(out.ClusterData.Clusters.size()))) {
            return false;
        }
        out.NativeView = out.NativeMesh->CaptureView();
        return out.NativeView && out.NativeView->IsValid() && out.NativeView->HasClusterMetadata();
    }

    // -------------------------------------------------------------------------
    // CPU Checks (C44-07 & C44-09)
    // -------------------------------------------------------------------------
    bool TestPreserveAreaFoliageDecimation() {
        bool ok = true;
        const KiteMeshSource canopy = MakeFoliageCanopySource(256u, 3.0f, 0.22f, "M44LeafCanopy512");

        StaticClusterDAGProfile unpreservedProf{};
        unpreservedProf.PreserveArea = false;
        unpreservedProf.SimplifyTargetRatio = 0.30f;
        unpreservedProf.MaxRelativeError = 0.85f;
        const auto resUnpres = StaticClusterDAGBuilder::Build(canopy, unpreservedProf);

        StaticClusterDAGProfile preservedProf{};
        preservedProf.PreserveArea = true;
        preservedProf.PreserveAreaScale = 1.0f;
        preservedProf.SimplifyTargetRatio = 0.30f;
        preservedProf.MaxRelativeError = 0.85f;
        const auto resPres = StaticClusterDAGBuilder::Build(canopy, preservedProf);

        ok &= Check(resUnpres.Success && resPres.Success, "PreserveArea CDAG builds must succeed");
        ok &= Check((resPres.Data.Flags & kStaticClusterDAGFlagPreserveArea) != 0u,
                    "PreserveArea build must set kStaticClusterDAGFlagPreserveArea");
        ok &= Check((resUnpres.Data.Flags & kStaticClusterDAGFlagPreserveArea) == 0u,
                    "Unpreserved build must not set kStaticClusterDAGFlagPreserveArea");

        std::string valErr;
        ok &= Check(StaticClusterDAGBuilder::Validate(resPres.Data, &canopy, &valErr),
                    "PreserveArea CDAG Validate failed: " + valErr);
        ok &= Check(resPres.Data.LevelCount >= 2u, "Canopy CDAG must produce coarse Level >= 1");

        const double areaPresL0 = StaticClusterDAGBuilder::ComputeLevelTotalSurfaceArea(resPres.Data, 0u);
        const double areaPresL1 = StaticClusterDAGBuilder::ComputeLevelTotalSurfaceArea(resPres.Data, 1u);
        const double ratioPres = (areaPresL0 > 1e-6) ? (areaPresL1 / areaPresL0) : 0.0;
        const double areaUnpL0 = StaticClusterDAGBuilder::ComputeLevelTotalSurfaceArea(resUnpres.Data, 0u);
        const double areaUnpL1 = StaticClusterDAGBuilder::ComputeLevelTotalSurfaceArea(resUnpres.Data, 1u);
        const double ratioUnp = (areaUnpL0 > 1e-6) ? (areaUnpL1 / areaUnpL0) : 0.0;

        ok &= Check(ratioPres >= 0.80,
                    "PreserveArea CDAG LOD1 must retain >= 80% foliage area (got " + std::to_string(ratioPres * 100.0) + "%)");
        std::cout << "[INFO] CPU PreserveArea foliage area retention: Preserved=" << (ratioPres * 100.0)
                  << "%, Unpreserved=" << (ratioUnp * 100.0) << "%\n";
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: PreserveArea foliage decimation\n";
        return ok;
    }

    bool TestBuildGPUSplineFramesParity() {
        bool ok = true;
        ok &= Check(sizeof(KiteSpline::GPUSplineSamplePOD) == 64u &&
                    sizeof(RenderSplineSampleGPU) == 64u,
                    "GPUSplineSamplePOD and RenderSplineSampleGPU must be 64 bytes");

        KiteSpline::NativeSpline spline{};
        spline.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
        spline.ControlPoints = {
            KiteSpline::SplineControlPoint{{ 0.0f, 0.0f, 0.0f }},
            KiteSpline::SplineControlPoint{{ 1.8f, 0.5f, 3.0f }},
            KiteSpline::SplineControlPoint{{ -1.2f, 0.8f, 6.0f }},
            KiteSpline::SplineControlPoint{{ 0.5f, 0.2f, 9.0f }}
        };
        spline.ControlPoints[1].Width = 10.0f;
        spline.ControlPoints[1].RollDeg = 18.0f;
        spline.ControlPoints[2].RollDeg = -12.0f;
        KiteSpline::AutoComputeKnotTangents(spline);

        KiteSpline::SplineArcLengthTable table;
        table.BuildLocal(spline, 32u);
        const auto frames = KiteSpline::SplineMeshDeformer::BuildGPUSplineFrames(table, 64u);
        ok &= Check(frames.size() == 64u, "BuildGPUSplineFrames must emit exact requested 64 samples");

        float prevArc = -1.0f;
        for (size_t i = 0u; i < frames.size(); ++i) {
            const auto& f = frames[i];
            ok &= Check(f.PositionAndArcLength[3] >= prevArc, "GPUSplineSamplePOD arc lengths must be monotonic");
            prevArc = f.PositionAndArcLength[3];
            const glm::vec3 t(f.TangentAndRoll[0], f.TangentAndRoll[1], f.TangentAndRoll[2]);
            const glm::vec3 u(f.UpAndWidthScale[0], f.UpAndWidthScale[1], f.UpAndWidthScale[2]);
            const glm::vec3 r(f.RightAndHeightScale[0], f.RightAndHeightScale[1], f.RightAndHeightScale[2]);
            ok &= Check(std::abs(glm::length(t) - 1.0f) < 1e-3f &&
                        std::abs(glm::length(u) - 1.0f) < 1e-3f &&
                        std::abs(glm::length(r) - 1.0f) < 1e-3f &&
                        std::abs(glm::dot(t, r)) < 1e-3f,
                        "GPU spline sample frame vectors must be unit orthonormal");
        }

        // Verify linearly interpolated GPU spline samples match CPU SplineArcLengthTable::SampleAtDistance
        const float totalLen = table.TotalLength();
        for (int k = 0; k <= 8; ++k) {
            const float u = static_cast<float>(k) / 8.0f;
            const float fIdx = u * static_cast<float>(frames.size() - 1u);
            const size_t i0 = static_cast<size_t>(fIdx);
            const size_t i1 = std::min(i0 + 1u, frames.size() - 1u);
            const float a = fIdx - static_cast<float>(i0);
            const glm::vec3 p0(frames[i0].PositionAndArcLength[0], frames[i0].PositionAndArcLength[1], frames[i0].PositionAndArcLength[2]);
            const glm::vec3 p1(frames[i1].PositionAndArcLength[0], frames[i1].PositionAndArcLength[1], frames[i1].PositionAndArcLength[2]);
            const glm::vec3 gpuPos = glm::mix(p0, p1, a);
            const float arc = glm::mix(frames[i0].PositionAndArcLength[3], frames[i1].PositionAndArcLength[3], a);
            const auto cpuSample = table.SampleAtDistance(std::clamp(arc, 0.0f, totalLen));
            const glm::vec3 cpuPos(cpuSample.Position[0], cpuSample.Position[1], cpuSample.Position[2]);
            ok &= Check(glm::length(gpuPos - cpuPos) <= 2e-2f,
                        "GPU spline frame position must match CPU SampleAtDistance within 2 cm");
        }

        // Verify DeformAlongSpline works on matching source beam
        std::vector<SDK::ProceduralVertexPOD> verts(4);
        verts[0].Position[0] = -0.25f; verts[0].Position[2] = 0.0f;
        verts[1].Position[0] =  0.25f; verts[1].Position[2] = 0.0f;
        verts[2].Position[0] =  0.25f; verts[2].Position[2] = 3.0f;
        verts[3].Position[0] = -0.25f; verts[3].Position[2] = 3.0f;
        const float bmin[3]{ -0.25f, 0.0f, 0.0f }, bmax[3]{ 0.25f, 0.0f, 3.0f };
        const std::vector<uint32_t> idxs{ 0u, 1u, 2u, 0u, 2u, 3u };
        const auto cpuDef = KiteSpline::SplineMeshDeformer::DeformAlongSpline(table, verts, idxs, bmin, bmax);
        ok &= Check(!cpuDef.Vertices.empty(), "CPU SplineMeshDeformer must produce valid vertices");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: BuildGPUSplineFrames parity\n";
        return ok;
    }

    bool TestDeformedCutoutVisibilityPolicy() {
        bool ok = true;
        RHI::RHIDeviceCapabilities caps{};
        caps.ActiveBackend = RHI::RHIType::Direct3D12;
        caps.MaxComputeWorkGroupInvocations = 1024u;
        caps.MaxTextureDimension2D = 16384u;
        caps.SupportsComputeShaders = true;
        caps.SupportsStorageTextures = true;
        caps.SupportsDescriptorSets = true;
        caps.SupportsVisibilityBufferFormats = true;
        caps.SupportsR32UIntStorageAtomics = true;
        caps.IsBindlessSupported = true;
        caps.BindlessTier = 2u;
        caps.MaxDrawIndirectCount = 1024u;
        const auto policy = RenderBackendPolicy::FromDevice(caps);
        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableBindlessMaterials = true;
        ViewRoutePolicyInput vi{};
        vi.ViewKind = RenderViewKind::Main;
        vi.HasAdmittedMeshletProducts = true;
        vi.HasSkeletalMeshes = true;
        vi.HasDeformedVertexArena = true;
        vi.HasIsolatedVSMState = true;
        vi.HasNaniteDeformationOptInSkins = true;
        const auto route = ResolveEffectiveViewRoute(policy, settings, vi);

        const auto blockedCutout = ClassifyMaterialVisibilityEligibility(
            route, SurfaceType::Cutout, true, false, false, false, false, true, false);
        const auto allowedCutout = ClassifyMaterialVisibilityEligibility(
            route, SurfaceType::Cutout, true, false, false, false, false, true, true);
        ok &= Check(blockedCutout == MaterialVisibilityEligibility::FallbackForwardSkeletal &&
                    allowedCutout == MaterialVisibilityEligibility::EligibleBuiltInCutout,
                    "allowDeformedCutout must gate deformed SurfaceType::Cutout eligibility");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Deformed Cutout visibility policy\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // GPU Checks (C44-08 & C44-09)
    // -------------------------------------------------------------------------
    bool TestInstancedFoliageAndProgrammableSW(RHI::RHIDevice& device, const char* tag) {
        bool ok = true;
        CookedMeshBundle leafBundle{};
        ok &= Check(CookStaticClusterBundle(MakeFoliageCanopySource(24u, 0.45f, 0.18f, "M44InstLeaf48"), true, leafBundle),
                    std::string(tag) + ": failed cooking micro-leaf tuft asset");

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto cubeView = cube ? cube->CaptureView() : nullptr;
        auto leafTex = CreateCutoutLeafMaskTexture(device, 64u, "M44CutoutLeafMask");
        if (!cube || !cubeView || !leafTex) {
            return Check(false, std::string(tag) + ": failed creating floor mesh or cutout leaf texture");
        }

        RHI::RHIMaterialDesc floorDesc{};
        floorDesc.Name = "M44FoliageFloor";
        floorDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        floorDesc.BaseColor = { 0.85f, 0.85f, 0.85f, 1.0f };
        floorDesc.Roughness = 0.6f;
        auto floorMat = std::make_shared<RHI::RHIMaterial>(floorDesc);

        RHI::RHIMaterialDesc leafDesc{};
        leafDesc.Name = "M44FoliageCutoutLeaf";
        leafDesc.ShadingModel = RHI::RHIShadingModel::TexturedPBR;
        leafDesc.TextureMode = TextureMode::SeparateMaps;
        leafDesc.SurfaceType = SurfaceType::Cutout;
        leafDesc.CullMode = CullMode::None;
        leafDesc.AlphaCutoff = 0.5f;
        leafDesc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        leafDesc.Roughness = 0.55f;
        auto leafMat = std::make_shared<RHI::RHIMaterial>(leafDesc);
        leafMat->SetAlbedoTexture(leafTex, "synthetic/m44_leaf_mask.png");

        ScopedSceneRenderer ssr{ &device, {} };
        ok &= Check(ssr.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed");
        if (!ok) return false;

        bool leafAdmitted = false;
        auto leafMesh = UploadAndAdmitMesh(*ssr.Ren.GetGeometryArena(), leafBundle, 0x44C2201ull, "M44InstLeaf48", leafAdmitted);
        ok &= Check(leafMesh && leafAdmitted, std::string(tag) + ": leaf CBVH admission failed");

        // Populate 1,089 instances (33x33 * 48 tris = 52,272 triangles)
        auto instVec = std::make_shared<std::vector<RenderFoliageInstancePOD>>();
        instVec->reserve(33u * 33u);
        for (uint32_t gz = 0u; gz < 33u; ++gz) {
            for (uint32_t gx = 0u; gx < 33u; ++gx) {
                const float x = (static_cast<float>(gx) - 16.0f) * 0.28f;
                const float z = -4.5f + (static_cast<float>(gz) - 16.0f) * 0.25f;
                const float y = 1.15f + 0.15f * std::sin(x * 1.4f + z);
                RenderFoliageInstancePOD pod{};
                pod.TransformRow0[0] = 0.7f; pod.TransformRow0[3] = x;
                pod.TransformRow1[1] = 0.7f; pod.TransformRow1[3] = y;
                pod.TransformRow2[2] = 0.7f; pod.TransformRow2[3] = z;
                pod.Seed = gx * 33u + gz + 1u;
                instVec->push_back(pod);
            }
        }

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.0f, 1.0f, 0.2f));
        sun.Intensity = 3.0f;
        sun.AmbientIntensity = 0.12f;
        sun.CastsShadows = true;
        sun.MaxShadowDistance = 60.0f;
        world.DirectionalLight = sun;

        RenderMeshInstance floor{};
        floor.EntityID = 10u;
        floor.StableUUID = 0x44C220Aull;
        floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.25f, -4.5f }), { 18.0f, 0.5f, 18.0f });
        floor.PrevWorldTransform = floor.WorldTransform;
        floor.CastsShadows = false;
        RenderMeshRecord floorRec{};
        floorRec.NativeMesh = cube;
        floorRec.NativeView = cubeView;
        RenderMaterialRecord floorMatRec{};
        floorMatRec.RHIMaterialAsset = floorMat;
        floorMatRec.AlbedoColor = floorDesc.BaseColor;
        world.EmplaceMeshInstance(floor, floorRec, floorMatRec);

        RenderInstancedBatch foliageBatch{};
        foliageBatch.OwnerId = 44u;
        foliageBatch.BatchId = 1u;
        foliageBatch.ContentRevision = 1u;
        foliageBatch.Visible = true;
        foliageBatch.BoundsMin = { -6.0f, 0.4f, -9.5f };
        foliageBatch.BoundsMax = { 6.0f, 2.2f, 0.5f };
        foliageBatch.ShadowPolicy = RenderFoliageShadowPolicy::Full;
        foliageBatch.NativeMesh = leafMesh;
        foliageBatch.NativeView = leafMesh->CaptureView();
        foliageBatch.Material.RHIMaterialAsset = leafMat;
        foliageBatch.Material.AlbedoColor = leafDesc.BaseColor;
        foliageBatch.Material.UseAlbedoMap = true;
        foliageBatch.Material.Roughness = 0.55f;
        foliageBatch.Instances = instVec;
        foliageBatch.VisibilityBitmask.assign((instVec->size() + 63u) / 64u, ~0ull);
        world.InstancedBatches.push_back(foliageBatch);

        constexpr uint32_t kW = 256u, kH = 256u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M44FoliageCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        ok &= Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M44FoliageDep")),
                    std::string(tag) + ": failed init foliage render targets");
        auto vt = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc vtd{};
        vtd.Width = kW; vtd.Height = kH; vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT; vtd.HistoryCount = 2u; vtd.OwnPrimary = false;
        ok &= Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": ViewTargets::Configure failed");

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 2.2f, 2.8f), glm::vec3(0.0f, 0.8f, -4.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 2.2f, 2.8f));

        auto runMode = [&](float swThreshPx, const char* label, uint32_t& outFoliagePx, double& outMs) -> bool {
            SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
            st.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            st.EnableBindlessMaterials = true;
            st.EnableShadows = true;
            st.EnableVirtualShadowMaps = true;
            st.VSMDirectionalClipmapCount = 4u;
            st.VSMClipmap0WorldExtent = 20.0f;
            st.VSMPhysicalPoolBudgetMB = 64u;
            st.NaniteSWThresholdPx = swThreshPx;

            const auto t0 = std::chrono::steady_clock::now();
            ssr.Ren.RenderWorldView(world, cam, &col, &dep, st, nullptr, vt, true);
            const bool devOk = device.WaitIdle() && ssr.Ren.WasLastRenderSuccessful();
            const auto t1 = std::chrono::steady_clock::now();
            outMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            if (!Check(devOk, std::string(tag) + ": foliage render failed (" + label + ")")) return false;

            std::vector<uint32_t> visPx;
            const auto* visTex = ssr.Ren.GetLastVisBufferTexture();
            if (!Check(visTex && ReadbackTexture(device, *visTex, RHI::RHIResourceLayout::ShaderResource, visPx),
                       std::string(tag) + ": VisBuffer readback failed (" + label + ")")) return false;

            outFoliagePx = 0u;
            for (const uint32_t v : visPx) {
                if (v != 0u) ++outFoliagePx;
            }
            const auto vsm = ssr.Ren.GetVSMTelemetryForView(0ull);
            ok &= Check(vsm.Active, std::string(tag) + ": VSM must be active with foliage casters");
            return true;
        };

        uint32_t swVisPx = 0u, hwVisPx = 0u;
        double swMs = 0.0, hwMs = 0.0;
        ok &= runMode(16.0f, "ProgSW", swVisPx, swMs);
        ok &= runMode(0.0f, "HWOnly", hwVisPx, hwMs);
        ok &= Check(swVisPx > 200u && hwVisPx > 200u,
                    std::string(tag) + ": Instanced foliage must emit substantial VisBuffer coverage (SW=" +
                    std::to_string(swVisPx) + ", HW=" + std::to_string(hwVisPx) + ")");
        const float ratio = (hwVisPx > 0u) ? (static_cast<float>(swVisPx) / static_cast<float>(hwVisPx)) : 0.0f;
        ok &= Check(ratio >= 0.65f && ratio <= 1.55f,
                    std::string(tag) + ": SW vs HW foliage coverage parity out of bounds (ratio=" + std::to_string(ratio) + ")");
        std::cout << "[DIAG-M44-C2.2] " << tag << " InstancedFoliage(52k tris): ProgSWPx=" << swVisPx
                  << " (" << swMs << " ms), HWPx=" << hwVisPx << " (" << hwMs << " ms)\n";
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": Instanced foliage & programmable SW\n";
        return ok;
    }

    bool TestGPUSplineDeformedClusters(RHI::RHIDevice& device, const char* tag) {
        bool ok = true;
        const KiteMeshSource beamSrc = MakeStraightBeamZSource(32u, 4u, 4.0f, 0.5f, "M44SplineBeam");
        CookedMeshBundle beamBundle{};
        ok &= Check(CookStaticClusterBundle(beamSrc, false, beamBundle),
                    std::string(tag) + ": failed cooking spline beam CDAG");

        KiteSpline::NativeSpline spline{};
        spline.Mode = KiteSpline::SplineInterpolationMode::CatmullRom;
        spline.ControlPoints = {
            KiteSpline::SplineControlPoint{{ 0.0f, 0.25f,  0.0f }},
            KiteSpline::SplineControlPoint{{ 2.2f, 0.35f, -2.0f }},
            KiteSpline::SplineControlPoint{{ 0.0f, 0.25f, -4.0f }}
        };
        KiteSpline::AutoComputeKnotTangents(spline);
        KiteSpline::SplineArcLengthTable table;
        table.BuildLocal(spline, 32u);
        const auto gpuFrames = KiteSpline::SplineMeshDeformer::BuildGPUSplineFrames(table, 64u);
        auto gpuSamples = std::make_shared<std::vector<RenderSplineSampleGPU>>();
        gpuSamples->reserve(gpuFrames.size());
        for (const auto& gf : gpuFrames) {
            RenderSplineSampleGPU s{};
            std::memcpy(&s, &gf, sizeof(RenderSplineSampleGPU));
            gpuSamples->push_back(s);
        }

        // Part A: Direct ComputeSkinningArena GPU spline deform readback check
        {
            UnifiedGeometryArena geoArena;
            UnifiedGeometryArenaDesc ad{};
            ad.InitialCapacityBytes = 4ull * 1024ull * 1024ull;
            ad.MaxCapacityBytes = 8ull * 1024ull * 1024ull;
            ad.DebugName = "M44SplineUnitArena";
            ok &= Check(geoArena.Init(ad), std::string(tag) + ": UnifiedGeometryArena::Init failed");
            bool admitted = false;
            auto beamMesh = UploadAndAdmitMesh(geoArena, beamBundle, 0x44C2202ull, "M44SplineBeamUnit", admitted);
            ok &= Check(beamMesh && admitted, std::string(tag) + ": beam mesh admission failed");

            ComputeSkinningArena arena;
            ok &= Check(arena.Init(device, 16u), std::string(tag) + ": ComputeSkinningArena::Init failed");
            if (ok) {
                RenderWorld w{};
                RenderMeshRecord rec{};
                rec.NativeMesh = beamMesh;
                rec.NativeView = beamMesh->CaptureView();
                rec.OptionalMeshlets = std::make_shared<StaticMeshletData>(beamBundle.Meshlets);
                rec.CBVHBlob = std::make_shared<std::vector<uint8_t>>(beamBundle.CBVHBlob);
                rec.ProceduralAssetKey = 0x44C2202ull;
                RenderMeshInstance inst{};
                inst.EntityID = 1u;
                inst.StableUUID = 0x44C2202ull;
                RenderMaterialData mat{};
                w.EmplaceMeshInstance(inst, rec, mat);

                RenderSplineDeformDesc sdesc{};
                sdesc.WorldMeshIndex = 0u;
                sdesc.DeformAxis = 1u; // PosZ
                sdesc.SegmentStartArc = 0.0f;
                sdesc.SegmentEndArc = table.TotalLength();
                sdesc.SourceAxisMin = 0.0f;
                sdesc.SourceAxisMax = 4.0f;
                sdesc.SplineRevision = 1u;
                sdesc.Samples = gpuSamples;
                w.SplineDeforms.push_back(sdesc);

                RHI::RHICommandBuffer cmd;
                ComputeSkinningFrameSlice slice{};
                ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), std::string(tag) + ": spline cmd init failed");
                ok &= Check(arena.PrepareFrame(w, {}, nullptr, nullptr, 16u, slice, nullptr, {}, {}, &geoArena, &cmd) &&
                            slice.ActiveSplineCount == 1u && !slice.SplineMeshAllocations.empty() &&
                            slice.SplineMeshAllocations[0].Valid,
                            std::string(tag) + ": PrepareFrame spline allocation failed");
                ok &= Check(arena.RecordComputeDispatches(cmd), std::string(tag) + ": RecordComputeDispatches spline failed");
                ok &= Check(cmd.End() && cmd.Submit(), std::string(tag) + ": spline dispatch submit failed");
                arena.MarkSlotSubmitted(device.GetLastSubmittedToken());
                ok &= Check(device.WaitIdle(), std::string(tag) + ": WaitIdle spline failed");

                if (ok) {
                    std::vector<uint8_t> vbBytes;
                    const auto& sa = slice.SplineMeshAllocations[0];
                    ok &= Check(arena.ReadbackDeformedSliceForTest(
                                    sa.VertexByteOffset, static_cast<uint64_t>(sa.VertexCount) * sizeof(RHI::RHIVertex3D), vbBytes),
                                std::string(tag) + ": spline deformed VB readback failed");
                    const auto* verts = reinterpret_cast<const RHI::RHIVertex3D*>(vbBytes.data());
                    float maxX = -1e9f;
                    for (uint32_t i = 0u; i < sa.VertexCount; ++i) {
                        maxX = std::max(maxX, verts[i].Position.x);
                    }
                    ok &= Check(maxX > 1.75f,
                                std::string(tag) + ": GPU spline deform must bend beam past x=1.75m (got maxX=" + std::to_string(maxX) + ")");
                }
            }
            arena.Shutdown();
        }

        // Part B: Full RHISceneRenderer VisBuffer + VSM for GPU spline-deformed mesh
        {
            ScopedSceneRenderer ssr{ &device, {} };
            ok &= Check(ssr.Ren.Init(device, false), std::string(tag) + ": Spline RHISceneRenderer::Init failed");
            if (!ok) return false;

            bool admitted = false;
            auto beamMesh = UploadAndAdmitMesh(*ssr.Ren.GetGeometryArena(), beamBundle, 0x44C2203ull, "M44SplineBeamScene", admitted);
            ok &= Check(beamMesh && admitted, std::string(tag) + ": spline scene mesh admission failed");

            RHI::RHIMaterialDesc bmDesc{};
            bmDesc.Name = "M44SplineMat";
            bmDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
            bmDesc.CullMode = CullMode::None;
            bmDesc.BaseColor = { 0.85f, 0.55f, 0.25f, 1.0f };
            auto beamMat = std::make_shared<RHI::RHIMaterial>(bmDesc);

            RenderWorld w{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f));
            sun.Intensity = 2.5f;
            sun.CastsShadows = true;
            w.DirectionalLight = sun;

            RenderMeshRecord rec{};
            rec.NativeMesh = beamMesh;
            rec.NativeView = beamMesh->CaptureView();
            rec.OptionalMeshlets = std::make_shared<StaticMeshletData>(beamBundle.Meshlets);
            rec.CBVHBlob = std::make_shared<std::vector<uint8_t>>(beamBundle.CBVHBlob);
            rec.ProceduralAssetKey = 0x44C2203ull;
            RenderMeshInstance inst{};
            inst.EntityID = 50u;
            inst.StableUUID = 0x44C2203ull;
            inst.WorldTransform = glm::mat4(1.0f);
            inst.PrevWorldTransform = glm::mat4(1.0f);
            RenderMaterialRecord mat{};
            mat.RHIMaterialAsset = beamMat;
            mat.AlbedoColor = bmDesc.BaseColor;
            w.EmplaceMeshInstance(inst, rec, mat);

            RenderSplineDeformDesc sdesc{};
            sdesc.WorldMeshIndex = 0u;
            sdesc.DeformAxis = 1u;
            sdesc.SegmentStartArc = 0.0f;
            sdesc.SegmentEndArc = table.TotalLength();
            sdesc.SourceAxisMin = 0.0f;
            sdesc.SourceAxisMax = 4.0f;
            sdesc.SplineRevision = 1u;
            sdesc.Samples = gpuSamples;
            w.SplineDeforms.push_back(sdesc);

            constexpr uint32_t kW = 256u, kH = 256u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M44SplineCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            ok &= Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M44SplineDep")),
                        std::string(tag) + ": failed init spline scene targets");
            auto vt = std::make_shared<RHI::RHIViewTargets>();
            RHI::RHIViewTargetDesc vtd{};
            vtd.Width = kW; vtd.Height = kH; vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT; vtd.HistoryCount = 2u; vtd.OwnPrimary = false;
            ok &= Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": spline ViewTargets configure failed");

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(1.1f, 3.8f, -2.0f), glm::vec3(1.1f, 0.2f, -2.0f), glm::vec3(0.0f, 0.0f, -1.0f)),
                              glm::vec3(1.1f, 3.8f, -2.0f));
            SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
            st.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            st.EnableShadows = true;
            st.EnableVirtualShadowMaps = true;

            ssr.Ren.RenderWorldView(w, cam, &col, &dep, st, nullptr, vt, true);
            ok &= Check(device.WaitIdle() && ssr.Ren.WasLastRenderSuccessful(),
                        std::string(tag) + ": GPU spline scene render failed");
            const auto skTel = ssr.Ren.GetComputeSkinningTelemetry();
            ok &= Check(skTel.DeformedVertexCount >= beamBundle.LODChain.Levels[0].Positions.size(),
                        std::string(tag) + ": ComputeSkinningTelemetry must record deformed spline vertices");

            std::vector<uint32_t> visPx;
            const auto* visTex = ssr.Ren.GetLastVisBufferTexture();
            ok &= Check(visTex && ReadbackTexture(device, *visTex, RHI::RHIResourceLayout::ShaderResource, visPx),
                        std::string(tag) + ": spline VisBuffer readback failed");
            uint32_t splineVisPx = 0u;
            for (const uint32_t v : visPx) {
                if (v != 0u) ++splineVisPx;
            }
            ok &= Check(splineVisPx > 80u,
                        std::string(tag) + ": curved GPU spline must rasterize into VisBuffer (px=" + std::to_string(splineVisPx) + ")");
        }

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": GPU spline-deformed clusters\n";
        return ok;
    }

    bool TestSkeletalCutoutAndMorphParity(RHI::RHIDevice& device, const char* tag) {
        bool ok = true;
        ProceduralRigBundle rig{};
        ok &= Check(BuildCutoutSkeletalRig(24u, 16u, rig),
                    std::string(tag) + ": BuildCutoutSkeletalRig failed");
        auto alphaTex = CreateCutoutLeafMaskTexture(device, 64u, "M44SkelCutoutAlphaTex");
        if (!ok || !alphaTex) return Check(false, std::string(tag) + ": missing rig or alpha tex");

        const uint32_t vCount = static_cast<uint32_t>(rig.MeshData.Vertices.size());
        auto morphDeltas = std::make_shared<std::vector<glm::vec4>>(static_cast<size_t>(vCount) * 2ull, glm::vec4(0.0f));
        for (uint32_t v = 0u; v < vCount; ++v) {
            (*morphDeltas)[static_cast<size_t>(v) * 2ull] = glm::vec4(0.65f, 0.0f, 0.0f, 0.0f);
        }

        RHI::RHIMaterialDesc cutMatDesc{};
        cutMatDesc.Name = "M44SkelCutoutMat";
        cutMatDesc.ShadingModel = RHI::RHIShadingModel::TexturedPBR;
        cutMatDesc.TextureMode = TextureMode::SeparateMaps;
        cutMatDesc.SurfaceType = SurfaceType::Cutout;
        cutMatDesc.CullMode = CullMode::None;
        cutMatDesc.AlphaCutoff = 0.5f;
        cutMatDesc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        auto cutMat = std::make_shared<RHI::RHIMaterial>(cutMatDesc);
        cutMat->SetAlbedoTexture(alphaTex, "synthetic/m44_skel_cutout.png");

        RenderMaterialData cutMatData{};
        cutMatData.RHIMaterialAsset = cutMat;
        cutMatData.AlbedoColor = cutMatDesc.BaseColor;
        cutMatData.UseAlbedoMap = true;

        // Part A: Direct ComputeSkinningArena morph target readback parity
        {
            RHI::RHISkinningPalettePool palettePool;
            ComputeSkinningArena arena;
            ok &= Check(palettePool.Init() && palettePool.BeginFrame() && arena.Init(device, 16u),
                        std::string(tag) + ": failed init palettePool/arena for morph test");
            if (ok) {
                const glm::mat4 idMat(1.0f);
                const std::vector<RenderPackedBoneMatrix3x4> idPal{ PackMat3x4(idMat), PackMat3x4(idMat) };
                std::string pDiag;
                const auto alloc = palettePool.AppendActorPalette(
                    std::span<const glm::vec4>(&idPal[0].Row0, 6u),
                    std::span<const glm::vec4>(&idPal[0].Row0, 6u), 2u, true, &pDiag);
                ok &= Check(alloc.Valid && palettePool.FlushToGPU(), std::string(tag) + ": palette flush failed");

                RenderWorld w{};
                RenderSkinInstance sk{};
                sk.EntityID = 90u;
                sk.StableUUID = 0x44C2209ull;
                sk.Visible = true;
                sk.EnableNaniteDeformation = true;
                sk.NativeMesh = rig.NativeMesh;
                sk.NativeView = rig.NativeView;
                sk.ActiveBoneCount = 2u;
                sk.BoneMatrices = { idMat, idMat };
                sk.CurrPalette = idPal;
                sk.PrevPalette = idPal;
                sk.SubmeshMaterials = { cutMatData };
                sk.MorphTargetCount = 1u;
                sk.MorphWeights = { 1.0f };
                sk.PrevMorphWeights = { 0.0f };
                sk.MorphTargetDeltas = morphDeltas;
                w.Skins.push_back(sk);

                RHI::RHICommandBuffer cmd;
                ComputeSkinningFrameSlice slice{};
                std::vector<RHI::RHISkinPaletteAllocation> allocs{ alloc };
                ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), std::string(tag) + ": morph cmd begin failed");
                ok &= Check(arena.PrepareFrame(w, allocs, palettePool.GetActivePaletteSRV(),
                                               palettePool.GetActiveDrawConstantsCBV(), 16u, slice) &&
                            slice.ActiveSkinCount == 1u,
                            std::string(tag) + ": morph PrepareFrame failed");
                ok &= Check(arena.RecordComputeDispatches(cmd), std::string(tag) + ": morph dispatches failed");
                ok &= Check(cmd.End() && cmd.Submit(), std::string(tag) + ": morph submit failed");
                const auto tok = device.GetLastSubmittedToken();
                palettePool.EndFrame(tok);
                arena.MarkSlotSubmitted(tok);
                ok &= Check(device.WaitIdle(), std::string(tag) + ": WaitIdle morph failed");

                std::vector<uint8_t> vbBytes;
                const auto& sa = slice.SkinAllocations[0];
                ok &= Check(arena.ReadbackDeformedSliceForTest(
                                sa.VertexByteOffset, static_cast<uint64_t>(sa.VertexCount) * sizeof(RHI::RHIVertex3D), vbBytes),
                            std::string(tag) + ": morph VB readback failed");
                const auto* defVerts = reinterpret_cast<const RHI::RHIVertex3D*>(vbBytes.data());
                float sumDeltaX = 0.0f;
                for (uint32_t v = 0u; v < sa.VertexCount; ++v) {
                    sumDeltaX += (defVerts[v].Position.x - rig.MeshData.Vertices[v].Position.x);
                }
                const float meanDeltaX = sumDeltaX / static_cast<float>(std::max(1u, sa.VertexCount));
                ok &= Check(std::abs(meanDeltaX - 0.65f) < 1e-3f,
                            std::string(tag) + ": GPU morph target +0.65f X delta mismatch (got " + std::to_string(meanDeltaX) + ")");
            }
            arena.Shutdown();
            palettePool.Shutdown();
        }

        // Part B: Full RHISceneRenderer Cutout + Morph skeletal VisBuffer rendering
        {
            ScopedSceneRenderer ssr{ &device, {} };
            ok &= Check(ssr.Ren.Init(device, false), std::string(tag) + ": Skel Cutout RHISceneRenderer::Init failed");
            if (!ok) return false;

            RenderWorld w{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.2f, 1.0f, 0.5f));
            sun.Intensity = 2.5f;
            sun.CastsShadows = true;
            w.DirectionalLight = sun;

            const glm::mat4 idMat(1.0f);
            RenderSkinInstance sk{};
            sk.EntityID = 91u;
            sk.StableUUID = 0x44C220Bull;
            sk.Visible = true;
            sk.CastsShadows = true;
            sk.EnableNaniteDeformation = true;
            sk.NativeMesh = rig.NativeMesh;
            sk.NativeView = rig.NativeView;
            sk.ActiveBoneCount = 2u;
            sk.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.45f, 0.0f, -2.5f });
            sk.PrevWorldTransform = sk.WorldTransform;
            sk.BoneMatrices = { idMat, idMat };
            sk.CurrPalette = { PackMat3x4(idMat), PackMat3x4(idMat) };
            sk.PrevPalette = sk.CurrPalette;
            sk.SubmeshMaterials = { cutMatData };
            sk.MorphTargetCount = 1u;
            sk.MorphWeights = { 1.0f };
            sk.PrevMorphWeights = { 0.0f };
            sk.MorphTargetDeltas = morphDeltas;
            w.Skins.push_back(std::move(sk));

            constexpr uint32_t kW = 256u, kH = 256u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M44SkelCutCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            ok &= Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M44SkelCutDep")),
                        std::string(tag) + ": failed init skel cutout targets");
            auto vt = std::make_shared<RHI::RHIViewTargets>();
            RHI::RHIViewTargetDesc vtd{};
            vtd.Width = kW; vtd.Height = kH; vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT; vtd.HistoryCount = 2u; vtd.OwnPrimary = false;
            ok &= Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": skel cutout ViewTargets configure failed");

            PerspectiveCamera cam;
            cam.SetPerspective(50.0f, 1.0f, 0.1f, 100.0f);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.9f, 2.0f), glm::vec3(0.15f, 0.9f, -2.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f, 0.9f, 2.0f));
            SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
            st.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            st.EnableBindlessMaterials = true;
            st.EnableShadows = true;
            st.EnableVirtualShadowMaps = true;

            ssr.Ren.RenderWorldView(w, cam, &col, &dep, st, nullptr, vt, true);
            ok &= Check(device.WaitIdle() && ssr.Ren.WasLastRenderSuccessful(),
                        std::string(tag) + ": skeletal cutout + morph render failed");
            const auto skTel = ssr.Ren.GetComputeSkinningTelemetry();
            ok &= Check(skTel.ActiveSkinCount == 1u,
                        std::string(tag) + ": skeletal cutout rig must run on ComputeSkinningArena");

            std::vector<uint32_t> visPx;
            const auto* visTex = ssr.Ren.GetLastVisBufferTexture();
            ok &= Check(visTex && ReadbackTexture(device, *visTex, RHI::RHIResourceLayout::ShaderResource, visPx),
                        std::string(tag) + ": skel cutout VisBuffer readback failed");
            uint32_t hitPx = 0u;
            for (const uint32_t v : visPx) {
                if (v != 0u) ++hitPx;
            }
            ok &= Check(hitPx > 100u && hitPx < (kW * kH) / 2u,
                        std::string(tag) + ": skeletal cutout must partially rasterize & alpha-discard (hitPx=" + std::to_string(hitPx) + ")");
        }

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": Skeletal Cutout + M38 Morph VisBuffer parity\n";
        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
#if defined(KITE_SOURCE_DIR)
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GPU checks.\n";
            return true;
        }
        struct DevGuard {
            ~DevGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        if (!RHI::RHIShaderCompiler::Get().IsInitialized() &&
            !Check(RHI::RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        ok &= TestInstancedFoliageAndProgrammableSW(device, tag);
        ok &= TestGPUSplineDeformedClusters(device, tag);
        ok &= TestSkeletalCutoutAndMorphParity(device, tag);
        const uint64_t valAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(valAfter == valBefore,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valAfter - valBefore) + ")");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            runCPU = true;
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
            runGPU = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    ScopedJobSystemGuard jobGuard{};
    if (!JobSystem::IsInitialized()) {
        JobSystem::Init(8u);
        jobGuard.ShutdownOnExit = true;
    }

    bool ok = true;
    if (runCPU) {
        ok &= TestPreserveAreaFoliageDecimation();
        ok &= TestBuildGPUSplineFramesParity();
        ok &= TestDeformedCutoutVisibilityPolicy();
    }
    if (ok && runGPU) {
        ok &= RunGPUBackend(RHI::RHIType::Direct3D12);
        ok &= RunGPUBackend(RHI::RHIType::Vulkan);
    }

    subsystems.ShutdownAll();
    MemoryTelemetryRegistry::Get().Shutdown();

    std::cout << (ok ? "=== KiteM44NaniteFoliageAndSplineTests PASSED ===\n"
                     : "=== KiteM44NaniteFoliageAndSplineTests FAILED ===\n");
    return ok ? 0 : 1;
}
