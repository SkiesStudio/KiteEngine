#include "VirtualGeometryStreamingCommon.hlsli"

#if defined(__spirv__)
struct VGPageRequestPushConstants_t {
    uint MaxRequests;
    uint HashCapacity;
    uint FrameIndex;
    uint SyntheticRequestCount;
};
[[vk::push_constant]] VGPageRequestPushConstants_t g_VGReqPush;
#define u_MaxRequests           (g_VGReqPush.MaxRequests)
#define u_HashCapacity          (g_VGReqPush.HashCapacity)
#define u_FrameIndex            (g_VGReqPush.FrameIndex)
#define u_SyntheticRequestCount (g_VGReqPush.SyntheticRequestCount)
#else
cbuffer VGPageRequestPushConstants : register(b0, space0) {
    uint u_MaxRequests;
    uint u_HashCapacity;
    uint u_FrameIndex;
    uint u_SyntheticRequestCount;
};
#endif

RWStructuredBuffer<GPUPageRequestHeader> g_PageReqHeader         : register(u0, space2);
RWStructuredBuffer<GPUPageRequestRecord> g_PageReqRecords        : register(u1, space2);
RWStructuredBuffer<uint>                 g_PageReqHashKeys       : register(u2, space2);
RWStructuredBuffer<uint>                 g_PageReqHashPriorities : register(u3, space2);

#if defined(KITE_VG_SYNTHETIC_REQUESTS)
StructuredBuffer<GPUPageRequestRecord>   g_SyntheticRequests     : register(t4, space2);

[numthreads(64, 1, 1)]
void CSGenerateSyntheticPageRequests(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= u_SyntheticRequestCount) {
        return;
    }
    GPUPageRequestRecord req = g_SyntheticRequests[tid.x];
    uint hashMask = (u_HashCapacity > 0u) ? (u_HashCapacity - 1u) : 0u;
    KiteRecordPageRequest(
        g_PageReqHashKeys,
        g_PageReqHashPriorities,
        hashMask,
        req.AssetRuntimeID,
        req.PageIndex,
        req.PriorityScore);
}
#else
[numthreads(64, 1, 1)]
void CSClearPageRequests(uint3 tid : SV_DispatchThreadID) {
    if (tid.x == 0u) {
        GPUPageRequestHeader hdr;
        hdr.RequestCount = 0u;
        hdr.DroppedOverflowCount = 0u;
        hdr.MaxRequests = u_MaxRequests;
        hdr.FrameIndex = u_FrameIndex;
        g_PageReqHeader[0] = hdr;
    }
    if (tid.x < u_HashCapacity) {
        g_PageReqHashKeys[tid.x] = KITE_VG_PAGE_REQ_HASH_EMPTY;
        g_PageReqHashPriorities[tid.x] = 0u;
    }
}

[numthreads(64, 1, 1)]
void CSCompactPageRequests(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= u_HashCapacity) {
        return;
    }
    uint key = g_PageReqHashKeys[tid.x];
    if (key == KITE_VG_PAGE_REQ_HASH_EMPTY) {
        return;
    }
    uint outIdx = 0u;
    InterlockedAdd(g_PageReqHeader[0].RequestCount, 1u, outIdx);
    if (outIdx >= u_MaxRequests) {
        InterlockedAdd(g_PageReqHeader[0].DroppedOverflowCount, 1u);
        return;
    }
    GPUPageRequestRecord rec;
    rec.AssetRuntimeID = (key >> 16u) & 0xFFFFu;
    rec.PageIndex = key & 0xFFFFu;
    rec.PriorityScore = g_PageReqHashPriorities[tid.x];
    rec.FrameStamp = u_FrameIndex;
    g_PageReqRecords[outIdx] = rec;
}
#endif
