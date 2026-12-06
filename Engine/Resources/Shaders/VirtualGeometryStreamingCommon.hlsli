#ifndef KITE_VIRTUAL_GEOMETRY_STREAMING_COMMON_HLSLI
#define KITE_VIRTUAL_GEOMETRY_STREAMING_COMMON_HLSLI

// Byte-locked HLSL mirror of Engine/Renderer/include/Kite/VirtualGeometryStreamingData.hpp

#define KITE_VG_PHYSICAL_SLOT_BYTES       131072u
#define KITE_VG_INVALID_PHYSICAL_SLOT     0xFFFFu
#define KITE_VG_INVALID_PAGE_TABLE_INDEX  0xFFFFFFFFu
#define KITE_VG_INVALID_GROUP_BIT_INDEX   0xFFFFFFFFu
#define KITE_VG_INVALID_GROUP_INDEX       0xFFFFFFFFu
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

struct GPUStreamingNodeDesc {
    uint  ParentGroupIndex;
    uint  ChildGroupIndex;
    uint  OwnAndChildPage; // bits0..15=OwnPageIndex, bits16..31=ChildPageIndex
    uint  LevelAndFlags;   // bits0..15=Level, bit16=IsRoot
    float SelfError;
    float ParentError;
    uint  AssetRuntimeID;
    uint  GroupBitBase;
};

struct GPUStreamingCutOutput {
    uint DAGNodeIndex;
    uint ResultCode;   // 1=ExactResident, 2=AncestorFallback
    uint PhysicalSlot;
    uint OwnPageIndex;
};

#define KITE_VG_INSTANCE_FLAG_RESIDENT_ROOT 1u

struct GPUInstanceStreamingDesc {
    uint AssetRuntimeID;
    uint PageTableOffset;
    uint GroupBitOffset;
    uint ClusterPageMapOffset;

    uint GroupPageMapOffset;
    uint ClusterCount;
    uint GroupCount;
    uint Flags;
};

inline uint KitePackVGPageRef(uint pageIdx, uint auxValue) {
    return (pageIdx & 0xFFFFu) | ((auxValue & 0xFFFFu) << 16u);
}

inline uint KiteUnpackVGPageRefPage(uint packedRef) {
    return packedRef & 0xFFFFu;
}

inline uint KiteUnpackVGPageRefAux(uint packedRef) {
    return (packedRef >> 16u) & 0xFFFFu;
}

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

bool KiteIsGroupResident(StructuredBuffer<uint> groupResidencyMask, uint globalGroupBitIndex) {
    uint wordIdx = globalGroupBitIndex >> 5u;
    uint bitMask = 1u << (globalGroupBitIndex & 31u);
    return (groupResidencyMask[wordIdx] & bitMask) != 0u;
}

// Evaluates a DAG node against live GPU PageTable & GroupResidencyMask:
//   0 = Not part of active cut (non-resident own/parent page, parent cut too fine, or resident child handles it)
//   1 = Selected at target error (ExactResident)
//   2 = Selected as Coarser Resident Ancestor Fallback while desired child group is missing (emits PageRequest)
uint KiteEvaluateStreamingCutNode(
    StructuredBuffer<GPUPageTableEntry> pageTable,
    StructuredBuffer<uint> groupResidencyMask,
    RWStructuredBuffer<uint> reqHashKeys,
    RWStructuredBuffer<uint> reqHashPriorities,
    uint pageTableBase,
    uint hashMask,
    GPUStreamingNodeDesc node,
    float errorThreshold,
    out uint outPhysicalSlot,
    out uint outOwnPageIndex)
{
    outPhysicalSlot = KITE_VG_INVALID_PHYSICAL_SLOT;
    uint ownPage = node.OwnAndChildPage & 0xFFFFu;
    uint childPage = (node.OwnAndChildPage >> 16u) & 0xFFFFu;
    outOwnPageIndex = ownPage;

    GPUPageTableEntry ownEntry = pageTable[pageTableBase + ownPage];
    if ((ownEntry.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_FLAG_RESIDENT) == 0u) {
        return 0u;
    }

    if (node.ParentGroupIndex != KITE_VG_INVALID_GROUP_INDEX) {
        if (!KiteIsGroupResident(groupResidencyMask, node.GroupBitBase + node.ParentGroupIndex)) {
            return 0u;
        }
    }

    if (node.ParentError <= errorThreshold) {
        return 0u;
    }

    bool wantsRefine = (node.ChildGroupIndex != KITE_VG_INVALID_GROUP_INDEX) && (node.SelfError > errorThreshold);
    if (!wantsRefine) {
        outPhysicalSlot = ownEntry.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_SLOT_MASK;
        return 1u;
    }

    if (KiteIsGroupResident(groupResidencyMask, node.GroupBitBase + node.ChildGroupIndex)) {
        return 0u;
    }

    if (childPage != 0xFFFFu) {
        float ratio = node.SelfError / max(errorThreshold, 1e-3f);
        uint prio = clamp(uint(ratio * 100.0f), 1u, 1000000u);
        KiteRecordPageRequest(reqHashKeys, reqHashPriorities, hashMask, node.AssetRuntimeID, childPage, prio);
    }

    outPhysicalSlot = ownEntry.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_SLOT_MASK;
    return 2u;
}

#endif
