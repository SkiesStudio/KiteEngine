#pragma once

#include <Kite/GPUInstanceData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <NRI.h>
#include <Extensions/NRIMeshShader.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kClusterDAGGPUMagic             = 0x47414443u; // 'CDAG'
    inline constexpr uint32_t kClusterDAGGPUVersion           = 1u;
    inline constexpr uint32_t kClusterDAGQuantizedMagic       = 0x51474443u; // 'CDGQ'
    inline constexpr uint32_t kClusterDAGQuantizedVersion     = 2u;
    inline constexpr uint32_t kClusterDAGBVHMagic             = 0x48564243u; // 'CBVH'
    inline constexpr uint32_t kClusterDAGBVHVersion           = 1u;
    inline constexpr uint32_t kClusterDAGBVHFanout            = 4u;
    inline constexpr uint32_t kClusterDAGBVHMaxDepth          = 10u;
    inline constexpr uint32_t kClusterBVHSlotFlagValid        = 1u << 0;
    inline constexpr uint32_t kClusterBVHSlotFlagLeaf         = 1u << 1;
    inline constexpr uint32_t kDAGCutFlagEnableFrustum        = 1u << 0;
    inline constexpr uint32_t kDAGCutFlagEnableNormalCone     = 1u << 1;
    inline constexpr uint32_t kDAGCutFlagEnableHiZ            = 1u << 2;
    inline constexpr uint32_t kDAGCutFlagEnableQueueRoute     = 1u << 3;
    inline constexpr uint32_t kDAGCutFlagEnableVPAGStreaming  = 1u << 4;
    inline constexpr uint32_t kDAGCutFlagForceVPAGToSW        = 1u << 5;
    inline constexpr uint32_t kDAGCutFlagEnableProgSW         = 1u << 6;
    inline constexpr uint32_t kDAGCutFlagEnableTessellation   = 1u << 7;
    inline constexpr uint32_t kDAGCutFlagFreezeLODCut         = 1u << 8;
    inline constexpr uint32_t kDAGCutFlagFreezeLODPerspective = 1u << 9;
    inline constexpr uint32_t kClusterBVHQueueLegacyCDAGBit    = 0x80000000u;
    inline constexpr uint32_t kClusterBVHQueueLeafSlotBit      = 0x40000000u;
    inline constexpr uint32_t kClusterBVHQueueSingleClusterBit = 0x20000000u;
    inline constexpr uint32_t kClusterDAGMaxInstances         = 131072u;
    inline constexpr uint32_t kClusterDAGMaxQueueNodes        = 1048576u;

    enum class ClusterRasterQueueKind : uint32_t {
        SW           = 0u,
        HW           = 1u,
        Programmable = 2u
    };

    struct GPUBVHQueueNode {
        uint32_t InputIndex = 0u;
        uint32_t BVHNodeOrTag = 0u;
    };
    static_assert(sizeof(GPUBVHQueueNode) == 8, "GPUBVHQueueNode must be 8 bytes");

    struct alignas(16) GPUBVHDispatchArg {
        uint32_t DispatchX = 0u;
        uint32_t DispatchY = 1u;
        uint32_t DispatchZ = 1u;
        uint32_t ActiveCount = 0u;
    };
    static_assert(sizeof(GPUBVHDispatchArg) == 16, "GPUBVHDispatchArg must be 16 bytes");

    struct GPUBVHTraversePushConstants {
        uint32_t SrcQueue = 0u;
        uint32_t DstQueue = 1u;
        uint32_t LevelPass = 0u;
        uint32_t MaxQueueNodes = 65536u;
        uint32_t Phase = 0u;
        uint32_t Pad0 = 0u;
        uint32_t Pad1 = 0u;
        uint32_t Pad2 = 0u;
    };
    static_assert(sizeof(GPUBVHTraversePushConstants) == 32, "GPUBVHTraversePushConstants must be 32 bytes");
    inline constexpr int32_t  kClusterDAGDefaultStepShift     = -13;
    inline constexpr int32_t  kClusterDAGQuantizedDeltaBias   = 8192;
    inline constexpr uint32_t kClusterDAGInvalidIndex         = 0xFFFFFFFFu;
    inline constexpr uint32_t kClusterDAGMaxGPUNodesPerMesh   = 4096u;
    inline constexpr uint32_t kClusterDAGMaxGPUGroupsPerMesh  = 2048u;
    inline constexpr uint32_t kClusterDAGMaxLevels            = 16u;
    inline constexpr uint32_t kClusterDAGTelemetryCount       = 16u;

    struct GPUClusterDAGQuantizedVertex {
        uint32_t Word0 = 0u;
        uint32_t Word1 = 0u;
        uint32_t Word2 = 0u;
    };
    static_assert(sizeof(GPUClusterDAGQuantizedVertex) == 12);

    struct alignas(16) GPUClusterDAGQuantizedHeader {
        int32_t OriginX = 0;
        int32_t OriginY = 0;
        int32_t OriginZ = 0;
        int32_t QuantizeStepShift = kClusterDAGDefaultStepShift;
        float UVMinX = 0.0f;
        float UVMinY = 0.0f;
        float UVRangeX = 0.0f;
        float UVRangeY = 0.0f;
        uint32_t VertexByteOffset = 0u;
        uint32_t TriangleByteOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t TriangleCount = 0u;
    };
    static_assert(sizeof(GPUClusterDAGQuantizedHeader) == 48);

    struct alignas(16) GPUClusterDAGQuantizedPayloadHeader {
        uint32_t Magic = kClusterDAGQuantizedMagic;
        uint32_t Version = kClusterDAGQuantizedVersion;
        uint32_t NodeCount = 0u;
        int32_t QuantizeStepShift = kClusterDAGDefaultStepShift;
        uint32_t HeadersByteOffset = 0u;
        uint32_t VerticesByteOffset = 0u;
        uint32_t TrianglesByteOffset = 0u;
        uint32_t TotalPayloadBytes = 0u;
    };
    static_assert(sizeof(GPUClusterDAGQuantizedPayloadHeader) == 32);

    /// Byte-locked 64-byte 4-way Cluster BVH child slot (mirrors `ClusterBVHChildSlot` / `ClusterDAGCommon.hlsli`).
    struct alignas(16) GPUClusterBVHChildSlot {
        glm::vec4 BoundsMinAndMaxParentError{ 0.0f };
        glm::vec4 BoundsMaxAndMinSelfError{ 0.0f };
        glm::vec4 LODSphere{ 0.0f };
        uint32_t ChildOffset = 0u;
        uint32_t ChildCount = 0u;
        uint32_t Flags = 0u;
        uint32_t MaterialMaskOrSlot = 0u;
    };
    static_assert(sizeof(GPUClusterBVHChildSlot) == 64, "GPUClusterBVHChildSlot must be 64 bytes");

    /// Byte-locked 256-byte 4-way Cluster BVH node.
    struct alignas(16) GPUClusterBVHNode {
        GPUClusterBVHChildSlot Children[kClusterDAGBVHFanout]{};
    };
    static_assert(sizeof(GPUClusterBVHNode) == 256, "GPUClusterBVHNode must be 256 bytes");

    /// Byte-locked 64-byte GPU Cluster BVH header.
    struct alignas(16) GPUClusterBVHHeader {
        uint32_t Magic = kClusterDAGBVHMagic;
        uint32_t Version = kClusterDAGBVHVersion;
        uint32_t BVHNodeCount = 0u;
        uint32_t BVHClusterIndexCount = 0u;

        uint32_t RootBVHNodeIndex = 0u;
        uint32_t MaxBVHDepth = 0u;
        uint32_t TotalDAGNodeCount = 0u;
        uint32_t ParentErrorsByteOffset = 0u;

        uint32_t BVHNodesByteOffset = 0u;
        uint32_t ClusterIndicesByteOffset = 0u;
        uint32_t DAGNodesByteOffset = 0u;
        uint32_t TotalBlobBytes = 0u;

        uint32_t LevelCount = 0u;
        uint32_t IndicesByteOffset = 0u;
        uint32_t GeometryHashLo = 0u;
        uint32_t GeometryHashHi = 0u;
    };
    static_assert(sizeof(GPUClusterBVHHeader) == 64, "GPUClusterBVHHeader must be 64 bytes");

    inline constexpr uint32_t kDAGCutModeNormal               = 0u;
    inline constexpr uint32_t kSelectedClusterFlagDiscreteFallback = 1u << 0;
    inline constexpr uint32_t kSelectedClusterFlagCoarserCutUsed   = 1u << 1;
    inline constexpr uint32_t kSelectedClusterFlagCoarserCut       = kSelectedClusterFlagCoarserCutUsed;
    inline constexpr uint32_t kSelectedClusterFlagQuantizedCDAG    = 1u << 2;
    inline constexpr uint32_t kSelectedClusterFlagSWRaster         = 1u << 3;
    inline constexpr uint32_t kSelectedClusterFlagDeformedArena    = 1u << 4;
    inline constexpr uint32_t kSelectedClusterFlagVPAGPagePool     = 1u << 5;
    inline constexpr uint32_t kSelectedClusterFlagSWProg           = 1u << 6;
    inline constexpr uint32_t kSelectedClusterFlagTessellated      = 1u << 7;

    /// Byte-locked 64-byte header at `hierOff + 0` inside UnifiedGeometryArena (`space8`).
    struct alignas(16) GPUClusterDAGHeader {
        uint32_t Magic                  = kClusterDAGGPUMagic;
        uint32_t Version                = kClusterDAGGPUVersion;
        uint32_t NodeCount              = 0u;
        uint32_t GroupCount             = 0u;

        uint32_t RootNodeCount          = 0u;
        uint32_t LevelCount             = 0u;
        uint32_t TotalIndexCount        = 0u;
        uint32_t Flags                  = 0u;

        uint32_t GroupsByteOffset       = 0u;
        uint32_t NodesByteOffset        = 0u;
        uint32_t GroupMembersByteOffset = 0u;
        uint32_t RootListByteOffset     = 0u;

        uint32_t IndicesByteOffset      = 0u;
        uint32_t TotalBlobBytes         = 0u;
        uint32_t GeometryHashLo         = 0u;
        uint32_t GeometryHashHi         = 0u;
    };
    static_assert(sizeof(GPUClusterDAGHeader) == 64, "GPUClusterDAGHeader must be 64 bytes");

    /// Byte-locked 128-byte per-level group range table at `hierOff + 64`.
    struct alignas(16) GPUClusterDAGLevelTable {
        uint32_t LevelGroupOffsets[16]{};
        uint32_t LevelGroupCounts[16]{};
    };
    static_assert(sizeof(GPUClusterDAGLevelTable) == 128, "GPUClusterDAGLevelTable must be 128 bytes");

    /// Byte-locked 48-byte DAG group replacement record.
    struct alignas(16) GPUClusterDAGGroup {
        glm::vec4 BoundsSphere{ 0.0f }; // xyz = local center, w = local radius
        float     Error        = 0.0f;
        uint32_t  ChildLevel   = 0u;
        uint32_t  MaterialSlot = 0u;
        uint32_t  Flags        = 0u;
        uint32_t  ChildOffset  = 0u; // uint32 element offset relative to GroupMembersByteOffset
        uint32_t  ChildCount   = 0u;
        uint32_t  ParentOffset = 0u; // uint32 element offset relative to GroupMembersByteOffset
        uint32_t  ParentCount  = 0u;
    };
    static_assert(sizeof(GPUClusterDAGGroup) == 48, "GPUClusterDAGGroup must be 48 bytes");

    /// Byte-locked 96-byte DAG cluster node record.
    struct alignas(16) GPUClusterDAGNode {
        glm::vec4  SelfSphere{ 0.0f };        // xyz = center, w = radius
        glm::vec4  ParentSphere{ 0.0f };      // xyz = center, w = radius
        glm::vec4  ConeApexAndCutoff{ 0.0f }; // xyz = apex, w = cutoff
        glm::vec4  ConeAxisAndError{ 0.0f };  // xyz = axis, w = SelfError
        glm::uvec4 IndexRangeAndMeta{ 0u };   // x = LocalIndexOffset, y = IndexCount, z = Level, w = MaterialSlot
        glm::uvec4 LinksAndFlags{ 0u };       // x = NodeIndex, y = ParentGroupIndex, z = ChildGroupIndex, w = Flags
    };
    static_assert(sizeof(GPUClusterDAGNode) == 96, "GPUClusterDAGNode must be 96 bytes");

    /// Byte-locked 32-byte selected cut output shared by indexed rasterization and Task/Mesh routes.
    struct alignas(16) GPUSelectedCluster {
        uint32_t InstanceIndex      = 0u;
        uint32_t ClusterIndex       = kClusterDAGInvalidIndex; // 0xFFFFFFFF = discrete LOD fallback
        uint32_t FirstIndex         = 0u;
        uint32_t IndexCount         = 0u;
        int32_t  BaseVertex         = 0;
        uint32_t MaterialIndex      = 0u;
        uint32_t Flags              = 0u;
        uint32_t GeometryGeneration = 1u;
    };
    static_assert(sizeof(GPUSelectedCluster) == 32, "GPUSelectedCluster must be 32 bytes");

    /// Byte-locked 32-byte per-instance cut selection input (`t5, space2`).
    struct alignas(16) DAGInstanceInput {
        uint32_t InstanceIndex            = 0u;
        uint32_t MaterialIndex            = 0u;
        uint32_t MaterialFlags            = kVisMaterialFlagBuiltInOpaque;
        uint32_t PartitionBase            = 1u;
        uint32_t ForceDiscreteLOD         = 0u;
        uint32_t MaxLocalClustersOverride = 0u;
        uint32_t Reserved0                = 0u;
        uint32_t Reserved1                = 0u;
    };
    static_assert(sizeof(DAGInstanceInput) == 32, "DAGInstanceInput must be 32 bytes");

    /// Byte-locked 304-byte cut selection constant buffer (`t14, space2`).
    struct alignas(16) DAGCutConstants {
        glm::vec4  CameraPosAndNear{ 0.0f, 0.0f, 0.0f, 0.1f }; // xyz = world cam pos, w = nearClip
        glm::vec4  ProjectionParams{ 500.0f, 1.0f, 720.0f, 1.0f }; // x=projScalePx, y=errThresholdPx, z=viewH, w=isPersp
        glm::uvec4 Budgets{ 0u, 4096u, 512u, 4096u }; // x=InstanceCount, y=MaxOutputClusters, z=MaxTraversalSteps, w=MaxClustersPerInstance
        glm::uvec4 FlagsAndArena{ 0u, 0u, 1u, 0u }; // x=ModeFlags, y=ArenaTotalBytes, z=CutSeed, w=ArgCapacity
        glm::vec4  ViewProjCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4  ViewProjCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4  ViewProjCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4  ViewProjCol3{ 0.0f, 0.0f, 0.0f, 1.0f };
        glm::vec4  PrevViewProjCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4  PrevViewProjCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4  PrevViewProjCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4  PrevViewProjCol3{ 0.0f, 0.0f, 0.0f, 1.0f };
        glm::vec4  ViewCol0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4  ViewCol1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4  ViewCol2{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4  ViewCol3{ 0.0f, 0.0f, 0.0f, 1.0f };
        glm::vec4  HiZParams{ 0.0f }; // x=width, y=height, z=levelCount, w=historyValid
        glm::vec4  CullThresholds{ 1e-4f, 1e-4f, 4.0f, 1280.0f }; // x=hiZDepthEps, y=coneEps, z=swThresholdPx, w=viewW
        glm::vec4  LODCameraPosAndScale{ 0.0f, 0.0f, 0.0f, 0.0f }; // xyz = LOD eval cam pos, w = projScalePx (0 -> ProjectionParams.x)
    };
    static_assert(sizeof(DAGCutConstants) == 304, "DAGCutConstants must be 304 bytes");

    /// Layout of `g_OutIndirectCounts[0..15]`.
    struct DAGCutTelemetry {
        uint32_t EmittedDrawCount             = 0u;
        uint32_t EvaluatedInstances           = 0u;
        uint32_t DAGInstancesSelected         = 0u;
        uint32_t DiscreteLODFallbackCount     = 0u;
        uint32_t InvalidHierarchyFallbackCount = 0u;
        uint32_t CoarserCutFallbackCount      = 0u;
        uint32_t TraversalBoundHitCount       = 0u;
        uint32_t OutputBudgetClampedCount     = 0u;
        uint32_t GlobalBudgetExhaustedCount   = 0u;
        uint32_t TotalGroupsRefined           = 0u;
        uint32_t TotalClustersEmitted         = 0u;
        uint32_t SubtreesHiZDeferred          = 0u;
        uint32_t SubtreesHiZOccluded          = 0u;
        uint32_t NormalConeRejected           = 0u;
        uint32_t SWClustersQueued             = 0u;
        uint32_t HWClustersQueued             = 0u;

        bool operator==(const DAGCutTelemetry&) const = default;
    };
    static_assert(sizeof(DAGCutTelemetry) == 64, "DAGCutTelemetry must be 64 bytes");

    /// Byte-locked 64-byte layout of `g_QueueCounts[0..15]`.
    struct alignas(16) DAGQueueRoutingTelemetry {
        uint32_t QueueACount            = 0u; // [0]
        uint32_t QueueBCount            = 0u; // [1]
        uint32_t QueueATruncated        = 0u; // [2]
        uint32_t QueueBTruncated        = 0u; // [3]
        uint32_t DeferredNodeCount      = 0u; // [4]
        uint32_t DeferredNodeTruncated  = 0u; // [5]
        uint32_t SWClusterCount         = 0u; // [6]
        uint32_t HWClusterCount         = 0u; // [7]
        uint32_t ProgrammableClusterCount = 0u; // [8]
        uint32_t BVHNodesExpanded       = 0u; // [9]
        uint32_t LeafClustersHiZDeferred = 0u; // [10]
        uint32_t LeafClustersHiZOccluded = 0u; // [11]
        uint32_t Phase1EmittedClusters  = 0u; // [12]
        uint32_t Phase2EmittedClusters  = 0u; // [13]
        uint32_t Reserved[2]{};               // [14..15]

        bool operator==(const DAGQueueRoutingTelemetry&) const = default;
    };
    static_assert(sizeof(DAGQueueRoutingTelemetry) == 64, "DAGQueueRoutingTelemetry must be 64 bytes");

    /// Byte-locked 16-byte indirect Task/Mesh dispatch argument written on GPU (`M23-H2.2`).
    struct alignas(16) GPUMeshTaskArg {
        uint32_t DispatchX            = 0u;
        uint32_t DispatchY            = 1u;
        uint32_t DispatchZ            = 1u;
        uint32_t SelectedClusterCount = 0u;

        bool operator==(const GPUMeshTaskArg&) const = default;
    };
    static_assert(sizeof(GPUMeshTaskArg) == 16, "GPUMeshTaskArg must be 16 bytes");
    static_assert(sizeof(GPUMeshTaskArg) >= sizeof(nri::DrawMeshTasksDesc), "GPUMeshTaskArg must hold nri::DrawMeshTasksDesc");

    inline float ComputeDAGProjectionScalePixels(const glm::mat4& projMatrix, uint32_t viewportHeight) {
        return 0.5f * static_cast<float>(std::max(1u, viewportHeight)) * std::abs(projMatrix[1][1]);
    }

    inline uint32_t PackClusterDAGGeometryGeneration(uint32_t instanceGeomGen,
                                                     uint32_t level,
                                                     uint32_t nodeOrLodIndex) {
        uint32_t h = instanceGeomGen * 0x9E3779B1u;
        h ^= (level + 1u) * 0x85EBCA77u;
        h ^= (nodeOrLodIndex + 1u) * 0xC2B2AE3Du;
        h ^= (h >> 16u);
        h *= 0x7FEB352Du;
        h ^= (h >> 15u);
        return h == 0u ? 1u : h;
    }

    inline glm::vec3 ResolveDAGLODCameraPos(const DAGCutConstants& constants) {
        return ((constants.FlagsAndArena.x & kDAGCutFlagFreezeLODCut) != 0u)
            ? glm::vec3(constants.LODCameraPosAndScale)
            : glm::vec3(constants.CameraPosAndNear);
    }

    inline float ResolveDAGLODProjScalePixels(const DAGCutConstants& constants) {
        return ((constants.FlagsAndArena.x & kDAGCutFlagFreezeLODCut) != 0u && constants.LODCameraPosAndScale.w > 0.0f)
            ? constants.LODCameraPosAndScale.w
            : constants.ProjectionParams.x;
    }

    inline bool ResolveDAGLODIsPerspective(const DAGCutConstants& constants) {
        return ((constants.FlagsAndArena.x & kDAGCutFlagFreezeLODCut) != 0u)
            ? ((constants.FlagsAndArena.x & kDAGCutFlagFreezeLODPerspective) != 0u)
            : (constants.ProjectionParams.w > 0.5f);
    }

    inline float ComputeDAGProjectedErrorCPU(const glm::vec4& localSphere,
                                             float localError,
                                             const GPUInstanceData& inst,
                                             const DAGCutConstants& constants) {
        const glm::vec3 worldCenter =
            glm::vec3(inst.WorldCol0) * localSphere.x +
            glm::vec3(inst.WorldCol1) * localSphere.y +
            glm::vec3(inst.WorldCol2) * localSphere.z +
            glm::vec3(inst.WorldCol3);
        const float axisScale = std::max(inst.LocalBoundsMinAndScale.w, 1e-6f);
        const float worldRadius = std::max(localSphere.w * axisScale, 0.0f);
        const float worldError = std::max(localError * axisScale, 0.0f);
        const glm::vec3 camPos = ResolveDAGLODCameraPos(constants);
        const float dist = std::max(glm::length(worldCenter - camPos) - worldRadius,
                                    std::max(constants.CameraPosAndNear.w, 1e-4f));
        const float projScalePixels = ResolveDAGLODProjScalePixels(constants);
        return ResolveDAGLODIsPerspective(constants)
            ? (worldError * projScalePixels / dist)
            : (worldError * projScalePixels);
    }

    struct DAGCutCPUEvalResult {
        DAGCutTelemetry Telemetry{};
        std::vector<GPUSelectedCluster> SelectedClusters;
        std::vector<VisDrawRecord> VisDrawRecords;
        std::vector<nri::DrawIndexedDesc> IndirectArgs;
    };

    /// Exact CPU oracle matching `ClusterDAGCutSelect.hlsl` cut decisions, budget bounds, and fallback emission.
    inline DAGCutCPUEvalResult EvaluateClusterDAGCutCPU(std::span<const uint8_t> arenaBytes,
                                                        std::span<const GPUInstanceData> instances,
                                                        std::span<const DAGInstanceInput> inputs,
                                                        const DAGCutConstants& constants) {
        DAGCutCPUEvalResult out{};
        const uint32_t maxGlobalOut = constants.Budgets.y;
        const uint32_t maxTraversalSteps = constants.Budgets.z;
        const uint32_t globalLocalCap = constants.Budgets.w > 0u
            ? std::min(constants.Budgets.w, kClusterDAGMaxGPUNodesPerMesh)
            : kClusterDAGMaxGPUNodesPerMesh;
        const uint32_t count = std::min<uint32_t>(constants.Budgets.x, static_cast<uint32_t>(inputs.size()));

        auto readBytes = [&](uint64_t off, void* dst, size_t n) -> bool {
            if (off + n > arenaBytes.size()) return false;
            std::memcpy(dst, arenaBytes.data() + off, n);
            return true;
        };

        auto selectDiscreteLOD = [&](const GPUInstanceData& inst) -> uint32_t {
            const uint32_t lodCount = std::clamp(inst.MaterialAndFlags.y & 0xFFu, 1u, 4u);
            if ((inst.MaterialAndFlags.z & kGPUInstanceFlagForceLOD0) != 0u || lodCount <= 1u) {
                return 0u;
            }
            GPUGeometryLODRecord lodRec{};
            if (!readBytes(inst.ArenaOffsets.w, &lodRec, sizeof(lodRec))) {
                return 0u;
            }
            const glm::vec3 camPos = ResolveDAGLODCameraPos(constants);
            const float dist = std::max(glm::length(glm::vec3(inst.WorldBoundsSphere) - camPos) - inst.WorldBoundsSphere.w,
                                        std::max(constants.CameraPosAndNear.w, 1e-4f));
            const float projScalePixels = ResolveDAGLODProjScalePixels(constants);
            const float errThresholdPx = constants.ProjectionParams.y;
            const float axisScale = std::max(inst.LocalBoundsMinAndScale.w, 1e-6f);
            uint32_t chosen = 0u;
            for (uint32_t l = 1u; l < lodCount; ++l) {
                const glm::uvec4& sl = lodRec.LODSlices[l];
                if (sl.y == 0u) continue;
                float signedErr = 0.0f;
                std::memcpy(&signedErr, &sl.w, sizeof(signedErr));
                const float worldErr = (signedErr >= 0.0f)
                    ? (signedErr * axisScale)
                    : (-signedErr * std::max(inst.WorldBoundsSphere.w, 0.0f));
                const float projErr = ResolveDAGLODIsPerspective(constants)
                    ? (worldErr * projScalePixels / dist)
                    : (worldErr * projScalePixels);
                if (projErr <= errThresholdPx) {
                    chosen = l;
                }
            }
            return chosen;
        };

        for (uint32_t ii = 0u; ii < count; ++ii) {
            const DAGInstanceInput& inp = inputs[ii];
            out.Telemetry.EvaluatedInstances += 1u;
            if (inp.InstanceIndex >= instances.size()) {
                out.Telemetry.InvalidHierarchyFallbackCount += 1u;
                continue;
            }
            const GPUInstanceData& inst = instances[inp.InstanceIndex];
            const uint32_t localCap = (inp.MaxLocalClustersOverride > 0u)
                ? std::min(inp.MaxLocalClustersOverride, globalLocalCap)
                : globalLocalCap;
            const int32_t instBaseVertex = static_cast<int32_t>(inst.ArenaOffsets.x >> 6u);

            const uint32_t hierOff = inst.ClusterAndReserved.y;
            const uint32_t hierSize = inst.ClusterAndReserved.z;
            const bool hasHierFlag = (inst.MaterialAndFlags.z & kGPUInstanceFlagHasClusterDAG) != 0u;

            GPUClusterDAGHeader hdr{};
            GPUClusterDAGLevelTable lvlTable{};
            bool validHier = false;
            bool forceDiscrete = (inp.ForceDiscreteLOD != 0u);
            if (!forceDiscrete && hasHierFlag &&
                hierSize >= sizeof(GPUClusterDAGHeader) + sizeof(GPUClusterDAGLevelTable) &&
                static_cast<uint64_t>(hierOff) + hierSize <= arenaBytes.size() &&
                readBytes(hierOff, &hdr, sizeof(hdr)) &&
                readBytes(hierOff + sizeof(GPUClusterDAGHeader), &lvlTable, sizeof(lvlTable))) {
                validHier =
                    (hdr.Magic == kClusterDAGGPUMagic) &&
                    (hdr.Version == kClusterDAGGPUVersion) &&
                    (hdr.NodeCount >= 1u && hdr.NodeCount <= kClusterDAGMaxGPUNodesPerMesh) &&
                    (hdr.GroupCount <= kClusterDAGMaxGPUGroupsPerMesh) &&
                    (hdr.RootNodeCount >= 1u && hdr.RootNodeCount <= hdr.NodeCount) &&
                    (hdr.LevelCount >= 1u && hdr.LevelCount <= kClusterDAGMaxLevels) &&
                    (hdr.TotalIndexCount > 0u) &&
                    (hdr.TotalBlobBytes <= hierSize) &&
                    (hdr.IndicesByteOffset + hdr.TotalIndexCount * 4u <= hdr.TotalBlobBytes);
            }

            bool useFallbackDiscrete = forceDiscrete || !validHier;
            if (!validHier && !forceDiscrete) {
                out.Telemetry.InvalidHierarchyFallbackCount += 1u;
            }

            std::array<uint32_t, 128> activeBits{};
            uint32_t activeCount = 0u;
            bool coarserUsed = false;

            auto resetToRoots = [&]() {
                activeBits.fill(0u);
                activeCount = 0u;
                for (uint32_t r = 0u; r < hdr.RootNodeCount; ++r) {
                    uint32_t ni = 0u;
                    if (!readBytes(static_cast<uint64_t>(hierOff) + hdr.RootListByteOffset + r * 4ull, &ni, 4u) ||
                        ni >= hdr.NodeCount) {
                        useFallbackDiscrete = true;
                        out.Telemetry.InvalidHierarchyFallbackCount += 1u;
                        return;
                    }
                    activeBits[ni >> 5u] |= (1u << (ni & 31u));
                    ++activeCount;
                }
            };

            if (!useFallbackDiscrete) {
                if (hdr.RootNodeCount > localCap) {
                    useFallbackDiscrete = true;
                } else {
                    resetToRoots();
                }
            }

            if (!useFallbackDiscrete && hdr.LevelCount >= 2u && hdr.GroupCount > 0u) {
                uint32_t stepsUsed = 0u;
                for (int level = static_cast<int>(hdr.LevelCount) - 2; level >= 0; --level) {
                    const uint32_t gStart = lvlTable.LevelGroupOffsets[level];
                    const uint32_t gCount = lvlTable.LevelGroupCounts[level];
                    for (uint32_t gIdx = gStart; gIdx < gStart + gCount && gIdx < hdr.GroupCount; ++gIdx) {
                        GPUClusterDAGGroup grp{};
                        if (!readBytes(static_cast<uint64_t>(hierOff) + hdr.GroupsByteOffset + static_cast<uint64_t>(gIdx) * sizeof(GPUClusterDAGGroup),
                                       &grp, sizeof(grp))) {
                            continue;
                        }
                        if (grp.ParentCount == 0u || grp.ChildCount == 0u) continue;

                        bool allParentsActive = true;
                        for (uint32_t p = 0u; p < grp.ParentCount; ++p) {
                            uint32_t pNode = 0u;
                            readBytes(static_cast<uint64_t>(hierOff) + hdr.GroupMembersByteOffset + static_cast<uint64_t>(grp.ParentOffset + p) * 4ull,
                                      &pNode, 4u);
                            if (pNode >= hdr.NodeCount || (activeBits[pNode >> 5u] & (1u << (pNode & 31u))) == 0u) {
                                allParentsActive = false;
                                break;
                            }
                        }
                        if (!allParentsActive) continue;

                        const float projErr = ComputeDAGProjectedErrorCPU(grp.BoundsSphere, grp.Error, inst, constants);
                        if (!(projErr > constants.ProjectionParams.y)) continue;

                        if (stepsUsed >= maxTraversalSteps) {
                            out.Telemetry.TraversalBoundHitCount += 1u;
                            coarserUsed = true;
                            level = -1;
                            break;
                        }
                        const uint32_t nextActive = activeCount - grp.ParentCount + grp.ChildCount;
                        if (nextActive > localCap) {
                            out.Telemetry.OutputBudgetClampedCount += 1u;
                            coarserUsed = true;
                            continue;
                        }

                        for (uint32_t p = 0u; p < grp.ParentCount; ++p) {
                            uint32_t pNode = 0u;
                            readBytes(static_cast<uint64_t>(hierOff) + hdr.GroupMembersByteOffset + static_cast<uint64_t>(grp.ParentOffset + p) * 4ull,
                                      &pNode, 4u);
                            activeBits[pNode >> 5u] &= ~(1u << (pNode & 31u));
                        }
                        for (uint32_t c = 0u; c < grp.ChildCount; ++c) {
                            uint32_t cNode = 0u;
                            readBytes(static_cast<uint64_t>(hierOff) + hdr.GroupMembersByteOffset + static_cast<uint64_t>(grp.ChildOffset + c) * 4ull,
                                      &cNode, 4u);
                            activeBits[cNode >> 5u] |= (1u << (cNode & 31u));
                        }
                        activeCount = nextActive;
                        ++stepsUsed;
                        out.Telemetry.TotalGroupsRefined += 1u;
                    }
                }
            }

            if (!useFallbackDiscrete && out.Telemetry.EmittedDrawCount + activeCount > maxGlobalOut) {
                if (out.Telemetry.EmittedDrawCount + hdr.RootNodeCount <= maxGlobalOut) {
                    resetToRoots();
                    coarserUsed = true;
                    out.Telemetry.CoarserCutFallbackCount += 1u;
                    out.Telemetry.OutputBudgetClampedCount += 1u;
                } else {
                    useFallbackDiscrete = true;
                    out.Telemetry.OutputBudgetClampedCount += 1u;
                }
            }

            if (useFallbackDiscrete) {
                if (out.Telemetry.EmittedDrawCount + 1u > maxGlobalOut) {
                    out.Telemetry.GlobalBudgetExhaustedCount += 1u;
                    continue;
                }
                const uint32_t lod = selectDiscreteLOD(inst);
                GPUGeometryLODRecord lodRec{};
                glm::uvec4 sl(inst.PrimaryGeometryAndMatGen.x, inst.PrimaryGeometryAndMatGen.y,
                              static_cast<uint32_t>(instBaseVertex), 0u);
                if (readBytes(inst.ArenaOffsets.w, &lodRec, sizeof(lodRec)) && lodRec.LODSlices[lod].y > 0u) {
                    sl = lodRec.LODSlices[lod];
                }
                const uint32_t slot = out.Telemetry.EmittedDrawCount++;
                const int32_t bv = static_cast<int32_t>(sl.z);
                const uint32_t gen = PackClusterDAGGeometryGeneration(inst.IdentityAndGeneration.w, lod, kClusterDAGInvalidIndex);

                nri::DrawIndexedDesc cmd{};
                cmd.indexNum = sl.y;
                cmd.instanceNum = 1u;
                cmd.baseIndex = sl.x;
                cmd.baseVertex = bv;
                cmd.baseInstance = slot;
                out.IndirectArgs.push_back(cmd);

                VisDrawRecord vr{};
                vr.InstanceIndex = inp.InstanceIndex;
                vr.ClusterIndex = kClusterDAGInvalidIndex;
                vr.BaseIndex = sl.x;
                vr.BaseVertex = bv;
                vr.MaterialIndex = inp.MaterialIndex;
                vr.MaterialFlags = inp.MaterialFlags;
                vr.PartitionID = inp.PartitionBase + slot;
                vr.GeometryGeneration = gen;
                out.VisDrawRecords.push_back(vr);

                GPUSelectedCluster sc{};
                sc.InstanceIndex = inp.InstanceIndex;
                sc.ClusterIndex = kClusterDAGInvalidIndex;
                sc.FirstIndex = sl.x;
                sc.IndexCount = sl.y;
                sc.BaseVertex = bv;
                sc.MaterialIndex = inp.MaterialIndex;
                sc.Flags = kSelectedClusterFlagDiscreteFallback;
                sc.GeometryGeneration = gen;
                out.SelectedClusters.push_back(sc);

                out.Telemetry.DiscreteLODFallbackCount += 1u;
                continue;
            }

            out.Telemetry.DAGInstancesSelected += 1u;
            const uint32_t arenaIndexBase = (hierOff + hdr.IndicesByteOffset) / 4u;
            for (uint32_t ni = 0u; ni < hdr.NodeCount; ++ni) {
                if ((activeBits[ni >> 5u] & (1u << (ni & 31u))) == 0u) continue;
                GPUClusterDAGNode node{};
                readBytes(static_cast<uint64_t>(hierOff) + hdr.NodesByteOffset + static_cast<uint64_t>(ni) * sizeof(GPUClusterDAGNode),
                          &node, sizeof(node));
                const uint32_t slot = out.Telemetry.EmittedDrawCount++;
                const uint32_t firstIndex = arenaIndexBase + node.IndexRangeAndMeta.x;
                const uint32_t idxCount = node.IndexRangeAndMeta.y;
                const uint32_t gen = PackClusterDAGGeometryGeneration(inst.IdentityAndGeneration.w, node.IndexRangeAndMeta.z, ni);

                nri::DrawIndexedDesc cmd{};
                cmd.indexNum = idxCount;
                cmd.instanceNum = 1u;
                cmd.baseIndex = firstIndex;
                cmd.baseVertex = instBaseVertex;
                cmd.baseInstance = slot;
                out.IndirectArgs.push_back(cmd);

                VisDrawRecord vr{};
                vr.InstanceIndex = inp.InstanceIndex;
                vr.ClusterIndex = ni;
                vr.BaseIndex = firstIndex;
                vr.BaseVertex = instBaseVertex;
                vr.MaterialIndex = inp.MaterialIndex;
                vr.MaterialFlags = inp.MaterialFlags;
                vr.PartitionID = inp.PartitionBase + slot;
                vr.GeometryGeneration = gen;
                out.VisDrawRecords.push_back(vr);

                GPUSelectedCluster sc{};
                sc.InstanceIndex = inp.InstanceIndex;
                sc.ClusterIndex = ni;
                sc.FirstIndex = firstIndex;
                sc.IndexCount = idxCount;
                sc.BaseVertex = instBaseVertex;
                sc.MaterialIndex = inp.MaterialIndex;
                sc.Flags = coarserUsed ? kSelectedClusterFlagCoarserCutUsed : 0u;
                sc.GeometryGeneration = gen;
                out.SelectedClusters.push_back(sc);

                out.Telemetry.TotalClustersEmitted += 1u;
            }
        }
        return out;
    }

    /// Exact CPU normal-cone culling oracle matching `ClusterDAGCommon.hlsli:KiteIsDAGNodeConeCulled`.
    inline bool IsClusterDAGNodeConeCulledCPU(const GPUClusterDAGNode& node,
                                              const GPUInstanceData& inst,
                                              const DAGCutConstants& constants) {
        const uint32_t cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
        if ((inst.MaterialAndFlags.z & (kGPUInstanceFlagTwoSided | kGPUInstanceFlagHasWPO)) != 0u ||
            inst.LocalBoundsMaxAndPad.w > 0.0f ||
            cullMode != 0u) {
            return false;
        }
        const float cutoff = node.ConeApexAndCutoff.w;
        const glm::vec3 localAxis(node.ConeAxisAndError);
        if (cutoff >= 0.999f || glm::length(localAxis) < 0.5f) {
            return false;
        }

        const glm::vec3 c0(inst.WorldCol0);
        const glm::vec3 c1(inst.WorldCol1);
        const glm::vec3 c2(inst.WorldCol2);
        const float s0 = glm::length(c0);
        const float s1 = glm::length(c1);
        const float s2 = glm::length(c2);
        const float sMin = std::min({ s0, s1, s2 });
        const float sMax = std::max({ s0, s1, s2 });
        const float det = glm::dot(c0, glm::cross(c1, c2));
        if (sMin <= 1e-6f || det <= 1e-12f || sMax > sMin * 1.001f) {
            return false;
        }
        if (std::abs(glm::dot(c0, c1)) > 1e-3f * s0 * s1 ||
            std::abs(glm::dot(c1, c2)) > 1e-3f * s1 * s2 ||
            std::abs(glm::dot(c2, c0)) > 1e-3f * s2 * s0) {
            return false;
        }

        const glm::vec3 worldCenter =
            c0 * node.SelfSphere.x + c1 * node.SelfSphere.y + c2 * node.SelfSphere.z + glm::vec3(inst.WorldCol3);
        const float worldRadius = std::max(node.SelfSphere.w * s0, 0.0f);
        const glm::vec3 viewPos =
            glm::vec3(constants.ViewCol0) * worldCenter.x +
            glm::vec3(constants.ViewCol1) * worldCenter.y +
            glm::vec3(constants.ViewCol2) * worldCenter.z +
            glm::vec3(constants.ViewCol3);
        const float depth = -viewPos.z;
        const float safeNear = std::max(constants.CameraPosAndNear.w, 0.001f);
        const glm::vec3 camPos(constants.CameraPosAndNear);
        if ((depth - worldRadius) <= safeNear * 1.05f ||
            glm::length(worldCenter - camPos) <= worldRadius * 1.05f) {
            return false;
        }

        const glm::vec3 worldAxis = glm::normalize(c0 * localAxis.x + c1 * localAxis.y + c2 * localAxis.z);
        const float coneEps = constants.CullThresholds.y;
        if (constants.ProjectionParams.w > 0.5f) {
            const glm::vec3 worldApex =
                c0 * node.ConeApexAndCutoff.x +
                c1 * node.ConeApexAndCutoff.y +
                c2 * node.ConeApexAndCutoff.z +
                glm::vec3(inst.WorldCol3);
            const glm::vec3 viewVec = worldApex - camPos;
            const float dist = glm::length(viewVec);
            if (dist <= 1e-4f) return false;
            return glm::dot(viewVec, worldAxis) >= (cutoff + coneEps) * dist;
        }
        const glm::vec3 worldForward = glm::normalize(-glm::vec3(constants.ViewCol0.z, constants.ViewCol1.z, constants.ViewCol2.z));
        return glm::dot(worldForward, worldAxis) >= (cutoff + coneEps);
    }

    /// Exact CPU cluster raster queue classifier matching `ClusterDAGCommon.hlsli:KiteClassifyClusterQueue`.
    inline ClusterRasterQueueKind ClassifyClusterQueueCPU(const GPUClusterDAGNode& node,
                                                          const GPUInstanceData& inst,
                                                          const DAGInstanceInput& inp,
                                                          const DAGCutConstants& constants) {
        if ((inst.MaterialAndFlags.z & (kGPUInstanceFlagCutout | kGPUInstanceFlagHasWPO)) != 0u ||
            (inp.MaterialFlags & kVisMaterialFlagCutout) != 0u ||
            inst.LocalBoundsMaxAndPad.w > 0.0f) {
            return ClusterRasterQueueKind::Programmable;
        }
        const float swThresh = constants.CullThresholds.z;
        if (swThresh <= 0.0f) {
            return ClusterRasterQueueKind::HW;
        }

        const float r = std::max(node.SelfSphere.w, 0.0f);
        const glm::vec3 bMin = glm::vec3(node.SelfSphere) - glm::vec3(r);
        const glm::vec3 bMax = glm::vec3(node.SelfSphere) + glm::vec3(r);
        glm::vec2 minNDC(1e9f, 1e9f);
        glm::vec2 maxNDC(-1e9f, -1e9f);
        for (uint32_t i = 0u; i < 8u; ++i) {
            const glm::vec3 lp(
                (i & 1u) != 0u ? bMax.x : bMin.x,
                (i & 2u) != 0u ? bMax.y : bMin.y,
                (i & 4u) != 0u ? bMax.z : bMin.z);
            const glm::vec4 wp =
                inst.WorldCol0 * lp.x +
                inst.WorldCol1 * lp.y +
                inst.WorldCol2 * lp.z +
                inst.WorldCol3;
            const glm::vec4 clip =
                constants.ViewProjCol0 * wp.x +
                constants.ViewProjCol1 * wp.y +
                constants.ViewProjCol2 * wp.z +
                constants.ViewProjCol3 * wp.w;
            if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w) ||
                clip.w <= 1e-4f || clip.z <= 0.0f || clip.z > clip.w) {
                return ClusterRasterQueueKind::HW;
            }
            const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / clip.w;
            minNDC = glm::min(minNDC, ndc);
            maxNDC = glm::max(maxNDC, ndc);
        }

        const glm::vec2 ndcExtent = glm::max(maxNDC - minNDC, glm::vec2(0.0f));
        const glm::vec2 viewport(std::max(constants.CullThresholds.w, 1.0f), std::max(constants.ProjectionParams.z, 1.0f));
        const glm::vec2 screenExtentPx = ndcExtent * 0.5f * viewport;
        const float triCount = std::max(static_cast<float>(node.IndexRangeAndMeta.y / 3u), 1.0f);
        const float avgTriEdgePx = std::sqrt(std::max(screenExtentPx.x * screenExtentPx.y, 0.0f) / triCount);
        const float maxExtentPx = std::max(screenExtentPx.x, screenExtentPx.y);
        return (avgTriEdgePx <= swThresh && maxExtentPx <= std::max(64.0f, swThresh * 32.0f))
            ? ClusterRasterQueueKind::SW
            : ClusterRasterQueueKind::HW;
    }

    /// Cap-free CPU N-ary Cluster BVH cut evaluator matching `KiteClusterBVHSlotMayContainCut`/`KiteClusterMatchesExactCut`.
    inline bool EvaluateClusterBVHCutCPU(std::span<const uint8_t> bvhBlob,
                                         const GPUInstanceData& inst,
                                         const DAGCutConstants& constants,
                                         std::vector<uint32_t>& outSelectedNodes,
                                         uint32_t* outVisitedBVHNodes = nullptr,
                                         uint32_t* outPrunedSlots = nullptr,
                                         uint32_t* outConeRejected = nullptr) {
        outSelectedNodes.clear();
        if (outVisitedBVHNodes) *outVisitedBVHNodes = 0u;
        if (outPrunedSlots) *outPrunedSlots = 0u;
        if (outConeRejected) *outConeRejected = 0u;
        if (bvhBlob.size() < sizeof(GPUClusterBVHHeader)) {
            return false;
        }

        GPUClusterBVHHeader hdr{};
        std::memcpy(&hdr, bvhBlob.data(), sizeof(hdr));
        if (hdr.Magic != kClusterDAGBVHMagic ||
            hdr.Version != kClusterDAGBVHVersion ||
            hdr.BVHNodeCount == 0u ||
            hdr.RootBVHNodeIndex >= hdr.BVHNodeCount ||
            hdr.TotalDAGNodeCount == 0u ||
            hdr.TotalBlobBytes > bvhBlob.size()) {
            return false;
        }

        auto readBytes = [&](uint64_t off, void* dst, size_t n) -> bool {
            if (off + n > bvhBlob.size()) return false;
            std::memcpy(dst, bvhBlob.data() + off, n);
            return true;
        };

        const float axisScale = std::max(inst.LocalBoundsMinAndScale.w, 1e-6f);
        const float projScalePixels = ResolveDAGLODProjScalePixels(constants);
        const float errThresholdPx = constants.ProjectionParams.y;
        const float nearClip = std::max(constants.CameraPosAndNear.w, 1e-4f);
        const glm::vec3 camPos = ResolveDAGLODCameraPos(constants);
        const bool isPersp = ResolveDAGLODIsPerspective(constants);
        const bool enableFrustum = (constants.FlagsAndArena.x & kDAGCutFlagEnableFrustum) != 0u;

        auto frustumTestLocalAABB = [&](glm::vec3 bMin, glm::vec3 bMax) -> bool {
            if (!enableFrustum) return true;
            if (!std::isfinite(bMin.x) || !std::isfinite(bMin.y) || !std::isfinite(bMin.z) ||
                !std::isfinite(bMax.x) || !std::isfinite(bMax.y) || !std::isfinite(bMax.z) ||
                bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
                return true;
            }
            const float maxWPO = std::max(inst.LocalBoundsMaxAndPad.w, 0.0f);
            if (maxWPO > 0.0f) {
                const float minAxisScale = std::max(
                    std::min({ glm::length(glm::vec3(inst.WorldCol0)),
                               glm::length(glm::vec3(inst.WorldCol1)),
                               glm::length(glm::vec3(inst.WorldCol2)) }),
                    1e-4f);
                const float localWPO = maxWPO / minAxisScale;
                bMin -= glm::vec3(localWPO);
                bMax += glm::vec3(localWPO);
            }
            glm::vec4 clips[8];
            for (uint32_t i = 0u; i < 8u; ++i) {
                const glm::vec3 lp(
                    (i & 1u) != 0u ? bMax.x : bMin.x,
                    (i & 2u) != 0u ? bMax.y : bMin.y,
                    (i & 4u) != 0u ? bMax.z : bMin.z);
                const glm::vec4 wp =
                    inst.WorldCol0 * lp.x +
                    inst.WorldCol1 * lp.y +
                    inst.WorldCol2 * lp.z +
                    inst.WorldCol3;
                clips[i] =
                    constants.ViewProjCol0 * wp.x +
                    constants.ViewProjCol1 * wp.y +
                    constants.ViewProjCol2 * wp.z +
                    constants.ViewProjCol3 * wp.w;
            }
            for (int plane = 0; plane < 6; ++plane) {
                bool outside = true;
                for (int c = 0; c < 8; ++c) {
                    const glm::vec4& p = clips[c];
                    const float v = (plane == 0) ? (p.x + p.w) :
                                    (plane == 1) ? (p.w - p.x) :
                                    (plane == 2) ? (p.y + p.w) :
                                    (plane == 3) ? (p.w - p.y) :
                                    (plane == 4) ? p.z : (p.w - p.z);
                    if (v >= 0.0f) {
                        outside = false;
                        break;
                    }
                }
                if (outside) return false;
            }
            return true;
        };

        if (!frustumTestLocalAABB(glm::vec3(inst.LocalBoundsMinAndScale), glm::vec3(inst.LocalBoundsMaxAndPad))) {
            return true;
        }

        auto slotMayContainCut = [&](const GPUClusterBVHChildSlot& slot) -> bool {
            if ((slot.Flags & kClusterBVHSlotFlagValid) == 0u || slot.ChildCount == 0u) {
                return false;
            }
            if (!frustumTestLocalAABB(glm::vec3(slot.BoundsMinAndMaxParentError), glm::vec3(slot.BoundsMaxAndMinSelfError))) {
                return false;
            }
            const glm::vec3 worldCenter =
                glm::vec3(inst.WorldCol0) * slot.LODSphere.x +
                glm::vec3(inst.WorldCol1) * slot.LODSphere.y +
                glm::vec3(inst.WorldCol2) * slot.LODSphere.z +
                glm::vec3(inst.WorldCol3);
            const float worldRadius = std::max(slot.LODSphere.w * axisScale, 0.0f);
            const float distCenter = glm::length(worldCenter - camPos);
            const float distMin = std::max(distCenter - worldRadius, nearClip);
            const float distMax = std::max(distCenter + worldRadius, nearClip);

            const float maxParentErr = slot.BoundsMinAndMaxParentError.w;
            if (maxParentErr < 1e29f) {
                const float worldMaxErr = std::max(maxParentErr * axisScale, 0.0f);
                const float upperProjParentErr = isPersp
                    ? (worldMaxErr * projScalePixels / distMin)
                    : (worldMaxErr * projScalePixels);
                if (!(upperProjParentErr > errThresholdPx)) {
                    return false;
                }
            }

            const float minSelfErr = slot.BoundsMaxAndMinSelfError.w;
            if (minSelfErr > 0.0f) {
                const float worldMinErr = std::max(minSelfErr * axisScale, 0.0f);
                const float lowerProjSelfErr = isPersp
                    ? (worldMinErr * projScalePixels / distMax)
                    : (worldMinErr * projScalePixels);
                if (!(lowerProjSelfErr <= errThresholdPx)) {
                    return false;
                }
            }
            return true;
        };

        std::vector<uint32_t> stack;
        stack.reserve(128u);
        stack.push_back(hdr.RootBVHNodeIndex);

        while (!stack.empty()) {
            const uint32_t bvhIdx = stack.back();
            stack.pop_back();
            if (bvhIdx >= hdr.BVHNodeCount) {
                return false;
            }
            if (outVisitedBVHNodes) {
                *outVisitedBVHNodes += 1u;
            }

            GPUClusterBVHNode bvhNode{};
            if (!readBytes(static_cast<uint64_t>(hdr.BVHNodesByteOffset) +
                               static_cast<uint64_t>(bvhIdx) * sizeof(GPUClusterBVHNode),
                           &bvhNode, sizeof(bvhNode))) {
                return false;
            }

            for (uint32_t si = 0u; si < kClusterDAGBVHFanout; ++si) {
                const GPUClusterBVHChildSlot& slot = bvhNode.Children[si];
                if ((slot.Flags & kClusterBVHSlotFlagValid) == 0u || slot.ChildCount == 0u) {
                    continue;
                }
                if (!slotMayContainCut(slot)) {
                    if (outPrunedSlots) {
                        *outPrunedSlots += 1u;
                    }
                    continue;
                }
                if ((slot.Flags & kClusterBVHSlotFlagLeaf) != 0u) {
                    for (uint32_t ci = 0u; ci < slot.ChildCount; ++ci) {
                        uint32_t dagNodeIdx = 0u;
                        if (!readBytes(static_cast<uint64_t>(hdr.ClusterIndicesByteOffset) +
                                           static_cast<uint64_t>(slot.ChildOffset + ci) * sizeof(uint32_t),
                                       &dagNodeIdx, sizeof(uint32_t)) ||
                            dagNodeIdx >= hdr.TotalDAGNodeCount) {
                            return false;
                        }
                        GPUClusterDAGNode node{};
                        float parentErr = 1e30f;
                        if (!readBytes(static_cast<uint64_t>(hdr.DAGNodesByteOffset) +
                                           static_cast<uint64_t>(dagNodeIdx) * sizeof(GPUClusterDAGNode),
                                       &node, sizeof(node)) ||
                            !readBytes(static_cast<uint64_t>(hdr.ParentErrorsByteOffset) +
                                           static_cast<uint64_t>(dagNodeIdx) * sizeof(float),
                                       &parentErr, sizeof(float))) {
                            return false;
                        }

                        const float selfProjErr = ComputeDAGProjectedErrorCPU(
                            node.SelfSphere, node.ConeAxisAndError.w, inst, constants);
                        const bool selfOk = (selfProjErr <= errThresholdPx);
                        const bool parentCoarse = (parentErr >= 1e29f) ||
                            (ComputeDAGProjectedErrorCPU(node.ParentSphere, parentErr, inst, constants) > errThresholdPx);
                        if (selfOk && parentCoarse) {
                            const glm::vec3 sMin = glm::vec3(node.SelfSphere) - glm::vec3(node.SelfSphere.w);
                            const glm::vec3 sMax = glm::vec3(node.SelfSphere) + glm::vec3(node.SelfSphere.w);
                            if (frustumTestLocalAABB(sMin, sMax)) {
                                if ((constants.FlagsAndArena.x & kDAGCutFlagEnableNormalCone) != 0u &&
                                    IsClusterDAGNodeConeCulledCPU(node, inst, constants)) {
                                    if (outConeRejected) {
                                        *outConeRejected += 1u;
                                    }
                                    continue;
                                }
                                outSelectedNodes.push_back(dagNodeIdx);
                            }
                        }
                    }
                } else {
                    stack.push_back(slot.ChildOffset);
                }
            }
        }
        return true;
    }

} // namespace Kite
