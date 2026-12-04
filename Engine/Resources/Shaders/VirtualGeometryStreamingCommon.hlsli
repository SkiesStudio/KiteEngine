#ifndef KITE_VIRTUAL_GEOMETRY_STREAMING_COMMON_HLSLI
#define KITE_VIRTUAL_GEOMETRY_STREAMING_COMMON_HLSLI

// Byte-locked HLSL mirror of Engine/Renderer/include/Kite/VirtualGeometryStreamingData.hpp

#define KITE_VG_PHYSICAL_SLOT_BYTES       131072u
#define KITE_VG_INVALID_PHYSICAL_SLOT     0xFFFFu
#define KITE_VG_PAGE_REQUEST_CAPACITY     4096u
#define KITE_VG_PAGE_REQ_HASH_CAPACITY    8192u
#define KITE_VG_PAGE_REQ_HASH_EMPTY       0xFFFFFFFFu
#define KITE_VG_PAGE_TABLE_FLAG_RESIDENT  0x80000000u
#define KITE_VG_PAGE_TABLE_FLAG_ROOT      0x40000000u
#define KITE_VG_PAGE_TABLE_SLOT_MASK      0xFFFFu

struct GPUPageRequestHeader {
    uint RequestCount;
    uint DroppedOverflowCount;
    uint MaxRequests;
    uint FrameIndex;
};

struct GPUPageRequestRecord {
    uint AssetRuntimeID;
    uint PageIndex;
    uint PriorityScore;
    uint FrameStamp;
};

struct GPUPageTableEntry {
    uint PhysicalSlotAndFlags;
    uint PageByteOffset;
    uint AssetRuntimeID;
    uint Generation;
};

struct GPUPageFixupCommand {
    uint GlobalPageTableIndex;
    uint PhysicalSlotAndFlags;
    uint GlobalGroupBitIndex;
    uint EnableFlag;
};

// Lock-free open-addressed deduplication accumulator backed by CSCompactPageRequests.
void KiteRecordPageRequest(
    RWStructuredBuffer<uint> hashKeys,
    RWStructuredBuffer<uint> hashPriorities,
    uint hashMask,
    uint assetID,
    uint pageIdx,
    uint priorityScore)
{
    uint key = ((assetID & 0xFFFFu) << 16u) | (pageIdx & 0xFFFFu);
    uint h = (key ^ (key >> 16u)) * 0x45d9f3bu;
    h = h ^ (h >> 16u);
    uint slotBase = h & hashMask;
    uint clampedPrio = max(priorityScore, 1u);

    [unroll]
    for (uint probe = 0u; probe < 16u; ++probe) {
        uint slot = (slotBase + probe) & hashMask;
        uint existing = hashKeys[slot];
        if (existing == key) {
            InterlockedMax(hashPriorities[slot], clampedPrio);
            return;
        }
        if (existing == KITE_VG_PAGE_REQ_HASH_EMPTY) {
            uint prev = KITE_VG_PAGE_REQ_HASH_EMPTY;
            InterlockedCompareExchange(hashKeys[slot], KITE_VG_PAGE_REQ_HASH_EMPTY, key, prev);
            if (prev == KITE_VG_PAGE_REQ_HASH_EMPTY || prev == key) {
                InterlockedMax(hashPriorities[slot], clampedPrio);
                return;
            }
        }
    }
}

#endif
