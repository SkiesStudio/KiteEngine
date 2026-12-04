#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <Kite/SDK/ProceduralGeometry.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {

enum class AssetIOStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    NotFound = 5,
    AccessDenied = 6,
    IoError = 7,
    CompressionError = 8,
    DecodeError = 9
};

using BinarySink = bool (*)(void* sinkUser, const void* bytes, std::uint64_t byteSize);
using MeshVertexSink = bool (*)(void* sinkUser, const ProceduralVertexPOD* vertices, std::uint32_t vertexCount);
using MeshIndexSink = bool (*)(void* sinkUser, const std::uint32_t* indices, std::uint32_t indexCount);
using Image16Sink = bool (*)(void* sinkUser, std::uint32_t width, std::uint32_t height, std::uint32_t channels,
                             const std::uint16_t* pixels, std::uint64_t sampleCount);

struct AssetIOService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    AssetIOStatus (*ReadVfsBinary)(void* user, std::uint64_t owner, const char* virtualPath,
        BinarySink sink, void* sinkUser);
    AssetIOStatus (*ReadVfsBinaryRange)(void* user, std::uint64_t owner, const char* virtualPath,
        std::uint64_t offset, std::uint64_t byteCount, BinarySink sink, void* sinkUser);
    AssetIOStatus (*WriteProjectBinary)(void* user, std::uint64_t owner, const char* projectRelativePath,
        const void* bytes, std::uint64_t byteSize);
    AssetIOStatus (*CompressLZ4)(void* user, std::uint64_t owner, const void* src, std::uint64_t srcBytes,
        BinarySink sink, void* sinkUser);
    AssetIOStatus (*DecompressLZ4)(void* user, std::uint64_t owner, const void* compressed, std::uint64_t compressedBytes,
        std::uint64_t expectedUncompressedBytes, BinarySink sink, void* sinkUser);
    AssetIOStatus (*ReadSourceMeshGeometry)(void* user, std::uint64_t owner, const char* meshAssetPath,
        MeshVertexSink vertexSink, MeshIndexSink indexSink,
        float* outBoundsMin3, float* outBoundsMax3, void* sinkUser);
    AssetIOStatus (*DecodeImage16)(void* user, std::uint64_t owner, const void* encodedBytes, std::uint64_t byteSize,
        std::uint32_t desiredChannels, Image16Sink sink, void* sinkUser);
    AssetIOStatus (*EncodePng16)(void* user, std::uint64_t owner, std::uint32_t width, std::uint32_t height,
        std::uint32_t channels, const std::uint16_t* pixels, BinarySink sink, void* sinkUser);
};
static_assert(std::is_standard_layout_v<AssetIOService> &&
              std::is_trivially_copyable_v<AssetIOService>);

} // namespace Kite::SDK
