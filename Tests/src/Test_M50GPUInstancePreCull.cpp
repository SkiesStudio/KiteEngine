#include <Kite/ClusterDAGData.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include "../../Engine/SceneRendering/src/GPUInstanceCullMirror.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace Kite;

namespace {
    void Require(bool condition, const char* diagnostic) {
        if (!condition) throw std::runtime_error(diagnostic);
    }

    using namespace Kite::RHI;

    std::shared_ptr<RHIMesh> MakeTriangle() {
        std::vector<RHIVertex3D> verts(3);
        verts[0].Position = {-0.5f, -0.5f, 0};
        verts[1].Position = { 0.5f, -0.5f, 0};
        verts[2].Position = { 0.0f,  0.5f, 0};
        auto mesh = std::make_shared<RHIMesh>();
        Require(mesh->Init(verts, std::vector<uint32_t>{0, 1, 2}, "M50Triangle"), "mesh init");
        return mesh;
    }

    void CheckIndirect() {
        auto& device = RHIDevice::Get();
        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc desc{};
        desc.InitialCapacityBytes = 1024u * 1024u;
        Require(arena.Init(desc), "arena init");
        GPUInstanceStream stream;
        GPUInstanceStreamDesc sd{};
        sd.MinSlots = 1;
        sd.InitialInstanceCapacity = 1;
        Require(stream.Init(sd), "stream init");
        RenderWorld world;
        auto mesh = MakeTriangle();
        auto& record = world.MeshTable.emplace_back();
        record.NativeMesh = mesh;
        record.NativeView = mesh->CaptureView();
        for (uint32_t i = 0; i < 6; ++i) {
            auto& m = world.Meshes.emplace_back();
            m.EntityID = i + 1;
            m.MeshIndex = 0;
            m.WorldTransform[3].z = -10.0f;
            m.MinScreenSizePx = -1;
        }
        world.Meshes[0].MaxDrawDistance = 8;
        world.Meshes[1].MinScreenSizePx = 16;
        world.Meshes[2].MaxDrawDistance = 10; // tie
        world.Meshes[3].MaxDrawDistance = 8;
        world.Meshes[3].MaxDisplacementExtent = 3;
        world.Meshes[4].MinScreenSizePx = 0; // inherited 12px
        auto& batch = world.InstancedBatches.emplace_back();
        batch.OwnerId = 1;
        batch.BatchId = 2;
        batch.ContentRevision = 1;
        batch.Visible = true;
        batch.NativeMesh = mesh;
        batch.NativeView = record.NativeView;
        batch.CullDistance = 20;
        auto pods = std::make_shared<std::vector<RenderFoliageInstancePOD>>(2);
        for (uint32_t i = 0; i < 2; ++i) {
            auto& pod = (*pods)[i];
            pod.DensityAndMaskFlags = 1;
            pod.TransformRow0[0] = pod.TransformRow1[1] = pod.TransformRow2[2] = 1;
            pod.TransformRow2[3] = i ? -30.0f : -8.0f;
        }
        batch.Instances = pods;
        auto check = [&](bool neutral, std::vector<uint32_t> expected) {
            RHICommandBuffer cmd;
            Require(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(), "begin indirect");
            auto slice = stream.BeginUploadSlice(world, &arena, nullptr, &cmd);
            Require(slice.Valid && slice.InstanceCount == world.Meshes.size() + 2 &&
                slice.CullMetaLease.IsLive(), "live slice and metadata");
            if (neutral) {
                slice.CullMetaBuffer = nullptr;
                slice.CullMetaLease.Reset();
                slice.FoliageMetaBuffer = nullptr;
                slice.FoliageMetaLease.Reset();
            }
            GPUIndirectCuller culler;
            auto view = GPUIndirectCuller::BuildCameraCullView(glm::mat4(1),
                glm::perspectiveZO(glm::radians(60.0f), 1.0f, 300.f, 0.1f),
                0.1f, 128, 128, LODSelectionPolicy{}, 0, slice.InstanceCount, 0, 16, 0, 0, 1, 0);
            view.CullPolicy.y = 12;
            if (!culler.Init() || !culler.Prepare(slice, arena, std::span(&view, 1)))
                throw std::runtime_error(culler.GetDiagnostic());
            RenderGraph graph;
            graph.AddPass("M50Indirect", {});
            Require(culler.DeclareCullPass(graph, "M50Indirect") && graph.Compile(false, false) &&
                graph.BeginPass("M50Indirect", cmd) && culler.RecordCull(cmd), "indirect graph");
            graph.EndRecording();
            RHIBuffer readback;
            RHIBufferDesc rb{};
            rb.Size = 128;
            rb.MemoryLocation = RHIMemoryLocation::HostReadback;
            Require(readback.Init(rb), "indirect readback init");
            auto copy = [&](const RHIBuffer* src, uint64_t offset, uint64_t bytes) {
                cmd.TransitionBuffer(src->GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                     RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
                cmd.CopyBuffer(*readback.GetNative(), offset, *src->GetNative(), 0, bytes);
            };
            copy(culler.GetActiveCountBuffer(), 0, 8);
            copy(culler.GetActiveInstanceLookupBuffer(), 8, slice.InstanceCount * 4);
            cmd.End();
            Require(cmd.Submit() && device.WaitIdle(), "indirect submit");
            const auto* result = static_cast<const uint32_t*>(readback.Map());
            Require(result != nullptr, "map indirect results");
            bool same = result[0] == expected.size() && result[1] == expected.size() &&
                std::equal(expected.begin(), expected.end(), result + 2);
            std::cout << "M50 indirect generation=" << slice.SliceGeneration << " neutral=" << neutral
                      << " emitted=" << result[0] << " total=" << result[1] << " ids=";
            for (uint32_t i = 0; i < std::min(result[0], slice.InstanceCount); ++i)
                std::cout << result[i + 2] << ',';
            std::cout << " metadataBytes=" << stream.GetStats().LastCullMetaUploadedBytes << '\n';
            readback.Unmap();
            cmd.Shutdown();
            stream.AbandonSlice(slice);
            Require(same, "GPU indirect survivors differ from fixture oracle");
        };
        check(false, {2, 3, 5, 6});
        world.Meshes[0].MaxDrawDistance = 12;
        check(false, {0, 2, 3, 5, 6});
        Require(stream.GetStats().LastCullMetaUploadedBytes == 16, "single record delta");
        std::swap(world.Meshes[0], world.Meshes[1]);
        check(false, {1, 2, 3, 5, 6});
        check(true, {0, 1, 2, 3, 4, 5, 6, 7});
        world.Meshes.erase(world.Meshes.begin());
        check(false, {0, 1, 2, 4, 5});
        stream.RetireView(0);
        check(false, {0, 1, 2, 4, 5});
    }

    void RunGPU(std::string_view backend) {
        Require(backend == "D3D12" || backend == "Vulkan", "backend");
        JobSystem::Init(4);
        auto& device = RHIDevice::Get();
        RHIDeviceDesc desc{};
        desc.PreferredBackend = backend == "Vulkan" ? RHIType::Vulkan : RHIType::Direct3D12;
        desc.AllowFallback = false;
        desc.Headless = true;
        desc.EnableValidation = true;
        Require(device.Init(desc), "headless RHI init");
        struct Cleanup {
            ~Cleanup() {
                RHIShaderCompiler::Get().Shutdown();
                RHIDevice::Get().Shutdown();
                JobSystem::Shutdown();
            }
        } cleanup;
        Require(RHIShaderCompiler::Get().Init(), "compiler init");
        CheckIndirect();
        std::cout << "M50 GPU " << backend << " PASS\n";
    }

    void CheckMetadata() {
        static_assert(sizeof(GPUInstanceData) == 256 && sizeof(DAGInstanceInput) == 32);
        static_assert(sizeof(GPUInstanceCullMeta) == 16 && alignof(GPUInstanceCullMeta) == 16);
        static_assert(offsetof(DAGInstanceInput, InstanceIndex) == 0);
        static_assert(offsetof(DAGInstanceInput, MaterialIndex) == 4);
        static_assert(offsetof(DAGInstanceInput, Reserved1) == 28);
        RenderMeshInstance a{}, b{};
        a.MaxDrawDistance = 32;
        a.MinScreenSizePx = 1.5f;
        a.IsHLODProxy = a.DisableHiZInstanceCull = a.DisableShadowDistanceCull = true;
        b.MaxDrawDistance = 95;
        Require(Detail::PackCullMeta(a) == GPUInstanceCullMeta{32, 1.5f, 0, 7}, "metadata ABI");
        Require(Detail::PackCullMeta(b) == GPUInstanceCullMeta{95, 0, 0, 0}, "inherited size");
        Detail::InstanceCullMirror mirror;
        struct Slot {
            uint64_t Epoch = 0;
            std::vector<GPUInstanceCullMeta> Data;
        } x, y;
        uint64_t epoch = 1;
        auto sync = [&](Slot& slot, std::initializer_list<const RenderMeshInstance*> meshes, size_t expected) {
            ++epoch;
            mirror.Resize(meshes.size());
            size_t index = 0;
            std::vector<GPUInstanceCullMeta> reference;
            for (auto* mesh : meshes) {
                reference.push_back(mesh ? Detail::PackCullMeta(*mesh) : GPUInstanceCullMeta{});
                mirror.Set(index++, reference.back(), epoch);
            }
            if (slot.Data.size() != meshes.size()) slot.Epoch = 0;
            slot.Data.resize(meshes.size());
            size_t touched = 0;
            Require(mirror.Upload(slot.Epoch, [&](size_t start, const auto* data, size_t count) {
                std::copy_n(data, count, slot.Data.begin() + start);
                touched += count;
                return true;
            }), "mirror upload");
            slot.Epoch = epoch;
            Require(touched == expected && reference == slot.Data, "delta differs from fresh upload");
        };
        sync(x, {&a, &b}, 2);
        sync(y, {&a, &b}, 2);
        a.MinScreenSizePx = -1;
        sync(x, {&a, &b}, 1);
        sync(x, {&a, &b}, 0);
        b.MaxDrawDistance = 97;
        sync(y, {&a, &b}, 2);
        sync(x, {&b, &a}, 2);
        sync(x, {&b, &a, &a, &b}, 4);
        sync(x, {nullptr, &a, &a, &b}, 1);
        sync(x, {&a}, 1);
        sync(x, {}, 0);
        sync(x, {&b}, 1);
        Require(!mirror.Upload(0, [](auto...) { return false; }), "write failure must propagate");
        std::cout << "M50 metadata layouts=256/32/16 full+delta lag reorder resize tombstone reuse PASS\n";
    }
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--cpu-only") {
            CheckMetadata();
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--gpu") {
            RunGPU(argv[2]);
            return 0;
        }
        throw std::runtime_error("Unexpected suite B arguments");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
