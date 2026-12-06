#pragma once

#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Kite {

    inline constexpr RHI::RHITextureFormat kVisBufferFormat = RHI::RHITextureFormat::R32_UINT;
    inline constexpr RHI::RHITextureFormat kVisGBuffer0Format = RHI::RHITextureFormat::RGBA8_UNORM;
    inline constexpr RHI::RHITextureFormat kVisGBuffer1Format = RHI::RHITextureFormat::RGBA16_FLOAT;
    inline constexpr RHI::RHITextureFormat kVisGBuffer2Format = RHI::RHITextureFormat::RGBA16_FLOAT;
    inline constexpr RHI::RHITextureFormat kVisGBuffer3Format = RHI::RHITextureFormat::RGBA16_FLOAT;

    enum class VisGBufferShadingModel : uint32_t {
        EmptyOrForward      = 0u,
        StandardPBR         = 1u,
        ClearcoatAnisotropy = 2u,
        Sheen               = 3u
    };

    inline constexpr uint32_t kVisGBufferFlagHasReflection    = 1u << 3;
    inline constexpr uint32_t kVisGBufferFlagAnisoBitangentNeg = 1u << 4;

    inline constexpr uint32_t kVisBufferClearDrawID         = 0u;
    inline constexpr uint32_t kVisBufferMaxDrawRecords      = 524288u;
    inline constexpr uint32_t kVisMeshModeIndirectList      = 0x80000000u;
    inline constexpr uint32_t kVisBufferMaxVerticesPerCluster      = 64u;
    inline constexpr uint32_t kVisBufferMaxTrianglesPerCluster     = 126u;
    inline constexpr uint32_t kVisBufferMaxDiscreteChunkTriangles  = 21u;
    inline constexpr uint32_t kVisBufferTriBits                    = 7u;
    inline constexpr uint32_t kVisBufferTriMask                    = (1u << kVisBufferTriBits) - 1u;

    inline constexpr uint32_t EncodeVisBufferID32(uint32_t clusterOrDrawIndex, uint32_t localTriIndex) {
        return ((clusterOrDrawIndex + 1u) << kVisBufferTriBits) | (localTriIndex & kVisBufferTriMask);
    }

    inline constexpr bool DecodeVisBufferID32(uint32_t packedVisID, uint32_t& outClusterOrDrawIndex, uint32_t& outLocalTriIndex) {
        const uint32_t drawPlus1 = packedVisID >> kVisBufferTriBits;
        if (drawPlus1 == 0u) {
            outClusterOrDrawIndex = 0u;
            outLocalTriIndex = 0u;
            return false;
        }
        outClusterOrDrawIndex = drawPlus1 - 1u;
        outLocalTriIndex = packedVisID & kVisBufferTriMask;
        return true;
    }

    inline constexpr uint64_t kVisBuffer64ClearValue = 0x0000000000000000ull;
    inline constexpr uint32_t kVisBuffer64ClearLo    = 0x00000000u;
    inline constexpr uint32_t kVisBuffer64ClearHi    = 0x00000000u;

    inline constexpr uint32_t ComputeVisBuffer64TileCountX(uint32_t width) {
        return (std::max(width, 1u) + 7u) >> 3u;
    }

    inline constexpr uint32_t ComputeVisBuffer64TileCountY(uint32_t height) {
        return (std::max(height, 1u) + 7u) >> 3u;
    }

    inline constexpr uint64_t ComputeVisBuffer64SwizzledElementCount(uint32_t width, uint32_t height) {
        return static_cast<uint64_t>(ComputeVisBuffer64TileCountX(width)) *
               static_cast<uint64_t>(ComputeVisBuffer64TileCountY(height)) * 64ull;
    }

    inline constexpr uint64_t ComputeVisBuffer64SwizzleIndex(uint32_t x, uint32_t y, uint32_t width) {
        const uint64_t tilesX = static_cast<uint64_t>(ComputeVisBuffer64TileCountX(width));
        const uint64_t tileIdx = static_cast<uint64_t>(y >> 3u) * tilesX + static_cast<uint64_t>(x >> 3u);
        return (tileIdx << 6u) | static_cast<uint64_t>((y & 7u) << 3u) | static_cast<uint64_t>(x & 7u);
    }

    inline constexpr uint64_t PackVisBuffer64Key(uint32_t depthBits, uint32_t packedVisID) {
        return (static_cast<uint64_t>(depthBits) << 32u) | static_cast<uint64_t>(packedVisID);
    }

    inline constexpr void UnpackVisBuffer64Key(uint64_t key, uint32_t& outDepthBits, uint32_t& outPackedVisID) {
        outDepthBits = static_cast<uint32_t>(key >> 32u);
        outPackedVisID = static_cast<uint32_t>(key & 0xFFFFFFFFull);
    }

    inline constexpr uint32_t kVisSWRasterModeIndirectQueue     = 1u << 0;
    inline constexpr uint32_t kVisSWRasterModeExplicitCullState = 1u << 1;
    inline constexpr uint32_t kVisSWRasterModeEnableStats       = 1u << 2;
    inline constexpr uint32_t kVisSWRasterModeDisableEarlyZ     = 1u << 3;

    /// Byte-locked 128-byte compute SW rasterizer constants (`b0, space0` in `VisBufferSWRaster.hlsl`).
    struct alignas(16) VisBufferSWRasterConstants {
        glm::mat4  ViewProjection{ 1.0f };
        uint32_t   ViewportWidth = 0u;
        uint32_t   ViewportHeight = 0u;
        uint32_t   ClusterBaseOffset = 0u;
        uint32_t   ClusterCount = 0u;
        uint32_t   ModeFlags = 0u;
        uint32_t   ExplicitCullState = 0u; // bits 0..1 = Kite::CullMode (0=Back,1=Front,2=None), bit 2 = ReverseWinding
        uint32_t   TilesX = 0u;
        uint32_t   Reserved0 = 0u;
        glm::vec4  CameraPosAndNear{ 0.0f };
        glm::uvec4 Reserved1{ 0u };
    };
    static_assert(sizeof(VisBufferSWRasterConstants) == 128, "VisBufferSWRasterConstants must be 128 bytes");

    /// Byte-locked 16-byte GPU compute SW rasterizer telemetry counters (`u1, space2`).
    struct alignas(16) VisBufferSWRasterStats {
        uint32_t ClustersDispatched = 0u;
        uint32_t TrianglesProcessed = 0u;
        uint32_t TrianglesRasterized = 0u;
        uint32_t PixelsWritten = 0u;

        bool operator==(const VisBufferSWRasterStats&) const = default;
    };
    static_assert(sizeof(VisBufferSWRasterStats) == 16, "VisBufferSWRasterStats must be 16 bytes");

    /// Byte-locked 16-byte unified HW/SW depth export push/constant payload (`b0, space0` in `VisBufferDepthExport.hlsl`).
    struct alignas(16) VisBufferDepthExportConstants {
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t TilesX = 0u;
        uint32_t Flags = 0u;
    };
    static_assert(sizeof(VisBufferDepthExportConstants) == 16, "VisBufferDepthExportConstants must be 16 bytes");

    inline constexpr uint32_t kVisResolveFlagDepthOwnerCheck         = 1u << 0;
    inline constexpr uint32_t kVisResolveFlagWriteReceiverOutputs    = 1u << 1;
    inline constexpr uint32_t kVisResolveFlagHasPrevCorrespondence   = 1u << 2;
    inline constexpr uint32_t kVisResolveFlagWriteScratchAlphaMask   = 1u << 3;
    inline constexpr uint32_t kVisResolveFlagWriteReflectionOutputs  = 1u << 4;
    inline constexpr uint32_t kVisResolveFlagHasUnjitteredMatrices   = 1u << 5;

    struct ReceiverSurfaceStats {
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t EligibleVisDrawCount = 0u;
        uint32_t FallbackForwardDrawCount = 0u;
        uint32_t SkeletalForwardDrawCount = 0u;
        uint32_t MaterialGraphBindlessDrawCount = 0u;
        uint32_t MaterialGraphFixedFallbackCount = 0u;
        uint32_t OpaqueBatchPrepCount = 0u;
        uint64_t VisBufferBytes = 0ull;
        uint64_t ReceiverTargetBytes = 0ull;
        uint32_t ActiveRouteEpoch = 0u;
        bool UsedInPlaceResolve = false;
        bool Valid = false;
    };

    inline constexpr uint32_t kVisMaterialFlagBuiltInOpaque  = 1u << 0;
    inline constexpr uint32_t kVisMaterialFlagMaterialGraph  = 1u << 1;
    inline constexpr uint32_t kVisMaterialFlagTwoSided       = 1u << 2;
    inline constexpr uint32_t kVisMaterialFlagHasAlbedoTex   = 1u << 3;
    inline constexpr uint32_t kVisMaterialFlagHasNormalTex   = 1u << 4;
    inline constexpr uint32_t kVisMaterialFlagHasRoughTex    = 1u << 5;
    inline constexpr uint32_t kVisMaterialFlagHasMetalTex    = 1u << 6;
    inline constexpr uint32_t kVisMaterialFlagHasAOTex       = 1u << 7;
    inline constexpr uint32_t kVisMaterialFlagHasEmissiveTex = 1u << 8;
    inline constexpr uint32_t kVisMaterialFlagPackedORM      = 1u << 9;
    inline constexpr uint32_t kVisMaterialFlagCutout         = 1u << 10;
    inline constexpr uint32_t kVisMaterialFlagQuantizedCDAG  = 1u << 11;
    inline constexpr uint32_t kVisMaterialFlagDeformedArena    = 1u << 12;
    inline constexpr uint32_t kVisMaterialFlagVPAGPagePool     = 1u << 13;
    inline constexpr uint32_t kVisMaterialFlagHasDisplacement  = 1u << 14;

    /// Byte-locked 32-byte per-draw visibility record in `space8` (`g_VisDrawRecords`).
    struct alignas(16) VisDrawRecord {
        uint32_t InstanceIndex      = 0u;
        uint32_t ClusterIndex       = 0xFFFFFFFFu; // 0xFFFFFFFF = discrete LOD draw
        uint32_t BaseIndex          = 0u;          // uint32 element offset in UnifiedGeometryArena
        int32_t  BaseVertex         = 0;           // 64B vertex element offset in UnifiedGeometryArena
        uint32_t MaterialIndex      = 0u;          // index in space9 g_BindlessMaterials
        uint32_t MaterialFlags      = kVisMaterialFlagBuiltInOpaque;
        uint32_t PartitionID        = 0u;          // multi-draw partition identity
        uint32_t GeometryGeneration = 1u;          // cut/generation token for temporal correspondence
    };
    static_assert(sizeof(VisDrawRecord) == 32, "VisDrawRecord must be 32 bytes");

    /// Byte-locked 448-byte compute resolve constants (`b0, space0` in `VisMaterialEvaluate.hlsl` / `VisDeferredLighting.hlsl`).
    struct alignas(16) VisResolveConstants {
        glm::mat4 ViewProjection{ 1.0f };
        glm::mat4 PrevViewProjection{ 1.0f };
        glm::mat4 Projection{ 1.0f };
        glm::vec4 CameraPosAndHDR{ 0.0f, 0.0f, 0.0f, 1.0f };
        glm::vec4 ViewportParams{ 1.0f, 1.0f, 1.0f, 1.0f }; // width, height, 1/width, 1/height
        glm::uvec4 ConfigParams{ 0u, 0u, 0u, 1u };          // drawRecordCount, flags, frameSeed, routeTag
        glm::mat4 InvViewProjection{ 1.0f };
        glm::vec4 TimeParams{ 0.0f, 0.0f, 0.0f, 0.0f };     // x=time, y=prevTime, z=deltaTime, w=0
        glm::mat4 UnjitteredViewProjection{ 1.0f };
        glm::mat4 PrevUnjitteredViewProjection{ 1.0f };
    };
    static_assert(sizeof(VisResolveConstants) == 448, "VisResolveConstants must be 448 bytes");

    inline glm::uvec2 EncodeVisBufferID(uint32_t drawRecordIndex, uint32_t primitiveID) {
        return { drawRecordIndex + 1u, primitiveID };
    }

    inline bool DecodeVisBufferID(glm::uvec2 visID,
                                  uint32_t& outDrawRecordIndex,
                                  uint32_t& outPrimitiveID) {
        if (visID.x == kVisBufferClearDrawID) {
            return false;
        }
        outDrawRecordIndex = visID.x - 1u;
        outPrimitiveID = visID.y;
        return true;
    }

    inline uint32_t ComputeSurfaceCorrespondenceID(uint32_t entityID,
                                                   uint32_t geometryGeneration,
                                                   uint32_t routeTag) {
        uint32_t h = entityID * 0x9E3779B1u;
        h ^= geometryGeneration * 0x85EBCA77u;
        h ^= routeTag * 0xC2B2AE3Du;
        h ^= (h >> 16u);
        h *= 0x7FEB352Du;
        h ^= (h >> 15u);
        return h == 0u ? 1u : h;
    }

    struct HomogeneousBarycentricsCPU {
        glm::vec3 Lambda{ 0.0f };
        glm::vec3 DLambdaDX{ 0.0f };
        glm::vec3 DLambdaDY{ 0.0f };
        float DepthZO = 1.0f;
        bool Valid = false;
    };

    /// Exact CPU oracle matching `VisMaterialEvaluate.hlsl`'s homogeneous clip-space barycentric derivatives.
    inline HomogeneousBarycentricsCPU EvaluateHomogeneousBarycentricsCPU(
        const glm::vec4& c0,
        const glm::vec4& c1,
        const glm::vec4& c2,
        float pixelX,
        float pixelY,
        float width,
        float height) {
        HomogeneousBarycentricsCPU out{};
        if (width <= 0.0f || height <= 0.0f) return out;

        const float ndcX = (pixelX / width) * 2.0f - 1.0f;
        const float ndcY = 1.0f - (pixelY / height) * 2.0f;
        const float dNdcX = 2.0f / width;
        const float dNdcY = -2.0f / height;

        // Adjoint rows of [c0.xyw, c1.xyw, c2.xyw]
        const glm::vec3 v0(c0.x, c0.y, c0.w);
        const glm::vec3 v1(c1.x, c1.y, c1.w);
        const glm::vec3 v2(c2.x, c2.y, c2.w);
        const glm::vec3 r0 = glm::cross(v1, v2);
        const glm::vec3 r1 = glm::cross(v2, v0);
        const glm::vec3 r2 = glm::cross(v0, v1);

        // Evaluate C_i = dot(r_i, (ndcX, ndcY, 1.0))
        const glm::vec3 ndcPos(ndcX, ndcY, 1.0f);
        const float e0 = glm::dot(r0, ndcPos);
        const float e1 = glm::dot(r1, ndcPos);
        const float e2 = glm::dot(r2, ndcPos);
        const float denom = e0 + e1 + e2;
        if (std::abs(denom) <= 1e-12f) {
            return out;
        }

        const float invDenom = 1.0f / denom;
        out.Lambda = glm::vec3(e0, e1, e2) * invDenom;

        const glm::vec3 dE_dNdcX(r0.x, r1.x, r2.x);
        const glm::vec3 dE_dNdcY(r0.y, r1.y, r2.y);
        const float dDenomX = dE_dNdcX.x + dE_dNdcX.y + dE_dNdcX.z;
        const float dDenomY = dE_dNdcY.x + dE_dNdcY.y + dE_dNdcY.z;

        out.DLambdaDX = (dE_dNdcX * invDenom - out.Lambda * (dDenomX * invDenom)) * dNdcX;
        out.DLambdaDY = (dE_dNdcY * invDenom - out.Lambda * (dDenomY * invDenom)) * dNdcY;

        const float wInterp = out.Lambda.x * c0.w + out.Lambda.y * c1.w + out.Lambda.z * c2.w;
        const float zInterp = out.Lambda.x * c0.z + out.Lambda.y * c1.z + out.Lambda.z * c2.z;
        out.DepthZO = (std::abs(wInterp) > 1e-6f) ? (zInterp / wInterp) : 1.0f;
        out.Valid = true;
        return out;
    }

} // namespace Kite
