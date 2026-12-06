#include "PluginServicesInternal.hpp"
#include <Kite/AssetSerializer.hpp>
#include <Kite/Compression.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryTangents.hpp>
#include <Kite/Path.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace Kite::PluginServicesDetail {

namespace {

SDK::AssetIOStatus ValidateAssetIOCall(void* user,
                                       std::uint64_t owner,
                                       PluginServiceSession::State*& outState) {
    outState = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::AssetIOStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::AssetIOStatus::WrongThread;
    if (!state->Access(owner)) return SDK::AssetIOStatus::InactiveScope;
    outState = state;
    return SDK::AssetIOStatus::Ok;
}

SDK::AssetIOStatus ValidateAssetIOWorkerSafeReadCall(void* user,
                                                     std::uint64_t owner,
                                                     PluginServiceSession::State*& outState) {
    outState = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state || !state->AccessThreadSafe(owner)) return SDK::AssetIOStatus::InactiveScope;
    outState = state;
    return SDK::AssetIOStatus::Ok;
}

bool IsSafeRelativeProjectPath(const std::filesystem::path& rel) {
    if (rel.empty() || rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
        return false;
    }
    for (const auto& part : rel) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

std::uint32_t ComputeCrc32(std::span<const std::uint8_t> data) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256u; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t b : data) {
        crc = table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

std::uint32_t ComputeAdler32(std::span<const std::uint8_t> data) {
    constexpr std::uint32_t kModAdler = 65521u;
    std::uint32_t a = 1u;
    std::uint32_t b = 0u;
    for (std::uint8_t byte : data) {
        a = (a + byte) % kModAdler;
        b = (b + a) % kModAdler;
    }
    return (b << 16) | a;
}

void AppendBE32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<std::uint8_t>& out, const char tag[4], std::span<const std::uint8_t> payload) {
    AppendBE32(out, static_cast<std::uint32_t>(payload.size()));
    const std::size_t tagStart = out.size();
    out.insert(out.end(), tag, tag + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    const std::uint32_t crc = ComputeCrc32(std::span<const std::uint8_t>(out.data() + tagStart, 4u + payload.size()));
    AppendBE32(out, crc);
}

struct BakeVertex {
    glm::vec3 Position;
    glm::vec3 Normal;
    glm::vec4 Tangent;
    glm::vec2 TexCoord;
    glm::vec4 Color;
};
static_assert(sizeof(BakeVertex) == sizeof(SDK::ProceduralVertexPOD) &&
              std::is_trivially_copyable_v<BakeVertex>);

} // namespace

