#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <NRI.h>
#include <memory>
#include <string>
#include <vector>

namespace Kite::RHI {

    struct RHICompletionToken;

    enum class RHITextureFormat {
        RGBA8_UNORM,
        RGBA8_SRGB,
        BGRA8_UNORM,
        R8_UNORM,
        R16_UNORM,
        RG16_FLOAT,
        RGBA16_FLOAT,
        RGBA32_FLOAT,
        R32_FLOAT,
        R32_UINT,
        RG32_UINT,
        R64_UINT,
        D32_FLOAT,
        D24_UNORM_S8_UINT,
        BC1_UNORM,
        BC1_SRGB,
        BC3_UNORM,
        BC3_SRGB,
        BC4_UNORM,
        BC5_UNORM,
        BC6H_UFLOAT,
        BC7_UNORM,
        BC7_SRGB
    };

    inline bool IsBlockCompressed(RHITextureFormat format) {
        switch (format) {
            case RHITextureFormat::BC1_UNORM:
            case RHITextureFormat::BC1_SRGB:
            case RHITextureFormat::BC3_UNORM:
            case RHITextureFormat::BC3_SRGB:
            case RHITextureFormat::BC4_UNORM:
            case RHITextureFormat::BC5_UNORM:
            case RHITextureFormat::BC6H_UFLOAT:
            case RHITextureFormat::BC7_UNORM:
            case RHITextureFormat::BC7_SRGB:
                return true;
            default:
                return false;
        }
    }

    inline uint32_t ComputeTextureRowPitchBytes(RHITextureFormat format, uint32_t width) {
        if (width == 0) return 0u;
        if (IsBlockCompressed(format)) {
            const uint32_t blockBytes = (format == RHITextureFormat::BC1_UNORM ||
                                         format == RHITextureFormat::BC1_SRGB ||
                                         format == RHITextureFormat::BC4_UNORM) ? 8u : 16u;
            const uint64_t blocksX = (static_cast<uint64_t>(width) + 3u) / 4u;
            return static_cast<uint32_t>(blocksX * blockBytes);
        }
        uint32_t bpp = 4u;
        switch (format) {
            case RHITextureFormat::R8_UNORM:     bpp = 1u; break;
            case RHITextureFormat::R16_UNORM:    bpp = 2u; break;
            case RHITextureFormat::RG16_FLOAT:
            case RHITextureFormat::RGBA8_UNORM:
            case RHITextureFormat::RGBA8_SRGB:
            case RHITextureFormat::BGRA8_UNORM:
            case RHITextureFormat::R32_FLOAT:
            case RHITextureFormat::R32_UINT:
            case RHITextureFormat::D32_FLOAT:
            case RHITextureFormat::D24_UNORM_S8_UINT: bpp = 4u; break;
            case RHITextureFormat::RG32_UINT:
            case RHITextureFormat::R64_UINT:
            case RHITextureFormat::RGBA16_FLOAT: bpp = 8u; break;
            case RHITextureFormat::RGBA32_FLOAT: bpp = 16u; break;
            default: break;
        }
        return static_cast<uint32_t>(static_cast<uint64_t>(width) * bpp);
    }

    inline uint64_t ComputeTextureSliceSizeBytes(RHITextureFormat format, uint32_t width, uint32_t height) {
        if (width == 0 || height == 0) return 0ull;
        const uint64_t rowPitch = ComputeTextureRowPitchBytes(format, width);
        const uint64_t rowsY = IsBlockCompressed(format) ? ((static_cast<uint64_t>(height) + 3u) / 4u) : height;
        return rowPitch * rowsY;
    }

