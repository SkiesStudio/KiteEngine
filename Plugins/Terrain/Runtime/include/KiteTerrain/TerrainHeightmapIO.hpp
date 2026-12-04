#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <cstdint>

namespace KiteTerrain {

struct TerrainHeightmapIO {
    static bool ImportHeightmapPng16(const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     const char* virtualPath,
                                     float minHeight,
                                     float maxHeight,
                                     NativeTerrain& ioTerrain);

    static bool ExportHeightmapPng16(const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     const char* projectRelativePath,
                                     const NativeTerrain& terrain);

    static bool ImportHeightmapRaw16(const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     const char* virtualPath,
                                     std::uint32_t width,
                                     std::uint32_t depth,
                                     bool bigEndian,
                                     float minHeight,
                                     float maxHeight,
                                     NativeTerrain& ioTerrain);

    static bool ExportHeightmapRaw16(const Kite::SDK::AssetIOService* assetIO,
                                     std::uint64_t owner,
                                     const char* projectRelativePath,
                                     bool bigEndian,
                                     const NativeTerrain& terrain);

    // Expects normalized/raw RGBA8 weights (width * depth * 4 bytes) for layers 0..3 or 4..7.
    static bool ImportSplatmapRGBA8(const Kite::SDK::AssetIOService* assetIO,
                                    std::uint64_t owner,
                                    const char* virtualPath,
                                    std::uint32_t width,
                                    std::uint32_t height,
                                    bool isSecondBank,
                                    NativeTerrain& ioTerrain);

    static bool ExportSplatmapRGBA8(const Kite::SDK::AssetIOService* assetIO,
                                    std::uint64_t owner,
                                    const char* projectRelativePath,
                                    bool isSecondBank,
                                    const NativeTerrain& terrain,
                                    std::uint32_t& outWidth,
                                    std::uint32_t& outHeight);
};

} // namespace KiteTerrain
