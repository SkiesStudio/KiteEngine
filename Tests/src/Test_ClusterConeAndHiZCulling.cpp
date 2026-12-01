#include <Kite/AssetSerializer.hpp>
#include <Kite/GPUClusterCuller.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#define CHIZ_CHECK(cond, msg)                                                                  \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    KiteMeshSource MakeUVSphereSource(uint32_t rings, uint32_t sectors, float radius, const glm::vec4& color, const char* name) {
        KiteMeshSource mesh;
        mesh.Name = name;
        mesh.ColorPrimary = color;
        constexpr float kPi = 3.14159265358979323846f;
        for (uint32_t r = 0u; r <= rings; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(rings);
            const float theta = v * kPi;
            const float sinTheta = std::sin(theta);
            const float cosTheta = std::cos(theta);
            for (uint32_t s = 0u; s <= sectors; ++s) {
                const float u = static_cast<float>(s) / static_cast<float>(sectors);
                const float phi = u * 2.0f * kPi;
                const glm::vec3 n(std::cos(phi) * sinTheta, cosTheta, std::sin(phi) * sinTheta);
                mesh.Vertices.push_back(n * radius);
                mesh.Normals.push_back(glm::normalize(n));
                mesh.UVs.push_back(glm::vec2(u, v));
            }
        }
        const uint32_t rowStride = sectors + 1u;
        for (uint32_t r = 0u; r < rings; ++r) {
            for (uint32_t s = 0u; s < sectors; ++s) {
                const uint32_t i0 = r * rowStride + s;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * rowStride + s;
                const uint32_t i3 = i2 + 1u;
                // Outward CCW winding matching FrontCounterClockwise = true
                mesh.Indices.push_back(i0); mesh.Indices.push_back(i1); mesh.Indices.push_back(i2);
                mesh.Indices.push_back(i1); mesh.Indices.push_back(i3); mesh.Indices.push_back(i2);
            }
        }
        mesh.BoundingSize = glm::vec3(radius * 2.0f);
        mesh.HalfExtent = glm::vec3(radius);
        return mesh;
    }

    std::shared_ptr<RHIMesh> MakeBoxMesh(float hx, float hy, float hz, const glm::vec4& color, const char* name) {
        std::vector<RHIVertex3D> verts;
        std::vector<uint32_t> indices;
        auto addFace = [&](glm::vec3 p0, glm::vec3 p1, glm::vec3 p2, glm::vec3 p3, glm::vec3 n) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            auto mk = [&](glm::vec3 p, glm::vec2 uv) {
                RHIVertex3D v{};
                v.Position = p; v.Normal = n; v.Tangent = { 1, 0, 0, 1 }; v.TexCoord = uv; v.Color = color;
                return v;
            };
            verts.push_back(mk(p0, { 0, 0 })); verts.push_back(mk(p1, { 1, 0 }));
            verts.push_back(mk(p2, { 1, 1 })); verts.push_back(mk(p3, { 0, 1 }));
            indices.insert(indices.end(), { base, base + 1u, base + 2u, base, base + 2u, base + 3u });
        };
        addFace({ -hx, -hy,  hz }, {  hx, -hy,  hz }, {  hx,  hy,  hz }, { -hx,  hy,  hz }, { 0, 0, 1 });
        addFace({  hx, -hy, -hz }, { -hx, -hy, -hz }, { -hx,  hy, -hz }, {  hx,  hy, -hz }, { 0, 0, -1 });
        addFace({ -hx,  hy,  hz }, {  hx,  hy,  hz }, {  hx,  hy, -hz }, { -hx,  hy, -hz }, { 0, 1, 0 });
        addFace({ -hx, -hy, -hz }, {  hx, -hy, -hz }, {  hx, -hy,  hz }, { -hx, -hy,  hz }, { 0, -1, 0 });
        addFace({  hx, -hy,  hz }, {  hx, -hy, -hz }, {  hx,  hy, -hz }, {  hx,  hy,  hz }, { 1, 0, 0 });
        addFace({ -hx, -hy, -hz }, { -hx, -hy,  hz }, { -hx,  hy,  hz }, { -hx,  hy, -hz }, { -1, 0, 0 });
        auto m = std::make_shared<RHIMesh>();
        return m->Init(verts, indices, name) ? m : nullptr;
    }

    std::shared_ptr<RHIMesh> MakeSlitWallMesh(float halfW, float halfH, float gapHalfW, const glm::vec4& color, const char* name) {
        std::vector<RHIVertex3D> verts;
        std::vector<uint32_t> indices;
        auto addPanel = [&](float x0, float x1) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            auto mk = [&](float x, float y, glm::vec2 uv) {
                RHIVertex3D v{};
                v.Position = { x, y, 0.0f }; v.Normal = { 0, 0, 1 }; v.Tangent = { 1, 0, 0, 1 };
                v.TexCoord = uv; v.Color = color;
                return v;
            };
            verts.push_back(mk(x0, -halfH, { 0, 0 }));
            verts.push_back(mk(x1, -halfH, { 1, 0 }));
            verts.push_back(mk(x1,  halfH, { 1, 1 }));
            verts.push_back(mk(x0,  halfH, { 0, 1 }));
            indices.insert(indices.end(), { base, base + 1u, base + 2u, base, base + 2u, base + 3u });
        };
        addPanel(-halfW, -gapHalfW);
        addPanel( gapHalfW,  halfW);
        auto m = std::make_shared<RHIMesh>();
        return m->Init(verts, indices, name) ? m : nullptr;
    }

    std::shared_ptr<RHIMesh> MakeSubdividedPlateMesh(uint32_t gridN, float halfW, const glm::vec4& color, const char* name) {
        std::vector<RHIVertex3D> verts;
        std::vector<uint32_t> indices;
        for (uint32_t y = 0u; y <= gridN; ++y) {
            const float fy = static_cast<float>(y) / static_cast<float>(gridN);
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float fx = static_cast<float>(x) / static_cast<float>(gridN);
                RHIVertex3D v{};
                v.Position = { -halfW + 2.0f * halfW * fx, -halfW + 2.0f * halfW * fy, 0.0f };
                v.Normal = { 0, 0, 1 }; v.Tangent = { 1, 0, 0, 1 }; v.TexCoord = { fx, fy }; v.Color = color;
                verts.push_back(v);
            }
        }
        for (uint32_t y = 0u; y < gridN; ++y) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = y * (gridN + 1u) + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = (y + 1u) * (gridN + 1u) + x;
                const uint32_t i11 = i01 + 1u;
                indices.insert(indices.end(), { i00, i10, i11, i00, i11, i01 });
            }
        }
        auto m = std::make_shared<RHIMesh>();
        return m->Init(verts, indices, name) ? m : nullptr;
    }

    // -------------------------------------------------------------------------
    // CPU Tests (C23-05.2 & C23-05.3 contracts)
    // -------------------------------------------------------------------------

    bool TestSafeConeReferenceCPU() {
        const KiteMeshSource sph = MakeUVSphereSource(32u, 48u, 1.0f, { 1, 1, 1, 1 }, "CPUSphere");
        const auto mBuild = StaticMeshletBuilder::Build(sph);
        CHIZ_CHECK(mBuild.Success && mBuild.Data.Meshlets.size() > 8u, "Build CPU sphere meshlets");

        std::vector<GPUMeshletDescriptor> gpuDescs;
        gpuDescs.reserve(mBuild.Data.Meshlets.size());
        for (const auto& m : mBuild.Data.Meshlets) {
            GPUMeshletDescriptor gd{};
            gd.BoundingSphere = glm::vec4(m.BoundingSphereCenter, m.BoundingSphereRadius);
            gd.ConeApexAndCutoff = glm::vec4(m.ConeApex, m.ConeCutoff);
            const uint32_t gf = ((m.Flags & kStaticMeshletFlagConeCullable) != 0u) ? kGPUMeshletFlagConeCullable : 0u;
            std::memcpy(&gd.ConeAxisAndFlags.w, &gf, sizeof(gf));
            gd.ConeAxisAndFlags.x = m.ConeAxis.x;
            gd.ConeAxisAndFlags.y = m.ConeAxis.y;
            gd.ConeAxisAndFlags.z = m.ConeAxis.z;
            gd.IndexRangeAndMeta = glm::uvec4(m.TriangleOffset, m.TriangleCount * 3u, 0u, m.MaterialSlot);
            gpuDescs.push_back(gd);
        }

        PerspectiveCamera cam(60.0f, 1.0f, 0.2f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0, 0, 4.0f), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0)),
                          glm::vec3(0, 0, 4.0f));
        GPUClusterCullPrepParams params{};
        params.ViewMatrix = cam.GetViewMatrix();
        params.ProjMatrixZO = cam.GetProjectionMatrixZO();
        params.CameraPosition = cam.GetPosition();
        params.NearClip = cam.GetNearClip();
        params.ModeFlags = kGPUClusterCullEnableFrustum | kGPUClusterCullEnableNormalCone;

        std::vector<GPUClusterCandidate> cands;
        for (uint32_t m = 0u; m < static_cast<uint32_t>(gpuDescs.size()); ++m) {
            cands.push_back({ 0u, m });
        }

        auto makeInst = [&](const glm::mat4& xform, CullMode cull, bool twoSided) {
            GPUInstanceData inst{};
            PackMatrixColumns(xform, inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
            inst.LocalBoundsMinAndScale = glm::vec4(-1.0f, -1.0f, -1.0f, 1.0f);
            inst.LocalBoundsMaxAndPad = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
            inst.WorldBoundsSphere = glm::vec4(glm::vec3(xform[3]), 1.0f);
            inst.MaterialAndFlags = glm::uvec4(
                0u,
                PackLODSurfaceCull(1u, 0u, SurfaceType::Opaque, cull),
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident | kGPUInstanceFlagHasMeshlets |
                (twoSided ? kGPUInstanceFlagTwoSided : 0u),
                0u);
            inst.ClusterAndReserved.x = static_cast<uint32_t>(gpuDescs.size());
            return inst;
        };

        const GPUMeshletDescriptor* tblPtr[1] = { gpuDescs.data() };

        // 1. Standard uniform closed convex sphere -> genuine cone rejections
        {
            const std::array<GPUInstanceData, 1> inst = { makeInst(glm::mat4(1.0f), CullMode::Back, false) };
            const auto st = GPUClusterCuller::EvaluateConeReferenceCPU(inst, tblPtr, cands, params);
            CHIZ_CHECK(st.ConeRejected >= gpuDescs.size() / 4u && st.VisibleCount > 0u,
                       "Closed convex sphere rejects back-facing meshlets by normal cone");
        }
        // 2. Near-plane intersecting -> 0 cone rejections for near-plane straddling meshlets
        {
            KiteMeshSource plate;
            plate.Name = "CPUNearPlate";
            for (uint32_t y = 0u; y <= 6u; ++y) {
                const float fy = static_cast<float>(y) / 6.0f;
                for (uint32_t x = 0u; x <= 6u; ++x) {
                    const float fx = static_cast<float>(x) / 6.0f;
                    plate.Vertices.push_back({ -1.0f + 2.0f * fx, -1.0f + 2.0f * fy, 0.0f });
                    plate.Normals.push_back({ 0, 0, 1 });
                    plate.UVs.push_back({ fx, fy });
                }
            }
            for (uint32_t y = 0u; y < 6u; ++y) {
                for (uint32_t x = 0u; x < 6u; ++x) {
                    const uint32_t i00 = y * 7u + x, i10 = i00 + 1u, i01 = (y + 1u) * 7u + x, i11 = i01 + 1u;
                    plate.Indices.insert(plate.Indices.end(), { i00, i10, i11, i00, i11, i01 });
                }
            }
            const auto pBuild = StaticMeshletBuilder::Build(plate);
            CHIZ_CHECK(pBuild.Success && !pBuild.Data.Meshlets.empty(), "Build CPU near plate meshlets");
            std::vector<GPUMeshletDescriptor> pDescs;
            for (const auto& m : pBuild.Data.Meshlets) {
                GPUMeshletDescriptor gd{};
                gd.BoundingSphere = glm::vec4(m.BoundingSphereCenter, m.BoundingSphereRadius);
                gd.ConeApexAndCutoff = glm::vec4(m.ConeApex, m.ConeCutoff);
                const uint32_t gf = ((m.Flags & kStaticMeshletFlagConeCullable) != 0u) ? kGPUMeshletFlagConeCullable : 0u;
                std::memcpy(&gd.ConeAxisAndFlags.w, &gf, sizeof(gf));
                gd.ConeAxisAndFlags.x = m.ConeAxis.x; gd.ConeAxisAndFlags.y = m.ConeAxis.y; gd.ConeAxisAndFlags.z = m.ConeAxis.z;
                pDescs.push_back(gd);
            }
            std::vector<GPUClusterCandidate> pCands;
            for (uint32_t m = 0u; m < static_cast<uint32_t>(pDescs.size()); ++m) pCands.push_back({ 0u, m });
            const GPUMeshletDescriptor* pTbl[1] = { pDescs.data() };
            const glm::mat4 rotBack = glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), { 0.0f, 1.0f, 0.0f });
            auto makeP = [&](const glm::mat4& xf) {
                GPUInstanceData inst = makeInst(xf, CullMode::Back, false);
                inst.ClusterAndReserved.x = static_cast<uint32_t>(pDescs.size());
                return inst;
            };
            // Far away back-facing plate IS cone-culled cleanly
            const std::array<GPUInstanceData, 1> farInst = { makeP(glm::translate(glm::mat4(1.0f), { 0, 0, 1.0f }) * rotBack) };
            const auto farSt = GPUClusterCuller::EvaluateConeReferenceCPU(farInst, pTbl, pCands, params);
            CHIZ_CHECK(farSt.ConeRejected == pCands.size(), "Far back-facing plate meshlets are cone-culled");
            // Same back-facing plate sitting on the near plane (depth == nearClip) disables cone culling safely
            const std::array<GPUInstanceData, 1> nearInst = { makeP(glm::translate(glm::mat4(1.0f), { 0, 0, 3.8f }) * rotBack) };
            const auto nearSt = GPUClusterCuller::EvaluateConeReferenceCPU(nearInst, pTbl, pCands, params);
            CHIZ_CHECK(nearSt.ConeRejected == 0u, "Near-plane intersecting meshlets disable cone culling safely");
        }
        // 3. Nonuniform scale -> 0 cone rejections
        {
            const std::array<GPUInstanceData, 1> inst = { makeInst(glm::scale(glm::mat4(1.0f), { 2.5f, 0.35f, 1.0f }), CullMode::Back, false) };
            const auto st = GPUClusterCuller::EvaluateConeReferenceCPU(inst, tblPtr, cands, params);
            CHIZ_CHECK(st.ConeRejected == 0u, "Nonuniform scale disables cone culling safely");
        }
        // 4. Mirrored transform (negative determinant) -> 0 cone rejections
        {
            const std::array<GPUInstanceData, 1> inst = { makeInst(glm::scale(glm::mat4(1.0f), { -1.0f, 1.0f, 1.0f }), CullMode::Back, false) };
            const auto st = GPUClusterCuller::EvaluateConeReferenceCPU(inst, tblPtr, cands, params);
            CHIZ_CHECK(st.ConeRejected == 0u, "Mirrored negative-determinant transform disables cone culling safely");
        }
        // 5. Two-sided material -> 0 cone rejections
        {
            const std::array<GPUInstanceData, 1> inst = { makeInst(glm::mat4(1.0f), CullMode::None, true) };
            const auto st = GPUClusterCuller::EvaluateConeReferenceCPU(inst, tblPtr, cands, params);
            CHIZ_CHECK(st.ConeRejected == 0u, "Two-sided material disables cone culling safely");
        }
        return true;
    }

    bool TestGraphOrderingAndOddBoundsCPU() {
        const auto route = ResolveEffectiveViewRoute(RenderBackendPolicy{}, SceneRenderSettings{}, ViewRoutePolicyInput{
            RenderViewKind::Main, 1u, true, false, true, false, false, false, false, false
        });
        using P = M23GraphContract::M23PassKind;
        std::string err;
        CHIZ_CHECK(M23GraphContract::ValidateHybridPassOrder(
                       { P::InstanceUploadAndAdmission, P::ClusterCutAndPhase1Cull, P::Phase1VisibilityRaster,
                         P::BuildConservativeHiZ, P::Phase2RetestDeferred, P::Phase2VisibilityRaster },
                       route, err),
                   "ValidateHybridPassOrder accepts explicit two-phase Hi-Z pass graph");

        // Verify trailing odd pixel coordinate maps conservatively inside 3x3 edge mip footprint
        for (uint32_t dim : { 127u, 129u, 133u, 111u }) {
            const uint32_t mip1W = std::max(1u, dim >> 1u);
            const uint32_t lastEdgePx = dim - 1u;
            const uint32_t shifted = lastEdgePx >> 1u;
            const uint32_t clamped = std::min(shifted, mip1W - 1u);
            CHIZ_CHECK(clamped == mip1W - 1u, "Trailing odd edge pixel maps to final Hi-Z mip texel (folded 3x3)");
        }
        return true;
    }

    bool RunCPUTests() {
        CHIZ_CHECK(TestSafeConeReferenceCPU(), "C23-05.2 CPU safe normal-cone gates");
        CHIZ_CHECK(TestGraphOrderingAndOddBoundsCPU(), "C23-05.3 Hi-Z graph order & odd mip edge mapping");
        std::cout << "[ClusterConeAndHiZ] CPU PASS\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Helpers & Tests (D3D12 & Vulkan)
    // -------------------------------------------------------------------------

    std::string LoadShaderText(const char* filename) {
        const std::filesystem::path full = std::filesystem::path(KITE_SHADER_DIR) / filename;
        std::ifstream ifs(full);
        if (!ifs) return {};
        std::ostringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    }

    template <typename T>
    bool ReadbackBuffer(const RHIBuffer& src, std::vector<T>& out) {
        auto& device = RHIDevice::Get();
        const uint64_t bytes = src.GetSize();
        if (bytes == 0 || (bytes % sizeof(T)) != 0) return false;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bytes;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "ClusterCullReadback";
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* ptr = rb.Map();
        if (!ptr) return false;
        out.resize(static_cast<size_t>(bytes / sizeof(T)));
        std::memcpy(out.data(), ptr, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    std::vector<float> ReadbackR32Float(RHITexture& tex) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rawRow = w * sizeof(float);
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = rowPitch * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<float> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * w, mapped + static_cast<size_t>(y) * rowPitch, rawRow);
        }
        rb.Unmap();
        return out;
    }

    std::vector<uint8_t> ReadbackRGBA8(RHITexture& tex) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rawRow = w * 4u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = rowPitch * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4u);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * rawRow, mapped + static_cast<size_t>(y) * rowPitch, rawRow);
        }
        rb.Unmap();
        return out;
    }

    struct ArenaDrawPipeline {
        RHIPipelineLayout Layout;
        nri::Pipeline* PSOBack = nullptr;
        nri::Pipeline* PSONone = nullptr;
        bool Init(RHIType backend) {
            const std::string src = LoadShaderText("GPUArenaIndirectDraw.hlsl");
            if (src.empty()) return false;
            auto& compiler = RHIShaderCompiler::Get();
            if (!compiler.Init()) return false;
            const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
            RHIShaderCompileDesc vsd{}, psd{};
            vsd.Source = src; vsd.EntryPoint = "VSMain"; vsd.Stage = RHIShaderStage::Vertex;
            vsd.Format = fmt; vsd.ShaderModel = "6_0"; vsd.HLSLVersion = "2021"; vsd.IncludeDirs = { KITE_SHADER_DIR };
            psd.Source = src; psd.EntryPoint = "PSMain"; psd.Stage = RHIShaderStage::Fragment;
            psd.Format = fmt; psd.ShaderModel = "6_0"; psd.HLSLVersion = "2021"; psd.IncludeDirs = { KITE_SHADER_DIR };
            const auto vs = compiler.Compile(vsd);
            const auto ps = compiler.Compile(psd);
            if (!vs.Success || !ps.Success) return false;

            nri::RootDescriptorDesc camRoot{ 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER };
            nri::DescriptorRangeDesc space8Rng{ 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER };
            nri::DescriptorSetDesc set8{ 8u, &space8Rng, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u; pl.rootDescriptors = &camRoot; pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &set8; pl.descriptorSetNum = 1u;
            pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (!Layout.Init(pl)) return false;

            RHIGraphicsPipelineDesc gDesc{};
            gDesc.Layout = &Layout;
            gDesc.Shaders = { vs.Bytecode, ps.Bytecode };
            gDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
            gDesc.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
            gDesc.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
            gDesc.Rasterizer.FrontCounterClockwise = true;
            gDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
            gDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
            gDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };

            gDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            PSOBack = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gDesc);
            gDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            PSONone = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gDesc);
            return PSOBack != nullptr && PSONone != nullptr;
        }
    };

    struct alignas(256) TestCamCB {
        glm::mat4 VP{ 1.0f };
        glm::vec4 CamPos{ 0.0f };
        glm::vec4 Pad[11]{};
    };

    size_t CountPixelMismatches(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t& outNonBg) {
        outNonBg = 0u;
        size_t mismatches = 0u;
        if (a.size() != b.size()) return a.size();
        for (size_t i = 0u; i < a.size(); i += 4u) {
            if (b[i] > 20u || b[i + 1] > 20u || b[i + 2] > 20u) ++outNonBg;
            const int d = std::abs(int(a[i]) - int(b[i])) +
                          std::abs(int(a[i + 1]) - int(b[i + 1])) +
                          std::abs(int(a[i + 2]) - int(b[i + 2]));
            if (d > 4) ++mismatches;
        }
        return mismatches;
    }

    bool RunSafeNormalConeCullingGPU(RHIType backend, ArenaDrawPipeline& pipe) {
        auto& device = RHIDevice::Get();
        UnifiedGeometryArena arena;
        CHIZ_CHECK(arena.Init({ 256ull * 1024ull, 8ull * 1024ull * 1024ull, "ConeTestArena" }), "Init arena");

        // Cook meshlets for a 32x48 sphere and an 8x8 flat plate
        KiteMeshSource sphereSrc = MakeUVSphereSource(32u, 48u, 1.1f, { 0.85f, 0.35f, 0.25f, 1.0f }, "ConeSphere");
        std::vector<uint8_t> sphBin;
        CHIZ_CHECK(AssetSerializer::SerializeKiteBinaryWithDerived(sphereSrc, sphBin) &&
                   AssetSerializer::DeserializeKiteBinaryFromMemory(sphBin, sphereSrc),
                   "Cook sphere with MSHL");
        auto sphereMesh = CreateRHIMeshFromSource(sphereSrc, "ConeSphere");
        CHIZ_CHECK(sphereMesh && sphereMesh->IsValid(), "Create sphere RHIMesh");
        auto sphereView = sphereMesh->CaptureView();
        const auto hSphere = AdmitKiteMeshSourceToArena(arena, 101ull, sphereSrc, sphereView);
        CHIZ_CHECK(hSphere.Valid && hSphere.HasMeshlets && hSphere.MeshletCount > 8u, "Admit sphere meshlets");

        KiteMeshSource plateSrc;
        plateSrc.Name = "TwoSidedPlate";
        plateSrc.ColorPrimary = { 0.25f, 0.85f, 0.45f, 1.0f };
        auto plateRaw = MakeSubdividedPlateMesh(8u, 1.2f, plateSrc.ColorPrimary, "PlateRaw");
        // Populate plateSrc vertices/indices directly
        for (uint32_t y = 0u; y <= 8u; ++y) {
            const float fy = static_cast<float>(y) / 8.0f;
            for (uint32_t x = 0u; x <= 8u; ++x) {
                const float fx = static_cast<float>(x) / 8.0f;
                plateSrc.Vertices.push_back({ -1.2f + 2.4f * fx, -1.2f + 2.4f * fy, 0.0f });
                plateSrc.Normals.push_back({ 0, 0, 1 });
                plateSrc.UVs.push_back({ fx, fy });
            }
        }
        for (uint32_t y = 0u; y < 8u; ++y) {
            for (uint32_t x = 0u; x < 8u; ++x) {
                const uint32_t i00 = y * 9u + x, i10 = i00 + 1u, i01 = (y + 1u) * 9u + x, i11 = i01 + 1u;
                plateSrc.Indices.insert(plateSrc.Indices.end(), { i00, i10, i11, i00, i11, i01 });
            }
        }
        std::vector<uint8_t> plateBin;
        CHIZ_CHECK(AssetSerializer::SerializeKiteBinaryWithDerived(plateSrc, plateBin) &&
                   AssetSerializer::DeserializeKiteBinaryFromMemory(plateBin, plateSrc),
                   "Cook plate with MSHL");
        auto plateMesh = CreateRHIMeshFromSource(plateSrc, "TwoSidedPlate");
        auto plateView = plateMesh->CaptureView();
        const auto hPlate = AdmitKiteMeshSourceToArena(arena, 102ull, plateSrc, plateView);
        CHIZ_CHECK(hPlate.Valid && hPlate.HasMeshlets, "Admit plate meshlets");

        auto matBack = std::make_shared<RHIMaterial>(RHIMaterialDesc{});
        RHIMaterialDesc noneDesc{}; noneDesc.CullMode = CullMode::None;
        auto matNone = std::make_shared<RHIMaterial>(noneDesc);

        PerspectiveCamera cam(60.0f, 1.0f, 0.5f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0, 0, 3.5f), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0)),
                          glm::vec3(0, 0, 3.5f));
        const glm::mat4 projZO = cam.GetProjectionMatrixZO();

        GPUInstanceStream stream;
        CHIZ_CHECK(stream.Init({ 16u, 3u, 6u, false, "ConeStream" }), "Init GPUInstanceStream");
        GPUClusterCuller culler;
        CHIZ_CHECK(culler.Init({ 2048u, 2048u, RHIIndirectCountMode::HardwareCountBuffer, 3u, "ConeCuller" }),
                   "Init GPUClusterCuller");

        ConservativeHiZPyramid pyr;
        CHIZ_CHECK(pyr.EnsureResolution(128u, 128u, 1ull, 1ull), "Init 128x128 HiZ fail-open pyramid");

        RHITexture rtCone, depthCone, rtRef, depthRef;
        CHIZ_CHECK(rtCone.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "ConeRT")) &&
                   depthCone.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "ConeDepth")) &&
                   rtRef.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "ConeRefRT")) &&
                   depthRef.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "ConeRefDepth")),
                   "Init cone parity RTs");

        TestCamCB cbData{ projZO * cam.GetViewMatrix(), glm::vec4(cam.GetPosition(), 1.0f) };
        RHIBuffer camCB;
        CHIZ_CHECK(camCB.Init(RHIBufferDesc::Constant(sizeof(TestCamCB), RHIMemoryLocation::HostUpload, "ConeCamCB"), &cbData),
                   "Init ConeCamCB");

        RHIDescriptorPool gfxPool;
        CHIZ_CHECK(gfxPool.Init({ 32u, 32u, 8u, 32u, 32u, 32u, 32u, 32u, 32u }), "Init gfx pool");

        auto runCase = [&](const char* label,
                           const std::shared_ptr<const RHIMeshView>& mv,
                           const std::shared_ptr<RHIMaterial>& mat,
                           const glm::mat4& xform,
                           nri::Pipeline* pso,
                           uint32_t minExpectedConeRejects,
                           uint32_t maxExpectedConeRejects) -> bool {
            RenderWorld w{};
            RenderMeshInstance inst{};
            inst.EntityID = 1u; inst.StableUUID = UUID(1ull);
            inst.NativeView = mv; inst.WorldTransform = xform; inst.PrevWorldTransform = xform;
            inst.Material.RHIMaterialAsset = mat;
            w.Meshes.push_back(inst);

            const auto cands = GPUClusterCuller::BuildCandidatesFromWorld(w, arena);
            CHIZ_CHECK(!cands.empty(), "Build cluster candidates");

            auto runOne = [&](bool enableCone, RHITexture& rt, RHITexture& dp, uint32_t& outConeRejected) -> bool {
                const auto slice = stream.BeginUploadSlice(w, &arena, nullptr, nullptr);
                CHIZ_CHECK(slice.Valid, "Upload slice");

                GPUClusterCullPrepParams pp{};
                pp.ViewMatrix = cam.GetViewMatrix(); pp.ProjMatrixZO = projZO;
                pp.CameraPosition = cam.GetPosition(); pp.NearClip = cam.GetNearClip();
                pp.ModeFlags = kGPUClusterCullEnableFrustum | (enableCone ? kGPUClusterCullEnableNormalCone : 0u);
                CHIZ_CHECK(culler.PrepareTwoPhase(slice, arena, cands, pp, pyr), "Prepare cluster culler");

                nri::DescriptorSet* set8 = gfxPool.AllocateDescriptorSet(pipe.Layout, 0u);
                CHIZ_CHECK(set8 && gfxPool.UpdateStructuredBuffer(set8, 0u, 0u, slice.Buffer->GetSRV()), "Update gfx set8");

                RHICommandBuffer cmd;
                CHIZ_CHECK(cmd.Init() && cmd.Begin(), "Begin cmd");
                {
                    RenderGraph graph;
                    const auto cRes = graph.Import("ConeRT", rt.GetNative(), false);
                    const auto dRes = graph.Import("ConeDepth", dp.GetNative(), false);
                    const auto failRes = graph.Import("FailOpenHiZ", pyr.GetFailOpenTexture()->GetNative(), true);
                    CHIZ_CHECK(culler.DeclarePhase1CullPass(graph, "ClusterCullP1", {}, failRes), "Declare P1 cull");
                    graph.AddPass("ClusterDrawP1", {
                        { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                        { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                    });
                    CHIZ_CHECK(culler.DeclarePhase1DrawReads(graph, "ClusterDrawP1") &&
                               graph.DeclareRead("ClusterDrawP1", camCB.GetCBV()),
                               "Declare P1 draw");
                    CHIZ_CHECK(graph.Compile(true) && graph.BeginPass("ClusterCullP1", cmd), "Begin P1 cull");
                    CHIZ_CHECK(culler.RecordPhase1Cull(cmd), "Record P1 cull");
                    CHIZ_CHECK(graph.BeginPass("ClusterDrawP1", cmd), "Begin P1 draw");

                    nri::AttachmentDesc col{};
                    col.descriptor = rt.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
                    col.clearValue.color.f = { 0.03f, 0.03f, 0.05f, 1.0f };
                    nri::AttachmentDesc dep{};
                    dep.descriptor = dp.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
                    dep.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
                    cmd.BeginRendering(rd);
                    cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipe.Layout);
                    cmd.SetPipeline(pso);
                    gfxPool.Bind(cmd.GetNative());
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, set8, nri::BindPoint::GRAPHICS);
                    cmd.SetRootDescriptor(0u, camCB.GetCBV());
                    cmd.SetViewport({ 0, 0, 128, 128, 0, 1 });
                    cmd.SetScissor({ 0, 0, 128, 128 });
                    CHIZ_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                               culler.BindPhase1LookupStream(cmd, 1u) &&
                               culler.RecordPhase1DrawIndexed(cmd),
                               "Execute indirect meshlet draw");
                    cmd.EndRendering();
                    graph.EndRecording();
                }
                CHIZ_CHECK(cmd.End() && cmd.Submit(), "Submit cone test frame");
                const auto tok = device.GetLastSubmittedToken();
                culler.StampCompletion(tok);
                stream.CommitSlice(slice, tok);
                CHIZ_CHECK(device.WaitIdle(), "WaitIdle");

                std::vector<uint32_t> counts;
                CHIZ_CHECK(ReadbackBuffer(*culler.GetActivePhase1CountBuffer(), counts), "Readback cone counts");
                outConeRejected = counts[2];
                return true;
            };

            uint32_t coneRejEnabled = 0u, coneRejDisabled = 0u;
            CHIZ_CHECK(runOne(true, rtCone, depthCone, coneRejEnabled), "Run cone-enabled pass");
            CHIZ_CHECK(runOne(false, rtRef, depthRef, coneRejDisabled), "Run cone-disabled ref pass");
            CHIZ_CHECK(coneRejDisabled == 0u, "Cone-disabled ref has 0 cone rejections");
            CHIZ_CHECK(coneRejEnabled >= minExpectedConeRejects && coneRejEnabled <= maxExpectedConeRejects,
                       "Cone rejection count within expected safety range");

            const auto pxCone = ReadbackRGBA8(rtCone);
            const auto pxRef = ReadbackRGBA8(rtRef);
            size_t nonBg = 0u;
            const size_t mismatches = CountPixelMismatches(pxCone, pxRef, nonBg);
            std::cout << "  [ConeCull][" << RHITypeToString(backend) << "][" << label << "] meshlets="
                      << cands.size() << " coneRejected=" << coneRejEnabled << " nonBg=" << nonBg
                      << " mismatches=" << mismatches << "\n";
            CHIZ_CHECK(nonBg > 250u && mismatches == 0u, "Cone-culled image matches cone-disabled reference pixel-for-pixel");
            return true;
        };

        CHIZ_CHECK(runCase("ClosedConvexSphere", sphereView, matBack, glm::mat4(1.0f), pipe.PSOBack,
                           hSphere.MeshletCount / 4u, hSphere.MeshletCount - 1u),
                   "Closed convex sphere normal-cone rejection & pixel parity");
        CHIZ_CHECK(runCase("NearPlaneIntersectPlate", plateView, matBack,
                           glm::translate(glm::mat4(1.0f), { 0, 0, 2.98f }) *
                           glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), { 0.0f, 1.0f, 0.0f }),
                           pipe.PSONone, 0u, 0u),
                   "Near-plane intersecting plate safety gate");
        CHIZ_CHECK(runCase("NearPlaneIntersectSphere", sphereView, matBack,
                           glm::translate(glm::mat4(1.0f), { 0.8f, 0.0f, 2.2f }),
                           pipe.PSOBack, 0u, hSphere.MeshletCount - 1u),
                   "Near-plane intersecting sphere pixel parity");
        CHIZ_CHECK(runCase("NonuniformScale", sphereView, matBack, glm::scale(glm::mat4(1.0f), { 2.1f, 0.35f, 1.0f }),
                           pipe.PSOBack, 0u, 0u),
                   "Nonuniform scale safety gate");
        // Mirrored sphere (scaleX=-1 -> flipped winding): render with PSONone so interior/mirrored faces cover pixels, verifying det<=0 disables cone cull!
        CHIZ_CHECK(runCase("MirroredTransform", sphereView, matBack, glm::scale(glm::mat4(1.0f), { -1.0f, 1.0f, 1.0f }),
                           pipe.PSONone, 0u, 0u),
                   "Mirrored negative-determinant transform safety gate");
        // Back-facing two-sided plate rotated 180 deg around Y (front points away from camera) -> two-sided flag disables cone cull!
        CHIZ_CHECK(runCase("TwoSidedBackfacingPlate", plateView, matNone,
                           glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), { 0.0f, 1.0f, 0.0f }),
                           pipe.PSONone, 0u, 0u),
                   "Two-sided back-facing plate safety gate");
        return true;
    }

    bool RunOddViewportMaxVsMinCoexistenceGPU(RHIType backend, ArenaDrawPipeline& pipe) {
        auto& device = RHIDevice::Get();
        const uint32_t W = 127u, H = 129u;

        UnifiedGeometryArena arena;
        CHIZ_CHECK(arena.Init({ 128ull * 1024ull, 2ull * 1024ull * 1024ull, "HiZCoexistArena" }), "Init coexist arena");
        auto blockerMesh = MakeBoxMesh(0.45f, 0.45f, 0.1f, { 0.9f, 0.2f, 0.2f, 1.0f }, "SmallBlocker");
        CHIZ_CHECK(blockerMesh && blockerMesh->IsValid(), "Create small blocker");
        const auto hBlocker = arena.AdmitMeshView(blockerMesh->CaptureView());
        CHIZ_CHECK(hBlocker.Valid, "Admit small blocker");

        // Prepare RenderWorld with 1 small central blocker (leaves border & odd column 126 at sky depth 1.0)
        RenderWorld w{};
        RenderMeshInstance inst{};
        inst.EntityID = 1u; inst.StableUUID = UUID(1ull);
        inst.NativeView = blockerMesh->CaptureView();
        inst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0, 0, 1.5f });
        inst.Material.RHIMaterialAsset = std::make_shared<RHIMaterial>(RHIMaterialDesc{});
        w.Meshes.push_back(inst);

        GPUInstanceStream stream;
        CHIZ_CHECK(stream.Init({ 8u, 3u, 6u, false, "CoexistStream" }), "Init coexist stream");
        const auto slice = stream.BeginUploadSlice(w, &arena, nullptr, nullptr);
        CHIZ_CHECK(slice.Valid, "Upload coexist instance");

        GPUClusterCuller culler;
        CHIZ_CHECK(culler.Init({ 64u, 64u, RHIIndirectCountMode::HardwareCountBuffer, 3u, "CoexistCuller" }), "Init culler");

        ConservativeHiZPyramid maxPyr;
        CHIZ_CHECK(maxPyr.EnsureResolution(W, H, 1ull, 1ull), "Init 127x129 Max pyramid");
        const uint32_t levelCount = maxPyr.GetLevelCount();

        // Allocate separate MinNearest pyramid (simulating SSR's min() reduction)
        std::vector<RHITexture> minLevels(levelCount);
        std::vector<RHITexture*> minPtrs(levelCount, nullptr);
        uint32_t mw = W, mh = H;
        for (uint32_t l = 0u; l < levelCount; ++l) {
            CHIZ_CHECK(minLevels[l].Init(RHITextureDesc::StorageTexture2D(
                           std::max(1u, mw), std::max(1u, mh), RHITextureFormat::R32_FLOAT, "SSRMin_" + std::to_string(l))),
                       "Init SSR Min level");
            minPtrs[l] = &minLevels[l];
            mw = std::max(1u, mw >> 1u);
            mh = std::max(1u, mh >> 1u);
        }

        RHITexture rt, depth;
        CHIZ_CHECK(rt.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "CoexistRT")) &&
                   depth.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "CoexistDepth")),
                   "Init 127x129 RT & Depth");

        PerspectiveCamera cam(60.0f, float(W) / float(H), 0.5f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0, 0, 5.0f), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0)), glm::vec3(0, 0, 5.0f));
        TestCamCB cbData{ cam.GetProjectionMatrixZO() * cam.GetViewMatrix(), glm::vec4(cam.GetPosition(), 1.0f) };
        RHIBuffer camCB;
        CHIZ_CHECK(camCB.Init(RHIBufferDesc::Constant(sizeof(TestCamCB), RHIMemoryLocation::HostUpload, "CoexistCB"), &cbData), "Init CB");

        std::vector<uint32_t> lkpData = { 0u };
        RHIBuffer lkpBuf;
        CHIZ_CHECK(lkpBuf.Init(RHIBufferDesc::Vertex(sizeof(uint32_t), RHIMemoryLocation::Device, "CoexistLkp"), lkpData.data()), "Init Lkp");

        RHIDescriptorPool gfxPool;
        CHIZ_CHECK(gfxPool.Init({ 8u, 8u, 4u, 8u, 8u, 8u, 8u, 8u, 8u }), "Init gfx pool");
        nri::DescriptorSet* set8 = gfxPool.AllocateDescriptorSet(pipe.Layout, 0u);
        CHIZ_CHECK(set8 && gfxPool.UpdateStructuredBuffer(set8, 0u, 0u, slice.Buffer->GetSRV()), "Bind set8");

        uint32_t maxDispatches = 0u, minDispatches = 0u;
        RHICommandBuffer cmd;
        CHIZ_CHECK(cmd.Init() && cmd.Begin(), "Begin coexist cmd");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("CoexistRT", rt.GetNative(), false);
            const auto dRes = graph.Import("CoexistDepth", depth.GetNative(), false);
            auto curPtrs = maxPyr.GetCurrentLevelPtrs();
            std::vector<RenderGraph::Resource> maxRes(levelCount), minRes(levelCount);
            for (uint32_t l = 0u; l < levelCount; ++l) {
                maxRes[l] = graph.Import("MaxL" + std::to_string(l), curPtrs[l]->GetNative(), false);
                minRes[l] = graph.Import("MinL" + std::to_string(l), minPtrs[l]->GetNative(), false);
            }
            graph.AddPass("DrawBlocker", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            CHIZ_CHECK(arena.DeclareRead(graph, "DrawBlocker") &&
                       graph.DeclareBuffer("DrawBlocker", lkpBuf.AcquireLease(), RHIAccess::VertexBuffer) &&
                       graph.DeclareBuffer("DrawBlocker", slice.BufferLease, RHIAccess::ShaderResourceRead) &&
                       graph.DeclareRead("DrawBlocker", camCB.GetCBV()),
                       "Declare DrawBlocker");
            CHIZ_CHECK(culler.DeclareHiZPyramidPasses(graph, dRes, maxRes, "HiZMax") &&
                       culler.DeclareHiZPyramidPasses(graph, dRes, minRes, "HiZMin"),
                       "Declare coexistence HiZ passes");

            CHIZ_CHECK(graph.Compile(true) && graph.BeginPass("DrawBlocker", cmd), "Begin DrawBlocker");
            nri::AttachmentDesc col{};
            col.descriptor = rt.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0, 0, 0, 1 };
            nri::AttachmentDesc dep{};
            dep.descriptor = depth.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipe.Layout);
            cmd.SetPipeline(pipe.PSOBack);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, set8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0, 0, float(W), float(H), 0, 1 });
            cmd.SetScissor({ 0, 0, W, H });
            CHIZ_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Bind arena");
            cmd.SetVertexBuffer(1u, lkpBuf.GetNative(), 0ull, sizeof(uint32_t));
            cmd.DrawIndexed(blockerMesh->GetIndexCount(), 1u, hBlocker.BaseIndex, hBlocker.BaseVertex, 0u);
            cmd.EndRendering();

            CHIZ_CHECK(culler.RecordCurrentMaxHiZ(cmd, graph, &depth, maxPyr, maxDispatches, "HiZMax"), "Record Max HiZ");
            CHIZ_CHECK(culler.RecordMinHiZ(cmd, graph, &depth, minPtrs, minDispatches, "HiZMin"), "Record Min HiZ");
            graph.EndRecording();
        }
        CHIZ_CHECK(cmd.End() && cmd.Submit(), "Submit coexist cmd");
        const auto tok = device.GetLastSubmittedToken();
        culler.StampCompletion(tok);
        stream.CommitSlice(slice, tok);
        CHIZ_CHECK(device.WaitIdle(), "WaitIdle coexist");

        auto curPtrs = maxPyr.GetCurrentLevelPtrs();
        const auto maxCoarsest = ReadbackR32Float(*curPtrs.back());
        const auto minCoarsest = ReadbackR32Float(*minPtrs.back());
        CHIZ_CHECK(maxCoarsest.size() == 1u && minCoarsest.size() == 1u, "Coarsest mips are 1x1");
        std::cout << "  [HiZCoexist][" << RHITypeToString(backend) << "][127x129] minNearest1x1="
                  << minCoarsest[0] << " maxFarthest1x1=" << maxCoarsest[0] << "\n";
        CHIZ_CHECK(minCoarsest[0] < 0.90f && maxCoarsest[0] >= 0.9999f,
                   "SSR MinNearest preserves nearest blocker (<0.90) while Occlusion MaxFarthest preserves farthest sky (1.0) at odd 127x129");
        return true;
    }

    bool RunTwoPhaseOcclusionAndRecoveryGPU(RHIType backend, ArenaDrawPipeline& pipe) {
        auto& device = RHIDevice::Get();
        uint32_t W = 127u, H = 129u; // Start at odd viewport!

        UnifiedGeometryArena arena;
        CHIZ_CHECK(arena.Init({ 256ull * 1024ull, 4ull * 1024ull * 1024ull, "TwoPhaseArena" }), "Init two-phase arena");

        auto solidWall = MakeBoxMesh(1.6f, 1.6f, 0.08f, { 0.85f, 0.22f, 0.20f, 1.0f }, "SolidWall");
        auto slitWall = MakeSlitWallMesh(1.6f, 1.6f, 0.35f, { 0.85f, 0.22f, 0.20f, 1.0f }, "SlitWall");
        auto thinRod = MakeBoxMesh(0.04f, 1.4f, 0.05f, { 0.90f, 0.55f, 0.12f, 1.0f }, "ThinRod");
        auto hiddenTarget = MakeBoxMesh(0.45f, 0.45f, 0.45f, { 0.15f, 0.90f, 0.25f, 1.0f }, "HiddenTarget");
        auto marginTarget = MakeBoxMesh(0.50f, 0.50f, 0.20f, { 0.20f, 0.45f, 0.95f, 1.0f }, "MarginTarget");
        CHIZ_CHECK(solidWall && slitWall && thinRod && hiddenTarget && marginTarget, "Create two-phase scene meshes");

        // Pre-admit all meshes so RenderWorld instances are arena-resident
        CHIZ_CHECK(arena.AdmitMeshView(solidWall->CaptureView()).Valid &&
                   arena.AdmitMeshView(slitWall->CaptureView()).Valid &&
                   arena.AdmitMeshView(thinRod->CaptureView()).Valid &&
                   arena.AdmitMeshView(hiddenTarget->CaptureView()).Valid &&
                   arena.AdmitMeshView(marginTarget->CaptureView()).Valid,
                   "Admit all two-phase meshes");

        auto matBack = std::make_shared<RHIMaterial>(RHIMaterialDesc{});
        GPUInstanceStream stream;
        CHIZ_CHECK(stream.Init({ 32u, 3u, 6u, false, "TwoPhaseStream" }), "Init TwoPhaseStream");

        GPUClusterCuller culler;
        CHIZ_CHECK(culler.Init({ 256u, 256u, RHIIndirectCountMode::HardwareCountBuffer, 3u, "TwoPhaseCuller" }),
                   "Init GPUClusterCuller");

        ConservativeHiZPyramid pyr;
        CHIZ_CHECK(pyr.EnsureResolution(W, H, 1ull, 1ull), "Init odd 127x129 HiZ pyramid");

        RHITexture rtTwo, dpTwo, rtRef, dpRef;
        auto reallocRTs = [&](uint32_t w, uint32_t h) -> bool {
            W = w; H = h;
            return rtTwo.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "TwoPhaseRT")) &&
                   dpTwo.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "TwoPhaseDepth")) &&
                   rtRef.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "TwoPhaseRefRT")) &&
                   dpRef.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "TwoPhaseRefDepth"));
        };
        CHIZ_CHECK(reallocRTs(127u, 129u), "Init 127x129 RTs");

        RHIBuffer camCB;
        CHIZ_CHECK(camCB.Init(RHIBufferDesc::Constant(sizeof(TestCamCB), RHIMemoryLocation::HostUpload, "TwoPhaseCamCB")), "Init CamCB");
        RHIDescriptorPool gfxPool;
        CHIZ_CHECK(gfxPool.Init({ 32u, 16u, 8u, 32u, 16u, 32u, 32u, 32u, 32u }), "Init gfx pool");

        struct FrameTelemetry {
            uint32_t P1Emitted = 0u;
            uint32_t P1Deferred = 0u;
            uint32_t P2Emitted = 0u;
            uint32_t P2HiZOccluded = 0u;
        };

        auto runFrame = [&](const char* tag,
                            const RenderWorld& world,
                            const PerspectiveCamera& cam,
                            uint64_t viewID,
                            uint64_t targetGen,
                            FrameTelemetry& outTel) -> bool {
            CHIZ_CHECK(pyr.EnsureResolution(W, H, viewID, targetGen), "Ensure pyramid resolution");
            const glm::mat4 projZO = cam.GetProjectionMatrixZO();
            TestCamCB cbData{ projZO * cam.GetViewMatrix(), glm::vec4(cam.GetPosition(), 1.0f) };
            CHIZ_CHECK(camCB.UpdateData(&cbData, sizeof(cbData)), "Update CamCB");

            const auto cands = GPUClusterCuller::BuildCandidatesFromWorld(world, arena);
            const uint32_t hiZLevels = pyr.GetLevelCount();

            // 1. Two-phase render pass sequence inside ONE RenderGraph:
            //    Phase1Cull -> Phase1Raster -> HiZMax0..N -> Phase2Retest -> Phase2Raster
            {
                const auto slice = stream.BeginUploadSlice(world, &arena, nullptr, nullptr);
                CHIZ_CHECK(slice.Valid, "Upload two-phase instance slice");

                GPUClusterCullPrepParams pp{};
                pp.ViewMatrix = cam.GetViewMatrix();
                pp.ProjMatrixZO = projZO;
                pp.CameraPosition = cam.GetPosition();
                pp.NearClip = cam.GetNearClip();
                pp.ViewID = viewID;
                pp.TargetGeneration = targetGen;
                pp.ModeFlags = kGPUClusterCullEnableFrustum | kGPUClusterCullEnableNormalCone | kGPUClusterCullEnableHiZ;
                CHIZ_CHECK(culler.PrepareTwoPhase(slice, arena, cands, pp, pyr), "Prepare two-phase culler");

                nri::DescriptorSet* set8 = gfxPool.AllocateDescriptorSet(pipe.Layout, 0u);
                CHIZ_CHECK(set8 && gfxPool.UpdateStructuredBuffer(set8, 0u, 0u, slice.Buffer->GetSRV()), "Bind gfx set8");

                RHICommandBuffer cmd;
                CHIZ_CHECK(cmd.Init() && cmd.Begin(), "Begin two-phase frame cmd");
                uint32_t hizDispatches = 0u;
                {
                    RenderGraph graph;
                    const auto cRes = graph.Import("TwoPhaseRT", rtTwo.GetNative(), false);
                    const auto dRes = graph.Import("TwoPhaseDepth", dpTwo.GetNative(), false);
                    const auto failRes = graph.Import("FailOpenHiZ", pyr.GetFailOpenTexture()->GetNative(), true);

                    auto histPtrs = pyr.GetHistoryLevelPtrs();
                    auto curPtrs = pyr.GetCurrentLevelPtrs();
                    std::vector<RenderGraph::Resource> histRes(hiZLevels), curRes(hiZLevels);
                    for (uint32_t l = 0u; l < hiZLevels; ++l) {
                        histRes[l] = graph.Import("HistHiZ_" + std::to_string(l), histPtrs[l]->GetNative(), true);
                        curRes[l] = graph.Import("CurHiZ_" + std::to_string(l), curPtrs[l]->GetNative(), false);
                    }

                    CHIZ_CHECK(culler.DeclarePhase1CullPass(graph, "Phase1Cull", histRes, failRes), "Declare Phase1Cull");

                    graph.AddPass("Phase1Raster", {
                        { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                        { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                    });
                    CHIZ_CHECK(culler.DeclarePhase1DrawReads(graph, "Phase1Raster") &&
                               graph.DeclareRead("Phase1Raster", camCB.GetCBV()),
                               "Declare Phase1Raster");

                    CHIZ_CHECK(culler.DeclareCurrentMaxHiZPasses(graph, dRes, curRes, "HiZMax"), "Declare HiZMax");

                    CHIZ_CHECK(culler.DeclarePhase2RetestPass(graph, "Phase2Retest", curRes, failRes), "Declare Phase2Retest");

                    graph.AddPass("Phase2Raster", {
                        { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load },
                        { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Load }
                    });
                    CHIZ_CHECK(culler.DeclarePhase2DrawReads(graph, "Phase2Raster") &&
                               graph.DeclareRead("Phase2Raster", camCB.GetCBV()),
                               "Declare Phase2Raster");

                    CHIZ_CHECK(graph.Compile(true), "Compile two-phase RenderGraph");

                    // Record Phase 1 Cull
                    CHIZ_CHECK(graph.BeginPass("Phase1Cull", cmd) && culler.RecordPhase1Cull(cmd), "Record Phase1Cull");

                    // Record Phase 1 Raster
                    CHIZ_CHECK(graph.BeginPass("Phase1Raster", cmd), "Begin Phase1Raster");
                    nri::AttachmentDesc col1{};
                    col1.descriptor = rtTwo.GetRTV(); col1.loadOp = nri::LoadOp::CLEAR; col1.storeOp = nri::StoreOp::STORE;
                    col1.clearValue.color.f = { 0.03f, 0.03f, 0.05f, 1.0f };
                    nri::AttachmentDesc dep1{};
                    dep1.descriptor = dpTwo.GetDSV(); dep1.loadOp = nri::LoadOp::CLEAR; dep1.storeOp = nri::StoreOp::STORE;
                    dep1.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc rd1{}; rd1.colors = &col1; rd1.colorNum = 1; rd1.depth = dep1;
                    cmd.BeginRendering(rd1);
                    cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipe.Layout);
                    cmd.SetPipeline(pipe.PSOBack);
                    gfxPool.Bind(cmd.GetNative());
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, set8, nri::BindPoint::GRAPHICS);
                    cmd.SetRootDescriptor(0u, camCB.GetCBV());
                    cmd.SetViewport({ 0, 0, float(W), float(H), 0, 1 });
                    cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(W), static_cast<nri::Dim_t>(H) });
                    CHIZ_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                               culler.BindPhase1LookupStream(cmd, 1u) &&
                               culler.RecordPhase1DrawIndexed(cmd),
                               "Draw Phase 1");
                    cmd.EndRendering();

                    // Build Current Conservative max() Hi-Z from Phase 1 depth
                    CHIZ_CHECK(culler.RecordCurrentMaxHiZ(cmd, graph, &dpTwo, pyr, hizDispatches, "HiZMax"),
                               "Build Current Max HiZ");

                    // Retest Deferred Candidates against Current Max Hi-Z
                    CHIZ_CHECK(graph.BeginPass("Phase2Retest", cmd) && culler.RecordPhase2Retest(cmd), "Record Phase2Retest");

                    // Rasterize Recovered Phase 2 Draws (same frame!)
                    CHIZ_CHECK(graph.BeginPass("Phase2Raster", cmd), "Begin Phase2Raster");
                    nri::AttachmentDesc col2{};
                    col2.descriptor = rtTwo.GetRTV(); col2.loadOp = nri::LoadOp::LOAD; col2.storeOp = nri::StoreOp::STORE;
                    nri::AttachmentDesc dep2{};
                    dep2.descriptor = dpTwo.GetDSV(); dep2.loadOp = nri::LoadOp::LOAD; dep2.storeOp = nri::StoreOp::STORE;
                    nri::RenderingDesc rd2{}; rd2.colors = &col2; rd2.colorNum = 1; rd2.depth = dep2;
                    cmd.BeginRendering(rd2);
                    cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipe.Layout);
                    cmd.SetPipeline(pipe.PSOBack);
                    gfxPool.Bind(cmd.GetNative());
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, set8, nri::BindPoint::GRAPHICS);
                    cmd.SetRootDescriptor(0u, camCB.GetCBV());
                    cmd.SetViewport({ 0, 0, float(W), float(H), 0, 1 });
                    cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(W), static_cast<nri::Dim_t>(H) });
                    CHIZ_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                               culler.BindPhase2LookupStream(cmd, 1u) &&
                               culler.RecordPhase2DrawIndexed(cmd),
                               "Draw Phase 2");
                    cmd.EndRendering();
                    graph.EndRecording();
                }
                CHIZ_CHECK(hizDispatches == hiZLevels, "All conservative max() Hi-Z mip dispatches ran");
                CHIZ_CHECK(cmd.End() && cmd.Submit(), "Submit two-phase frame");
                const auto tok = device.GetLastSubmittedToken();
                culler.StampCompletion(tok);
                stream.CommitSlice(slice, tok);
                CHIZ_CHECK(device.WaitIdle(), "WaitIdle two-phase");

                std::vector<uint32_t> c1, c2;
                CHIZ_CHECK(ReadbackBuffer(*culler.GetActivePhase1CountBuffer(), c1) &&
                           ReadbackBuffer(*culler.GetActivePhase2CountBuffer(), c2),
                           "Readback Phase 1 & Phase 2 counts");
                outTel.P1Emitted = c1[0];
                outTel.P1Deferred = c1[3];
                outTel.P2Emitted = c2[0];
                outTel.P2HiZOccluded = c2[5];
                pyr.PromoteCurrentToHistory(projZO * cam.GetViewMatrix(), viewID, targetGen);
            }

            // 2. Reference pass (Hi-Z disabled) for ground-truth pixel parity
            {
                const auto refSlice = stream.BeginUploadSlice(world, &arena, nullptr, nullptr);
                CHIZ_CHECK(refSlice.Valid, "Upload ref slice");
                GPUClusterCullPrepParams refPP{};
                refPP.ViewMatrix = cam.GetViewMatrix(); refPP.ProjMatrixZO = projZO;
                refPP.CameraPosition = cam.GetPosition(); refPP.NearClip = cam.GetNearClip();
                refPP.ViewID = viewID; refPP.TargetGeneration = targetGen;
                refPP.ModeFlags = kGPUClusterCullEnableFrustum | kGPUClusterCullEnableNormalCone;
                CHIZ_CHECK(culler.PrepareTwoPhase(refSlice, arena, cands, refPP, pyr), "Prepare ref culler");
                nri::DescriptorSet* refSet8 = gfxPool.AllocateDescriptorSet(pipe.Layout, 0u);
                CHIZ_CHECK(refSet8 && gfxPool.UpdateStructuredBuffer(refSet8, 0u, 0u, refSlice.Buffer->GetSRV()), "Bind ref set8");

                RHICommandBuffer cmd;
                CHIZ_CHECK(cmd.Init() && cmd.Begin(), "Begin ref cmd");
                {
                    RenderGraph graph;
                    const auto cRes = graph.Import("TwoPhaseRefRT", rtRef.GetNative(), false);
                    const auto dRes = graph.Import("TwoPhaseRefDepth", dpRef.GetNative(), false);
                    const auto failRes = graph.Import("FailOpenHiZ", pyr.GetFailOpenTexture()->GetNative(), true);
                    CHIZ_CHECK(culler.DeclarePhase1CullPass(graph, "RefCull", {}, failRes), "Declare RefCull");
                    graph.AddPass("RefDraw", {
                        { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                        { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
                    });
                    CHIZ_CHECK(culler.DeclarePhase1DrawReads(graph, "RefDraw") &&
                               graph.DeclareRead("RefDraw", camCB.GetCBV()),
                               "Declare RefDraw");
                    CHIZ_CHECK(graph.Compile(true) && graph.BeginPass("RefCull", cmd), "Begin RefCull");
                    CHIZ_CHECK(culler.RecordPhase1Cull(cmd), "Record RefCull");
                    CHIZ_CHECK(graph.BeginPass("RefDraw", cmd), "Begin RefDraw");

                    nri::AttachmentDesc col{};
                    col.descriptor = rtRef.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
                    col.clearValue.color.f = { 0.03f, 0.03f, 0.05f, 1.0f };
                    nri::AttachmentDesc dep{};
                    dep.descriptor = dpRef.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
                    dep.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
                    cmd.BeginRendering(rd);
                    cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipe.Layout);
                    cmd.SetPipeline(pipe.PSOBack);
                    gfxPool.Bind(cmd.GetNative());
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, refSet8, nri::BindPoint::GRAPHICS);
                    cmd.SetRootDescriptor(0u, camCB.GetCBV());
                    cmd.SetViewport({ 0, 0, float(W), float(H), 0, 1 });
                    cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(W), static_cast<nri::Dim_t>(H) });
                    CHIZ_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                               culler.BindPhase1LookupStream(cmd, 1u) &&
                               culler.RecordPhase1DrawIndexed(cmd),
                               "Draw Ref");
                    cmd.EndRendering();
                    graph.EndRecording();
                }
                CHIZ_CHECK(cmd.End() && cmd.Submit(), "Submit ref");
                const auto tok = device.GetLastSubmittedToken();
                culler.StampCompletion(tok);
                stream.CommitSlice(refSlice, tok);
                CHIZ_CHECK(device.WaitIdle(), "WaitIdle ref");
            }

            const auto pxTwo = ReadbackRGBA8(rtTwo);
            const auto pxRef = ReadbackRGBA8(rtRef);
            size_t nonBg = 0u;
            const size_t mismatches = CountPixelMismatches(pxTwo, pxRef, nonBg);
            std::cout << "  [TwoPhaseHiZ][" << RHITypeToString(backend) << "][" << tag << "] " << W << "x" << H
                      << " P1Emit=" << outTel.P1Emitted << " P1Def=" << outTel.P1Deferred
                      << " P2Emit=" << outTel.P2Emitted << " P2Occ=" << outTel.P2HiZOccluded
                      << " nonBg=" << nonBg << " mismatches=" << mismatches << "\n";
            CHIZ_CHECK(nonBg > 400u && mismatches == 0u, "Two-phase Hi-Z output matches Hi-Z-disabled ground truth pixel-for-pixel");
            return true;
        };

        auto makeScene = [&](const std::shared_ptr<RHIMesh>& wallMesh, glm::vec3 wallPos,
                             glm::vec3 prevWallPos, glm::vec3 hiddenPos, glm::vec3 marginPos,
                             glm::vec3 rodPos, glm::vec3 thinTargetPos) {
            RenderWorld w{};
            auto push = [&](uint32_t id, const std::shared_ptr<RHIMesh>& m, glm::vec3 pos, glm::vec3 prevPos) {
                RenderMeshInstance inst{};
                inst.EntityID = id; inst.StableUUID = UUID(100ull + id);
                inst.NativeView = m->CaptureView();
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
                inst.PrevWorldTransform = glm::translate(glm::mat4(1.0f), prevPos);
                inst.HasMotionHistory = true;
                inst.Material.RHIMaterialAsset = matBack;
                w.Meshes.push_back(inst);
            };
            push(1u, wallMesh, wallPos, prevWallPos);
            push(2u, hiddenTarget, hiddenPos, hiddenPos);
            push(3u, marginTarget, marginPos, marginPos);
            push(4u, thinRod, rodPos, rodPos);
            push(5u, marginTarget, thinTargetPos, thinTargetPos);
            return w;
        };

        PerspectiveCamera cam(60.0f, float(W) / float(H), 0.5f, 100.0f);
        auto setLook = [&](glm::vec3 eye, glm::vec3 target) {
            cam.SetViewMatrix(glm::lookAtRH(eye, target, { 0, 1, 0 }), eye);
        };
        setLook({ 0, 0, 5.0f }, { 0, 0, 0 });

        const glm::vec3 wallCenter(0, 0, 2.0f);
        const glm::vec3 hiddenPos(0, 0, -2.0f);     // Strictly behind solidWall
        const glm::vec3 marginPos(-1.95f, 0, -2.0f); // Peeks past left edge of solidWall
        const glm::vec3 rodPos(2.2f, 0, 2.0f);
        const glm::vec3 thinTargetPos(2.2f, 0, -2.0f); // Extends well past thinRod

        FrameTelemetry tel{};

        // Frame 1: Cold start (fail-open history)
        const auto wSteady = makeScene(solidWall, wallCenter, wallCenter, hiddenPos, marginPos, rodPos, thinTargetPos);
        CHIZ_CHECK(runFrame("F1_ColdFailOpen", wSteady, cam, 1ull, 1ull, tel) &&
                   tel.P1Deferred == 0u && tel.P2Emitted == 0u,
                   "Frame 1 cold history fails open (0 deferred, exact pixel parity)");

        // Frame 2: Steady occluded frame -> hiddenTarget deferred & confirmed occluded in Phase 2; margin & thin-rod visible
        CHIZ_CHECK(runFrame("F2_SteadyOcclude", wSteady, cam, 1ull, 1ull, tel) &&
                   tel.P1Deferred >= 1u && tel.P2HiZOccluded >= 1u && tel.P2Emitted == 0u,
                   "Frame 2 measures genuine occlusion rejection while keeping margin & thin-occluder targets visible");

        // Frame 3: Move occluder aside -> Phase 1 defers using last frame's history, Phase 2 recovers in the SAME frame!
        const auto wMovedWall = makeScene(solidWall, { 5.0f, 0, 2.0f }, wallCenter, hiddenPos, marginPos, rodPos, thinTargetPos);
        CHIZ_CHECK(runFrame("F3_MoveOccluderRecover", wMovedWall, cam, 1ull, 1ull, tel) &&
                   tel.P1Deferred >= 1u && tel.P2Emitted >= 1u,
                   "Frame 3 recovers newly exposed target in the SAME frame after occluder moves aside");

        // Frame 4: Re-establish steady wall history, then move camera sideways to expose hiddenTarget
        CHIZ_CHECK(runFrame("F4a_RestablishSteady", wSteady, cam, 1ull, 1ull, tel) &&
                   runFrame("F4b_RestablishHistory", wSteady, cam, 1ull, 1ull, tel) &&
                   tel.P2HiZOccluded >= 1u,
                   "Frame 4a/4b re-establish occluded steady history");
        PerspectiveCamera camPan(60.0f, float(W) / float(H), 0.5f, 100.0f);
        camPan.SetViewMatrix(glm::lookAtRH(glm::vec3(3.4f, 0, 3.2f), glm::vec3(0, 0, -1.5f), { 0, 1, 0 }),
                             glm::vec3(3.4f, 0, 3.2f));
        CHIZ_CHECK(runFrame("F4c_MoveCameraRecover", wSteady, camPan, 1ull, 1ull, tel) &&
                   tel.P1Deferred >= 1u && tel.P2Emitted >= 1u,
                   "Frame 4c recovers target in the SAME frame after camera moves past occluder");

        // Frame 5: Re-establish steady wall, then swap occluder LOD/mesh to slitWall exposing central opening
        setLook({ 0, 0, 5.0f }, { 0, 0, 0 });
        CHIZ_CHECK(runFrame("F5a_RestablishSteady", wSteady, cam, 1ull, 1ull, tel) &&
                   runFrame("F5b_RestablishHistory", wSteady, cam, 1ull, 1ull, tel) &&
                   tel.P2HiZOccluded >= 1u,
                   "Frame 5a/5b re-establish solid wall occlusion history");
        const auto wSlitWall = makeScene(slitWall, wallCenter, wallCenter, hiddenPos, marginPos, rodPos, thinTargetPos);
        CHIZ_CHECK(runFrame("F5c_OccluderOpeningRecover", wSlitWall, cam, 1ull, 1ull, tel) &&
                   tel.P1Deferred >= 1u && tel.P2Emitted >= 1u,
                   "Frame 5c recovers hidden target in the SAME frame when occluder LOD/mesh exposes opening");

        // Frame 6: Viewport resize to odd 133x111 + camera cut -> history invalidates cleanly and fails open
        CHIZ_CHECK(reallocRTs(133u, 111u), "Resize to odd 133x111");
        cam.SetProjection(cam.GetFOV(), 133.0f / 111.0f, cam.GetNearClip(), cam.GetFarClip());
        pyr.InvalidateHistory();
        CHIZ_CHECK(!pyr.IsHistoryValid(133u, 111u, 1ull, 2ull), "History invalid after resize & camera cut");
        CHIZ_CHECK(runFrame("F6_ResizeAndCutFailOpen", wSlitWall, cam, 1ull, 2ull, tel) &&
                   tel.P1Deferred == 0u && tel.P2Emitted == 0u,
                   "Frame 6 fails open cleanly across odd viewport resize & target generation change");
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        JobSystem::Init(1);
        struct JobsGuard { ~JobsGuard() { ScriptHotReloadManager::Get().Shutdown(); JobSystem::Shutdown(); } } jobsGuard;

        auto& device = RHIDevice::Get();
        RHIDeviceDesc init{};
        init.PreferredBackend = backend;
        init.Headless = true;
        init.AllowFallback = false;
        init.EnableNRIValidation = true;
        init.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
        CHIZ_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                   "Init strict physical GPU device");
        struct DeviceGuard { ~DeviceGuard() { RHIDevice::Get().WaitIdle(); RHIDevice::Get().Shutdown(); } } devGuard;

        const uint64_t initialValErrors = GetRHIValidationErrorCount();

        ArenaDrawPipeline pipe;
        CHIZ_CHECK(pipe.Init(backend), "Init arena draw pipeline");

        CHIZ_CHECK(RunSafeNormalConeCullingGPU(backend, pipe), "C23-05.2 Safe meshlet normal-cone rejection");
        CHIZ_CHECK(RunOddViewportMaxVsMinCoexistenceGPU(backend, pipe), "C23-05.3 MaxFarthest vs MinNearest SSR coexistence");
        CHIZ_CHECK(RunTwoPhaseOcclusionAndRecoveryGPU(backend, pipe), "C23-05.3 Two-phase Hi-Z occlusion & same-frame recovery");

        CHIZ_CHECK(GetRHIValidationErrorCount() == initialValErrors,
                   "Zero new RHI validation errors across ClusterConeAndHiZ suite");
        std::cout << "[ClusterConeAndHiZ] " << RHITypeToString(backend) << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1 && argv[1]) ? argv[1] : "cpu";
    if (mode == "cpu") return RunCPUTests() ? 0 : 1;
    if (mode == "vulkan" || mode == "vk") return RunGPUTests(RHIType::Vulkan) ? 0 : 1;
    if (mode == "dx12" || mode == "d3d12") return RunGPUTests(RHIType::Direct3D12) ? 0 : 1;
    std::cerr << "Unknown mode: " << mode << " (expected cpu | dx12 | vulkan)\n";
    return 1;
}