    inline nri::Format ToNRIFormat(RHITextureFormat format) {
        switch (format) {
            case RHITextureFormat::RGBA8_UNORM:       return nri::Format::RGBA8_UNORM;
            case RHITextureFormat::RGBA8_SRGB:        return nri::Format::RGBA8_SRGB;
            case RHITextureFormat::BGRA8_UNORM:       return nri::Format::BGRA8_UNORM;
            case RHITextureFormat::R8_UNORM:          return nri::Format::R8_UNORM;
            case RHITextureFormat::R16_UNORM:         return nri::Format::R16_UNORM;
            case RHITextureFormat::RG16_FLOAT:        return nri::Format::RG16_SFLOAT;
            case RHITextureFormat::RGBA16_FLOAT:      return nri::Format::RGBA16_SFLOAT;
            case RHITextureFormat::RGBA32_FLOAT:      return nri::Format::RGBA32_SFLOAT;
            case RHITextureFormat::R32_FLOAT:         return nri::Format::R32_SFLOAT;
            case RHITextureFormat::R32_UINT:          return nri::Format::R32_UINT;
            case RHITextureFormat::RG32_UINT:         return nri::Format::RG32_UINT;
            case RHITextureFormat::R64_UINT:          return nri::Format::R64_UINT;
            case RHITextureFormat::D32_FLOAT:         return nri::Format::D32_SFLOAT;
            case RHITextureFormat::D24_UNORM_S8_UINT: return nri::Format::D24_UNORM_S8_UINT;
            case RHITextureFormat::BC1_UNORM:         return nri::Format::BC1_RGBA_UNORM;
            case RHITextureFormat::BC1_SRGB:          return nri::Format::BC1_RGBA_SRGB;
            case RHITextureFormat::BC3_UNORM:         return nri::Format::BC3_RGBA_UNORM;
            case RHITextureFormat::BC3_SRGB:          return nri::Format::BC3_RGBA_SRGB;
            case RHITextureFormat::BC4_UNORM:         return nri::Format::BC4_R_UNORM;
            case RHITextureFormat::BC5_UNORM:         return nri::Format::BC5_RG_UNORM;
            case RHITextureFormat::BC6H_UFLOAT:       return nri::Format::BC6H_RGB_UFLOAT;
            case RHITextureFormat::BC7_UNORM:         return nri::Format::BC7_RGBA_UNORM;
            case RHITextureFormat::BC7_SRGB:          return nri::Format::BC7_RGBA_SRGB;
            default:                                  return nri::Format::UNKNOWN;
        }
    }

    inline RHITextureFormat FromNRIFormat(nri::Format format) {
        switch (format) {
            case nri::Format::RGBA8_UNORM:       return RHITextureFormat::RGBA8_UNORM;
            case nri::Format::RGBA8_SRGB:        return RHITextureFormat::RGBA8_SRGB;
            case nri::Format::BGRA8_UNORM:       return RHITextureFormat::BGRA8_UNORM;
            case nri::Format::R8_UNORM:          return RHITextureFormat::R8_UNORM;
            case nri::Format::R16_UNORM:         return RHITextureFormat::R16_UNORM;
            case nri::Format::RG16_SFLOAT:       return RHITextureFormat::RG16_FLOAT;
            case nri::Format::RGBA16_SFLOAT:     return RHITextureFormat::RGBA16_FLOAT;
            case nri::Format::RGBA32_SFLOAT:     return RHITextureFormat::RGBA32_FLOAT;
            case nri::Format::R32_SFLOAT:        return RHITextureFormat::R32_FLOAT;
            case nri::Format::R32_UINT:          return RHITextureFormat::R32_UINT;
            case nri::Format::RG32_UINT:         return RHITextureFormat::RG32_UINT;
            case nri::Format::R64_UINT:          return RHITextureFormat::R64_UINT;
            case nri::Format::D32_SFLOAT:        return RHITextureFormat::D32_FLOAT;
            case nri::Format::D24_UNORM_S8_UINT: return RHITextureFormat::D24_UNORM_S8_UINT;
            case nri::Format::BC1_RGBA_UNORM:    return RHITextureFormat::BC1_UNORM;
            case nri::Format::BC1_RGBA_SRGB:     return RHITextureFormat::BC1_SRGB;
            case nri::Format::BC3_RGBA_UNORM:    return RHITextureFormat::BC3_UNORM;
            case nri::Format::BC3_RGBA_SRGB:     return RHITextureFormat::BC3_SRGB;
            case nri::Format::BC4_R_UNORM:       return RHITextureFormat::BC4_UNORM;
            case nri::Format::BC5_RG_UNORM:      return RHITextureFormat::BC5_UNORM;
            case nri::Format::BC6H_RGB_UFLOAT:   return RHITextureFormat::BC6H_UFLOAT;
            case nri::Format::BC7_RGBA_UNORM:    return RHITextureFormat::BC7_UNORM;
            case nri::Format::BC7_RGBA_SRGB:     return RHITextureFormat::BC7_SRGB;
            default:                             return RHITextureFormat::RGBA8_UNORM;
        }
    }

    enum class RHITextureUsage : uint32_t {
        None            = 0,
        ShaderResource  = 1 << 0,
        ColorAttachment = 1 << 1,
        DepthStencil    = 1 << 2,
        Storage         = 1 << 3,
        CopySource      = 1 << 4,
        CopyDest        = 1 << 5,
        HostTransfer    = 1 << 6
    };

    inline RHITextureUsage operator|(RHITextureUsage a, RHITextureUsage b) {
        return static_cast<RHITextureUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }
    inline bool operator&(RHITextureUsage a, RHITextureUsage b) {
        return (static_cast<uint32_t>(a) & static_cast<uint32_t>(b)) != 0;
    }

