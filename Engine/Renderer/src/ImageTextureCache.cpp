#include <Kite/ImageTextureCache.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Window.hpp>
#include <Kite/Log.hpp>
#include <glad/glad.h>
#if KITE_ENABLE_GL_COMPATIBILITY
#include <kite_bcn_decode.hpp>
#endif
#include <algorithm>
#include <atomic>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT 0x8C4D
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT 0x8C4F
#endif

namespace Kite {
    namespace {
        struct Entry {
            uint64_t Epoch = 0, Revision = 0, Used = 0;
            std::shared_ptr<RHI::RHITexture> Native;
            std::shared_ptr<Texture2D> GL;
        };
        struct Cache {
            uint64_t Clock = 0;
            std::unordered_map<std::string, Entry> Entries;
            std::unordered_set<uint64_t> NativeOwners, GLOwners;
            std::unordered_map<std::string, std::weak_ptr<RHI::RHITexture>> NativeLastGood;
            std::unordered_map<std::string, std::weak_ptr<Texture2D>> GLLastGood;
            ImageTextureCache::SourceResolver Resolver;
            std::atomic<bool> ForceGLSoftwareBCnDecode{ false };
        };
        Cache& State() { static Cache cache; return cache; }
        template<class T> std::shared_ptr<T> Last(const std::unordered_map<std::string, std::weak_ptr<T>>& aliases, const std::string& key) {
            auto found = aliases.find(key); return found == aliases.end() ? nullptr : found->second.lock();
        }
        template<class T> void Remember(std::unordered_map<std::string, std::weak_ptr<T>>& aliases, const std::string& key, const std::shared_ptr<T>& resource) {
            aliases[key] = resource;
            if (aliases.size() > 512) for (auto it = aliases.begin(); it != aliases.end(); ++it) if (it->first != key) { aliases.erase(it); break; }
        }
        std::string Key(const ImageSourceData& source) {
            return source.SourceKey + "|" + source.ImportKey + "|" + ImageInterpretationKey(source.Image->Options) +
                "|" + std::to_string(static_cast<int>(source.Image->EffectiveFormat()));
        }
        bool Valid(const ImageSourceData& source) {
            if (!source.Image || source.SourceKey.empty() || source.Image->Mips.empty()) return false;
            const CookedPixelFormat fmt = source.Image->EffectiveFormat();
            uint32_t width = source.Image->Mips.front().Width, height = source.Image->Mips.front().Height;
            if (!width || !height) return false;
            for (const auto& mip : source.Image->Mips) {
                const uint64_t expectedSlice = ComputeSliceSizeBytes(fmt, width, height);
                if (mip.Width != width || mip.Height != height || expectedSlice == 0 ||
                    mip.Pixels.size() != expectedSlice || mip.Pixels.size() > UINT32_MAX) return false;
                width = (std::max)(1u, width / 2); height = (std::max)(1u, height / 2);
            }
            return true;
        }
        RHI::RHITextureFormat ToRHIFormat(CookedPixelFormat fmt) {
            switch (fmt) {
                case CookedPixelFormat::RGBA8_UNORM:  return RHI::RHITextureFormat::RGBA8_UNORM;
                case CookedPixelFormat::RGBA8_SRGB:   return RHI::RHITextureFormat::RGBA8_SRGB;
                case CookedPixelFormat::RGBA16_FLOAT: return RHI::RHITextureFormat::RGBA16_FLOAT;
                case CookedPixelFormat::RGBA32_FLOAT: return RHI::RHITextureFormat::RGBA32_FLOAT;
                case CookedPixelFormat::BC1_UNORM:    return RHI::RHITextureFormat::BC1_UNORM;
                case CookedPixelFormat::BC1_SRGB:     return RHI::RHITextureFormat::BC1_SRGB;
                case CookedPixelFormat::BC3_UNORM:    return RHI::RHITextureFormat::BC3_UNORM;
                case CookedPixelFormat::BC3_SRGB:     return RHI::RHITextureFormat::BC3_SRGB;
                case CookedPixelFormat::BC4_UNORM:    return RHI::RHITextureFormat::BC4_UNORM;
                case CookedPixelFormat::BC5_UNORM:    return RHI::RHITextureFormat::BC5_UNORM;
                case CookedPixelFormat::BC6H_UFLOAT:  return RHI::RHITextureFormat::BC6H_UFLOAT;
                case CookedPixelFormat::BC7_UNORM:    return RHI::RHITextureFormat::BC7_UNORM;
                case CookedPixelFormat::BC7_SRGB:     return RHI::RHITextureFormat::BC7_SRGB;
                default:                              return RHI::RHITextureFormat::RGBA8_UNORM;
            }
        }
        bool HasGLExtension(const char* name) {
            if (!glGetIntegerv || !glGetStringi) return false;
            GLint count = 0;
            glGetIntegerv(GL_NUM_EXTENSIONS, &count);
            for (GLint i = 0; i < count; ++i) {
                const auto* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
                if (ext && std::strcmp(ext, name) == 0) return true;
            }
            return false;
        }
        bool IsGLCompressedFormatSupported(CookedPixelFormat fmt, GLenum& outInternalFormat) {
            outInternalFormat = 0;
            GLint glMajor = 0, glMinor = 0;
            if (glGetIntegerv) {
                glGetIntegerv(GL_MAJOR_VERSION, &glMajor);
                glGetIntegerv(GL_MINOR_VERSION, &glMinor);
            }
            const bool gl42 = (glMajor > 4) || (glMajor == 4 && glMinor >= 2);
            const bool gl30 = (glMajor >= 3);
            switch (fmt) {
                case CookedPixelFormat::BC1_UNORM:
                    outInternalFormat = GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
                    return HasGLExtension("GL_EXT_texture_compression_s3tc");
                case CookedPixelFormat::BC1_SRGB:
                    outInternalFormat = GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT;
                    return HasGLExtension("GL_EXT_texture_compression_s3tc") && HasGLExtension("GL_EXT_texture_sRGB");
                case CookedPixelFormat::BC3_UNORM:
                    outInternalFormat = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
                    return HasGLExtension("GL_EXT_texture_compression_s3tc");
                case CookedPixelFormat::BC3_SRGB:
                    outInternalFormat = GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT;
                    return HasGLExtension("GL_EXT_texture_compression_s3tc") && HasGLExtension("GL_EXT_texture_sRGB");
                case CookedPixelFormat::BC4_UNORM:
                    outInternalFormat = GL_COMPRESSED_RED_RGTC1;
                    return gl30 || HasGLExtension("GL_ARB_texture_compression_rgtc");
                case CookedPixelFormat::BC5_UNORM:
                    outInternalFormat = GL_COMPRESSED_RG_RGTC2;
                    return gl30 || HasGLExtension("GL_ARB_texture_compression_rgtc");
                case CookedPixelFormat::BC7_UNORM:
                    outInternalFormat = GL_COMPRESSED_RGBA_BPTC_UNORM;
                    return gl42 || HasGLExtension("GL_ARB_texture_compression_bptc");
                case CookedPixelFormat::BC7_SRGB:
                    outInternalFormat = GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM;
                    return gl42 || HasGLExtension("GL_ARB_texture_compression_bptc");
                default:
                    return false;
            }
        }
#if KITE_ENABLE_GL_COMPATIBILITY
        bool ToBCnDecodeFormat(CookedPixelFormat fmt, BCn::DecodeFormat& outFmt) {
            switch (fmt) {
                case CookedPixelFormat::BC1_UNORM:
                case CookedPixelFormat::BC1_SRGB:  outFmt = BCn::DecodeFormat::BC1; return true;
                case CookedPixelFormat::BC3_UNORM:
                case CookedPixelFormat::BC3_SRGB:  outFmt = BCn::DecodeFormat::BC3; return true;
                case CookedPixelFormat::BC4_UNORM: outFmt = BCn::DecodeFormat::BC4; return true;
                case CookedPixelFormat::BC5_UNORM: outFmt = BCn::DecodeFormat::BC5; return true;
                case CookedPixelFormat::BC7_UNORM:
                case CookedPixelFormat::BC7_SRGB:  outFmt = BCn::DecodeFormat::BC7; return true;
                default: return false;
            }
        }
#endif
        void RetireOwner(uint64_t epoch, bool native) {
            auto& cache = State();
            for (auto it = cache.Entries.begin(); it != cache.Entries.end();)
                if (it->second.Epoch == epoch && (native ? bool(it->second.Native) : bool(it->second.GL))) it = cache.Entries.erase(it); else ++it;
            (native ? cache.NativeOwners : cache.GLOwners).erase(epoch);
            const auto prefix = std::to_string(epoch) + ":";
            if (native) {
                for (auto it = cache.NativeLastGood.begin(); it != cache.NativeLastGood.end();)
                    if (it->first.starts_with(prefix)) it = cache.NativeLastGood.erase(it); else ++it;
            } else for (auto it = cache.GLLastGood.begin(); it != cache.GLLastGood.end();)
                if (it->first.starts_with(prefix)) it = cache.GLLastGood.erase(it); else ++it;
        }
        void Bound(const std::string& current) {
            auto& entries = State().Entries;
            if (entries.size() <= 256) return;
            auto oldest = entries.end();
            for (auto it = entries.begin(); it != entries.end(); ++it)
                if (it->first != current && (oldest == entries.end() || it->second.Used < oldest->second.Used)) oldest = it;
            if (oldest != entries.end()) entries.erase(oldest);
        }
    }
    void ImageTextureCache::SetForceGLSoftwareBCnDecode(bool force) {
        State().ForceGLSoftwareBCnDecode.store(force, std::memory_order_relaxed);
    }
    bool ImageTextureCache::GetForceGLSoftwareBCnDecode() {
        return State().ForceGLSoftwareBCnDecode.load(std::memory_order_relaxed);
    }
    void ImageTextureCache::SetSourceResolver(SourceResolver resolver) { State().Resolver = std::move(resolver); }
    ImageSourceData ImageTextureCache::Resolve(const std::filesystem::path& path, const ImageDecodeOptions& options) {
        return State().Resolver ? State().Resolver(path, options) : LoadRawImageSource(path, options);
    }
    std::shared_ptr<RHI::RHITexture> ImageTextureCache::GetNative(const ImageSourceData& source) {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) return {};
        const auto epoch = device.GetEpoch(); auto& cache = State();
        const auto request = std::to_string(epoch) + ":" + (source.RequestKey.empty() ? source.SourceKey : source.RequestKey);
        auto previous = Last(cache.NativeLastGood, request);
        if (!Valid(source)) return previous && previous->IsValid() ? previous : nullptr;
        if (cache.NativeOwners.insert(epoch).second)
            device.GetResources().BeforeDeviceClose([epoch] { RetireOwner(epoch, true); });
        const auto key = "N:" + std::to_string(epoch) + ":" + Key(source);
        auto& entry = cache.Entries[key]; entry.Used = ++cache.Clock;
        if (entry.Native && entry.Native->IsValid() && entry.Revision == source.Revision) {
            Remember(cache.NativeLastGood, request, entry.Native); return entry.Native;
        }
        const auto& image = *source.Image;
        const CookedPixelFormat fmt = image.EffectiveFormat();
        auto texture = std::make_shared<RHI::RHITexture>();
        RHI::RHITextureDesc desc; desc.Width = image.Mips.front().Width; desc.Height = image.Mips.front().Height;
        desc.MipLevels = static_cast<uint32_t>(image.Mips.size()); desc.Usage = RHI::RHITextureUsage::ShaderResource;
        desc.Format = ToRHIFormat(fmt);
        desc.DebugName = source.SourceKey;
        bool success = texture->Init(desc);
        if (success) {
            std::vector<nri::TextureSubresourceUploadDesc> levels;
            levels.reserve(image.Mips.size());
            for (const auto& mip : image.Mips) {
                const uint32_t rowPitch = ComputeRowPitchBytes(fmt, mip.Width);
                const uint32_t slicePitch = static_cast<uint32_t>(ComputeSliceSizeBytes(fmt, mip.Width, mip.Height));
                levels.push_back({mip.Pixels.data(), 1, rowPitch, slicePitch});
            }
            nri::TextureUploadDesc upload{}; upload.texture = texture->GetNative(); upload.subresources = levels.data(); upload.planes = nri::PlaneBits::COLOR;
            upload.after = {nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL};
            success = device.UploadData(&upload, 1, nullptr, 0) == nri::Result::SUCCESS;
        }
        if (success) { entry.Native = std::move(texture); entry.Revision = source.Revision; entry.Epoch = epoch; }
        auto result = entry.Native && entry.Native->IsValid() ? entry.Native : previous && previous->IsValid() ? previous : nullptr;
        if (result) Remember(cache.NativeLastGood, request, result);
        Bound(key); return result;
    }
    std::shared_ptr<Texture2D> ImageTextureCache::GetGL(const ImageSourceData& source, const TextureSpecification& requested) {
        const auto epoch = Window::GetContextGeneration();
        if (!epoch || !glCreateTextures || !glTexImage2D) return {};
        auto& cache = State();
        const auto request = std::to_string(epoch) + ":" + (source.RequestKey.empty() ? source.SourceKey : source.RequestKey);
        auto previousGood = Last(cache.GLLastGood, request);
        if (!Valid(source)) return previousGood && previousGood->IsLoaded() ? previousGood : nullptr;
        if (cache.GLOwners.insert(epoch).second) Window::BeforeContextClose(epoch, [epoch] { RetireOwner(epoch, false); });
        auto spec = requested; const auto& image = *source.Image;
        const CookedPixelFormat fmt = image.EffectiveFormat();
        const bool isCompressed = IsBlockCompressedFormat(fmt);
        const bool forceSW = isCompressed && GetForceGLSoftwareBCnDecode();
        const bool sRGB = IsSRGBFormat(fmt) || image.Options.SRGB;

        spec.Width = image.Mips.front().Width; spec.Height = image.Mips.front().Height;
        if (fmt == CookedPixelFormat::RGBA16_FLOAT) spec.Format = ImageFormat::RGBA16F;
        else if (fmt == CookedPixelFormat::RGBA32_FLOAT) spec.Format = ImageFormat::RGBA32F;
        else spec.Format = ImageFormat::RGBA8;
        spec.sRGB = sRGB;

        const auto key = "G:" + std::to_string(epoch) + ":" + Key(source) + ":" +
            std::to_string(forceSW ? 1 : 0) + ":" +
            std::to_string(static_cast<int>(spec.MinFilter)) + ":" +
            std::to_string(static_cast<int>(spec.MagFilter)) + ":" +
            std::to_string(static_cast<int>(spec.WrapS)) + ":" +
            std::to_string(static_cast<int>(spec.WrapT));
        auto& entry = cache.Entries[key]; entry.Used = ++cache.Clock;
        if (entry.GL && entry.GL->IsLoaded() && entry.Revision == source.Revision) {
            Remember(cache.GLLastGood, request, entry.GL); return entry.GL;
        }
        auto fallback = [&] { auto result = entry.GL && entry.GL->IsLoaded() ? entry.GL : previousGood && previousGood->IsLoaded() ? previousGood : nullptr; Bound(key); return result; };
        GLint maximum = 0; glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
        if (spec.Width > static_cast<uint32_t>(maximum) || spec.Height > static_cast<uint32_t>(maximum)) return fallback();

        std::shared_ptr<Texture2D> texture;
        GLenum compressedInternal = 0;
        const bool useHWCompressed = isCompressed && !forceSW && glCompressedTexImage2D && IsGLCompressedFormatSupported(fmt, compressedInternal);

        if (isCompressed && useHWCompressed) {
            while (glGetError() != GL_NO_ERROR) {}
            GLuint texId = 0;
            glCreateTextures(GL_TEXTURE_2D, 1, &texId);
            if (!texId) return fallback();
            GLint previous = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
            glBindTexture(GL_TEXTURE_2D, texId);
            auto toGLWrap = [](TextureWrap w) -> GLint {
                switch (w) {
                    case TextureWrap::ClampToEdge: return GL_CLAMP_TO_EDGE;
                    case TextureWrap::MirroredRepeat: return GL_MIRRORED_REPEAT;
                    default: return GL_REPEAT;
                }
            };
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, toGLWrap(spec.WrapS));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, toGLWrap(spec.WrapT));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                image.Mips.size() > 1
                    ? (spec.MinFilter == TextureFilter::Linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST)
                    : (spec.MinFilter == TextureFilter::Linear ? GL_LINEAR : GL_NEAREST));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                spec.MagFilter == TextureFilter::Linear ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(image.Mips.size() - 1));
            for (size_t i = 0; i < image.Mips.size(); ++i) {
                const auto& mip = image.Mips[i];
                glCompressedTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), compressedInternal,
                    static_cast<GLsizei>(mip.Width), static_cast<GLsizei>(mip.Height), 0,
                    static_cast<GLsizei>(mip.Pixels.size()), mip.Pixels.data());
            }
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
            const auto error = glGetError();
            if (error != GL_NO_ERROR) {
                glDeleteTextures(1, &texId);
                KITE_CORE_ERROR("Compressed GL texture upload encountered GL error {0}", error);
                return fallback();
            }
            texture = std::make_shared<Texture2D>(texId, spec.Width, spec.Height);
            texture->m_Specification = spec;
            texture->m_OwnsTexture = true;
            texture->m_IsLoaded = true;
            texture->m_FilePath = source.SourcePath.generic_string();
        } else if (isCompressed) {
#if KITE_ENABLE_GL_COMPATIBILITY
            BCn::DecodeFormat decFmt{};
            if (!ToBCnDecodeFormat(fmt, decFmt)) return fallback();
            std::vector<std::vector<uint8_t>> decodedMips(image.Mips.size());
            for (size_t i = 0; i < image.Mips.size(); ++i) {
                const auto& mip = image.Mips[i];
                if (!BCn::DecodeSurfaceToRGBA8(decFmt, mip.Width, mip.Height, mip.Pixels.data(), mip.Pixels.size(), decodedMips[i])) {
                    KITE_CORE_ERROR("Software BCn decode failed for GL fallback on '{0}' mip {1}", source.SourceKey, i);
                    return fallback();
                }
            }
            TextureSpecification swSpec = spec;
            swSpec.Format = ImageFormat::RGBA8;
            swSpec.GenerateMipmaps = false;
            texture = std::make_shared<Texture2D>(swSpec, decodedMips.front().data());
            if (!texture->IsLoaded()) return fallback();
            texture->m_FilePath = source.SourcePath.generic_string();
            const GLenum internal = sRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8;
            GLint previous = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
            glBindTexture(GL_TEXTURE_2D, texture->GetRendererID());
            for (size_t i = 1; i < decodedMips.size(); ++i) {
                const auto& mip = image.Mips[i];
                glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), internal, mip.Width, mip.Height, 0,
                    GL_RGBA, GL_UNSIGNED_BYTE, decodedMips[i].data());
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(image.Mips.size() - 1));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                image.Mips.size() > 1
                    ? (spec.MinFilter == TextureFilter::Linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST)
                    : (spec.MinFilter == TextureFilter::Linear ? GL_LINEAR : GL_NEAREST));
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
            const auto error = glGetError();
            if (error != GL_NO_ERROR) { KITE_CORE_ERROR("Decoded BCn GL upload encountered GL error {0}", error); return fallback(); }
