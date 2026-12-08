#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <NRI.h>
#include <Extensions/NRIRayTracing.h>

#include <cstdint>
#include <glm/glm.hpp>
#include <span>
#include <string>
#include <vector>

namespace Kite::RHI {

    enum class RHIAccelerationStructureType : uint8_t {
        BottomLevel = 0,
        TopLevel    = 1
    };

    enum class RHIAccelerationStructureFlags : uint8_t {
        None             = 0,
        AllowUpdate      = 1 << 0,
        AllowCompaction  = 1 << 1,
        AllowDataAccess  = 1 << 2,
        PreferFastTrace  = 1 << 3,
        PreferFastBuild  = 1 << 4,
        MinimizeMemory   = 1 << 5
    };

    inline constexpr RHIAccelerationStructureFlags operator|(RHIAccelerationStructureFlags a, RHIAccelerationStructureFlags b) {
        return static_cast<RHIAccelerationStructureFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
    }
    inline constexpr RHIAccelerationStructureFlags operator&(RHIAccelerationStructureFlags a, RHIAccelerationStructureFlags b) {
        return static_cast<RHIAccelerationStructureFlags>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
    }
    inline RHIAccelerationStructureFlags& operator|=(RHIAccelerationStructureFlags& a, RHIAccelerationStructureFlags b) {
        a = a | b;
        return a;
    }

    enum class RHIBottomLevelGeometryFlags : uint8_t {
        None               = 0,
        Opaque             = 1 << 0,
        NoDuplicateAnyHit  = 1 << 1
    };

    inline constexpr RHIBottomLevelGeometryFlags operator|(RHIBottomLevelGeometryFlags a, RHIBottomLevelGeometryFlags b) {
        return static_cast<RHIBottomLevelGeometryFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
    }
    inline constexpr RHIBottomLevelGeometryFlags operator&(RHIBottomLevelGeometryFlags a, RHIBottomLevelGeometryFlags b) {
        return static_cast<RHIBottomLevelGeometryFlags>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
    }

    struct RHIBottomLevelTrianglesDesc {
        const nri::Buffer* VertexBuffer = nullptr;
        uint64_t VertexOffset = 0;
        uint32_t VertexCount = 0;
        uint16_t VertexStride = 0;
        nri::Format VertexFormat = nri::Format::RGB32_SFLOAT;

        const nri::Buffer* IndexBuffer = nullptr;
        uint64_t IndexOffset = 0;
        uint32_t IndexCount = 0;
        nri::IndexType IndexType = nri::IndexType::UINT32;

        const nri::Buffer* TransformBuffer = nullptr;
        uint64_t TransformOffset = 0;
    };

    struct RHIBottomLevelGeometryDesc {
        RHIBottomLevelGeometryFlags Flags = RHIBottomLevelGeometryFlags::Opaque;
        nri::BottomLevelGeometryType Type = nri::BottomLevelGeometryType::TRIANGLES;
        RHIBottomLevelTrianglesDesc Triangles{};
        nri::BottomLevelAabbsDesc Aabbs{};
    };

    struct RHIAccelerationStructureDesc {
        RHIAccelerationStructureType Type = RHIAccelerationStructureType::BottomLevel;
        RHIAccelerationStructureFlags Flags = RHIAccelerationStructureFlags::PreferFastTrace;
        std::vector<RHIBottomLevelGeometryDesc> Geometries;
        uint32_t InstanceCount = 0;
        uint64_t OptimizedCompactedSize = 0;
        std::string DebugName = "RHIAccelerationStructure";

        static RHIAccelerationStructureDesc BottomLevel(
            std::vector<RHIBottomLevelGeometryDesc> geometries,
            RHIAccelerationStructureFlags flags = RHIAccelerationStructureFlags::PreferFastTrace,
            std::string debugName = "RHI_BLAS") {
            RHIAccelerationStructureDesc desc;
            desc.Type = RHIAccelerationStructureType::BottomLevel;
            desc.Flags = flags;
            desc.Geometries = std::move(geometries);
            desc.DebugName = std::move(debugName);
            return desc;
        }

        static RHIAccelerationStructureDesc TopLevel(
            uint32_t maxInstances,
            RHIAccelerationStructureFlags flags = RHIAccelerationStructureFlags::PreferFastTrace,
            std::string debugName = "RHI_TLAS") {
            RHIAccelerationStructureDesc desc;
            desc.Type = RHIAccelerationStructureType::TopLevel;
            desc.Flags = flags;
            desc.InstanceCount = maxInstances;
            desc.DebugName = std::move(debugName);
            return desc;
        }
    };