    inline nri::TextureUsageBits ToNRITextureUsage(RHITextureUsage usage) {
        nri::TextureUsageBits bits = nri::TextureUsageBits::NONE;
        if (usage & RHITextureUsage::ShaderResource)  bits |= nri::TextureUsageBits::SHADER_RESOURCE;
        if (usage & RHITextureUsage::ColorAttachment) bits |= nri::TextureUsageBits::COLOR_ATTACHMENT;
        if (usage & RHITextureUsage::DepthStencil)    bits |= nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT;
        if (usage & RHITextureUsage::Storage)         bits |= nri::TextureUsageBits::SHADER_RESOURCE_STORAGE;
        if (usage & RHITextureUsage::HostTransfer)    bits |= nri::TextureUsageBits::HOST_TRANSFER;
        return bits;
    }

    struct RHITextureDesc {
        uint32_t Width = 1;
        uint32_t Height = 1;
        uint32_t Depth = 1;
        uint32_t MipLevels = 1;
        uint32_t ArrayLayers = 1;
        uint32_t SampleCount = 1;
        bool IsCubeMap = false;
        bool IsTextureArray = false;
        RHITextureFormat Format = RHITextureFormat::RGBA8_UNORM;
        RHITextureUsage Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment;
        std::string DebugName = "RHITexture";
        bool IsVolume = false; // Also identifies a 3D texture with a single depth slice.

        bool Is3D() const { return IsVolume || Depth > 1; }
        bool IsArray2D() const { return !IsCubeMap && !Is3D() && (IsTextureArray || ArrayLayers > 1); }

