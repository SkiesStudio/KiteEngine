#pragma once
#include <Kite/Compression.hpp>
#include <Kite/Navigation/NavMeshTileCache.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourTileCache.h>
#include <DetourTileCacheBuilder.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

namespace Kite::Navigation {

    class KiteTileCacheCompressor final : public dtTileCacheCompressor {
    public:
        int maxCompressedSize(const int bufferSize) override {
            return Kite::Compression::MaxCompressedSizeLZ4(bufferSize);
        }

        dtStatus compress(const unsigned char* buffer,
                          const int bufferSize,
                          unsigned char* compressed,
                          const int maxCompressedSize,
                          int* compressedSize) override {
            if (!buffer || bufferSize < 0 || !compressed || maxCompressedSize < 0 || !compressedSize) {
                return DT_FAILURE | DT_INVALID_PARAM;
            }
            if (bufferSize == 0) {
                *compressedSize = 0;
                return DT_SUCCESS;
            }
            size_t outWritten = 0;
            if (!Kite::Compression::CompressLZ4(buffer,
                                                static_cast<size_t>(bufferSize),
                                                compressed,
                                                static_cast<size_t>(maxCompressedSize),
                                                outWritten)) {
                return DT_FAILURE | DT_BUFFER_TOO_SMALL;
            }
            *compressedSize = static_cast<int>(outWritten);
            return DT_SUCCESS;
        }

        dtStatus decompress(const unsigned char* compressed,
                            const int compressedSize,
                            unsigned char* buffer,
                            const int maxBufferSize,
                            int* bufferSize) override {
            if (!compressed || compressedSize < 0 || !buffer || maxBufferSize < 0 || !bufferSize) {
                return DT_FAILURE | DT_INVALID_PARAM;
            }
            if (compressedSize == 0) {
                *bufferSize = 0;
                return DT_SUCCESS;
            }
            size_t outWritten = 0;
            if (!Kite::Compression::DecompressLZ4(compressed,
                                                  static_cast<size_t>(compressedSize),
                                                  buffer,
                                                  static_cast<size_t>(maxBufferSize),
                                                  outWritten)) {
                return DT_FAILURE;
            }
            *bufferSize = static_cast<int>(outWritten);
            return DT_SUCCESS;
        }
    };

    inline void FillDtQueryFilter(const NavQueryFilter& in, dtQueryFilter& out) noexcept {
        for (int i = 0; i < DT_MAX_AREAS; ++i) {
            out.setAreaCost(i, in.AreaCosts[static_cast<size_t>(i)]);
        }
        out.setIncludeFlags(in.IncludeFlags);
        out.setExcludeFlags(in.ExcludeFlags);
    }

    struct TileOffMeshScratch {
        std::vector<float> Verts;
        std::vector<float> Radii;
        std::vector<unsigned short> Flags;
        std::vector<unsigned char> Areas;
        std::vector<unsigned char> Dirs;
        std::vector<unsigned int> UserIds;

        void PopulateForCreateParams(uint32_t agentTypeId,
                                     const float* tileOrigin,
                                     float tileWidth,
                                     float tileHeight,
                                     std::span<const NavOffMeshLinkInput> links,
                                     dtNavMeshCreateParams& params) {
            Verts.clear();
            Radii.clear();
            Flags.clear();
            Areas.clear();
            Dirs.clear();
            UserIds.clear();

            const uint32_t agentBit = (agentTypeId < 32u) ? (1u << agentTypeId) : 0xFFFFFFFFu;
            for (const auto& link : links) {
                if ((link.AgentTypeMask & agentBit) == 0u) {
                    continue;
                }
                const int startTx = static_cast<int>(std::floor((link.Start.x - tileOrigin[0]) / tileWidth));
                const int startTy = static_cast<int>(std::floor((link.Start.z - tileOrigin[2]) / tileHeight));
                if (startTx != params.tileX || startTy != params.tileY) {
                    continue;
                }
                const float yPad = std::max(0.5f, params.walkableHeight);
                if (link.Start.y < params.bmin[1] - yPad || link.Start.y > params.bmax[1] + yPad) {
                    continue;
                }

                Verts.push_back(link.Start.x);
                Verts.push_back(link.Start.y);
                Verts.push_back(link.Start.z);
                Verts.push_back(link.End.x);
                Verts.push_back(link.End.y);
                Verts.push_back(link.End.z);
                Radii.push_back(std::max(0.05f, link.Radius));
                const NavAreaId safeArea = static_cast<NavAreaId>(
                    (static_cast<uint8_t>(link.AreaId) < DT_MAX_AREAS)
                        ? static_cast<uint8_t>(link.AreaId)
                        : static_cast<uint8_t>(NavAreaId::Jump));
                Flags.push_back(DefaultPolyFlagsForArea(safeArea));
                Areas.push_back(static_cast<unsigned char>(safeArea));
                Dirs.push_back(link.Bidirectional ? static_cast<unsigned char>(DT_OFFMESH_CON_BIDIR) : 0u);
                UserIds.push_back(link.UserId);
            }

            if (!Radii.empty()) {
                params.offMeshConVerts = Verts.data();
                params.offMeshConRad = Radii.data();
                params.offMeshConFlags = Flags.data();
                params.offMeshConAreas = Areas.data();
                params.offMeshConDir = Dirs.data();
                params.offMeshConUserID = UserIds.data();
                params.offMeshConCount = static_cast<int>(Radii.size());
            } else {
                params.offMeshConVerts = nullptr;
                params.offMeshConRad = nullptr;
                params.offMeshConFlags = nullptr;
                params.offMeshConAreas = nullptr;
                params.offMeshConDir = nullptr;
                params.offMeshConUserID = nullptr;
                params.offMeshConCount = 0;
            }
        }
    };

    struct NavMeshTileCacheInternal {
        static dtNavMesh* GetDtNavMesh(const NavMeshTileCache& cache) noexcept;
    };

} // namespace Kite::Navigation