    struct RHITopLevelInstanceDesc {
        glm::mat4 Transform{ 1.0f };
        uint32_t InstanceID = 0;       // 24-bit user ID in shader InstanceID()
        uint8_t Mask = 0xFFu;          // 8-bit visibility mask
        uint32_t SBTOffset = 0;        // 24-bit hit group record offset
        nri::TopLevelInstanceBits Flags = nri::TopLevelInstanceBits::NONE;
        uint64_t BLASDeviceAddress = 0;
    };

    KITE_API nri::TopLevelInstance PackTopLevelInstance(const RHITopLevelInstanceDesc& desc);
    KITE_API nri::AccelerationStructureBits ToNRIAccelerationStructureBits(RHIAccelerationStructureFlags flags);
    KITE_API nri::BottomLevelGeometryDesc ToNRIBottomLevelGeometryDesc(const RHIBottomLevelGeometryDesc& desc);

    class RHIAccelerationStructure {
    public:
        RHIAccelerationStructure() = default;
        KITE_API ~RHIAccelerationStructure();

        RHIAccelerationStructure(const RHIAccelerationStructure&) = delete;
        RHIAccelerationStructure& operator=(const RHIAccelerationStructure&) = delete;

        KITE_API RHIAccelerationStructure(RHIAccelerationStructure&& other) noexcept;
        KITE_API RHIAccelerationStructure& operator=(RHIAccelerationStructure&& other) noexcept;

        KITE_API bool Init(const RHIAccelerationStructureDesc& desc);
        KITE_API bool InitCompactedFrom(const RHIAccelerationStructure& source, uint64_t compactedSizeBytes, const std::string& debugName = {});
        KITE_API void Shutdown();

        bool IsValid() const { return m_AS != nullptr && m_Lease.IsLive(); }
        bool IsBuilt() const { return IsValid() && m_IsBuilt; }
        void MarkBuilt(bool built = true) { m_IsBuilt = built; }

        RHIAccelerationStructureType GetType() const { return m_Desc.Type; }
        const RHIAccelerationStructureDesc& GetDesc() const { return m_Desc; }
        uint32_t GetGeometryOrInstanceCapacity() const {
            return m_Desc.Type == RHIAccelerationStructureType::TopLevel
                ? m_Desc.InstanceCount
                : static_cast<uint32_t>(m_Desc.Geometries.size());
        }

        RHIResourceHandle GetHandle() const { return m_Lease.GetHandle(); }
        RHIResourceLease AcquireLease() const { return m_Lease; }

        nri::AccelerationStructure* GetNative() const { return IsValid() ? m_AS : nullptr; }
        nri::Buffer* GetBackingBuffer() const { return IsValid() ? m_BackingBuffer : nullptr; }
        nri::Descriptor* GetSRV() const { return IsValid() ? m_SRV : nullptr; }
        uint64_t GetDeviceAddress() const { return IsValid() ? m_DeviceAddress : 0ull; }
        uint64_t GetBuildScratchSize() const { return IsValid() ? m_BuildScratchSize : 0ull; }
        uint64_t GetUpdateScratchSize() const { return IsValid() ? m_UpdateScratchSize : 0ull; }
        uint64_t GetAllocatedBytes() const { return IsValid() ? m_AllocatedBytes : 0ull; }

        operator nri::AccelerationStructure*() const { return GetNative(); }

    private:
        RHIResourceLease m_Lease;
        RHIAccelerationStructureDesc m_Desc{};
        nri::AccelerationStructure* m_AS = nullptr;
        nri::Buffer* m_BackingBuffer = nullptr;
        nri::Memory* m_Memory = nullptr;
        nri::Descriptor* m_SRV = nullptr;
        uint64_t m_DeviceAddress = 0;
        uint64_t m_BuildScratchSize = 0;
        uint64_t m_UpdateScratchSize = 0;
        uint64_t m_AllocatedBytes = 0;
        bool m_IsBuilt = false;
    };

    // Defers destruction of retired AS wrappers (e.g. uncompacted BLASes or
    // resized TLASes) until their associated RHICompletionToken retires on GPU.
    class RHIAccelerationStructureRetireQueue {
    public:
        KITE_API ~RHIAccelerationStructureRetireQueue();

        KITE_API void Retire(RHIAccelerationStructure&& as, RHICompletionToken token);
        KITE_API uint32_t Collect();
        KITE_API void Flush();

        size_t GetPendingCount() const { return m_Pending.size(); }
        KITE_API uint64_t GetPendingBytes() const;

    private:
        struct PendingEntry {
            RHIAccelerationStructure AS;
            RHICompletionToken Token;
        };
        std::vector<PendingEntry> m_Pending;
    };

} // namespace Kite::RHI