        static RHITextureDesc Texture2DArray(uint32_t width, uint32_t height, uint32_t layers, uint32_t mipLevels = 1, RHITextureFormat format = RHITextureFormat::RGBA8_UNORM, const std::string& name = "Texture2DArray") {
            RHITextureDesc desc;
            desc.Width = width;
            desc.Height = height;
            desc.ArrayLayers = (std::max)(1u, layers);
            desc.MipLevels = (std::max)(1u, mipLevels);
            desc.IsTextureArray = true;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc RenderTarget2D(uint32_t width, uint32_t height, RHITextureFormat format = RHITextureFormat::RGBA8_UNORM, const std::string& name = "RenderTarget2D") {
            RHITextureDesc desc;
            desc.Width = width;
            desc.Height = height;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc IntegerTarget2D(uint32_t width, uint32_t height, const std::string& name = "IntegerTarget2D") {
            RHITextureDesc desc;
            desc.Width = width;
            desc.Height = height;
            desc.Format = RHITextureFormat::R32_UINT;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment | RHITextureUsage::HostTransfer;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc DepthStencil2D(uint32_t width, uint32_t height, RHITextureFormat format = RHITextureFormat::D32_FLOAT, const std::string& name = "DepthStencil2D") {
            RHITextureDesc desc;
            desc.Width = width;
            desc.Height = height;
            desc.Format = format;
            desc.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc StorageTexture2D(uint32_t width, uint32_t height, RHITextureFormat format = RHITextureFormat::RGBA8_UNORM, const std::string& name = "StorageTexture2D") {
            RHITextureDesc desc;
            desc.Width = width;
            desc.Height = height;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc Volume3D(uint32_t width, uint32_t height, uint32_t depth,
                                       RHITextureFormat format = RHITextureFormat::RGBA16_FLOAT,
                                       const std::string& name = "VolumeTexture3D") {
            RHITextureDesc desc;
            desc.Width = (std::max)(1u, width);
            desc.Height = (std::max)(1u, height);
            desc.Depth = (std::max)(1u, depth);
            desc.MipLevels = 1;
            desc.ArrayLayers = 1;
            desc.IsVolume = true;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc StorageTexture3D(uint32_t width, uint32_t height, uint32_t depth, RHITextureFormat format = RHITextureFormat::RGBA16_FLOAT, const std::string& name = "StorageTexture3D") {
            RHITextureDesc desc;
            desc.Width = width;
            desc.Height = height;
            desc.Depth = depth;
            desc.IsVolume = true;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc Cubemap(uint32_t size, uint32_t mipLevels = 1, RHITextureFormat format = RHITextureFormat::RGBA8_UNORM, const std::string& name = "RHICubemap") {
            RHITextureDesc desc;
            desc.Width = size;
            desc.Height = size;
            desc.ArrayLayers = 6;
            desc.MipLevels = mipLevels;
            desc.IsCubeMap = true;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource;
            desc.DebugName = name;
            return desc;
        }

        static RHITextureDesc CubemapStorage(uint32_t size, uint32_t mipLevels = 1, RHITextureFormat format = RHITextureFormat::RGBA16_FLOAT, const std::string& name = "RHICubemapStorage") {
            RHITextureDesc desc;
            desc.Width = size;
            desc.Height = size;
            desc.ArrayLayers = 6;
            desc.MipLevels = mipLevels;
            desc.IsCubeMap = true;
            desc.Format = format;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
            desc.DebugName = name;
            return desc;
        }
    };

    class RHITexture {
    public:
        RHITexture() = default;
        KITE_API ~RHITexture();

        RHITexture(const RHITexture&) = delete;
        RHITexture& operator=(const RHITexture&) = delete;

        KITE_API RHITexture(RHITexture&& other) noexcept;
        KITE_API RHITexture& operator=(RHITexture&& other) noexcept;

        KITE_API bool Init(const RHITextureDesc& desc);
        // Borrow memory; its owner must outlive every bound generation/lease.
        // Registered memory generations are retained as dependencies automatically.
        KITE_API bool InitPlaced(const RHITextureDesc& desc, nri::Memory* memory, uint64_t offset = 0);
        KITE_API static bool QueryMemoryRequirements(const RHITextureDesc& desc, nri::MemoryDesc& requirements);
        KITE_API void Shutdown();
        // Keeps this exact generation independently of the original wrapper.
        KITE_API RHITexture RetainGeneration() const;

        bool IsValid() const { return m_Texture && m_Lease.IsLive(); }
        RHIResourceHandle GetHandle() const { return m_Lease.GetHandle(); }
        RHIResourceLease AcquireLease() const { return m_Lease; }
        const RHITextureDesc& GetDesc() const { return m_Desc; }
        uint32_t GetWidth() const { return m_Desc.Width; }
        uint32_t GetHeight() const { return m_Desc.Height; }
        uint32_t GetDepth() const { return m_Desc.Depth; }
        uint32_t GetMipCount() const { return m_Desc.MipLevels; }
        RHITextureFormat GetFormat() const { return m_Desc.Format; }

        nri::Texture* GetNative() const { return IsValid() ? m_Texture : nullptr; }
        nri::Descriptor* GetSRV() const { return IsValid() ? m_SRV : nullptr; }
        nri::Descriptor* GetRTV() const { return IsValid() ? m_RTV : nullptr; }
        nri::Descriptor* GetDSV() const { return IsValid() ? m_DSV : nullptr; }
        nri::Descriptor* GetUAV() const { return IsValid() ? m_UAV : nullptr; }
        nri::Descriptor* GetMipSRV(uint32_t mip) const { return (IsValid() && mip < m_MipSRVs.size()) ? m_MipSRVs[mip] : nullptr; }
        nri::Descriptor* GetMipUAV(uint32_t mip) const { return (IsValid() && mip < m_MipUAVs.size()) ? m_MipUAVs[mip] : nullptr; }
        KITE_API nri::Descriptor* GetOrCreateMipClampedSRV(uint32_t minResidentMip);
        KITE_API bool UploadMipSubresourceAsync(uint32_t mipLevel,
                                                const void* data,
                                                size_t dataBytes,
                                                uint32_t rowPitchBytes,
                                                RHICompletionToken& outToken,
                                                uint32_t arrayLayer = 0u);
        KITE_API bool UploadVolume3D(const void* data,
                                     size_t dataBytes,
                                     nri::StageBits afterStages = nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER);
        KITE_API bool UploadRegion2D(uint32_t layer,
                                     uint32_t x,
                                     uint32_t y,
                                     uint32_t width,
                                     uint32_t height,
                                     const void* data,
                                     uint32_t srcRowPitchBytes,
                                     size_t dataBytes);

        // Returns native platform descriptor handle (e.g. D3D12_CPU_DESCRIPTOR_HANDLE ptr for SRV)
        KITE_API uint64_t GetNativeSRVHandle() const;
        KITE_API uint64_t GetNativeRTVHandle() const;
        KITE_API uint64_t GetNativeDSVHandle() const;
        KITE_API uint64_t GetNativeUAVHandle() const;

    private:
        KITE_API bool Build(const RHITextureDesc& desc, nri::Memory* borrowedMemory = nullptr, uint64_t offset = 0,
                   nri::MemoryDesc* queryOnly = nullptr);
        RHITextureDesc m_Desc;
        RHIResourceLease m_Lease;
        nri::Texture* m_Texture = nullptr;
        nri::Memory* m_Memory = nullptr;
        bool m_OwnsMemory = false;
        uint64_t m_AllocatedMemoryBytes = 0;
        nri::Descriptor* m_SRV = nullptr;
        nri::Descriptor* m_RTV = nullptr;
        nri::Descriptor* m_DSV = nullptr;
        nri::Descriptor* m_UAV = nullptr;
        std::vector<nri::Descriptor*> m_MipSRVs;
        std::vector<nri::Descriptor*> m_MipUAVs;
        std::shared_ptr<std::vector<nri::Descriptor*>> m_DynamicClampedSRVs;
    };

}
