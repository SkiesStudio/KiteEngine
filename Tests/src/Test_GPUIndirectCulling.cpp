#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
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
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#define IND_CULL_CHECK(cond, msg)                                                              \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    std::string LoadShaderText(const char* filename) {
        const std::filesystem::path full = std::filesystem::path(KITE_SHADER_DIR) / filename;
        std::ifstream ifs(full);
        if (!ifs) return {};
        std::ostringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    }

    template <typename T>
    bool ReadbackBuffer(RHIBuffer& src, std::vector<T>& out) {
        auto& device = RHIDevice::Get();
        const uint64_t bytes = src.GetSize();
        if (bytes == 0 || (bytes % sizeof(T)) != 0) return false;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bytes;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "GPUCullReadback";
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
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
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
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * rawRow, mapped + static_cast<size_t>(y) * rowPitch, rawRow);
        }
        rb.Unmap();
        return out;
    }

    RHIMeshLODLevelInput MakeGridPlateLODLevel(uint32_t gridN,
                                                float halfWidth,
                                                const glm::vec4& color,
                                                float relErr,
                                                float objErr) {
        RHIMeshLODLevelInput lvl{};
        lvl.RelativeError = relErr;
        lvl.ObjectSpaceError = objErr;
        const uint32_t n = std::max(1u, gridN);
        lvl.Vertices.reserve(static_cast<size_t>(n + 1u) * (n + 1u));
        for (uint32_t y = 0u; y <= n; ++y) {
            const float fy = static_cast<float>(y) / static_cast<float>(n);
            for (uint32_t x = 0u; x <= n; ++x) {
                const float fx = static_cast<float>(x) / static_cast<float>(n);
                RHIVertex3D v{};
                v.Position = { -halfWidth + 2.0f * halfWidth * fx, -halfWidth + 2.0f * halfWidth * fy, 0.0f };
                v.Normal = { 0.0f, 0.0f, 1.0f };
                v.Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
                v.TexCoord = { fx, fy };
                v.Color = color;
                lvl.Vertices.push_back(v);
            }
        }
        for (uint32_t y = 0u; y < n; ++y) {
            for (uint32_t x = 0u; x < n; ++x) {
                const uint32_t i00 = y * (n + 1u) + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = (y + 1u) * (n + 1u) + x;
                const uint32_t i11 = i01 + 1u;
                lvl.Indices.push_back(i00); lvl.Indices.push_back(i10); lvl.Indices.push_back(i11);
                lvl.Indices.push_back(i00); lvl.Indices.push_back(i11); lvl.Indices.push_back(i01);
            }
        }
        return lvl;
    }

    std::shared_ptr<RHIMesh> MakeMultiLODPlateMesh(const glm::vec4& color, float halfWidth, const char* name) {
        auto mesh = std::make_shared<RHIMesh>();
        std::vector<RHIMeshLODLevelInput> levels;
        levels.push_back(MakeGridPlateLODLevel(16u, halfWidth, color, 0.0f, 0.0f));
        levels.push_back(MakeGridPlateLODLevel(8u,  halfWidth, color, 0.004f, 0.004f * halfWidth));
        levels.push_back(MakeGridPlateLODLevel(4u,  halfWidth, color, 0.015f, 0.015f * halfWidth));
        levels.push_back(MakeGridPlateLODLevel(1u,  halfWidth, color, 0.04f,  0.04f * halfWidth));
        if (!mesh->InitWithLODs(levels, name)) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIViewTargets> MakeViewTargets(const RHIDevice& device,
                                                    const SceneRenderSettings& reqSettings,
                                                    uint32_t width,
                                                    uint32_t height) {
        const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(
            backendPolicy.ResolveSettings(reqSettings), false, true, nullptr);
        ViewTargetContract::ViewTargetPolicyInput ti{};
        ti.Width = width;
        ti.Height = height;
        ti.ColorFormat = RHITextureFormat::RGBA8_UNORM;
        ti.DepthFormat = RHITextureFormat::D32_FLOAT;
        ti.EnableDepth = true;
        ti.OwnPrimary = false;
        ti.IsSubCapture = false;
        ti.WantsSubsurface = false;
        const RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, ti);
        auto vt = std::make_shared<RHIViewTargets>();
        if (!vt->Configure(desc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) return nullptr;
        return vt;
    }

    bool RunCPUTests() {
        static_assert(sizeof(GPUCullViewDesc) == 256);

        PerspectiveCamera cam(60.0f, 1.0f, 0.5f, 200.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f));
        const glm::mat4 projZO = cam.GetProjectionMatrixZO();
        const LODSelectionPolicy policy{};

        std::vector<GPUInstanceData> instances(4);
        std::vector<GPUGeometryLODRecord> lodRecs(4);
        auto fillInst = [&](size_t idx, glm::vec3 pos, float scale, uint32_t bucket) {
            const glm::mat4 m = glm::translate(glm::mat4(1.0f), pos) * glm::scale(glm::mat4(1.0f), glm::vec3(scale));
            PackMatrixColumns(m, instances[idx].WorldCol0, instances[idx].WorldCol1, instances[idx].WorldCol2, instances[idx].WorldCol3);
            const auto sph = ComputeConservativeWorldSphere(glm::vec3(-0.5f), glm::vec3(0.5f), m);
            instances[idx].WorldBoundsSphere = glm::vec4(sph.Center, sph.Radius);
            instances[idx].LocalBoundsMinAndScale = glm::vec4(-0.5f, -0.5f, -0.5f, sph.MaxAxisScale);
            instances[idx].LocalBoundsMaxAndPad = glm::vec4(0.5f, 0.5f, 0.5f, 0.0f);
            instances[idx].MaterialAndFlags = glm::uvec4(
                0u,
                PackLODSurfaceCull(4u, 0u, SurfaceType::Opaque, CullMode::Back),
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                bucket);
            for (uint32_t l = 0; l < 4; ++l) {
                lodRecs[idx].LODSlices[l] = glm::uvec4(100u * static_cast<uint32_t>(idx + 1) + l * 6u,
                                                       96u >> (l * 1u),
                                                       10u * static_cast<uint32_t>(idx + 1) + l * 4u,
                                                       0u);
            }
        };

        fillInst(0, {  0.0f, 0.0f,  -4.0f }, 1.0f, kGPUPipelineBucketOpaqueCullBack); // Close -> LOD0
        fillInst(1, {  0.0f, 0.0f, -80.0f }, 1.0f, kGPUPipelineBucketOpaqueCullBack); // Far -> coarse LOD (>0)
        fillInst(2, { 90.0f, 0.0f, -20.0f }, 1.0f, kGPUPipelineBucketOpaqueCullBack); // Outside frustum -> culled
        fillInst(3, {  1.0f, 0.0f, -10.0f }, 1.0f, kGPUPipelineBucketOpaqueCullNone); // Different bucket

        const auto viewNormal = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 1024u, 1024u, policy,
            0u, 4u, 0u, 4u, 0u, 0u, 1u, 0u, kGPUPipelineBucketOpaqueCullBack);
        const auto viewEmpty = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 1024u, 1024u, policy,
            0u, 4u, 0u, 4u, 0u, 0u, 1u, 0u, kGPUPipelineBucketOpaqueCullFront);
        const auto viewOverflow = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 1024u, 1024u, policy,
            0u, 4u, 0u, 1u, 0u, 0u, 1u, 0u, kGPUPipelineBucketWildcard);

        const std::array<GPUCullViewDesc, 3> views = { viewNormal, viewEmpty, viewOverflow };
        const auto ref1 = GPUIndirectCuller::EvaluateReferenceCPU(instances, lodRecs, views);
        const auto ref2 = GPUIndirectCuller::EvaluateReferenceCPU(instances, lodRecs, views);
        IND_CULL_CHECK(ref1.size() == 3u && ref2.size() == 3u, "Reference output count matches views");
        IND_CULL_CHECK(ref1[0].EmittedCount == 2u && ref1[0].TotalVisibleCount == 2u && !ref1[0].Overflowed,
                       "Bucket & frustum cull keep 2 visible CullBack instances");
        IND_CULL_CHECK(ref1[0].SelectedLODs[0] == 0u && ref1[0].SelectedLODs[1] > 0u,
                       "Near instance gets LOD0 and far instance gets coarser discrete LOD");
        IND_CULL_CHECK(ref1[0].Commands[0].baseVertex == 10 && ref1[0].Commands[0].baseIndex == 100 &&
                       ref1[0].InstanceIndices[0] == 0u && ref1[0].InstanceIndices[1] == 1u,
                       "Emitted indirect commands preserve nonzero arena offsets and instance indices");
        IND_CULL_CHECK(ref1[1].EmittedCount == 0u && ref1[1].TotalVisibleCount == 0u,
                       "Empty bucket view emits 0 commands");
        IND_CULL_CHECK(ref1[2].EmittedCount == 1u && ref1[2].TotalVisibleCount == 3u && ref1[2].Overflowed,
                       "Overflow clamps EmittedCount to capacity while reporting TotalVisibleCount");
        IND_CULL_CHECK(ref1[0].InstanceIndices == ref2[0].InstanceIndices &&
                       ref1[0].SelectedLODs == ref2[0].SelectedLODs,
                       "CPU reference evaluation is strictly deterministic");

        std::cout << "[GPUIndirectCulling] CPU PASS\n";
        return true;
    }

    bool RunParityTest(RHIType backend, RHIIndirectCountMode countMode) {
        auto& device = RHIDevice::Get();

        // Populate UnifiedGeometryArena with an initial dummy raw block so MeshA/MeshB get nonzero BaseVertex & BaseIndex.
        UnifiedGeometryArena arena;
        IND_CULL_CHECK(arena.Init({ 64ull * 1024ull, 4ull * 1024ull * 1024ull, "CullParityArena" }), "Init UnifiedGeometryArena");
        const std::vector<uint32_t> padData(256u, 0x12345678u);
        uint64_t padOff = 0ull;
        IND_CULL_CHECK(arena.SuballocateAndUploadRaw(padData.data(), padData.size() * sizeof(uint32_t), padOff, nullptr),
                       "Pad arena start for nonzero BaseVertex/BaseIndex");

        auto meshA = MakeMultiLODPlateMesh({ 0.9f, 0.25f, 0.2f, 1.0f }, 0.8f, "PlateA");
        auto meshB = MakeMultiLODPlateMesh({ 0.2f, 0.85f, 0.35f, 1.0f }, 0.6f, "PlateB");
        IND_CULL_CHECK(meshA && meshB, "Create two multi-LOD plate meshes");

        RHIMaterialDesc matBackDesc{};
        matBackDesc.CullMode = CullMode::Back;
        matBackDesc.SurfaceType = SurfaceType::Opaque;
        RHIMaterialDesc matNoneDesc{};
        matNoneDesc.CullMode = CullMode::None;
        matNoneDesc.SurfaceType = SurfaceType::Opaque;
        auto matBack = std::make_shared<RHIMaterial>(matBackDesc);
        auto matNone = std::make_shared<RHIMaterial>(matNoneDesc);

        PerspectiveCamera cam(60.0f, 1.0f, 0.5f, 300.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f));
        const glm::mat4 projZO = cam.GetProjectionMatrixZO();
        LODSelectionPolicy lodPolicy{};

        RenderWorld world{};
        auto addInst = [&](uint32_t id, const std::shared_ptr<RHIMesh>& m, const std::shared_ptr<RHIMaterial>& mat, glm::vec3 pos, float s = 1.0f) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = UUID(1000ull + id);
            inst.NativeView = m->CaptureView();
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos) * glm::scale(glm::mat4(1.0f), glm::vec3(s));
            inst.PrevWorldTransform = inst.WorldTransform;
            inst.Material.RHIMaterialAsset = mat;
            world.Meshes.push_back(inst);
        };
        addInst(1u, meshA, matBack, { -0.35f,  0.20f,  -2.5f }); // Visible LOD0 (CullBack)
        addInst(2u, meshB, matBack, {  0.65f, -0.20f, -65.0f }); // Visible coarser LOD (CullBack)
        addInst(3u, meshA, matBack, { 80.0f,   0.0f,  -15.0f }); // Outside frustum
        addInst(4u, meshB, matBack, {  1.50f,  1.20f, -18.0f }); // Visible mid LOD (CullBack)
        addInst(5u, meshA, matNone, { -1.20f, -1.00f, -12.0f }); // Different bucket (CullNone)
        addInst(6u, meshB, matBack, {  0.0f,   0.0f,  -45.0f }); // Visible coarser LOD (CullBack)

        GPUInstanceStream stream;
        IND_CULL_CHECK(stream.Init({ 32u, 3u, 6u, false, "ParityStream" }), "Init GPUInstanceStream");
        const auto slice = stream.BeginUploadSlice(world, &arena, nullptr, nullptr);
        IND_CULL_CHECK(slice.Valid && slice.InstanceCount == 6u, "Upload 6 instances to stream & arena");

        // Prepare matching CPU instance + LODRecord tables to drive EvaluateReferenceCPU
        std::vector<GPUInstanceData> cpuInstances(world.Meshes.size());
        std::vector<GPUGeometryLODRecord> cpuLODRecs(world.Meshes.size());
        for (size_t i = 0; i < world.Meshes.size(); ++i) {
            const auto& mi = world.Meshes[i];
            const ArenaGeometryHandle geo = arena.AdmitMeshView(mi.NativeView);
            IND_CULL_CHECK(geo.Valid && geo.BaseVertex > 0 && geo.BaseIndex > 0u, "Admitted mesh has nonzero BaseVertex & BaseIndex");
            PackMatrixColumns(mi.WorldTransform, cpuInstances[i].WorldCol0, cpuInstances[i].WorldCol1, cpuInstances[i].WorldCol2, cpuInstances[i].WorldCol3);
            cpuInstances[i].PrevWorldCol0 = cpuInstances[i].WorldCol0;
            cpuInstances[i].PrevWorldCol1 = cpuInstances[i].WorldCol1;
            cpuInstances[i].PrevWorldCol2 = cpuInstances[i].WorldCol2;
            cpuInstances[i].PrevWorldCol3 = cpuInstances[i].WorldCol3;
            const auto sph = ComputeConservativeWorldSphere(mi.NativeView->GetBoundingMin(), mi.NativeView->GetBoundingMax(), mi.WorldTransform);
            cpuInstances[i].WorldBoundsSphere = glm::vec4(sph.Center, sph.Radius);
            cpuInstances[i].LocalBoundsMinAndScale = glm::vec4(mi.NativeView->GetBoundingMin(), sph.MaxAxisScale);
            cpuInstances[i].LocalBoundsMaxAndPad = glm::vec4(mi.NativeView->GetBoundingMax(), 0.0f);
            const auto surf = mi.Material.RHIMaterialAsset->GetSurfaceType();
            const auto cull = mi.Material.RHIMaterialAsset->GetDesc().CullMode;
            const uint32_t cullIdx = (cull == CullMode::Back) ? 1u : ((cull == CullMode::Front) ? 2u : 0u);
            cpuInstances[i].MaterialAndFlags = glm::uvec4(
                0u,
                PackLODSurfaceCull(static_cast<uint8_t>(mi.NativeView->GetLODCount()), 0u, surf, cull),
                kGPUInstanceFlagVisible | kGPUInstanceFlagCastsShadows | kGPUInstanceFlagArenaResident,
                cullIdx);
            cpuInstances[i].ArenaOffsets.w = static_cast<uint32_t>(geo.LODRecordByteOffset);
            const auto& slices = mi.NativeView->GetLODSlices();
            for (uint32_t l = 0; l < slices.size() && l < 4u; ++l) {
                const float err = slices[l].ObjectSpaceError > 0.0f ? slices[l].ObjectSpaceError : -slices[l].RelativeError;
                uint32_t errBits = 0u;
                std::memcpy(&errBits, &err, sizeof(errBits));
                cpuLODRecs[i].LODSlices[l] = glm::uvec4(
                    geo.BaseIndex + slices[l].IndexOffset,
                    slices[l].IndexCount,
                    static_cast<uint32_t>(geo.BaseVertex + static_cast<int32_t>(slices[l].VertexOffset)),
                    errBits);
            }
        }

        GPUIndirectCuller culler;
        IND_CULL_CHECK(culler.Init({ 64u, 8u, 64u, countMode, 3u, "ParityCuller" }), "Init GPUIndirectCuller");
        IND_CULL_CHECK(countMode == RHIIndirectCountMode::FixedCount
                           ? !culler.UsesHardwareCountBuffer()
                           : culler.UsesHardwareCountBuffer(),
                       "Resolved indirect count mode matches request");

        // Exercise nonzero argOffset (argBase=5), nonzero countSlot (2..7), empty output (view 1), and overflow (view 2 cap=2).
        const GPUCullViewDesc vBack = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 128u, 128u, lodPolicy,
            0u, 6u, 5u, 10u, 5u, 2u, 3u, 0u, kGPUPipelineBucketOpaqueCullBack);
        const GPUCullViewDesc vEmpty = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 128u, 128u, lodPolicy,
            0u, 6u, 15u, 4u, 15u, 4u, 5u, 6u, kGPUPipelineBucketOpaqueCullFront);
        const GPUCullViewDesc vOverflow = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 128u, 128u, lodPolicy,
            0u, 6u, 20u, 2u, 20u, 6u, 7u, 12u, kGPUPipelineBucketWildcard);

        const std::array<GPUCullViewDesc, 3> views = { vBack, vEmpty, vOverflow };
        IND_CULL_CHECK(culler.Prepare(slice, arena, views), "Prepare parity GPUIndirectCuller");

        RHICommandBuffer cmd;
        IND_CULL_CHECK(cmd.Init() && cmd.Begin(), "Begin cull parity command buffer");
        {
            RenderGraph graph;
            graph.AddPass("GPUCullParity", {});
            IND_CULL_CHECK(culler.DeclareCullPass(graph, "GPUCullParity"), "Declare cull pass resources");
            IND_CULL_CHECK(graph.Compile(true) && graph.BeginPass("GPUCullParity", cmd), "Compile & begin GPUCullParity");
            IND_CULL_CHECK(culler.RecordCull(cmd), "Record compute cull passes");
            graph.EndRecording();
        }
        IND_CULL_CHECK(cmd.End() && cmd.Submit(), "Submit compute cull parity");
        const RHICompletionToken tok = device.GetLastSubmittedToken();
        culler.StampCompletion(tok);
        stream.CommitSlice(slice, tok);
        IND_CULL_CHECK(device.WaitIdle(), "WaitIdle after compute cull parity");

        std::vector<nri::DrawIndexedDesc> gpuArgs;
        std::vector<uint32_t> gpuCounts;
        std::vector<uint32_t> gpuLookup;
        IND_CULL_CHECK(ReadbackBuffer(*const_cast<RHIBuffer*>(culler.GetActiveArgumentBuffer()), gpuArgs), "Readback ArgumentBuffer");
        IND_CULL_CHECK(ReadbackBuffer(*const_cast<RHIBuffer*>(culler.GetActiveCountBuffer()), gpuCounts), "Readback CountBuffer");
        IND_CULL_CHECK(ReadbackBuffer(*const_cast<RHIBuffer*>(culler.GetActiveInstanceLookupBuffer()), gpuLookup), "Readback InstanceLookupBuffer");

        const auto cpuRef = GPUIndirectCuller::EvaluateReferenceCPU(cpuInstances, cpuLODRecs, views);
        IND_CULL_CHECK(cpuRef[0].EmittedCount == 4u && cpuRef[0].SelectedLODs[0] == 0u && cpuRef[0].SelectedLODs[1] > 0u,
                       "CPU ref selects LOD0 for near and coarser LOD for far");
        IND_CULL_CHECK(gpuCounts[2] == cpuRef[0].EmittedCount && gpuCounts[3] == cpuRef[0].TotalVisibleCount,
                       "GPU CountBuffer matches CPU ref for nonzero offset camera bucket view");
        IND_CULL_CHECK(gpuCounts[4] == 0u && gpuCounts[5] == 0u, "Empty output view writes 0 count");
        IND_CULL_CHECK(gpuCounts[6] == 2u && gpuCounts[7] == 5u,
                       "Overflow clamps emitted count to 2 while preserving TotalVisibleCount=5");

        for (uint32_t i = 0; i < cpuRef[0].EmittedCount; ++i) {
            const auto& g = gpuArgs[5u + i];
            const auto& r = cpuRef[0].Commands[i];
            IND_CULL_CHECK(g.indexNum == r.indexNum && g.instanceNum == r.instanceNum &&
                           g.baseIndex == r.baseIndex && g.baseVertex == r.baseVertex &&
                           g.baseInstance == r.baseInstance && gpuLookup[5u + i] == cpuRef[0].InstanceIndices[i],
                           "GPU emitted DrawIndexedDesc & InstanceLookup match CPU reference bit-for-bit");
        }
        // Canary untouched past overflow range (arg index 22 is untouched)
        IND_CULL_CHECK(gpuArgs[22].indexNum == 0u && gpuArgs[22].instanceNum == 0u,
                       "Overflow does not clobber adjacent indirect buffer slots");
        if (countMode == RHIIndirectCountMode::FixedCount) {
            for (uint32_t i = cpuRef[0].EmittedCount; i < 10u; ++i) {
                IND_CULL_CHECK(gpuArgs[5u + i].indexNum == 0u && gpuArgs[5u + i].instanceNum == 0u,
                               "FixedCount zeroes trailing unused argument slots");
            }
        }

        // Single-arena multi-draw indirect render pixel parity vs direct CPU reference
        const std::string shaderSrc = LoadShaderText("GPUArenaIndirectDraw.hlsl");
        IND_CULL_CHECK(!shaderSrc.empty(), "Load GPUArenaIndirectDraw.hlsl");
        auto& compiler = RHIShaderCompiler::Get();
        IND_CULL_CHECK(compiler.Init(), "Init RHIShaderCompiler");
        const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        RHIShaderCompileDesc vsd{}, psd{};
        vsd.Source = shaderSrc; vsd.EntryPoint = "VSMain"; vsd.Stage = RHIShaderStage::Vertex;
        vsd.Format = fmt; vsd.ShaderModel = "6_0"; vsd.HLSLVersion = "2021"; vsd.IncludeDirs = { KITE_SHADER_DIR };
        psd.Source = shaderSrc; psd.EntryPoint = "PSMain"; psd.Stage = RHIShaderStage::Fragment;
        psd.Format = fmt; psd.ShaderModel = "6_0"; psd.HLSLVersion = "2021"; psd.IncludeDirs = { KITE_SHADER_DIR };
        const auto vsRes = compiler.Compile(vsd);
        const auto psRes = compiler.Compile(psd);
        IND_CULL_CHECK(vsRes.Success && psRes.Success, "Compile GPUArenaIndirectDraw shaders");

        RHIPipelineLayout gfxLayout;
        {
            nri::RootDescriptorDesc camRoot{ 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER };
            nri::DescriptorRangeDesc space8Rng{ 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER };
            nri::DescriptorSetDesc set8{ 8u, &space8Rng, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &camRoot;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &set8;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            IND_CULL_CHECK(gfxLayout.Init(pl), "Init GPUArenaIndirectDraw graphics layout");
        }
        RHIGraphicsPipelineDesc gDesc{};
        gDesc.Layout = &gfxLayout;
        gDesc.Shaders = { vsRes.Bytecode, psRes.Bytecode };
        gDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        gDesc.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
        gDesc.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
        gDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gDesc.Rasterizer.FrontCounterClockwise = true;
        gDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
        gDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
        nri::Pipeline* gfxPSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gDesc);
        IND_CULL_CHECK(gfxPSO != nullptr, "Create GPUArenaIndirectDraw PSO");

        struct alignas(256) CamCBData {
            glm::mat4 ViewProjection{ 1.0f };
            glm::vec4 CameraPos{ 0.0f };
            glm::vec4 Pad[11]{};
        } camCBData{};
        camCBData.ViewProjection = projZO * cam.GetViewMatrix();
        camCBData.CameraPos = glm::vec4(cam.GetPosition(), 1.0f);
        RHIBuffer camCB;
        IND_CULL_CHECK(camCB.Init(RHIBufferDesc::Constant(sizeof(CamCBData), RHIMemoryLocation::HostUpload, "ParityCamCB"), &camCBData),
                       "Init parity Camera CBV");

        // Build lookup buffer containing exact CPU instance indices for direct reference draws
        std::vector<uint32_t> directLookupData(6u);
        for (uint32_t i = 0; i < 6u; ++i) directLookupData[i] = i;
        RHIBuffer directLookupBuf;
        IND_CULL_CHECK(directLookupBuf.Init(RHIBufferDesc::Vertex(6u * sizeof(uint32_t), RHIMemoryLocation::Device, "DirectLookup"),
                                            directLookupData.data()),
                       "Init CPU direct lookup buffer");

        RHITexture rtInd, depthInd, rtDirect, depthDirect;
        IND_CULL_CHECK(rtInd.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "IndirectParityRT")) &&
                       depthInd.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "IndirectParityDepth")) &&
                       rtDirect.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "DirectParityRT")) &&
                       depthDirect.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "DirectParityDepth")),
                       "Init parity render targets");

        // Benchmark & render 128 indirect vs 128 direct instances in UnifiedGeometryArena
        RenderWorld benchWorld{};
        for (uint32_t i = 0; i < 128u; ++i) {
            const auto& m = (i % 2u == 0u) ? meshA : meshB;
            const auto mat = (i % 3u == 0u) ? matNone : matBack;
            const float x = (static_cast<float>(i % 8u) - 3.5f) * 0.45f;
            const float y = (static_cast<float>((i / 8u) % 4u) - 1.5f) * 0.45f;
            const float z = -4.0f - static_cast<float>(i / 16u) * 8.0f;
            RenderMeshInstance inst{};
            inst.EntityID = 100u + i;
            inst.StableUUID = UUID(2000ull + i);
            inst.NativeView = m->CaptureView();
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), { x, y, z });
            inst.PrevWorldTransform = inst.WorldTransform;
            inst.Material.RHIMaterialAsset = mat;
            benchWorld.Meshes.push_back(inst);
        }
        const auto benchSlice = stream.BeginUploadSlice(benchWorld, &arena, nullptr, nullptr);
        IND_CULL_CHECK(benchSlice.Valid && benchSlice.InstanceCount == 128u, "Upload 128 bench instances");

        std::vector<GPUInstanceData> benchCPUInst(128u);
        std::vector<GPUGeometryLODRecord> benchCPULOD(128u);
        for (size_t i = 0; i < 128u; ++i) {
            const auto& mi = benchWorld.Meshes[i];
            const ArenaGeometryHandle geo = arena.AdmitMeshView(mi.NativeView);
            PackMatrixColumns(mi.WorldTransform, benchCPUInst[i].WorldCol0, benchCPUInst[i].WorldCol1, benchCPUInst[i].WorldCol2, benchCPUInst[i].WorldCol3);
            const auto sph = ComputeConservativeWorldSphere(mi.NativeView->GetBoundingMin(), mi.NativeView->GetBoundingMax(), mi.WorldTransform);
            benchCPUInst[i].WorldBoundsSphere = glm::vec4(sph.Center, sph.Radius);
            benchCPUInst[i].LocalBoundsMinAndScale = glm::vec4(mi.NativeView->GetBoundingMin(), sph.MaxAxisScale);
            benchCPUInst[i].LocalBoundsMaxAndPad = glm::vec4(mi.NativeView->GetBoundingMax(), 0.0f);
            benchCPUInst[i].MaterialAndFlags = glm::uvec4(
                0u,
                PackLODSurfaceCull(static_cast<uint8_t>(mi.NativeView->GetLODCount()), 0u, SurfaceType::Opaque, mi.Material.RHIMaterialAsset->GetDesc().CullMode),
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                (mi.Material.RHIMaterialAsset->GetDesc().CullMode == CullMode::Back) ? 1u : 0u);
            const auto& slices = mi.NativeView->GetLODSlices();
            for (uint32_t l = 0; l < slices.size() && l < 4u; ++l) {
                const float err = slices[l].ObjectSpaceError > 0.0f ? slices[l].ObjectSpaceError : -slices[l].RelativeError;
                uint32_t eb = 0u; std::memcpy(&eb, &err, sizeof(eb));
                benchCPULOD[i].LODSlices[l] = glm::uvec4(geo.BaseIndex + slices[l].IndexOffset, slices[l].IndexCount,
                                                         static_cast<uint32_t>(geo.BaseVertex + static_cast<int32_t>(slices[l].VertexOffset)), eb);
            }
        }
        std::vector<uint32_t> benchLookupIdx(128u);
        for (uint32_t i = 0; i < 128u; ++i) benchLookupIdx[i] = i;
        RHIBuffer benchDirectLookup;
        IND_CULL_CHECK(benchDirectLookup.Init(RHIBufferDesc::Vertex(128u * sizeof(uint32_t), RHIMemoryLocation::Device, "BenchDirectLookup"),
                                              benchLookupIdx.data()),
                       "Init 128 direct lookup buffer");

        GPUIndirectCuller benchCuller;
        IND_CULL_CHECK(benchCuller.Init({ 256u, 2u, 256u, countMode, 3u, "BenchCuller" }), "Init bench culler");
        const auto benchView = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 128u, 128u, lodPolicy,
            0u, 128u, 0u, 128u, 0u, 0u, 1u, 0u, kGPUPipelineBucketWildcard);
        IND_CULL_CHECK(benchCuller.Prepare(benchSlice, arena, std::span<const GPUCullViewDesc>(&benchView, 1u)), "Prepare bench culler");

        RHIDescriptorPool gfxPool;
        IND_CULL_CHECK(gfxPool.Init(), "Init graphics pool");
        nri::DescriptorSet* gfxSet8 = gfxPool.AllocateDescriptorSet(gfxLayout, 0u);
        IND_CULL_CHECK(gfxSet8 && gfxPool.UpdateStructuredBuffer(gfxSet8, 0u, 0u, benchSlice.Buffer->GetSRV()),
                       "Bind bench instance SRV to space8");

        const auto tInd0 = std::chrono::high_resolution_clock::now();
        IND_CULL_CHECK(cmd.Reset() && cmd.Begin(), "Begin indirect render cmd");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("IndirectParityRT", rtInd.GetNative(), false);
            const auto dRes = graph.Import("IndirectParityDepth", depthInd.GetNative(), false);
            graph.AddPass("BenchCull", {});
            IND_CULL_CHECK(benchCuller.DeclareCullPass(graph, "BenchCull"), "Declare BenchCull");
            graph.AddPass("BenchIndirectDraw", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            IND_CULL_CHECK(benchCuller.DeclareDrawPassReads(graph, "BenchIndirectDraw") &&
                           graph.DeclareRead("BenchIndirectDraw", camCB.GetCBV()),
                           "Declare BenchIndirectDraw reads");
            IND_CULL_CHECK(graph.Compile(true) && graph.BeginPass("BenchCull", cmd), "Begin BenchCull");
            IND_CULL_CHECK(benchCuller.RecordCull(cmd), "Record BenchCull");
            IND_CULL_CHECK(graph.BeginPass("BenchIndirectDraw", cmd), "Begin BenchIndirectDraw");

            nri::AttachmentDesc col{};
            col.descriptor = rtInd.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0.05f, 0.05f, 0.08f, 1.0f };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthInd.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, gfxSet8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 128u, 128u });
            IND_CULL_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                           benchCuller.BindInstanceLookupVertexStream(cmd, 1u) &&
                           benchCuller.RecordDrawIndexed(cmd, 0u),
                           "Execute single-arena indirect draw batch");
            cmd.EndRendering();
            graph.EndRecording();
        }
        const auto tInd1 = std::chrono::high_resolution_clock::now();
        IND_CULL_CHECK(cmd.End() && cmd.Submit(), "Submit BenchIndirectDraw");
        const auto benchTok = device.GetLastSubmittedToken();
        benchCuller.StampCompletion(benchTok);
        stream.CommitSlice(benchSlice, benchTok);
        IND_CULL_CHECK(device.WaitIdle(), "WaitIdle BenchIndirectDraw");

        // CPU direct reference pass executing the exact same CPU-evaluated draws & LODs
        const auto benchRef = GPUIndirectCuller::EvaluateReferenceCPU(benchCPUInst, benchCPULOD, std::span<const GPUCullViewDesc>(&benchView, 1u));
        const auto tDir0 = std::chrono::high_resolution_clock::now();
        IND_CULL_CHECK(cmd.Reset() && cmd.Begin(), "Begin direct reference render cmd");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("DirectParityRT", rtDirect.GetNative(), false);
            const auto dRes = graph.Import("DirectParityDepth", depthDirect.GetNative(), false);
            graph.AddPass("BenchDirectDraw", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            IND_CULL_CHECK(arena.DeclareRead(graph, "BenchDirectDraw") &&
                           graph.DeclareBuffer("BenchDirectDraw", benchDirectLookup.AcquireLease(), RHIAccess::VertexBuffer) &&
                           graph.DeclareBuffer("BenchDirectDraw", benchSlice.BufferLease, RHIAccess::ShaderResourceRead) &&
                           graph.DeclareRead("BenchDirectDraw", camCB.GetCBV()),
                           "Declare direct draw reads");
            IND_CULL_CHECK(graph.Compile(true) && graph.BeginPass("BenchDirectDraw", cmd), "Begin BenchDirectDraw");

            nri::AttachmentDesc col{};
            col.descriptor = rtDirect.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0.05f, 0.05f, 0.08f, 1.0f };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthDirect.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, gfxSet8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 128u, 128u });
            IND_CULL_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Bind arena VB/IB for direct draw");
            cmd.SetVertexBuffer(1u, benchDirectLookup.GetNative(), 0ull, sizeof(uint32_t));
            for (size_t i = 0; i < benchRef[0].Commands.size(); ++i) {
                const auto& c = benchRef[0].Commands[i];
                cmd.DrawIndexed(c.indexNum, 1u, c.baseIndex, c.baseVertex, benchRef[0].InstanceIndices[i]);
            }
            cmd.EndRendering();
            graph.EndRecording();
        }
        const auto tDir1 = std::chrono::high_resolution_clock::now();
        IND_CULL_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit BenchDirectDraw");

        const auto indUs = std::chrono::duration_cast<std::chrono::microseconds>(tInd1 - tInd0).count();
        const auto dirUs = std::chrono::duration_cast<std::chrono::microseconds>(tDir1 - tDir0).count();
        std::cout << "  [GPUIndirect][" << RHITypeToString(backend)
                  << "][" << (countMode == RHIIndirectCountMode::FixedCount ? "FixedCount" : "HwCount")
                  << "] visible=" << benchRef[0].EmittedCount << "/128, indirectRecordUs=" << indUs
                  << ", directRecordUs=" << dirUs << ", arenaBindings=1, batches=1\n";

        const auto pxInd = ReadbackRGBA8(rtInd);
        const auto pxDir = ReadbackRGBA8(rtDirect);
        IND_CULL_CHECK(pxInd.size() == pxDir.size() && !pxInd.empty(), "Readback indirect & direct parity pixels");
        size_t mismatchedPixels = 0u;
        size_t nonBgPixels = 0u;
        for (size_t i = 0; i < pxInd.size(); i += 4u) {
            if (pxDir[i] > 20u || pxDir[i + 1] > 20u) ++nonBgPixels;
            const int d = std::abs(int(pxInd[i]) - int(pxDir[i])) +
                          std::abs(int(pxInd[i + 1]) - int(pxDir[i + 1])) +
                          std::abs(int(pxInd[i + 2]) - int(pxDir[i + 2]));
            if (d > 4) ++mismatchedPixels;
        }
        IND_CULL_CHECK(nonBgPixels > 500u && mismatchedPixels == 0u,
                       "Single-arena multi-draw indirect output is pixel-identical to CPU direct draws at identical LOD");
        return true;
    }

    bool RunShadowPassGPUIndirectTest(RHIType backend) {
        auto& device = RHIDevice::Get();
        RHISceneRenderer renderer;
        IND_CULL_CHECK(renderer.Init(device, false), "Init RHISceneRenderer for ShadowPass indirect test");
        struct CleanupRenderer {
            RHISceneRenderer& R;
            ~CleanupRenderer() { R.Shutdown(); }
        } cleanup{ renderer };

        auto plate = MakeMultiLODPlateMesh({ 0.72f, 0.72f, 0.76f, 1.0f }, 1.0f, "ShadowCasterSphere");
        auto floorMesh = RHIMesh::CreatePlane(80.0f, 80.0f, 1u, 1u);
        auto cubeMesh = RHIMesh::CreateCube(1.4f);
        IND_CULL_CHECK(plate && floorMesh && cubeMesh, "Create shadow caster & receiver meshes");

        RHIMaterialDesc matBackDesc{};
        matBackDesc.CullMode = CullMode::Back;
        matBackDesc.SurfaceType = SurfaceType::Opaque;
        matBackDesc.Roughness = 0.8f;
        auto matBack = std::make_shared<RHIMaterial>(matBackDesc);

        RHIMaterialDesc cutoutDesc{};
        cutoutDesc.CullMode = CullMode::None;
        cutoutDesc.SurfaceType = SurfaceType::Cutout;
        cutoutDesc.BaseColor = { 0.8f, 0.8f, 0.8f, 1.0f };
        auto matCutout = std::make_shared<RHIMaterial>(cutoutDesc);

        RenderWorld world{};
        RenderMeshInstance floorInst{};
        floorInst.EntityID = 1u;
        floorInst.StableUUID = UUID(50001ull);
        floorInst.NativeView = floorMesh->CaptureView();
        floorInst.Material.RHIMaterialAsset = matBack;
        floorInst.CastsShadows = false;
        world.Meshes.push_back(floorInst);

        // 48 multi-LOD opaque casters spread across cascade ranges + 1 off-camera caster + 1 cutout caster
        for (uint32_t i = 0; i < 48u; ++i) {
            RenderMeshInstance inst{};
            inst.EntityID = 10u + i;
            inst.StableUUID = UUID(50100ull + i);
            inst.NativeView = plate->CaptureView();
            const float x = (static_cast<float>(i % 6u) - 2.5f) * 2.5f;
            const float z = 4.0f - static_cast<float>(i / 6u) * 5.0f;
            inst.WorldTransform =
                glm::translate(glm::mat4(1.0f), { x, 1.6f, z }) *
                glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            inst.PrevWorldTransform = inst.WorldTransform;
            inst.Material.RHIMaterialAsset = matBack;
            inst.CastsShadows = true;
            world.Meshes.push_back(inst);
        }
        // Cutout caster (hybrid check: cutout remains on direct path alongside indirect static opaque)
        RenderMeshInstance cutoutInst{};
        cutoutInst.EntityID = 900u;
        cutoutInst.StableUUID = UUID(50900ull);
        cutoutInst.NativeView = cubeMesh->CaptureView();
        cutoutInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.5f, 1.0f, -2.0f });
        cutoutInst.PrevWorldTransform = cutoutInst.WorldTransform;
        cutoutInst.Material.RHIMaterialAsset = matCutout;
        cutoutInst.CastsShadows = true;
        world.Meshes.push_back(cutoutInst);

        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.45f, 0.9f, 0.35f));
        world.DirectionalLight->MaxShadowDistance = 80.0f;
        world.DirectionalLight->ShadowQuality = 0;

        RenderSpotLight spot{};
        spot.EntityID = 950u;
        spot.Position = { -4.0f, 10.0f, 8.0f };
        spot.Direction = glm::normalize(glm::vec3(0.0f, 0.0f, -4.0f) - spot.Position);
        spot.Range = 55.0f;
        spot.Intensity = 6000.0f;
        spot.InnerAngle = 25.0f;
        spot.OuterAngle = 45.0f;
        world.SpotLights = { spot };

        PerspectiveCamera camera(55.0f, 1.0f, 0.2f, 150.0f);
        camera.SetViewMatrix(
            glm::lookAtRH(glm::vec3(0.0f, 9.0f, 14.0f), glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            glm::vec3(0.0f, 9.0f, 14.0f));

        SceneRenderSettings settings{};
        settings.EnableSkybox = false;
        settings.EnableParticles = false;
        settings.EnableToneMapping = false;
        settings.EnableShadows = true;
        settings.EnableShadowLOD = true;
        settings.ShadowCascadeCount = 4;
        settings.LocalShadowResolution = 512u;

        auto vt = MakeViewTargets(device, settings, 128u, 128u);
        IND_CULL_CHECK(vt != nullptr, "Configure ViewTargets for shadow GPU indirect test");
        RHITexture color, depth;
        IND_CULL_CHECK(color.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "ShadowIndRT")) &&
                       depth.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "ShadowIndDepth")),
                       "Init shadow parity color & depth targets");

        renderer.RenderWorldView(world, camera, &color, &depth, settings, nullptr, vt, false);
        IND_CULL_CHECK(renderer.WasLastRenderSuccessful(), "RenderWorldView succeeds with GPU indirect ShadowPass");

        const auto& csm = renderer.GetCascadedShadows();
        const auto& local = renderer.GetLocalShadows();
        const auto csmStats = csm.GetLastShadowLODStats();
        const auto localStats = local.GetLastShadowLODStats();
        std::cout << "  [ShadowPass][" << RHITypeToString(backend) << "] CSM staticCasters="
                  << csm.GetIndirectStaticCasterCount() << " indirectBatches=" << csm.GetIndirectBatchCount()
                  << " totalDrawCalls=" << csm.GetDrawCount() << " (vs 192+ CPU draws) | Local staticCasters="
                  << local.GetIndirectStaticCasterCount() << " indirectBatches=" << local.GetIndirectBatchCount()
                  << " totalDrawCalls=" << local.GetDrawCount() << "\n";

        IND_CULL_CHECK(csm.GetIndirectStaticCasterCount() == 48u && csm.GetIndirectBatchCount() == 4u && csm.GetDrawCount() <= 8u,
                       "CSM routes 48 static opaque casters through 4 indirect batches (O(Cascades), not O(N*Cascades))");
        IND_CULL_CHECK(csmStats.SubmittedTriangles < csmStats.LOD0BaselineTriangles,
                       "CSM GPU shadow LOD selection reduces submitted triangles");
        IND_CULL_CHECK(local.GetIndirectStaticCasterCount() == 48u && local.GetIndirectBatchCount() == 1u,
                       "Local Spot shadow routes 48 static opaque casters through 1 indirect batch");
        IND_CULL_CHECK(localStats.SubmittedTriangles < localStats.LOD0BaselineTriangles,
                       "Local Shadow GPU LOD selection reduces submitted triangles");

        // Second steady frame hits local shadow cache (0 draws for LocalShadows)
        renderer.RenderWorldView(world, camera, &color, &depth, settings, nullptr, vt, false);
        IND_CULL_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() == 0u,
                       "Steady frame hits LocalShadows cache cleanly (DrawCount == 0)");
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
        IND_CULL_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                       "Init strict physical GPU device");
        struct DeviceGuard { ~DeviceGuard() { RHIDevice::Get().WaitIdle(); RHIDevice::Get().Shutdown(); } } devGuard;

        const uint64_t initialValErrors = GetRHIValidationErrorCount();

        IND_CULL_CHECK(RunParityTest(backend, RHIIndirectCountMode::HardwareCountBuffer),
                       "GPU indirect culling parity in HardwareCountBuffer mode");
        IND_CULL_CHECK(RunParityTest(backend, RHIIndirectCountMode::FixedCount),
                       "GPU indirect culling parity in FixedCount mode");
        IND_CULL_CHECK(RunShadowPassGPUIndirectTest(backend),
                       "ShadowPass CSM + LocalShadow GPU indirect culling & caching verification");

        IND_CULL_CHECK(GetRHIValidationErrorCount() == initialValErrors,
                       "Zero new RHI validation errors across GPUIndirectCulling suite");
        std::cout << "[GPUIndirectCulling] " << RHITypeToString(backend) << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1 && argv[1]) ? argv[1] : "cpu";
    if (mode == "cpu") return RunCPUTests() ? 0 : 1;
    if (mode == "vulkan" || mode == "vk") return RunGPUTests(Kite::RHI::RHIType::Vulkan) ? 0 : 1;
    if (mode == "dx12" || mode == "d3d12") return RunGPUTests(Kite::RHI::RHIType::Direct3D12) ? 0 : 1;
    std::cerr << "Unknown mode: " << mode << " (expected cpu | dx12 | vulkan)\n";
    return 1;
}
