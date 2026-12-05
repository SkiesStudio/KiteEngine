#include <Kite/Components.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderSnapshotQueue.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/TrackedTempArena.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <glm/gtc/matrix_transform.hpp>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace {

    using namespace Kite;

    static_assert(std::is_trivially_copyable_v<RenderMeshInstance>,
                  "M29B-B1.1 (C29B-03): RenderMeshInstance must remain trivially copyable");

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    std::shared_ptr<RHI::RHIMesh> CreateUnitMesh(const char* debugName, float halfExtent) {
        std::vector<RHI::RHIVertex3D> verts(3);
        verts[0].Position = { -halfExtent, -halfExtent, 0.0f };
        verts[1].Position = {  halfExtent, -halfExtent, 0.0f };
        verts[2].Position = {  0.0f,        halfExtent, 0.0f };
        for (auto& v : verts) {
            v.Normal = { 0.0f, 0.0f, 1.0f };
            v.Color = { 1.0f, 1.0f, 1.0f, 1.0f };
        }
        std::vector<uint32_t> indices = { 0u, 1u, 2u };
        auto mesh = std::make_shared<RHI::RHIMesh>();
        if (!mesh->Init(verts, indices, debugName)) {
            return nullptr;
        }
        return mesh;
    }

    bool WriteTestTGA32(const std::filesystem::path& path, uint16_t width, uint16_t height, uint8_t seed) {
        std::vector<uint8_t> bytes(18u + static_cast<size_t>(width) * height * 4u, 0u);
        bytes[2] = 2u; // Uncompressed true-color
        bytes[12] = static_cast<uint8_t>(width & 0xFFu);
        bytes[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
        bytes[14] = static_cast<uint8_t>(height & 0xFFu);
        bytes[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
        bytes[16] = 32u;
        bytes[17] = 0x20u; // Top-left origin
        for (size_t i = 18u; i < bytes.size(); i += 4u) {
            bytes[i + 0u] = seed;
            bytes[i + 1u] = static_cast<uint8_t>(seed + 40u);
            bytes[i + 2u] = static_cast<uint8_t>(seed + 80u);
            bytes[i + 3u] = 255u;
        }
        return FileSystem::WriteBinaryFileAtomically(path, bytes.data(), bytes.size());
    }

    bool RunBackendTests(RHI::RHIType backend, const char* label, uint32_t entityCount) {
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping backend test.\n";
            return true;
        }

        struct DeviceGuard {
            ~DeviceGuard() {
                ImageTextureCache::SetVRAMBudgetBytes(0ull);
                ImageTextureCache::Clear();
                RenderService::Get().Shutdown();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            }
        } devGuard;
        MemoryTelemetryRegistry::Get().ResetForTests();

        bool ok = true;

        auto meshA = CreateUnitMesh("M29B_UnitTriA", 0.5f);
        auto meshB = CreateUnitMesh("M29B_UnitTriB", 0.75f);
        ok &= Check(meshA && meshA->IsValid() && meshB && meshB->IsValid(),
                    "Unit meshes must initialize cleanly on active backend");
        if (!ok) return false;

        std::vector<std::shared_ptr<RHI::RHIMaterial>> mats;
        for (uint32_t m = 0u; m < 3u; ++m) {
            RHI::RHIMaterialDesc md{};
            md.Name = "M29B_Mat_" + std::to_string(m);
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = { 0.25f * static_cast<float>(m + 1u), 0.5f, 0.7f, 1.0f };
            md.Roughness = 0.25f + 0.2f * static_cast<float>(m);
            mats.push_back(std::make_shared<RHI::RHIMaterial>(md));
        }

        // Build scene with `entityCount` entities sharing 2 meshes and 3 materials
        Scene scene;
        std::vector<entt::entity> entities;
        std::vector<UUID> entityUUIDs;
        entities.reserve(entityCount);
        entityUUIDs.reserve(entityCount);

        for (uint32_t i = 0u; i < entityCount; ++i) {
            Entity ent = scene.CreateEntity("Ent_" + std::to_string(i));
            const entt::entity eid = static_cast<entt::entity>(ent);
            auto& tc = scene.GetRegistry().get<TransformComponent>(eid);
            tc.Translation = { static_cast<float>(i % 64u) * 2.0f, 0.0f, -static_cast<float>(i / 64u) * 2.0f - 5.0f };
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(eid);
            mc.RHIMeshAsset = (i % 2u == 0u) ? meshA : meshB;
            mc.RHIMaterialAsset = mats[i % 3u];
            mc.Color1 = { 1.0f, 1.0f, 1.0f, 1.0f };
            mc.Color2 = { 1.0f, 1.0f, 1.0f, 1.0f };
            entities.push_back(eid);
            entityUUIDs.push_back(ent.GetUUID());
        }
        scene.UpdateWorldTransforms();

        // Capture initial TransformEpochs
        std::vector<uint64_t> initialEpochs(entityCount, 0ull);
        for (uint32_t i = 0u; i < entityCount; ++i) {
            initialEpochs[i] = scene.GetRegistry().get<TransformComponent>(entities[i]).TransformEpoch;
            ok &= Check(initialEpochs[i] >= 1ull, "TransformEpoch must initialize >= 1 on ECS entities");
        }

        // C29B-03 + C29B-04: Steady-state ExtractRenderWorldInto + Scratch Arena telemetry
        ResetSceneExtractionScratchStatsForTest();
        SceneExtractionOptions extractOpts{};
        extractOpts.UpdateTransforms = false;
        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 4.0f, 12.0f });
        cam.SetPerspective(60.0f, 16.0f / 9.0f, 0.1f, 500.0f);
        extractOpts.CameraOverride = &cam;

        RenderWorld reusedWorld{};
        ExtractRenderWorldInto(scene, reusedWorld, extractOpts); // warmup capacity
        const size_t capMeshes = reusedWorld.Meshes.capacity();
        const size_t capMeshTable = reusedWorld.MeshTable.capacity();
        const size_t capMatTable = reusedWorld.MaterialTable.capacity();

        for (int f = 0; f < 10; ++f) {
            ExtractRenderWorldInto(scene, reusedWorld, extractOpts);
        }
        const auto scratchStats = GetSceneExtractionScratchStats();
        std::cout << "[INFO] " << label << " ScratchStats: cap=" << scratchStats.CapacityBytes
                  << " peak=" << scratchStats.PeakUsedBytes
                  << " last=" << scratchStats.LastUsedBytes
                  << " overflows=" << scratchStats.OverflowCount << "\n";

        ok &= Check(reusedWorld.Meshes.size() == entityCount,
                    "ExtractRenderWorldInto must extract all scene entities");
        ok &= Check(reusedWorld.MeshTable.size() == 2u && reusedWorld.MaterialTable.size() == 3u,
                    "C29B-03: Shared meshes/materials must deduplicate cleanly into MeshTable(2)/MaterialTable(3)");
        ok &= Check(reusedWorld.Meshes.capacity() == capMeshes &&
                    reusedWorld.MeshTable.capacity() == capMeshTable &&
                    reusedWorld.MaterialTable.capacity() == capMatTable,
                    "C29B-04: ExtractRenderWorldInto steady-state vector capacities must not reallocate");
        ok &= Check(scratchStats.PeakUsedBytes > 0ull &&
                    scratchStats.CurrentUsedBytes == 0ull &&
                    scratchStats.OverflowCount == 0ull &&
                    scratchStats.ExtractCount >= 11ull,
                    "C29B-04: Thread-local TrackedTempArena must be active with 0 overflows and 0 live bytes after return");

        if (entityCount > 0u) {
            const uint32_t mid = entityCount / 2u;
            ok &= Check(reusedWorld.FindStableUUID(static_cast<uint32_t>(entities[0])) == entityUUIDs[0] &&
                        reusedWorld.FindStableUUID(static_cast<uint32_t>(entities[mid])) == entityUUIDs[mid] &&
                        reusedWorld.FindStableUUID(static_cast<uint32_t>(entities.back())) == entityUUIDs.back(),
                        "C29B-03: Contiguous RenderEntityUUIDTable must resolve entity UUIDs accurately");
        }

        // C29B-04: TrackedTempArena telemetry domain roundtrip + thread-local extraction scratch
        const uint64_t scratchBaseBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RenderExtractionScratch).CurrentBytes;
        {
            TrackedTempArena localArena(65536u, MemoryDomain::RenderExtractionScratch);
            const uint64_t liveBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RenderExtractionScratch).CurrentBytes;
            ok &= Check(liveBytes >= scratchBaseBytes + 65536ull,
                        "C29B-04: TrackedTempArena must report allocated bytes under MemoryDomain::RenderExtractionScratch");
            void* p = localArena.Allocate(1024u, 64u);
            ok &= Check(p != nullptr && (reinterpret_cast<uintptr_t>(p) & 63u) == 0u && localArena.UsedBytes() >= 1024u,
                        "C29B-04: TrackedTempArena must provide 64-byte aligned bump allocations");
        }
        ok &= Check(MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RenderExtractionScratch).CurrentBytes == scratchBaseBytes,
                    "C29B-04: TrackedTempArena destruction must release tracked backing bytes cleanly");

        // C29B-04: RenderSnapshotQueue recycling + move-only RenderView handoff
        {
            RenderSnapshotQueue q(3);
            RenderSnapshotTicket ticket{};
            ExtractRenderWorldInto(scene, ticket.World, extractOpts);
            ok &= Check(q.Push(std::move(ticket)) == RenderSnapshotPushResult::Accepted,
                        "RenderSnapshotQueue push must succeed");
            auto popped = q.Pop();
            ok &= Check(popped.has_value() && popped->World.Meshes.size() == entityCount,
                        "RenderSnapshotQueue pop must transfer RenderWorld via move");
            if (popped) {
                q.RecycleWorld(std::move(popped->World));
                RenderWorld recycled{};
                ok &= Check(q.AcquireRecycledWorld(recycled) && recycled.Meshes.empty(),
                            "RenderSnapshotQueue must recycle reset RenderWorld capacity");
            }

            auto& svc = RenderService::Get();
            ok &= Check(svc.Init(), "RenderService::Init must succeed");
            ViewRequest req{};
            req.Width = 64u;
            req.Height = 64u;
            req.Camera = cam;
            req.Kind = RenderViewKind::Main;
            RenderWorld moveWorld{};
            ExtractRenderWorldInto(scene, moveWorld, extractOpts);
            const auto renderRes = svc.RenderView(std::move(moveWorld), req);
            ok &= Check(renderRes.Success && device.WaitIdle(),
                        "C29B-04: Move-only RenderService::RenderView(RenderWorld&&) must succeed");
            svc.Shutdown();
        }

        // C29B-05: TransformEpoch selective increment + GPUInstanceStream delta upload
        {
            const uint32_t moveCount = std::max(1u, entityCount / 200u); // 0.5% dynamic entities
            for (uint32_t i = 0u; i < moveCount; ++i) {
                auto& tc = scene.GetRegistry().get<TransformComponent>(entities[i]);
                tc.Translation.y += 1.0f;
                scene.MarkTransformDirty(entities[i]);
            }
            scene.UpdateWorldTransforms();

            for (uint32_t i = 0u; i < entityCount; ++i) {
                const uint64_t ep = scene.GetRegistry().get<TransformComponent>(entities[i]).TransformEpoch;
                if (i < moveCount) {
                    ok &= Check(ep > initialEpochs[i], "C29B-05: Mutated entity must increment TransformEpoch");
                } else {
                    ok &= Check(ep == initialEpochs[i], "C29B-05: Stationary entity TransformEpoch must remain unchanged");
                }
            }

            UnifiedGeometryArena arena;
            UnifiedGeometryArenaDesc arenaDesc{};
            arenaDesc.InitialCapacityBytes = 1024ull * 1024ull;
            arenaDesc.MaxCapacityBytes = 8ull * 1024ull * 1024ull;
            arena.Init(arenaDesc);

            GPUInstanceStream stream;
            GPUInstanceStreamDesc streamDesc{};
            streamDesc.InitialInstanceCapacity = entityCount + 64u;
            streamDesc.MinSlots = 3u;
            streamDesc.MaxSlots = 4u;
            ok &= Check(stream.Init(streamDesc), "GPUInstanceStream::Init must succeed");

            // Fill all 3 ring slots cleanly during warmup
            ExtractRenderWorldInto(scene, reusedWorld, extractOpts);
            for (int w = 0; w < 3; ++w) {
                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin(), "Warmup command buffer init/begin must succeed");
                const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(reusedWorld, &arena, nullptr, &cmd);
                ok &= Check(slice.Valid && slice.InstanceCount == entityCount,
                            "Warmup BeginUploadSlice must succeed for all entities");
                ok &= Check(cmd.End() && cmd.Submit(), "Warmup command buffer submit must succeed");
                stream.CommitSlice(slice, {});
                device.WaitIdle();
            }

            // Frame with 0.5% scattered dynamic motion across 6 steady-state frames
            uint64_t prevDeltaCount = stream.GetStats().DeltaUploadCount;
            for (int df = 0; df < 6; ++df) {
                for (uint32_t i = 0u; i < moveCount; ++i) {
                    auto& tc = scene.GetRegistry().get<TransformComponent>(entities[(i * 100u) % entityCount]);
                    tc.Translation.y += 0.25f;
                    scene.MarkTransformDirty(entities[(i * 100u) % entityCount]);
                }
                scene.UpdateWorldTransforms();
                ExtractRenderWorldInto(scene, reusedWorld, extractOpts);

                RHI::RHICommandBuffer cmd;
                cmd.Init();
                cmd.Begin();
                const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(reusedWorld, &arena, nullptr, &cmd);
                cmd.End();
                cmd.Submit();
                const auto st = stream.GetStats();
                std::cout << "[INFO] " << label << " df=" << df
                          << " full=" << st.FullUploadCount
                          << " delta=" << st.DeltaUploadCount
                          << " upInst=" << st.LastUploadedInstanceCount << "/" << st.LastTotalInstanceCount
                          << " upBytes=" << st.LastUploadedBytes << "/" << st.LastTotalBytes << "\n";
                ok &= Check(slice.Valid, "Delta BeginUploadSlice must succeed");
                ok &= Check(st.DeltaUploadCount > prevDeltaCount,
                            "C29B-05: Steady-state dynamic frame must take DeltaUploadCount path");
                ok &= Check(st.LastUploadedBytes > 0ull &&
                            st.LastUploadedBytes * 20ull <= st.LastTotalBytes,
                            "C29B-05: 0.5% dynamic scene must upload <= 5% of total GPUInstanceData bytes");

                // Test PatchReservedTags idempotency + reset to 0 on first delta frame
                if (df == 0) {
                    std::vector<uint32_t> tags(entityCount, 0u);
                    tags[0] = 42u;
                    tags[1] = 43u;
                    ok &= Check(stream.PatchReservedTags(slice, tags), "PatchReservedTags first call must succeed");
                    const uint64_t mapsAfterFirst = stream.GetStats().PatchMapCalls;
                    ok &= Check(stream.PatchReservedTags(slice, tags), "PatchReservedTags duplicate call must succeed");
                    ok &= Check(stream.GetStats().PatchMapCalls == mapsAfterFirst,
                                "C29B-05: Idempotent PatchReservedTags call must invoke 0 Map calls");
                    tags[0] = 0u;
                    tags[1] = 0u;
                    ok &= Check(stream.PatchReservedTags(slice, tags), "PatchReservedTags reset to 0 must succeed");
                    ok &= Check(stream.GetStats().PatchMapCalls > mapsAfterFirst,
                                "C29B-05: Resetting non-zero tag back to 0 must update mapped slot");
                }

                prevDeltaCount = st.DeltaUploadCount;
                stream.CommitSlice(slice, {});
                device.WaitIdle();
            }

            // Stationary cycles across the ring -> should settle at 0 bytes uploaded
            for (int sf = 0; sf < 3; ++sf) {
                RHI::RHICommandBuffer cmd;
                cmd.Init();
                cmd.Begin();
                const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(reusedWorld, &arena, nullptr, &cmd);
                cmd.End();
                cmd.Submit();
                stream.CommitSlice(slice, {});
                device.WaitIdle();
            }
            {
                RHI::RHICommandBuffer cmd;
                cmd.Init();
                cmd.Begin();
                const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(reusedWorld, &arena, nullptr, &cmd);
                cmd.End();
                cmd.Submit();
                const auto stZero = stream.GetStats();
                ok &= Check(slice.Valid && stZero.LastUploadedBytes == 0ull,
                            "C29B-05: Fully stationary frame after ring sync must upload 0 bytes");
                stream.CommitSlice(slice, {});
                device.WaitIdle();
            }

            // Foliage InstancedBatches ContentRevision caching
            {
                RenderWorld folWorld{};
                RenderInstancedBatch rb{};
                rb.OwnerId = 9001ull;
                rb.BatchId = 1ull;
                rb.ContentRevision = 10ull;
                rb.Visible = true;
                rb.NativeMesh = meshA;
                rb.NativeView = meshA->CaptureView();
                rb.Material.RHIMaterialAsset = mats[0];
                auto vec = std::make_shared<std::vector<RenderFoliageInstancePOD>>(16u);
                for (size_t fi = 0u; fi < vec->size(); ++fi) {
                    (*vec)[fi].DensityAndMaskFlags = 1u;
                    (*vec)[fi].TransformRow0[3] = static_cast<float>(fi) * 2.0f;
                }
                rb.Instances = std::move(vec);
                folWorld.InstancedBatches.push_back(rb);

                const uint64_t misses0 = stream.GetStats().FoliageBatchCacheMisses;
                const uint64_t hits0 = stream.GetStats().FoliageBatchCacheHits;
                auto runFol = [&](uint64_t rev) {
                    folWorld.InstancedBatches[0].ContentRevision = rev;
                    RHI::RHICommandBuffer cmd;
                    cmd.Init();
                    cmd.Begin();
                    const auto sl = stream.BeginUploadSlice(folWorld, &arena, nullptr, &cmd);
                    cmd.End();
                    cmd.Submit();
                    ok &= Check(sl.Valid && sl.InstanceCount == 16u, "Foliage batch BeginUploadSlice must succeed");
                    stream.CommitSlice(sl, {});
                    device.WaitIdle();
                };
                runFol(10ull);
                ok &= Check(stream.GetStats().FoliageBatchCacheMisses == misses0 + 1ull,
                            "First foliage revision must count 1 cache miss");
                runFol(10ull);
                ok &= Check(stream.GetStats().FoliageBatchCacheHits == hits0 + 1ull &&
                            stream.GetStats().FoliageBatchCacheMisses == misses0 + 1ull,
                            "C29B-05: Unchanged foliage ContentRevision must hit batch cache cleanly");
                runFol(11ull);
                ok &= Check(stream.GetStats().FoliageBatchCacheMisses == misses0 + 2ull,
                            "C29B-05: Bumped foliage ContentRevision must invalidate and rebuild batch cache");
            }

            stream.RetireView(0ull);
            stream.Shutdown();
            arena.Shutdown();
        }

        // C29B-06: ImageTextureCache LRU eviction & MaterialTextureCache stat/intra-frame fast-path
        {
            ImageTextureCache::Clear();
            ImageTextureCache::ResetStats();
            ImageTextureCache::SetVRAMBudgetBytes(512ull * 1024ull);

            for (int t = 0; t < 4; ++t) {
                auto decoded = std::make_shared<DecodedImage>();
                decoded->Format = CookedPixelFormat::RGBA8_UNORM;
                ImageMipData mip{};
                mip.Width = 256u;
                mip.Height = 256u;
                mip.Pixels.assign(256u * 256u * 4u, static_cast<uint8_t>(40 + t * 20));
                decoded->Mips.push_back(std::move(mip));

                ImageSourceData src{};
                src.SourceKey = "mem://m29b_lru_" + std::to_string(t);
                src.ImportKey = "test";
                src.Revision = 1ull;
                src.Image = decoded;
                auto tex = ImageTextureCache::GetNative(src);
                ok &= Check(tex && tex->IsValid(), "ImageTextureCache::GetNative must upload synthetic 256x256 texture");
            }
            const auto imgStats = ImageTextureCache::GetStats();
            const auto imgSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
            bool hasImgDomain = false;
            for (const auto& d : imgSnap.Domains) {
                if (d.Name == "ImageTextureCache") hasImgDomain = true;
            }
            std::cout << "[INFO] " << label << " ImageTextureCache: entries=" << imgStats.EntryCount
                      << " resident=" << imgStats.ResidentBytes
                      << " evictions=" << imgStats.EvictionCount << "\n";
            ok &= Check(imgStats.EvictionCount >= 2ull &&
                        imgStats.ResidentBytes <= 512ull * 1024ull &&
                        hasImgDomain,
                        "C29B-06: ImageTextureCache must enforce LRU VRAM budget and register telemetry");
            ImageTextureCache::SetVRAMBudgetBytes(0ull);
            ImageTextureCache::Clear();

            const std::filesystem::path tempTga = std::filesystem::temp_directory_path() / "kite_m29b_cache_test.tga";
            struct TempFileGuard {
                std::filesystem::path P;
                ~TempFileGuard() {
                    std::error_code ec;
                    std::filesystem::remove(P, ec);
                }
            } tgaGuard{ tempTga };
            ok &= Check(WriteTestTGA32(tempTga, 4u, 4u, 96u), "Must write temporary test TGA file");

            MaterialTextureCache matTexCache;
            matTexCache.ResetStats();
            matTexCache.BeginFrame();
            const std::string tgaUtf8 = tempTga.string();
            auto tex1 = matTexCache.Get(tgaUtf8, true);
            auto tex2SameFrame = matTexCache.Get(tgaUtf8, true);
            matTexCache.BeginFrame();
            auto tex3NextFrame = matTexCache.Get(tgaUtf8, true);
            ok &= Check(tex1 && tex1->IsValid() && tex2SameFrame == tex1 && tex3NextFrame == tex1,
                        "C29B-06: MaterialTextureCache must return valid cached RHITexture across hits");
            ok &= Check(matTexCache.GetDecodeMisses() == 1ull && matTexCache.GetFastPathHits() == 2ull,
                        "C29B-06: MaterialTextureCache must serve intra-frame and unchanged stat lookups via fast path");
            matTexCache.Clear();
        }

        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    uint32_t entityCount = 2000u;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--entities") {
            const unsigned long parsed = std::strtoul(argv[i + 1], nullptr, 10);
            if (parsed > 0ul) entityCount = static_cast<uint32_t>(parsed);
        }
    }

    bool ok = true;
    ok &= Check(RunBackendTests(RHI::RHIType::Direct3D12, "Direct3D12", entityCount), "RunBackendTests(Direct3D12)");
    ok &= Check(RunBackendTests(RHI::RHIType::Vulkan, "Vulkan", entityCount), "RunBackendTests(Vulkan)");
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM29BExtractionAndDeltaUploadTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM29BExtractionAndDeltaUploadTests checks passed.\n";
    return 0;
}
