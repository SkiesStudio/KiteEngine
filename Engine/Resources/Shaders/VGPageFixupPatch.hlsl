#include "VirtualGeometryStreamingCommon.hlsli"

#if defined(KITE_VG_STREAMING_CUT_EVAL)

#if defined(__spirv__)
struct VGStreamingCutPushConstants_t {
    uint NodeCount;
    uint PageTableBase;
    uint HashMask;
    uint MaxOutputs;
    float ErrorThreshold;
    uint ClearOutputsOnly;
    uint Pad0;
    uint Pad1;
};
[[vk::push_constant]] VGStreamingCutPushConstants_t g_VGCutPush;
#define u_NodeCount        (g_VGCutPush.NodeCount)
#define u_PageTableBase    (g_VGCutPush.PageTableBase)
#define u_HashMask         (g_VGCutPush.HashMask)
#define u_MaxOutputs       (g_VGCutPush.MaxOutputs)
#define u_ErrorThreshold   (g_VGCutPush.ErrorThreshold)
#define u_ClearOutputsOnly (g_VGCutPush.ClearOutputsOnly)
#else
cbuffer VGStreamingCutPushConstants : register(b0, space0) {
    uint  u_NodeCount;
    uint  u_PageTableBase;
    uint  u_HashMask;
    uint  u_MaxOutputs;
    float u_ErrorThreshold;
    uint  u_ClearOutputsOnly;
    uint  u_Pad0;
    uint  u_Pad1;
};
#endif

StructuredBuffer<GPUPageTableEntry>     g_PageTableSRV          : register(t0, space2);
StructuredBuffer<uint>                  g_GroupResidencyMaskSRV : register(t1, space2);
StructuredBuffer<GPUStreamingNodeDesc>  g_StreamingNodes        : register(t2, space2);
RWStructuredBuffer<uint>                g_PageReqHashKeys       : register(u3, space2);
RWStructuredBuffer<uint>                g_PageReqHashPriorities : register(u4, space2);
RWStructuredBuffer<GPUStreamingCutOutput> g_CutOutputs          : register(u5, space2);
RWStructuredBuffer<uint>                g_CutCounters           : register(u6, space2);

[numthreads(64, 1, 1)]
void CSEvaluateStreamingCut(uint3 tid : SV_DispatchThreadID) {
    if (u_ClearOutputsOnly != 0u) {
        if (tid.x < 4u) {
            g_CutCounters[tid.x] = 0u;
        }
        return;
    }

    if (tid.x >= u_NodeCount) {
        return;
    }

    GPUStreamingNodeDesc node = g_StreamingNodes[tid.x];
    uint physSlot = KITE_VG_INVALID_PHYSICAL_SLOT;
    uint ownPage = 0u;
    uint code = KiteEvaluateStreamingCutNode(
        g_PageTableSRV,
        g_GroupResidencyMaskSRV,
        g_PageReqHashKeys,
        g_PageReqHashPriorities,
        u_PageTableBase,
        u_HashMask,
        node,
        u_ErrorThreshold,
        physSlot,
        ownPage);

    if (code == 0u) {
        return;
    }

    uint outIdx = 0u;
    InterlockedAdd(g_CutCounters[0], 1u, outIdx);
    InterlockedAdd(g_CutCounters[code], 1u);

    if (outIdx < u_MaxOutputs) {
        GPUStreamingCutOutput outRec;
        outRec.DAGNodeIndex = tid.x;
        outRec.ResultCode = code;
        outRec.PhysicalSlot = physSlot;
        outRec.OwnPageIndex = ownPage;
        g_CutOutputs[outIdx] = outRec;
    } else {
        InterlockedAdd(g_CutCounters[3], 1u);
    }
}

#else

#if defined(__spirv__)
struct VGPageFixupPushConstants_t {
    uint CommandOffset;
    uint CommandCount;
    uint MaxPageTableEntries;
    uint MaxGroupMaskWords;
};
[[vk::push_constant]] VGPageFixupPushConstants_t g_VGFixupPush;
#define u_CommandOffset       (g_VGFixupPush.CommandOffset)
#define u_CommandCount        (g_VGFixupPush.CommandCount)
#define u_MaxPageTableEntries (g_VGFixupPush.MaxPageTableEntries)
#define u_MaxGroupMaskWords   (g_VGFixupPush.MaxGroupMaskWords)
#else
cbuffer VGPageFixupPushConstants : register(b0, space0) {
    uint u_CommandOffset;
    uint u_CommandCount;
    uint u_MaxPageTableEntries;
    uint u_MaxGroupMaskWords;
};
#endif

RWStructuredBuffer<GPUPageTableEntry>   g_PageTable          : register(u0, space2);
RWStructuredBuffer<uint>                g_GroupResidencyMask : register(u1, space2);
StructuredBuffer<GPUPageFixupCommand>   g_FixupCommands      : register(t2, space2);

[numthreads(64, 1, 1)]
void CSClearPageTables(uint3 tid : SV_DispatchThreadID) {
    if (tid.x < u_MaxPageTableEntries) {
        GPUPageTableEntry emptyEntry;
        emptyEntry.PhysicalSlotAndFlags = KITE_VG_INVALID_PHYSICAL_SLOT;
        emptyEntry.PageByteOffset = 0u;
        emptyEntry.AssetRuntimeID = 0u;
        emptyEntry.Generation = 0u;
        g_PageTable[tid.x] = emptyEntry;
    }
    if (tid.x < u_MaxGroupMaskWords) {
        g_GroupResidencyMask[tid.x] = 0u;
    }
}

[numthreads(64, 1, 1)]
void CSApplyPageFixups(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= u_CommandCount) {
        return;
    }

    GPUPageFixupCommand cmd = g_FixupCommands[u_CommandOffset + tid.x];
    if (cmd.GlobalPageTableIndex < u_MaxPageTableEntries) {
        uint idx = cmd.GlobalPageTableIndex;
        bool isResident = (cmd.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_FLAG_RESIDENT) != 0u;
        uint slot = cmd.PhysicalSlotAndFlags & KITE_VG_PAGE_TABLE_SLOT_MASK;
        GPUPageTableEntry entry;
        entry.PhysicalSlotAndFlags = isResident ? cmd.PhysicalSlotAndFlags : KITE_VG_INVALID_PHYSICAL_SLOT;
        entry.PageByteOffset = isResident ? (slot * KITE_VG_PHYSICAL_SLOT_BYTES) : 0u;
        entry.AssetRuntimeID = (cmd.EnableFlag >> 16u) & 0xFFFFu;
        entry.Generation = g_PageTable[idx].Generation + 1u;
        g_PageTable[idx] = entry;
    }

    if (cmd.GlobalGroupBitIndex != KITE_VG_INVALID_GROUP_BIT_INDEX) {
        uint wordIdx = cmd.GlobalGroupBitIndex >> 5u;
        uint bitMask = 1u << (cmd.GlobalGroupBitIndex & 31u);
        if (wordIdx < u_MaxGroupMaskWords) {
            if ((cmd.EnableFlag & 1u) != 0u) {
                InterlockedOr(g_GroupResidencyMask[wordIdx], bitMask);
            } else {
                InterlockedAnd(g_GroupResidencyMask[wordIdx], ~bitMask);
            }
        }
    }
}

#endif