void InitAssetIOService(PluginServiceSession::State& state) {
    state.AssetIOApi = {};
    state.AssetIOApi.StructSize = sizeof(SDK::AssetIOService);
    state.AssetIOApi.Version = SDK::Version;
    state.AssetIOApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    state.AssetIOApi.User = &state;

    state.AssetIOApi.ReadVfsBinary = [](void* user, std::uint64_t owner, const char* virtualPath,
                                        SDK::BinarySink sink, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if (!virtualPath || virtualPath[0] == '\0' || !sink) return SDK::AssetIOStatus::InvalidArgument;

        const std::filesystem::path reqPath = PathFromUtf8(virtualPath);
        const std::filesystem::path resolved = FileSystem::IsStrictPackageMode() ? reqPath : FileSystem::ResolveAssetPath(reqPath);
        const bool existsDirect = FileSystem::Exists(reqPath);
        const bool existsResolved = !FileSystem::IsStrictPackageMode() && !resolved.empty() && FileSystem::Exists(resolved);
        if (!existsDirect && !existsResolved) {
            return SDK::AssetIOStatus::NotFound;
        }
        std::vector<std::uint8_t> bytes = FileSystem::ReadBinaryFile(existsDirect ? reqPath : resolved);
        if (!Checked([&] {
                return sink(sinkUser, bytes.empty() ? nullptr : bytes.data(), static_cast<std::uint64_t>(bytes.size()));
            })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.ReadVfsBinaryRange = [](void* user, std::uint64_t owner, const char* virtualPath,
                                             std::uint64_t offset, std::uint64_t byteCount,
                                             SDK::BinarySink sink, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOWorkerSafeReadCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if (!virtualPath || virtualPath[0] == '\0' || !sink) return SDK::AssetIOStatus::InvalidArgument;

        const std::filesystem::path reqPath = PathFromUtf8(virtualPath);
        const std::filesystem::path resolved = FileSystem::IsStrictPackageMode() ? reqPath : FileSystem::ResolveAssetPath(reqPath);
        const bool existsDirect = FileSystem::Exists(reqPath);
        const bool existsResolved = !FileSystem::IsStrictPackageMode() && !resolved.empty() && FileSystem::Exists(resolved);
        if (!existsDirect && !existsResolved) {
            return SDK::AssetIOStatus::NotFound;
        }
        std::vector<std::uint8_t> bytes;
        std::string err;
        if (!FileSystem::ReadFileRange(existsDirect ? reqPath : resolved, offset, byteCount, bytes, &err)) {
            return SDK::AssetIOStatus::IoError;
        }
        if (!Checked([&] {
                return sink(sinkUser, bytes.empty() ? nullptr : bytes.data(), static_cast<std::uint64_t>(bytes.size()));
            })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.WriteProjectBinary = [](void* user, std::uint64_t owner, const char* projectRelativePath,
                                             const void* bytes, std::uint64_t byteSize) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if (!projectRelativePath || projectRelativePath[0] == '\0' || (!bytes && byteSize > 0ull))
            return SDK::AssetIOStatus::InvalidArgument;
        if (FileSystem::IsStrictPackageMode()) {
            return SDK::AssetIOStatus::AccessDenied;
        }
        const std::filesystem::path rel = PathFromUtf8(projectRelativePath).lexically_normal();
        if (!IsSafeRelativeProjectPath(rel)) {
            return SDK::AssetIOStatus::AccessDenied;
        }
        const std::filesystem::path root = FileSystem::GetAssetDirectory().empty()
            ? std::filesystem::current_path()
            : FileSystem::GetAssetDirectory();
        const std::filesystem::path target = (root / rel).lexically_normal();
        std::error_code ec;
        if (target.has_parent_path()) {
            std::filesystem::create_directories(target.parent_path(), ec);
            if (ec) return SDK::AssetIOStatus::IoError;
        }
        std::string err;
        if (!FileSystem::WriteBinaryFileAtomically(target, bytes, static_cast<std::size_t>(byteSize), &err)) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.CompressLZ4 = [](void* user, std::uint64_t owner, const void* src, std::uint64_t srcBytes,
                                      SDK::BinarySink sink, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if ((!src && srcBytes > 0ull) || !sink || srcBytes > static_cast<std::uint64_t>(std::numeric_limits<int32_t>::max()))
            return SDK::AssetIOStatus::InvalidArgument;

        std::vector<std::uint8_t> compressed;
        std::string err;
        const std::span<const std::uint8_t> srcSpan(static_cast<const std::uint8_t*>(src), static_cast<std::size_t>(srcBytes));
        if (!Kite::CompressLZ4(srcSpan, compressed, false, 9, &err)) {
            return SDK::AssetIOStatus::CompressionError;
        }
        if (!Checked([&] {
                return sink(sinkUser, compressed.empty() ? nullptr : compressed.data(), static_cast<std::uint64_t>(compressed.size()));
            })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.DecompressLZ4 = [](void* user, std::uint64_t owner, const void* compressed, std::uint64_t compressedBytes,
                                        std::uint64_t expectedUncompressedBytes, SDK::BinarySink sink, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOWorkerSafeReadCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if ((!compressed && compressedBytes > 0ull) || !sink ||
            compressedBytes > static_cast<std::uint64_t>(std::numeric_limits<int32_t>::max())) {
            return SDK::AssetIOStatus::InvalidArgument;
        }

        std::vector<std::uint8_t> uncompressed;
        std::string err;
        const std::span<const std::uint8_t> compSpan(static_cast<const std::uint8_t*>(compressed), static_cast<std::size_t>(compressedBytes));
        if (!Kite::DecompressLZ4(compSpan, expectedUncompressedBytes, uncompressed, &err)) {
            return SDK::AssetIOStatus::CompressionError;
        }
        if (!Checked([&] {
                return sink(sinkUser, uncompressed.empty() ? nullptr : uncompressed.data(), static_cast<std::uint64_t>(uncompressed.size()));
            })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.ReadSourceMeshGeometry = [](void* user, std::uint64_t owner, const char* meshAssetPath,
                                                 SDK::MeshVertexSink vertexSink, SDK::MeshIndexSink indexSink,
                                                 float* outBoundsMin3, float* outBoundsMax3, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if (!meshAssetPath || meshAssetPath[0] == '\0' || !vertexSink || !indexSink || !outBoundsMin3 || !outBoundsMax3)
            return SDK::AssetIOStatus::InvalidArgument;

        const std::filesystem::path reqPath = PathFromUtf8(meshAssetPath);
        const std::filesystem::path resolved = FileSystem::IsStrictPackageMode() ? reqPath : FileSystem::ResolveAssetPath(reqPath);
        const bool existsDirect = FileSystem::Exists(reqPath);
        const bool existsResolved = !FileSystem::IsStrictPackageMode() && !resolved.empty() && FileSystem::Exists(resolved);
        if (!existsDirect && !existsResolved) {
            return SDK::AssetIOStatus::NotFound;
        }
        const std::filesystem::path effectivePath = existsDirect ? reqPath : resolved;

        KiteLoadedPackage pkg = AssetSerializer::LoadPackage(effectivePath);
        if (!pkg.Success || pkg.Parts.empty()) {
            pkg = AssetSerializer::LoadPackage(reqPath);
        }

        std::vector<BakeVertex> bakedVertices;
        std::vector<std::uint32_t> bakedIndices;

        auto appendSource = [&](const KiteMeshSource& src, const glm::mat4& partTransform) {
            if (src.Vertices.empty()) return;
            const std::uint32_t baseVertex = static_cast<std::uint32_t>(bakedVertices.size());
            const glm::mat3 linear3(partTransform);
            const float det = glm::determinant(linear3);
            const glm::mat3 normalMat = (std::abs(det) > 1e-8f) ? glm::transpose(glm::inverse(linear3)) : glm::mat3(1.0f);

            bakedVertices.reserve(bakedVertices.size() + src.Vertices.size());
            for (std::size_t i = 0; i < src.Vertices.size(); ++i) {
                BakeVertex v{};
                const glm::vec4 wp = partTransform * glm::vec4(src.Vertices[i], 1.0f);
                v.Position = glm::vec3(wp);
                const glm::vec3 srcNormal = (i < src.Normals.size()) ? src.Normals[i] : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::vec3 n = normalMat * srcNormal;
                const float nLen = glm::length(n);
                v.Normal = (nLen > 1e-6f) ? (n / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);
                v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                v.TexCoord = (i < src.UVs.size()) ? src.UVs[i] : glm::vec2(0.0f);
                v.Color = src.ColorPrimary;
                bakedVertices.push_back(v);
            }

            if (!src.Indices.empty()) {
                bakedIndices.reserve(bakedIndices.size() + src.Indices.size());
                for (std::uint32_t idx : src.Indices) {
                    if (idx < src.Vertices.size()) {
                        bakedIndices.push_back(baseVertex + idx);
                    }
                }
            } else {
                const std::uint32_t triCount = static_cast<std::uint32_t>(src.Vertices.size() / 3u) * 3u;
                bakedIndices.reserve(bakedIndices.size() + triCount);
                for (std::uint32_t idx = 0; idx < triCount; ++idx) {
                    bakedIndices.push_back(baseVertex + idx);
                }
            }
        };

        if (pkg.Success && !pkg.Parts.empty()) {
            for (const auto& part : pkg.Parts) {
                if (!part.LoadedMesh.Success) continue;
                glm::quat rot = part.LocalRotation;
                if (glm::dot(rot, rot) > 1e-8f) rot = glm::normalize(rot);
                else rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                const glm::mat4 trs = glm::translate(glm::mat4(1.0f), part.LocalTranslation) *
                                      glm::mat4_cast(rot) *
                                      glm::scale(glm::mat4(1.0f), part.LocalScale);
                appendSource(part.LoadedMesh.SourceData, trs);
            }
        } else {
            KiteLoadedMesh single = AssetSerializer::LoadMesh(effectivePath);
            if (!single.Success) {
                single = AssetSerializer::LoadMesh(reqPath);
            }
            if (single.Success) {
                appendSource(single.SourceData, glm::mat4(1.0f));
            }
        }

        if (bakedVertices.empty() || bakedIndices.empty()) {
            return SDK::AssetIOStatus::DecodeError;
        }

        Geometry::ComputeTriangleMeshTangents(
            bakedVertices.data(), bakedVertices.size(), bakedIndices.data(), bakedIndices.size());

        glm::vec3 bmin(std::numeric_limits<float>::max());
        glm::vec3 bmax(-std::numeric_limits<float>::max());
        for (const auto& v : bakedVertices) {
            bmin = glm::min(bmin, v.Position);
            bmax = glm::max(bmax, v.Position);
        }
        outBoundsMin3[0] = bmin.x; outBoundsMin3[1] = bmin.y; outBoundsMin3[2] = bmin.z;
        outBoundsMax3[0] = bmax.x; outBoundsMax3[1] = bmax.y; outBoundsMax3[2] = bmax.z;

        const auto* podVerts = reinterpret_cast<const SDK::ProceduralVertexPOD*>(bakedVertices.data());
        if (!Checked([&] { return vertexSink(sinkUser, podVerts, static_cast<std::uint32_t>(bakedVertices.size())); }) ||
            !Checked([&] { return indexSink(sinkUser, bakedIndices.data(), static_cast<std::uint32_t>(bakedIndices.size())); })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.DecodeImage16 = [](void* user, std::uint64_t owner, const void* encodedBytes, std::uint64_t byteSize,
                                        std::uint32_t desiredChannels, SDK::Image16Sink sink, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if (!encodedBytes || byteSize == 0ull || !sink || desiredChannels > 4u)
            return SDK::AssetIOStatus::InvalidArgument;

        Kite::DecodedImage16 decoded;
        std::string err;
        const std::span<const std::uint8_t> bytesSpan(static_cast<const std::uint8_t*>(encodedBytes), static_cast<std::size_t>(byteSize));
        if (!Kite::DecodeImage16(bytesSpan, desiredChannels, decoded, &err)) {
            return SDK::AssetIOStatus::DecodeError;
        }
        if (!Checked([&] {
                return sink(sinkUser, decoded.Width, decoded.Height, decoded.Channels,
                            decoded.Pixels.data(), static_cast<std::uint64_t>(decoded.Pixels.size()));
            })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };

    state.AssetIOApi.EncodePng16 = [](void* user, std::uint64_t owner, std::uint32_t width, std::uint32_t height,
                                      std::uint32_t channels, const std::uint16_t* pixels,
                                      SDK::BinarySink sink, void* sinkUser) -> SDK::AssetIOStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateAssetIOCall(user, owner, st); s != SDK::AssetIOStatus::Ok) return s;
        if (width == 0u || height == 0u || width > 16384u || height > 16384u ||
            (channels != 1u && channels != 3u && channels != 4u) || !pixels || !sink) {
            return SDK::AssetIOStatus::InvalidArgument;
        }

        const std::uint8_t colorType = (channels == 1u) ? 0u : (channels == 3u) ? 2u : 6u;
        const std::size_t rowSamples = static_cast<std::size_t>(width) * channels;
        const std::size_t scanlineBytes = 1u + rowSamples * 2u;
        const std::size_t rawSize = scanlineBytes * height;

        std::vector<std::uint8_t> scanlines(rawSize);
        for (std::uint32_t y = 0; y < height; ++y) {
            std::uint8_t* dst = scanlines.data() + static_cast<std::size_t>(y) * scanlineBytes;
            dst[0] = 0u; // Filter None
            const std::uint16_t* srcRow = pixels + static_cast<std::size_t>(y) * rowSamples;
            for (std::size_t s = 0; s < rowSamples; ++s) {
                const std::uint16_t sample = srcRow[s];
                dst[1u + s * 2u] = static_cast<std::uint8_t>((sample >> 8) & 0xFFu);
                dst[1u + s * 2u + 1u] = static_cast<std::uint8_t>(sample & 0xFFu);
            }
        }

        // Build zlib stream using stored (uncompressed) DEFLATE blocks so 16-bit precision
        // stays exact without third-party zlib linkage.
        std::vector<std::uint8_t> zlibStream;
        zlibStream.reserve(rawSize + (rawSize / 65535u + 1u) * 5u + 6u);
        zlibStream.push_back(0x78u); // CMF: DEFLATE, 32K window
        zlibStream.push_back(0x01u); // FLG: no preset dict, FCHECK matches (0x7801 % 31 == 0)

        std::size_t offset = 0;
        while (offset < rawSize || rawSize == 0u) {
            const std::uint16_t blockLen = static_cast<std::uint16_t>(std::min<std::size_t>(65535u, rawSize - offset));
            const bool isFinal = (offset + blockLen) >= rawSize;
            const std::uint16_t nlen = static_cast<std::uint16_t>(~blockLen);
            zlibStream.push_back(isFinal ? 0x01u : 0x00u);
            zlibStream.push_back(static_cast<std::uint8_t>(blockLen & 0xFFu));
            zlibStream.push_back(static_cast<std::uint8_t>((blockLen >> 8) & 0xFFu));
            zlibStream.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
            zlibStream.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFFu));
            if (blockLen > 0u) {
                zlibStream.insert(zlibStream.end(), scanlines.data() + offset, scanlines.data() + offset + blockLen);
            }
            offset += blockLen;
            if (isFinal) break;
        }
        AppendBE32(zlibStream, ComputeAdler32(scanlines));

        std::vector<std::uint8_t> png;
        png.reserve(zlibStream.size() + 64u);
        const std::uint8_t kSignature[8] = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
        png.insert(png.end(), std::begin(kSignature), std::end(kSignature));

        std::vector<std::uint8_t> ihdr;
        ihdr.reserve(13u);
        AppendBE32(ihdr, width);
        AppendBE32(ihdr, height);
        ihdr.push_back(16u); // Bit depth = 16
        ihdr.push_back(colorType);
        ihdr.push_back(0u);  // Compression method
        ihdr.push_back(0u);  // Filter method
        ihdr.push_back(0u);  // Interlace none
        AppendPngChunk(png, "IHDR", ihdr);
        AppendPngChunk(png, "IDAT", zlibStream);
        AppendPngChunk(png, "IEND", {});

        if (!Checked([&] { return sink(sinkUser, png.data(), static_cast<std::uint64_t>(png.size())); })) {
            return SDK::AssetIOStatus::IoError;
        }
        return SDK::AssetIOStatus::Ok;
    };
}

} // namespace Kite::PluginServicesDetail