#else
            return fallback();
#endif
        } else {
            TextureSpecification uncompSpec = spec;
            uncompSpec.GenerateMipmaps = false;
            texture = std::make_shared<Texture2D>(uncompSpec, image.Mips.front().Pixels.data());
            if (!texture->IsLoaded()) return fallback();
            texture->m_FilePath = source.SourcePath.generic_string();
            const GLenum internal = (fmt == CookedPixelFormat::RGBA16_FLOAT) ? GL_RGBA16F
                : ((fmt == CookedPixelFormat::RGBA32_FLOAT) ? GL_RGBA32F
                : (sRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8));
            const GLenum dataType = (fmt == CookedPixelFormat::RGBA16_FLOAT) ? GL_HALF_FLOAT
                : ((fmt == CookedPixelFormat::RGBA32_FLOAT) ? GL_FLOAT : GL_UNSIGNED_BYTE);
            GLint previous = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous); glBindTexture(GL_TEXTURE_2D, texture->GetRendererID());
            for (size_t i = 1; i < image.Mips.size(); ++i) {
                const auto& mip = image.Mips[i];
                glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), internal, mip.Width, mip.Height, 0, GL_RGBA, dataType, mip.Pixels.data());
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(image.Mips.size() - 1));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, image.Mips.size() > 1 ? (spec.MinFilter == TextureFilter::Linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST) : (spec.MinFilter == TextureFilter::Linear ? GL_LINEAR : GL_NEAREST));
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
            const auto error = glGetError();
            if (error != GL_NO_ERROR) { KITE_CORE_ERROR("Image GPU upload encountered GL error {0}", error); return fallback(); }
        }

        entry.GL = std::move(texture); entry.Revision = source.Revision; entry.Epoch = epoch;
        auto result = entry.GL; Remember(cache.GLLastGood, request, result);
        Bound(key); return result;
    }
    void ImageTextureCache::Clear() { State().Entries.clear(); State().NativeLastGood.clear(); State().GLLastGood.clear(); }
}
