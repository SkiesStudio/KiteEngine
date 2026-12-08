#include <Kite/RHI/RHIAccelerationStructure.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>

#include <algorithm>
#include <utility>

namespace Kite::RHI {

    static_assert(sizeof(nri::TopLevelInstance) == 64u, "NRI TopLevelInstance must match 64-byte hardware instance layout");

    nri::TopLevelInstance PackTopLevelInstance(const RHITopLevelInstanceDesc& desc) {
        nri::TopLevelInstance inst = {};
        // GLM stores matrices column-major; NRI TopLevelInstance expects 3x4 row-major.
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 4; ++col) {
                inst.transform[row][col] = desc.Transform[col][row];
            }
        }
        inst.instanceId = desc.InstanceID & 0x00FFFFFFu;
        inst.mask = desc.Mask;
        inst.shaderBindingTableRecordOffset = desc.SBTOffset & 0x00FFFFFFu;
        inst.flags = desc.Flags;
        inst.accelerationStructureHandle = desc.BLASDeviceAddress;
        return inst;
    }

    nri::AccelerationStructureBits ToNRIAccelerationStructureBits(RHIAccelerationStructureFlags flags) {
        uint8_t bits = 0;
        if ((flags & RHIAccelerationStructureFlags::AllowUpdate) != RHIAccelerationStructureFlags::None)
            bits |= static_cast<uint8_t>(nri::AccelerationStructureBits::ALLOW_UPDATE);
        if ((flags & RHIAccelerationStructureFlags::AllowCompaction) != RHIAccelerationStructureFlags::None)
            bits |= static_cast<uint8_t>(nri::AccelerationStructureBits::ALLOW_COMPACTION);
        if ((flags & RHIAccelerationStructureFlags::AllowDataAccess) != RHIAccelerationStructureFlags::None)
            bits |= static_cast<uint8_t>(nri::AccelerationStructureBits::ALLOW_DATA_ACCESS);
        if ((flags & RHIAccelerationStructureFlags::PreferFastTrace) != RHIAccelerationStructureFlags::None)
            bits |= static_cast<uint8_t>(nri::AccelerationStructureBits::PREFER_FAST_TRACE);
        if ((flags & RHIAccelerationStructureFlags::PreferFastBuild) != RHIAccelerationStructureFlags::None)
            bits |= static_cast<uint8_t>(nri::AccelerationStructureBits::PREFER_FAST_BUILD);
        if ((flags & RHIAccelerationStructureFlags::MinimizeMemory) != RHIAccelerationStructureFlags::None)
            bits |= static_cast<uint8_t>(nri::AccelerationStructureBits::MINIMIZE_MEMORY);
        return static_cast<nri::AccelerationStructureBits>(bits);
    }

    nri::BottomLevelGeometryDesc ToNRIBottomLevelGeometryDesc(const RHIBottomLevelGeometryDesc& desc) {
        nri::BottomLevelGeometryDesc nriGeom = {};
        uint8_t gflags = 0;
        if ((desc.Flags & RHIBottomLevelGeometryFlags::Opaque) != RHIBottomLevelGeometryFlags::None)
            gflags |= static_cast<uint8_t>(nri::BottomLevelGeometryBits::OPAQUE_GEOMETRY);
        if ((desc.Flags & RHIBottomLevelGeometryFlags::NoDuplicateAnyHit) != RHIBottomLevelGeometryFlags::None)
            gflags |= static_cast<uint8_t>(nri::BottomLevelGeometryBits::NO_DUPLICATE_ANY_HIT_INVOCATION);
        nriGeom.flags = static_cast<nri::BottomLevelGeometryBits>(gflags);
        nriGeom.type = desc.Type;
        if (desc.Type == nri::BottomLevelGeometryType::TRIANGLES) {
            nriGeom.triangles.vertexBuffer = desc.Triangles.VertexBuffer;
            nriGeom.triangles.vertexOffset = desc.Triangles.VertexOffset;
            nriGeom.triangles.vertexNum = desc.Triangles.VertexCount;
            nriGeom.triangles.vertexStride = desc.Triangles.VertexStride;
            nriGeom.triangles.vertexFormat = desc.Triangles.VertexFormat;
            nriGeom.triangles.indexBuffer = desc.Triangles.IndexBuffer;
            nriGeom.triangles.indexOffset = desc.Triangles.IndexOffset;
            nriGeom.triangles.indexNum = desc.Triangles.IndexCount;
            nriGeom.triangles.indexType = desc.Triangles.IndexType;
            nriGeom.triangles.transformBuffer = desc.Triangles.TransformBuffer;
            nriGeom.triangles.transformOffset = desc.Triangles.TransformOffset;
            nriGeom.triangles.micromap = nullptr;
        } else {
            nriGeom.aabbs = desc.Aabbs;
        }
        return nriGeom;
    }

    RHIAccelerationStructure::~RHIAccelerationStructure() {
        Shutdown();
    }

    RHIAccelerationStructure::RHIAccelerationStructure(RHIAccelerationStructure&& other) noexcept {
        *this = std::move(other);
    }

    RHIAccelerationStructure& RHIAccelerationStructure::operator=(RHIAccelerationStructure&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_Lease = std::move(other.m_Lease);
            m_Desc = std::move(other.m_Desc);
            m_AS = std::exchange(other.m_AS, nullptr);
            m_BackingBuffer = std::exchange(other.m_BackingBuffer, nullptr);
            m_Memory = std::exchange(other.m_Memory, nullptr);
            m_SRV = std::exchange(other.m_SRV, nullptr);
            m_DeviceAddress = std::exchange(other.m_DeviceAddress, 0ull);
            m_BuildScratchSize = std::exchange(other.m_BuildScratchSize, 0ull);
            m_UpdateScratchSize = std::exchange(other.m_UpdateScratchSize, 0ull);
            m_AllocatedBytes = std::exchange(other.m_AllocatedBytes, 0ull);
            m_IsBuilt = std::exchange(other.m_IsBuilt, false);
        }
        return *this;
    }

    bool RHIAccelerationStructure::Init(const RHIAccelerationStructureDesc& desc) {
        ScopedRHIOperation operation(desc.DebugName);
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || !device.HasRayTracingInterface()) {
            return device.ObserveResult(nri::Result::UNSUPPORTED, "CreateAccelerationStructure", desc.DebugName);
        }

        if (desc.Type == RHIAccelerationStructureType::BottomLevel && desc.Geometries.empty()) {
            return device.ObserveResult(nri::Result::INVALID_ARGUMENT, "CreateAccelerationStructure", "empty BLAS geometry list");
        }
        if (desc.Type == RHIAccelerationStructureType::TopLevel && desc.InstanceCount == 0u) {
            return device.ObserveResult(nri::Result::INVALID_ARGUMENT, "CreateAccelerationStructure", "zero TLAS instance count");
        }

        const auto& nriCore = device.GetNRICore();
        const auto& nriRT = device.GetNRIRayTracing();
        auto* nativeDevice = device.GetNRIDevice();
        if (!nativeDevice) return false;

        std::vector<nri::BottomLevelGeometryDesc> nriGeometries;
        if (desc.Type == RHIAccelerationStructureType::BottomLevel) {
            nriGeometries.reserve(desc.Geometries.size());
            for (const auto& g : desc.Geometries) {
                nriGeometries.push_back(ToNRIBottomLevelGeometryDesc(g));
            }
        }

        nri::AccelerationStructureDesc nriDesc = {};
        nriDesc.optimizedSize = desc.OptimizedCompactedSize;
        nriDesc.geometries = nriGeometries.empty() ? nullptr : nriGeometries.data();
        nriDesc.geometryOrInstanceNum = (desc.Type == RHIAccelerationStructureType::TopLevel)
            ? desc.InstanceCount
            : static_cast<uint32_t>(nriGeometries.size());
        nriDesc.flags = ToNRIAccelerationStructureBits(desc.Flags);
        nriDesc.type = (desc.Type == RHIAccelerationStructureType::TopLevel)
            ? nri::AccelerationStructureType::TOP_LEVEL
            : nri::AccelerationStructureType::BOTTOM_LEVEL;

        nri::AccelerationStructure* as = nullptr;
        nri::Memory* memory = nullptr;
        nri::Descriptor* srv = nullptr;
        uint64_t allocatedBytes = 0ull;

        auto cleanupRaw = [&]() {
            if (srv && nriCore.DestroyDescriptor) nriCore.DestroyDescriptor(srv);
            if (as && nriRT.DestroyAccelerationStructure) nriRT.DestroyAccelerationStructure(as);
            if (memory && nriCore.FreeMemory) {
                nriCore.FreeMemory(memory);
                if (allocatedBytes > 0ull) {
                    MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_MemoryBlocks, allocatedBytes);
                    MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHIAccelerationStructures, allocatedBytes);
                }
            }
        };

        nri::Result res = ScopedRHIFault::Invoke("CreateAccelerationStructure", [&] {
            return nriRT.CreateAccelerationStructure(*nativeDevice, nriDesc, as);
        });
        if (res != nri::Result::SUCCESS || !as) {
            KITE_CORE_ERROR("RHIAccelerationStructure: CreateAccelerationStructure failed for '{0}' (res={1})",
                            desc.DebugName, static_cast<int32_t>(res));
            return false;
        }

        nri::MemoryDesc memDesc = {};
        nriRT.GetAccelerationStructureMemoryDesc(*as, nri::MemoryLocation::DEVICE, memDesc);
        if (memDesc.size == 0ull || memDesc.size > nriCore.GetDeviceDesc(*nativeDevice).memory.allocationMaxSize) {
            cleanupRaw();
            return device.ObserveResult(nri::Result::INVALID_ARGUMENT, "GetAccelerationStructureMemoryDesc", desc.DebugName);
        }

        nri::AllocateMemoryDesc allocDesc = {};
        allocDesc.size = memDesc.size;
        allocDesc.type = memDesc.type;
        res = ScopedRHIFault::Invoke("AllocateASMemory", [&] {
            return nriCore.AllocateMemory(*nativeDevice, allocDesc, memory);
        });
        if (res != nri::Result::SUCCESS || !memory) {
            cleanupRaw();
            return false;
        }
        allocatedBytes = allocDesc.size;
        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::RHI_MemoryBlocks, allocatedBytes);
        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::RHIAccelerationStructures, allocatedBytes);

        nri::BindAccelerationStructureMemoryDesc bindDesc = {};
        bindDesc.accelerationStructure = as;
        bindDesc.memory = memory;
        bindDesc.offset = 0;
        res = ScopedRHIFault::Invoke("BindASMemory", [&] {
            return nriRT.BindAccelerationStructureMemory(&bindDesc, 1);
        });
        if (res != nri::Result::SUCCESS) {
            cleanupRaw();
            return false;
        }

        if (nriRT.CreateAccelerationStructureDescriptor) {
            res = ScopedRHIFault::Invoke("CreateASDescriptor", [&] {
                return nriRT.CreateAccelerationStructureDescriptor(*as, srv);
            });
            if (res != nri::Result::SUCCESS) {
                cleanupRaw();
                return false;
            }
        }

        nri::Buffer* backingBuffer = nriRT.GetAccelerationStructureBuffer ? nriRT.GetAccelerationStructureBuffer(*as) : nullptr;
        const uint64_t deviceAddress = nriRT.GetAccelerationStructureHandle ? nriRT.GetAccelerationStructureHandle(*as) : 0ull;
        const uint64_t buildScratch = nriRT.GetAccelerationStructureBuildScratchBufferSize ? nriRT.GetAccelerationStructureBuildScratchBufferSize(*as) : 0ull;
        const uint64_t updateScratch = nriRT.GetAccelerationStructureUpdateScratchBufferSize ? nriRT.GetAccelerationStructureUpdateScratchBufferSize(*as) : 0ull;

        if (!backingBuffer || !deviceAddress) {
            cleanupRaw();
            return false;
        }

        if (!desc.DebugName.empty() && nriCore.SetDebugName) {
            nriCore.SetDebugName(as, desc.DebugName.c_str());
        }

        RHIAccelerationStructure candidate;
        candidate.m_Desc = desc;
        candidate.m_AS = as;
        candidate.m_BackingBuffer = backingBuffer;
        candidate.m_Memory = memory;
        candidate.m_SRV = srv;
        candidate.m_DeviceAddress = deviceAddress;
        candidate.m_BuildScratchSize = buildScratch;
        candidate.m_UpdateScratchSize = updateScratch;
        candidate.m_AllocatedBytes = allocatedBytes;
        candidate.m_IsBuilt = false;

        candidate.m_Lease = device.GetResources().Publish(
            RHIResourceKind::AccelerationStructure,
            desc.DebugName,
            { backingBuffer, as, srv },
            [nriCore, nriRT, srv, as, memory, allocatedBytes] {
                if (srv && nriCore.DestroyDescriptor) nriCore.DestroyDescriptor(srv);
                if (as && nriRT.DestroyAccelerationStructure) nriRT.DestroyAccelerationStructure(as);
                if (memory && nriCore.FreeMemory) {
                    nriCore.FreeMemory(memory);
                    if (allocatedBytes > 0ull) {
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_MemoryBlocks, allocatedBytes);
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHIAccelerationStructures, allocatedBytes);
                    }
                }
            });

        if (!candidate.m_Lease.IsLive()) {
            cleanupRaw();
            return false;
        }

        // Acceleration structure buffers originate in RT AS state and transition between
        // ACCELERATION_STRUCTURE_WRITE (build/copy) and ACCELERATION_STRUCTURE_READ (trace).
        if (!device.GetResources().DefineBufferState(
                candidate.m_Lease,
                { nri::AccessBits::ACCELERATION_STRUCTURE_READ, nri::StageBits::ACCELERATION_STRUCTURE })) {
            return false;
        }
        if (srv) {
            device.GetResources().DefineViewAccess(srv, nri::AccessBits::ACCELERATION_STRUCTURE_READ);
        }

        *this = std::move(candidate);
        return true;
    }

    bool RHIAccelerationStructure::InitCompactedFrom(const RHIAccelerationStructure& source,
                                                     uint64_t compactedSizeBytes,
                                                     const std::string& debugName) {
        if (!source.IsValid() || compactedSizeBytes == 0ull) return false;
        RHIAccelerationStructureDesc desc = source.m_Desc;
        desc.OptimizedCompactedSize = compactedSizeBytes;
        desc.Flags = static_cast<RHIAccelerationStructureFlags>(
            static_cast<uint8_t>(desc.Flags) & ~static_cast<uint8_t>(RHIAccelerationStructureFlags::AllowCompaction));
        if (!debugName.empty()) {
            desc.DebugName = debugName;
        } else {
            desc.DebugName = source.m_Desc.DebugName + "_Compacted";
        }
        return Init(desc);
    }

    void RHIAccelerationStructure::Shutdown() {
        m_IsBuilt = false;
        auto& device = RHIDevice::Get();
        if (m_Lease) {
            m_Lease.Reset();
        } else if (device.IsNativeReady() && (m_SRV || m_AS || m_Memory)) {
            const auto nriCore = device.GetNRICore();
            const auto nriRT = device.GetNRIRayTracing();
            auto srv = m_SRV;
            auto as = m_AS;
            auto memory = m_Memory;
            const uint64_t allocatedBytes = m_AllocatedBytes;
            device.ReleaseNative([nriCore, nriRT, srv, as, memory, allocatedBytes] {
                if (srv && nriCore.DestroyDescriptor) nriCore.DestroyDescriptor(srv);
                if (as && nriRT.DestroyAccelerationStructure) nriRT.DestroyAccelerationStructure(as);
                if (memory && nriCore.FreeMemory) {
                    nriCore.FreeMemory(memory);
                    if (allocatedBytes > 0ull) {
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_MemoryBlocks, allocatedBytes);
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHIAccelerationStructures, allocatedBytes);
                    }
                }
            });
        }
        m_AS = nullptr;
        m_BackingBuffer = nullptr;
        m_Memory = nullptr;
        m_SRV = nullptr;
        m_DeviceAddress = 0;
        m_BuildScratchSize = 0;
        m_UpdateScratchSize = 0;
        m_AllocatedBytes = 0;
        m_Desc = {};
    }

    RHIAccelerationStructureRetireQueue::~RHIAccelerationStructureRetireQueue() {
        Flush();
    }

    void RHIAccelerationStructureRetireQueue::Retire(RHIAccelerationStructure&& as, RHICompletionToken token) {
        if (!as.IsValid()) return;
        auto& device = RHIDevice::Get();
        if (!token || device.IsCompleted(token)) {
            as.Shutdown();
            return;
        }
        m_Pending.push_back({ std::move(as), token });
    }

    uint32_t RHIAccelerationStructureRetireQueue::Collect() {
        if (m_Pending.empty()) return 0u;
        auto& device = RHIDevice::Get();
        device.PollCompletedSubmissions();
        uint32_t freed = 0u;
        std::erase_if(m_Pending, [&](PendingEntry& entry) {
            if (!entry.Token || entry.Token.Epoch != device.GetEpoch() || device.IsCompleted(entry.Token)) {
                entry.AS.Shutdown();
                ++freed;
                return true;
            }
            return false;
        });
        return freed;
    }

    void RHIAccelerationStructureRetireQueue::Flush() {
        if (m_Pending.empty()) return;
        auto& device = RHIDevice::Get();
        if (device.IsNativeReady() && device.IsOwnerThread()) {
            for (auto& entry : m_Pending) {
                if (entry.Token && entry.Token.Epoch == device.GetEpoch() && !device.IsCompleted(entry.Token)) {
                    device.WaitForCompletion(entry.Token, 2000u);
                }
                entry.AS.Shutdown();
            }
        } else {
            for (auto& entry : m_Pending) {
                entry.AS.Shutdown();
            }
        }
        m_Pending.clear();
    }

    uint64_t RHIAccelerationStructureRetireQueue::GetPendingBytes() const {
        uint64_t total = 0ull;
        for (const auto& entry : m_Pending) {
            total += entry.AS.GetAllocatedBytes();
        }
        return total;
    }

    uint64_t ComputeRayTracingPipelineHash(const RHIRayTracingPipelineDesc& desc) {
        uint64_t hash = 0xcbf29ce484222325ULL;
        HashCombine64(hash, desc.Layout ? reinterpret_cast<uint64_t>(desc.Layout->GetNative()) : 0ULL);
        HashCombine64(hash, static_cast<uint64_t>(desc.MaxRecursionDepth));
        HashCombine64(hash, static_cast<uint64_t>(desc.MaxPayloadSize));
        HashCombine64(hash, static_cast<uint64_t>(desc.MaxAttributeSize));
        HashCombine64(hash, static_cast<uint64_t>(desc.Flags));
        HashCombine64(hash, static_cast<uint64_t>(desc.Shaders.size()));
        for (const auto& shader : desc.Shaders) {
            HashCombine64(hash, static_cast<uint64_t>(shader.Stage));
            HashCombine64(hash, static_cast<uint64_t>(shader.Format));
            HashCombine64(hash, shader.GetBytecodeHash());
            HashCombine64(hash, Hash64Bytes(shader.EntryPoint.data(), shader.EntryPoint.size()));
        }
        HashCombine64(hash, static_cast<uint64_t>(desc.ShaderGroups.size()));
        for (const auto& group : desc.ShaderGroups) {
            HashCombine64(hash, static_cast<uint64_t>(group.ShaderIndices[0]));
            HashCombine64(hash, static_cast<uint64_t>(group.ShaderIndices[1]));
            HashCombine64(hash, static_cast<uint64_t>(group.ShaderIndices[2]));
        }
        return hash;
    }

    nri::Pipeline* RHIPipelineCache::GetOrCreateRayTracingPipeline(const RHIRayTracingPipelineDesc& desc) {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources() || !rhiDevice.GetCapabilities().SupportsRayTracingPipeline) {
            return nullptr;
        }
        if (!desc.Layout || !desc.Layout->IsValid() || desc.Shaders.empty() || desc.ShaderGroups.empty()) {
            return nullptr;
        }
        for (const auto& shader : desc.Shaders) {
            if (!shader.GetData() || !shader.GetSize()) return nullptr;
        }

        const uint64_t hash = ComputeRayTracingPipelineHash(desc);
        auto it = m_Lookup.find(hash);
        if (it != m_Lookup.end() && !it->second->Lease.IsLive()) {
            m_LRUList.erase(it->second);
            m_Lookup.erase(it);
            it = m_Lookup.end();
        }
        if (it != m_Lookup.end()) {
            m_HitCount++;
            m_LRUList.splice(m_LRUList.begin(), m_LRUList, it->second);
            return it->second->Pipeline;
        }
        m_MissCount++;

        std::vector<nri::ShaderDesc> nriShaders;
        nriShaders.reserve(desc.Shaders.size());
        std::vector<std::string> shaderNames;
        for (const auto& s : desc.Shaders) {
            nriShaders.push_back(s.ToNRIShaderDesc());
            if (!s.SourceName.empty()) shaderNames.push_back(s.SourceName);
        }

        std::vector<nri::ShaderGroupDesc> nriGroups;
        nriGroups.reserve(desc.ShaderGroups.size());
        for (const auto& g : desc.ShaderGroups) {
            nri::ShaderGroupDesc sg{};
            sg.shaderIndices[0] = g.ShaderIndices[0];
            sg.shaderIndices[1] = g.ShaderIndices[1];
            sg.shaderIndices[2] = g.ShaderIndices[2];
            nriGroups.push_back(sg);
        }

        nri::ShaderLibraryDesc libDesc{};
        libDesc.shaders = nriShaders.data();
        libDesc.shaderNum = static_cast<uint32_t>(nriShaders.size());

        nri::RayTracingPipelineDesc rtDesc{};
        rtDesc.pipelineLayout = desc.Layout->GetNative();
        rtDesc.shaderLibrary = &libDesc;
        rtDesc.shaderGroups = nriGroups.data();
        rtDesc.shaderGroupNum = static_cast<uint32_t>(nriGroups.size());
        rtDesc.recursionMaxDepth = desc.MaxRecursionDepth;
        rtDesc.rayPayloadMaxSize = desc.MaxPayloadSize;
        rtDesc.rayHitAttributeMaxSize = desc.MaxAttributeSize;
        rtDesc.flags = desc.Flags;
        rtDesc.cache = rhiDevice.GetDriverPipelineCache();

        const auto nriCore = rhiDevice.GetNRICore();
        const auto& nriRT = rhiDevice.GetNRIRayTracing();
        auto* nativeDevice = rhiDevice.GetNRIDevice();
        if (!nativeDevice || !nriRT.CreateRayTracingPipeline) return nullptr;

        nri::Pipeline* newPipeline = nullptr;
        const nri::Result res = ScopedRHIFault::Invoke("CreateRayTracingPipeline", [&] {
            return nriRT.CreateRayTracingPipeline(*nativeDevice, rtDesc, newPipeline);
        });
        if (res != nri::Result::SUCCESS || !newPipeline) {
            if (newPipeline && nriCore.DestroyPipeline) nriCore.DestroyPipeline(newPipeline);
            KITE_CORE_ERROR("RHIPipelineCache: CreateRayTracingPipeline failed with code {0}", static_cast<int32_t>(res));
            return nullptr;
        }
        rhiDevice.MarkDriverPipelineCacheDirty();

        if (m_LRUList.size() >= m_MaxCapacity && m_MaxCapacity > 0u) {
            const auto& victim = m_LRUList.back();
            m_Lookup.erase(victim.Hash);
            m_LRUList.pop_back();
        }

        PipelineEntry entry;
        entry.Hash = hash;
        entry.Pipeline = newPipeline;
        entry.IsCompute = false;
        entry.ShaderNames = std::move(shaderNames);
        entry.Lease = rhiDevice.GetResources().Publish(
            RHIResourceKind::Pipeline, "RayTracingPipeline", { newPipeline },
            [nriCore, newPipeline] {
                if (nriCore.DestroyPipeline) nriCore.DestroyPipeline(newPipeline);
            },
            { desc.Layout->AcquireLease() });
        if (!entry.Lease.IsLive()) {
            if (nriCore.DestroyPipeline) nriCore.DestroyPipeline(newPipeline);
            return nullptr;
        }

        m_LRUList.push_front(std::move(entry));
        m_Lookup[hash] = m_LRUList.begin();
        return newPipeline;
    }

    bool RHIPipelineCache::WriteShaderGroupIdentifiers(nri::Pipeline* pipeline,
                                                       uint32_t baseShaderGroupIndex,
                                                       uint32_t shaderGroupNum,
                                                       uint32_t dstStride,
                                                       void* dst) const {
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.IsNativeReady() || !rhiDevice.GetCapabilities().SupportsRayTracingPipeline ||
            !pipeline || !dst || shaderGroupNum == 0u || dstStride == 0u) {
            return false;
        }
        const auto& nriRT = rhiDevice.GetNRIRayTracing();
        if (!nriRT.WriteShaderGroupIdentifiers) return false;
        const nri::Result res = nriRT.WriteShaderGroupIdentifiers(
            *pipeline, baseShaderGroupIndex, shaderGroupNum, dstStride, dst);
        return res == nri::Result::SUCCESS;
    }

} // namespace Kite::RHI
