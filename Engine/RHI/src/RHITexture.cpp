#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <algorithm>
#include <cstring>
#include <limits>

namespace Kite::RHI {

    RHITexture::~RHITexture() {
        Shutdown();
    }

    RHITexture::RHITexture(RHITexture&& other) noexcept
        : m_Desc(std::move(other.m_Desc))
        , m_Lease(std::move(other.m_Lease))
        , m_Texture(other.m_Texture)
        , m_Memory(other.m_Memory)
        , m_OwnsMemory(other.m_OwnsMemory)
        , m_AllocatedMemoryBytes(other.m_AllocatedMemoryBytes)
        , m_SRV(other.m_SRV)
        , m_RTV(other.m_RTV)
        , m_DSV(other.m_DSV)
        , m_UAV(other.m_UAV)
        , m_MipSRVs(std::move(other.m_MipSRVs))
        , m_MipUAVs(std::move(other.m_MipUAVs))
        , m_DynamicClampedSRVs(std::move(other.m_DynamicClampedSRVs)) {
        other.m_Texture = nullptr;
        other.m_Memory = nullptr;
        other.m_OwnsMemory = false;
        other.m_AllocatedMemoryBytes = 0;
        other.m_SRV = nullptr;
        other.m_RTV = nullptr;
        other.m_DSV = nullptr;
        other.m_UAV = nullptr;
        other.m_MipSRVs.clear();
        other.m_MipUAVs.clear();
    }

    RHITexture& RHITexture::operator=(RHITexture&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_Desc = std::move(other.m_Desc);
            m_Lease = std::move(other.m_Lease);
            m_Texture = other.m_Texture;
            m_Memory = other.m_Memory;
            m_OwnsMemory = other.m_OwnsMemory;
            m_AllocatedMemoryBytes = other.m_AllocatedMemoryBytes;
            m_SRV = other.m_SRV;
            m_RTV = other.m_RTV;
            m_DSV = other.m_DSV;
            m_UAV = other.m_UAV;
            m_MipSRVs = std::move(other.m_MipSRVs);
            m_MipUAVs = std::move(other.m_MipUAVs);
            m_DynamicClampedSRVs = std::move(other.m_DynamicClampedSRVs);
            other.m_Texture = nullptr;
            other.m_Memory = nullptr;
            other.m_OwnsMemory = false;
            other.m_AllocatedMemoryBytes = 0;
            other.m_SRV = nullptr;
            other.m_RTV = nullptr;
            other.m_DSV = nullptr;
            other.m_UAV = nullptr;
            other.m_MipSRVs.clear();
            other.m_MipUAVs.clear();
        }
        return *this;
    }

    bool RHITexture::Init(const RHITextureDesc& desc) {
        RHITexture candidate;
        if (!candidate.Build(desc)) return false;
        *this = std::move(candidate);
        return true;
    }

    bool RHITexture::InitPlaced(const RHITextureDesc& desc, nri::Memory* memory, uint64_t offset) {
        if (!memory) return false;
        RHITexture candidate;
        if (!candidate.Build(desc, memory, offset)) return false;
        *this = std::move(candidate); return true;
    }

    bool RHITexture::QueryMemoryRequirements(const RHITextureDesc& desc, nri::MemoryDesc& requirements) {
        RHITexture probe; nri::MemoryDesc queried{};
        if (!probe.Build(desc, nullptr, 0, &queried)) return false;
        // The unbound probe was never published or recorded and owns no memory.
        RHIDevice::Get().GetNRICore().DestroyTexture(probe.m_Texture); probe.m_Texture = nullptr;
        requirements = queried; return true;
    }

    bool RHITexture::Build(const RHITextureDesc& desc, nri::Memory* borrowedMemory, uint64_t offset, nri::MemoryDesc* queryOnly) {
        ScopedRHIOperation operation(desc.DebugName);
        m_Desc = desc;

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) {
            KITE_CORE_ERROR("RHITexture::Init failed: RHIDevice is not initialized!");
            return false;
        }

        const auto& core = rhiDevice.GetNRICore();
        auto* dev = rhiDevice.GetNRIDevice();

        const auto& limits = core.GetDeviceDesc(*dev);
        const auto format = ToNRIFormat(desc.Format);
        const bool depthFormat = desc.Format == RHITextureFormat::D32_FLOAT || desc.Format == RHITextureFormat::D24_UNORM_S8_UINT;
        const bool isVolume = desc.Is3D();
        const uint32_t dimLimit = isVolume ? limits.dimensions.texture3DMaxDim : limits.dimensions.texture2DMaxDim;
        const uint32_t nativeLimit = std::numeric_limits<nri::Dim_t>::max();
        uint32_t maxMips = 0;
        for (auto dim = std::max({desc.Width, desc.Height, desc.Depth}); dim; dim >>= 1) ++maxMips;
        if (!desc.Width || !desc.Height || !desc.Depth || !desc.ArrayLayers || !desc.MipLevels ||
            desc.Width > std::min(dimLimit, nativeLimit) || desc.Height > std::min(dimLimit, nativeLimit) ||
            desc.Depth > std::min(dimLimit, nativeLimit) || desc.ArrayLayers > limits.dimensions.textureLayerMaxNum ||
            desc.MipLevels > maxMips || format == nri::Format::UNKNOWN ||
            (static_cast<uint32_t>(desc.Usage) & ~127u) || desc.Usage == RHITextureUsage::None ||
            (isVolume && (desc.ArrayLayers != 1 || desc.IsCubeMap || (desc.Usage & RHITextureUsage::DepthStencil))) ||
            (desc.IsCubeMap && (desc.Width != desc.Height || desc.ArrayLayers != 6 || desc.SampleCount != 1)) ||
            ((desc.Usage & RHITextureUsage::DepthStencil) && !depthFormat) ||
            (depthFormat && ((desc.Usage & RHITextureUsage::ColorAttachment) || (desc.Usage & RHITextureUsage::Storage))) ||
            (IsBlockCompressed(desc.Format) && ((desc.Usage & RHITextureUsage::ColorAttachment) ||
                (desc.Usage & RHITextureUsage::DepthStencil) || (desc.Usage & RHITextureUsage::Storage) ||
                desc.SampleCount > 1)) ||
            (desc.SampleCount != 1 && desc.SampleCount != 2 && desc.SampleCount != 4 && desc.SampleCount != 8) ||
            (desc.SampleCount > 1 && (isVolume || desc.MipLevels != 1 || (desc.Usage & RHITextureUsage::HostTransfer))) ||
            (desc.SampleCount > 1 && (desc.Usage & RHITextureUsage::Storage)) ||
            (((desc.Usage & RHITextureUsage::ColorAttachment) || (desc.Usage & RHITextureUsage::DepthStencil)) &&
                (desc.Width > limits.dimensions.attachmentMaxDim || desc.Height > limits.dimensions.attachmentMaxDim ||
                 desc.ArrayLayers > limits.dimensions.attachmentLayerMaxNum))) {
            KITE_CORE_ERROR("RHITexture '{}': invalid dimensions, format, samples or usage", desc.DebugName);
            return rhiDevice.ObserveResult(nri::Result::INVALID_ARGUMENT, "ValidateTextureDesc", desc.DebugName);
        }
        // Pinned NRI attaches sliced-3D metadata to these Vulkan views, which
        // cannot legally span mip levels. Reject rather than silently narrow the SRV.
        if (isVolume && desc.MipLevels > 1 && (desc.Usage & RHITextureUsage::ShaderResource) &&
            rhiDevice.GetBackend() == RHIType::Vulkan)
            return rhiDevice.ObserveResult(nri::Result::UNSUPPORTED, "ValidateTextureDesc", "Vulkan multi-mip 3D shader views are unsupported by pinned NRI");
        const auto support = rhiDevice.GetTextureFormatSupport(format);
        auto required = nri::FormatSupportBits::UNSUPPORTED;
        if (desc.Usage & RHITextureUsage::ShaderResource) required |= nri::FormatSupportBits::TEXTURE;
        if (desc.Usage & RHITextureUsage::ColorAttachment) required |= nri::FormatSupportBits::COLOR_ATTACHMENT;
        if (desc.Usage & RHITextureUsage::DepthStencil) required |= nri::FormatSupportBits::DEPTH_STENCIL_ATTACHMENT;
        if (desc.Usage & RHITextureUsage::Storage) required |= nri::FormatSupportBits::STORAGE_TEXTURE;
        if (desc.Usage & RHITextureUsage::HostTransfer) required |= nri::FormatSupportBits::HOST_COPY;
        if (desc.SampleCount == 2) required |= nri::FormatSupportBits::MULTISAMPLE_2X;
        if (desc.SampleCount == 4) required |= nri::FormatSupportBits::MULTISAMPLE_4X;
        if (desc.SampleCount == 8) required |= nri::FormatSupportBits::MULTISAMPLE_8X;
        if (support == nri::FormatSupportBits::UNSUPPORTED ||
            (static_cast<uint32_t>(support) & static_cast<uint32_t>(required)) != static_cast<uint32_t>(required)) {
            KITE_CORE_ERROR("RHITexture '{}': requested format usage is unsupported", desc.DebugName);
            return rhiDevice.ObserveResult(nri::Result::UNSUPPORTED, "ValidateTextureFormat", desc.DebugName);
        }

        nri::TextureDesc texDesc = {};
        texDesc.type = isVolume ? nri::TextureType::TEXTURE_3D : nri::TextureType::TEXTURE_2D;
        texDesc.usage = ToNRITextureUsage(desc.Usage);
        texDesc.format = ToNRIFormat(desc.Format);
        texDesc.width = static_cast<nri::Dim_t>(desc.Width);
        texDesc.height = static_cast<nri::Dim_t>(desc.Height);
        texDesc.depth = static_cast<nri::Dim_t>(desc.Depth);
        texDesc.mipNum = static_cast<nri::Dim_t>(desc.MipLevels);
        texDesc.layerNum = static_cast<nri::Dim_t>((std::max)(1u, desc.ArrayLayers));
        texDesc.sampleNum = static_cast<nri::Sample_t>(desc.SampleCount);

        // Separate wrapper/allocation/binding stages expose ownership even if a
        // later native stage fails. The candidate destructor rolls each stage back.
        auto res = ScopedRHIFault::Invoke("CreateTexture", [&] { return core.CreateTexture(*dev, texDesc, m_Texture); });
        if (res != nri::Result::SUCCESS || !m_Texture) return false;
        nri::MemoryDesc memory{};
        core.GetTextureMemoryDesc(*m_Texture, nri::MemoryLocation::DEVICE, memory);
        if (!memory.size || !memory.alignment || memory.size > limits.memory.allocationMaxSize ||
            offset % memory.alignment || offset > UINT64_MAX - memory.size || (memory.mustBeDedicated && offset)) return false;
        if (queryOnly) { *queryOnly = memory; return true; }
        m_Memory = borrowedMemory; m_OwnsMemory = borrowedMemory == nullptr;
        if (m_OwnsMemory) {
            nri::AllocateMemoryDesc allocation{};
            allocation.size = memory.size; allocation.type = memory.type;
            allocation.allowMultisampleTextures = desc.SampleCount > 1;
            res = ScopedRHIFault::Invoke("AllocateTextureMemory", [&] { return core.AllocateMemory(*dev, allocation, m_Memory); });
            if (res != nri::Result::SUCCESS || !m_Memory) return false;
            m_AllocatedMemoryBytes = allocation.size;
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::RHI_Textures, allocation.size);
        }
        nri::BindTextureMemoryDesc binding{m_Texture, m_Memory, offset};
        res = ScopedRHIFault::Invoke("BindTextureMemory", [&] { return core.BindTextureMemory(&binding, 1); });
        if (res != nri::Result::SUCCESS) return false;

        if (!desc.DebugName.empty()) {
            core.SetDebugName(m_Texture, desc.DebugName.c_str());
        }

        // 1. Create Shader Resource View (SRV) if requested
        if (desc.Usage & RHITextureUsage::ShaderResource) {
            nri::TextureViewDesc srvView = {};
            srvView.texture = m_Texture;
            srvView.type = desc.IsCubeMap ? nri::TextureView::TEXTURE_CUBE : (desc.IsArray2D() ? nri::TextureView::TEXTURE_ARRAY : nri::TextureView::TEXTURE);
            srvView.format = ToNRIFormat(desc.Format);
            srvView.mipOffset = 0;
            srvView.mipNum = static_cast<nri::Dim_t>(desc.MipLevels);
            srvView.layerOffset = 0;
            srvView.layerNum = static_cast<nri::Dim_t>(desc.ArrayLayers);
            if (isVolume) srvView.sliceNum = static_cast<nri::Dim_t>(desc.Depth);

            res = ScopedRHIFault::Invoke("CreateTextureSRV", [&] { return core.CreateTextureView(srvView, m_SRV); });
            if (res != nri::Result::SUCCESS || !m_SRV) {
                KITE_CORE_ERROR("RHITexture::Init failed to create SRV! Result: {0}", static_cast<int>(res));
                Shutdown();
                return false;
            }

            if (desc.MipLevels == 1) {
                m_MipSRVs.push_back(m_SRV);
            } else if (!isVolume) {
                m_MipSRVs.resize(desc.MipLevels, nullptr);
                for (uint32_t mip = 0; mip < desc.MipLevels; ++mip) {
                    nri::TextureViewDesc mipSrvView = srvView;
                    mipSrvView.mipOffset = static_cast<nri::Dim_t>(mip);
                    mipSrvView.mipNum = 1;
                    res = ScopedRHIFault::Invoke("CreateTextureSRV", [&] { return core.CreateTextureView(mipSrvView, m_MipSRVs[mip]); });
                    if (res != nri::Result::SUCCESS || !m_MipSRVs[mip]) {
                        KITE_CORE_ERROR("RHITexture::Init failed to create per-mip SRV mip {0}! Result: {1}", mip, static_cast<int>(res));
                        Shutdown();
                        return false;
                    }
                }
            }
            m_DynamicClampedSRVs = std::make_shared<std::vector<nri::Descriptor*>>(desc.MipLevels, nullptr);
            if (!m_DynamicClampedSRVs->empty()) {
                (*m_DynamicClampedSRVs)[0] = m_SRV;
            }
        }

        // 2. Create Render Target View (RTV) if requested
        if (desc.Usage & RHITextureUsage::ColorAttachment) {
            nri::TextureViewDesc rtvView = {};
            rtvView.texture = m_Texture;
            rtvView.type = nri::TextureView::COLOR_ATTACHMENT;
            rtvView.format = ToNRIFormat(desc.Format);
            rtvView.mipOffset = 0;
            rtvView.mipNum = 1;
            rtvView.layerOffset = 0;
            rtvView.layerNum = 1;

            res = ScopedRHIFault::Invoke("CreateTextureRTV", [&] { return core.CreateTextureView(rtvView, m_RTV); });
            if (res != nri::Result::SUCCESS || !m_RTV) {
                KITE_CORE_ERROR("RHITexture::Init failed to create RTV! Result: {0}", static_cast<int>(res));
                Shutdown();
                return false;
            }
        }

        // 3. Create Depth Stencil View (DSV) if requested
        if (desc.Usage & RHITextureUsage::DepthStencil) {
            nri::TextureViewDesc dsvView = {};
            dsvView.texture = m_Texture;
            dsvView.type = nri::TextureView::DEPTH_STENCIL_ATTACHMENT;
            dsvView.format = ToNRIFormat(desc.Format);
            dsvView.mipOffset = 0;
            dsvView.mipNum = 1;
            dsvView.layerOffset = 0;
            dsvView.layerNum = 1;

            res = ScopedRHIFault::Invoke("CreateTextureDSV", [&] { return core.CreateTextureView(dsvView, m_DSV); });
            if (res != nri::Result::SUCCESS || !m_DSV) {
                KITE_CORE_ERROR("RHITexture::Init failed to create DSV! Result: {0}", static_cast<int>(res));
                Shutdown();
                return false;
            }
        }

        // 4. Create Storage View (UAV) if requested
        if (desc.Usage & RHITextureUsage::Storage) {
            nri::TextureViewDesc uavView = {};
            uavView.texture = m_Texture;
            const bool isStorageArray = !isVolume && (desc.IsArray2D() || desc.IsCubeMap);
            uavView.type = isStorageArray ? nri::TextureView::STORAGE_TEXTURE_ARRAY : nri::TextureView::STORAGE_TEXTURE;
            uavView.format = ToNRIFormat(desc.Format);
            uavView.mipOffset = 0;
            uavView.mipNum = 1;
            uavView.layerOffset = 0;
            uavView.layerNum = static_cast<nri::Dim_t>((std::max)(1u, desc.ArrayLayers));
            // NRI's REMAINING sentinel resolves to the base depth, not the mip depth.
            if (isVolume) uavView.sliceNum = static_cast<nri::Dim_t>(desc.Depth);

            res = ScopedRHIFault::Invoke("CreateTextureUAV", [&] { return core.CreateTextureView(uavView, m_UAV); });
            if (res != nri::Result::SUCCESS || !m_UAV) {
                KITE_CORE_ERROR("RHITexture::Init failed to create UAV! Result: {0}", static_cast<int>(res));
                Shutdown();
                return false;
            }

            m_MipUAVs.resize(desc.MipLevels, nullptr);
            m_MipUAVs[0] = m_UAV;
            for (uint32_t mip = 1; mip < desc.MipLevels; ++mip) {
                nri::TextureViewDesc mipUavView = uavView;
                mipUavView.mipOffset = static_cast<nri::Dim_t>(mip);
                mipUavView.mipNum = 1;
                if (isVolume)
                    mipUavView.sliceNum = static_cast<nri::Dim_t>(std::max(1u, desc.Depth >> mip));
                res = ScopedRHIFault::Invoke("CreateTextureUAV", [&] { return core.CreateTextureView(mipUavView, m_MipUAVs[mip]); });
                if (res != nri::Result::SUCCESS || !m_MipUAVs[mip]) {
                    KITE_CORE_ERROR("RHITexture::Init failed to create per-mip UAV mip {0}! Result: {1}", mip, static_cast<int>(res));
                    Shutdown();
                    return false;
                }
            }
        }

        const auto functions = core;
        auto srv = m_SRV, rtv = m_RTV, dsv = m_DSV, uav = m_UAV;
        auto mipSRVs = m_MipSRVs;
        auto mipUAVs = m_MipUAVs;
        auto dynamicClampedSRVs = m_DynamicClampedSRVs;
        auto texture = m_Texture; auto ownedMemory = m_OwnsMemory ? m_Memory : nullptr;
        const uint64_t allocatedBytes = m_OwnsMemory ? m_AllocatedMemoryBytes : 0ull;
        std::vector<RHIResourceLease> dependencies;
        if (borrowedMemory) {
            auto lease = rhiDevice.GetResources().AcquireNative(borrowedMemory);
            if (lease.IsLive()) dependencies.push_back(std::move(lease));
        }
        m_Lease = rhiDevice.GetResources().Publish(RHIResourceKind::Texture, desc.DebugName, {texture, srv, rtv, dsv, uav},
            [functions, srv, rtv, dsv, uav, mipSRVs, mipUAVs, dynamicClampedSRVs, texture, ownedMemory, allocatedBytes] {
                if (dynamicClampedSRVs) {
                    for (nri::Descriptor* view : *dynamicClampedSRVs) {
                        if (view && view != srv) functions.DestroyDescriptor(view);
                    }
                    dynamicClampedSRVs->clear();
                }
                for (nri::Descriptor* view : mipSRVs) {
                    if (view && view != srv) functions.DestroyDescriptor(view);
                }
                for (nri::Descriptor* view : mipUAVs) {
                    if (view && view != uav) functions.DestroyDescriptor(view);
                }
                if (srv) functions.DestroyDescriptor(srv);
                if (rtv) functions.DestroyDescriptor(rtv);
                if (dsv) functions.DestroyDescriptor(dsv);
                if (uav) functions.DestroyDescriptor(uav);
                functions.DestroyTexture(texture);
                if (ownedMemory) {
                    functions.FreeMemory(ownedMemory);
                    if (allocatedBytes > 0) {
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_Textures, allocatedBytes);
                    }
                }
            }, std::move(dependencies));
        auto& resources = rhiDevice.GetResources();
        const auto planes = desc.Format == RHITextureFormat::D24_UNORM_S8_UINT ? nri::PlaneBits::DEPTH | nri::PlaneBits::STENCIL :
            desc.Format == RHITextureFormat::D32_FLOAT ? nri::PlaneBits::DEPTH : nri::PlaneBits::COLOR;
        if (!m_Lease.IsLive() || !resources.DefineTextureState(m_Lease,
            static_cast<uint16_t>(desc.MipLevels), static_cast<uint16_t>(desc.ArrayLayers), planes)) return false;
        resources.DefineViewAccess(srv, nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        resources.DefineViewAccess(uav, nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::Layout::SHADER_RESOURCE_STORAGE);
        for (nri::Descriptor* view : m_MipSRVs) {
            if (view && view != srv) {
                resources.AddAlias(m_Lease, view);
                resources.DefineViewAccess(view, nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
            }
        }
        for (nri::Descriptor* view : m_MipUAVs) {
            if (view && view != uav) {
                resources.AddAlias(m_Lease, view);
                resources.DefineViewAccess(view, nri::AccessBits::SHADER_RESOURCE_STORAGE, nri::Layout::SHADER_RESOURCE_STORAGE);
            }
        }
        resources.DefineViewAccess(rtv, nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT);
        resources.DefineViewAccess(dsv, nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT);
        return true;
    }

    RHITexture RHITexture::RetainGeneration() const {
        RHITexture snapshot;
        if (!IsValid()) return snapshot;
        snapshot.m_Desc = m_Desc; snapshot.m_Lease = m_Lease;
        snapshot.m_Texture = m_Texture; snapshot.m_Memory = m_Memory;
        snapshot.m_OwnsMemory = m_OwnsMemory;
        snapshot.m_AllocatedMemoryBytes = m_AllocatedMemoryBytes;
        snapshot.m_SRV = m_SRV; snapshot.m_RTV = m_RTV; snapshot.m_DSV = m_DSV; snapshot.m_UAV = m_UAV;
        snapshot.m_MipSRVs = m_MipSRVs; snapshot.m_MipUAVs = m_MipUAVs;
        snapshot.m_DynamicClampedSRVs = m_DynamicClampedSRVs;
        return snapshot;
    }

    void RHITexture::Shutdown() {
        auto& device = RHIDevice::Get();
        auto texture = m_Texture; auto memory = m_OwnsMemory ? m_Memory : nullptr;
        const uint64_t allocatedBytes = m_OwnsMemory ? m_AllocatedMemoryBytes : 0ull;
        if (m_Lease) m_Lease.Reset();
        else if (device.IsNativeReady()) {
            const auto core = device.GetNRICore();
            auto srv = m_SRV, rtv = m_RTV, dsv = m_DSV, uav = m_UAV;
            auto mipSRVs = std::move(m_MipSRVs);
            auto mipUAVs = std::move(m_MipUAVs);
            auto dynamicClampedSRVs = std::move(m_DynamicClampedSRVs);
            device.ReleaseNative([core, srv, rtv, dsv, uav, mipSRVs, mipUAVs, dynamicClampedSRVs, texture, memory, allocatedBytes] {
                if (dynamicClampedSRVs) {
                    for (nri::Descriptor* view : *dynamicClampedSRVs) {
                        if (view && view != srv) core.DestroyDescriptor(view);
                    }
                    dynamicClampedSRVs->clear();
                }
                for (nri::Descriptor* view : mipSRVs) {
                    if (view && view != srv) core.DestroyDescriptor(view);
                }
                for (nri::Descriptor* view : mipUAVs) {
                    if (view && view != uav) core.DestroyDescriptor(view);
                }
                if (srv) core.DestroyDescriptor(srv);
                if (rtv) core.DestroyDescriptor(rtv);
                if (dsv) core.DestroyDescriptor(dsv);
                if (uav) core.DestroyDescriptor(uav);
                if (texture) core.DestroyTexture(texture);
                if (memory) {
                    core.FreeMemory(memory);
                    if (allocatedBytes > 0) {
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_Textures, allocatedBytes);
                    }
                }
            });
        }
        m_MipSRVs.clear();
        m_MipUAVs.clear();
        m_DynamicClampedSRVs.reset();
        m_SRV = m_RTV = m_DSV = m_UAV = nullptr;
        m_Texture = nullptr;
        m_Memory = nullptr;
        m_OwnsMemory = false;
        m_AllocatedMemoryBytes = 0;
        m_Desc = {};
    }

    nri::Descriptor* RHITexture::GetOrCreateMipClampedSRV(uint32_t minResidentMip) {
        if (!IsValid() || !m_SRV || !(m_Desc.Usage & RHITextureUsage::ShaderResource) || m_Desc.IsVolume) {
            return IsValid() ? m_SRV : nullptr;
        }
        const uint32_t maxMip = (m_Desc.MipLevels > 0u) ? (m_Desc.MipLevels - 1u) : 0u;
        const uint32_t clampedMip = (std::min)(minResidentMip, maxMip);
        if (clampedMip == 0u) {
            return m_SRV;
        }
        if (!m_DynamicClampedSRVs || m_DynamicClampedSRVs->size() != m_Desc.MipLevels) {
            return m_SRV;
        }
        if ((*m_DynamicClampedSRVs)[clampedMip] != nullptr) {
            return (*m_DynamicClampedSRVs)[clampedMip];
        }

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) {
            return nullptr;
        }
        const auto& core = rhiDevice.GetNRICore();
        nri::TextureViewDesc srvView = {};
        srvView.texture = m_Texture;
        srvView.type = m_Desc.IsCubeMap ? nri::TextureView::TEXTURE_CUBE
                                        : (m_Desc.IsArray2D() ? nri::TextureView::TEXTURE_ARRAY : nri::TextureView::TEXTURE);
        srvView.format = ToNRIFormat(m_Desc.Format);
        srvView.mipOffset = static_cast<nri::Dim_t>(clampedMip);
        srvView.mipNum = static_cast<nri::Dim_t>(m_Desc.MipLevels - clampedMip);
        srvView.layerOffset = 0;
        srvView.layerNum = static_cast<nri::Dim_t>((std::max)(1u, m_Desc.ArrayLayers));

        nri::Descriptor* createdView = nullptr;
        const nri::Result res = ScopedRHIFault::Invoke("CreateTextureMipClampedSRV", [&] {
            return core.CreateTextureView(srvView, createdView);
        });
        if (res != nri::Result::SUCCESS || !createdView) {
            KITE_CORE_ERROR("RHITexture::GetOrCreateMipClampedSRV(mip={0}) failed with Result: {1}", clampedMip, static_cast<int>(res));
            return nullptr;
        }

        auto& resources = rhiDevice.GetResources();
        resources.AddAlias(m_Lease, createdView);
        resources.DefineViewAccess(createdView, nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        (*m_DynamicClampedSRVs)[clampedMip] = createdView;
        return createdView;
    }

    bool RHITexture::UploadMipSubresourceAsync(uint32_t mipLevel,
                                               const void* data,
                                               size_t dataBytes,
                                               uint32_t rowPitchBytes,
                                               RHICompletionToken& outToken,
                                               uint32_t arrayLayer) {
        outToken = {};
        if (!IsValid() || !data || dataBytes == 0u || rowPitchBytes == 0u ||
            mipLevel >= m_Desc.MipLevels || arrayLayer >= (std::max)(1u, m_Desc.ArrayLayers)) {
            return false;
        }
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanSubmit()) {
            return false;
        }
        const auto& core = rhiDevice.GetNRICore();
        const auto& alignDesc = core.GetDeviceDesc(*rhiDevice.GetNRIDevice()).memoryAlignment;
        const uint32_t rowAlign = (std::max)(1u, static_cast<uint32_t>(alignDesc.uploadBufferTextureRow));
        const uint32_t sliceAlign = (std::max)(1u, static_cast<uint32_t>(alignDesc.uploadBufferTextureSlice));

        const uint32_t mipW = (std::max)(1u, static_cast<uint32_t>(m_Desc.Width >> mipLevel));
        const uint32_t mipH = (std::max)(1u, static_cast<uint32_t>(m_Desc.Height >> mipLevel));
        const uint32_t rowCount = IsBlockCompressed(m_Desc.Format)
            ? (std::max)(1u, (mipH + 3u) / 4u)
            : (std::max)(1u, mipH);

        const uint32_t alignedRowPitch = ((rowPitchBytes + rowAlign - 1u) / rowAlign) * rowAlign;
        const size_t rawSliceBytes = static_cast<size_t>(alignedRowPitch) * rowCount;
        const size_t totalStagingBytes = ((rawSliceBytes + sliceAlign - 1u) / sliceAlign) * sliceAlign;
        if (totalStagingBytes == 0u) {
            return false;
        }

        std::vector<uint8_t> staged(totalStagingBytes, 0u);
        const auto* srcBytes = static_cast<const uint8_t*>(data);
        for (uint32_t r = 0u; r < rowCount; ++r) {
            const size_t srcOff = static_cast<size_t>(r) * rowPitchBytes;
            if (srcOff >= dataBytes) {
                break;
            }
            const size_t copyLen = (std::min)(static_cast<size_t>(rowPitchBytes), dataBytes - srcOff);
            std::memcpy(staged.data() + static_cast<size_t>(r) * alignedRowPitch, srcBytes + srcOff, copyLen);
        }

        RHIBufferDesc stagingDesc{};
        stagingDesc.Size = totalStagingBytes;
        stagingDesc.Usage = RHIBufferUsage::None;
        stagingDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        stagingDesc.DebugName = "TexMipUploadStaging";
        RHIBuffer staging;
        if (!staging.Init(stagingDesc, staged.data())) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(rhiDevice.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(staging.AcquireLease());
        cmd.KeepAlive(m_Lease);

        nri::TextureRegionDesc region = {};
        region.mipOffset = static_cast<nri::Dim_t>(mipLevel);
        region.layerOffset = static_cast<nri::Dim_t>(arrayLayer);
        region.width = static_cast<nri::Dim_t>(mipW);
        region.height = static_cast<nri::Dim_t>(mipH);
        region.depth = 1;
        region.planes = nri::PlaneBits::ALL;

        nri::TextureDataLayoutDesc layout = {};
        layout.offset = 0;
        layout.rowPitch = alignedRowPitch;
        layout.slicePitch = static_cast<uint32_t>(totalStagingBytes);

        cmd.UploadBufferToTexture(*m_Texture, region, *staging.GetNative(), layout);
        cmd.TransitionTexture(m_Texture, RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        if (!cmd.End()) {
            return false;
        }
        return cmd.SubmitAsync(outToken, rhiDevice.GetGraphicsQueue());
    }

    bool RHITexture::UploadVolume3D(const void* data,
                                    size_t dataBytes,
                                    nri::StageBits afterStages) {
        (void)afterStages;
        if (!IsValid() || !m_Desc.Is3D() || !data ||
            m_Desc.Width == 0u || m_Desc.Height == 0u || m_Desc.Depth == 0u) {
            return false;
        }
        const uint32_t rowPitch = ComputeTextureRowPitchBytes(m_Desc.Format, m_Desc.Width);
        const uint64_t slicePitch = ComputeTextureSliceSizeBytes(m_Desc.Format, m_Desc.Width, m_Desc.Height);
        if (rowPitch == 0u || slicePitch == 0ull ||
            dataBytes < static_cast<size_t>(slicePitch) * static_cast<size_t>(m_Desc.Depth)) {
            return false;
        }

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanSubmit()) {
            return false;
        }
        const auto& core = rhiDevice.GetNRICore();
        const auto& alignDesc = core.GetDeviceDesc(*rhiDevice.GetNRIDevice()).memoryAlignment;
        const uint32_t rowAlign = (std::max)(1u, static_cast<uint32_t>(alignDesc.uploadBufferTextureRow));
        const uint32_t sliceAlign = (std::max)(1u, static_cast<uint32_t>(alignDesc.uploadBufferTextureSlice));

        const uint32_t rowsY = IsBlockCompressed(m_Desc.Format)
            ? (std::max)(1u, (m_Desc.Height + 3u) / 4u)
            : (std::max)(1u, m_Desc.Height);
        const uint32_t alignedRowPitch = ((rowPitch + rowAlign - 1u) / rowAlign) * rowAlign;
        const size_t rawSliceBytes = static_cast<size_t>(alignedRowPitch) * rowsY;
        const size_t alignedSlicePitch = ((rawSliceBytes + sliceAlign - 1u) / sliceAlign) * sliceAlign;
        const size_t totalStagingBytes = alignedSlicePitch * static_cast<size_t>(m_Desc.Depth);
        if (alignedSlicePitch == 0u || totalStagingBytes == 0u) {
            return false;
        }

        std::vector<uint8_t> staged(totalStagingBytes, 0u);
        const auto* srcBytes = static_cast<const uint8_t*>(data);
        for (uint32_t z = 0u; z < m_Desc.Depth; ++z) {
            const size_t srcSliceOff = static_cast<size_t>(z) * static_cast<size_t>(slicePitch);
            const size_t dstSliceOff = static_cast<size_t>(z) * alignedSlicePitch;
            for (uint32_t y = 0u; y < rowsY; ++y) {
                const size_t srcOff = srcSliceOff + static_cast<size_t>(y) * rowPitch;
                if (srcOff + rowPitch > dataBytes) {
                    break;
                }
                std::memcpy(staged.data() + dstSliceOff + static_cast<size_t>(y) * alignedRowPitch,
                            srcBytes + srcOff,
                            rowPitch);
            }
        }

        RHIBufferDesc stagingDesc{};
        stagingDesc.Size = totalStagingBytes;
        stagingDesc.Usage = RHIBufferUsage::None;
        stagingDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        stagingDesc.DebugName = "TexVolume3DUploadStaging";
        RHIBuffer staging;
        if (!staging.Init(stagingDesc, staged.data())) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(rhiDevice.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(staging.AcquireLease());
        cmd.KeepAlive(m_Lease);

        nri::TextureRegionDesc region = {};
        region.width = static_cast<nri::Dim_t>(m_Desc.Width);
        region.height = static_cast<nri::Dim_t>(m_Desc.Height);
        region.depth = static_cast<nri::Dim_t>(m_Desc.Depth);
        region.planes = nri::PlaneBits::COLOR;

        nri::TextureDataLayoutDesc layout = {};
        layout.offset = 0;
        layout.rowPitch = alignedRowPitch;
        layout.slicePitch = static_cast<uint32_t>(alignedSlicePitch);

        cmd.UploadBufferToTexture(*m_Texture, region, *staging.GetNative(), layout);
        cmd.TransitionTexture(m_Texture, RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        if (!cmd.End()) {
            return false;
        }
        RHICompletionToken token{};
        if (!cmd.SubmitAsync(token, rhiDevice.GetGraphicsQueue())) {
            return false;
        }
        if (!rhiDevice.WaitForCompletion(token)) {
            return false;
        }
        rhiDevice.GetResources().DefineViewAccess(m_SRV, nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        return true;
    }

    bool RHITexture::UploadRegion2D(uint32_t layer,
                                    uint32_t x,
                                    uint32_t y,
                                    uint32_t width,
                                    uint32_t height,
                                    const void* data,
                                    uint32_t srcRowPitchBytes,
                                    size_t dataBytes) {
        if (!IsValid() || m_Desc.Is3D() || !data || width == 0u || height == 0u ||
            layer >= (std::max)(1u, m_Desc.ArrayLayers) ||
            x + width > m_Desc.Width || y + height > m_Desc.Height || IsBlockCompressed(m_Desc.Format)) {
            return false;
        }
        const uint32_t minRowPitch = ComputeTextureRowPitchBytes(m_Desc.Format, width);
        if (minRowPitch == 0u || srcRowPitchBytes < minRowPitch ||
            dataBytes < static_cast<size_t>(srcRowPitchBytes) * height) {
            return false;
        }

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanSubmit()) {
            return false;
        }
        const auto& core = rhiDevice.GetNRICore();
        const auto& alignDesc = core.GetDeviceDesc(*rhiDevice.GetNRIDevice()).memoryAlignment;
        const uint32_t rowAlign = (std::max)(1u, static_cast<uint32_t>(alignDesc.uploadBufferTextureRow));
        const uint32_t sliceAlign = (std::max)(1u, static_cast<uint32_t>(alignDesc.uploadBufferTextureSlice));

        const uint32_t alignedRowPitch = ((minRowPitch + rowAlign - 1u) / rowAlign) * rowAlign;
        const size_t rawSliceBytes = static_cast<size_t>(alignedRowPitch) * height;
        const size_t alignedSlicePitch = ((rawSliceBytes + sliceAlign - 1u) / sliceAlign) * sliceAlign;
        if (alignedRowPitch == 0u || alignedSlicePitch == 0u) {
            return false;
        }

        std::vector<uint8_t> staged(alignedSlicePitch, 0u);
        const auto* srcBytes = static_cast<const uint8_t*>(data);
        for (uint32_t row = 0u; row < height; ++row) {
            std::memcpy(staged.data() + static_cast<size_t>(row) * alignedRowPitch,
                        srcBytes + static_cast<size_t>(row) * srcRowPitchBytes,
                        minRowPitch);
        }

        RHIBufferDesc stagingDesc{};
        stagingDesc.Size = alignedSlicePitch;
        stagingDesc.Usage = RHIBufferUsage::None;
        stagingDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
        stagingDesc.DebugName = "TexRegion2DUploadStaging";
        RHIBuffer staging;
        if (!staging.Init(stagingDesc, staged.data())) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(rhiDevice.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(staging.AcquireLease());
        cmd.KeepAlive(m_Lease);

        nri::TextureRegionDesc region = {};
        region.x = static_cast<uint16_t>(x);
        region.y = static_cast<uint16_t>(y);
        region.z = 0u;
        region.width = static_cast<nri::Dim_t>(width);
        region.height = static_cast<nri::Dim_t>(height);
        region.depth = 1u;
        region.mipOffset = 0u;
        region.layerOffset = static_cast<nri::Dim_t>(layer);
        region.planes = nri::PlaneBits::COLOR;

        nri::TextureDataLayoutDesc layout = {};
        layout.offset = 0;
        layout.rowPitch = alignedRowPitch;
        layout.slicePitch = static_cast<uint32_t>(alignedSlicePitch);

        cmd.UploadBufferToTexture(*m_Texture, region, *staging.GetNative(), layout);
        RHITextureBarrier barrier(m_Texture, RHIResourceLayout::CopyDest, RHIResourceLayout::ShaderResource);
        barrier.MipOffset = 0u;
        barrier.MipNum = 1u;
        barrier.LayerOffset = static_cast<uint16_t>(layer);
        barrier.LayerNum = 1u;
        barrier.Planes = nri::PlaneBits::COLOR;
        RHIBarrierGroup barriers;
        barriers.AddTexture(barrier);
        cmd.PipelineBarrier(barriers);
        if (!cmd.End()) {
            return false;
        }
        RHICompletionToken token{};
        if (!cmd.SubmitAsync(token, rhiDevice.GetGraphicsQueue())) {
            return false;
        }
        if (!rhiDevice.WaitForCompletion(token)) {
            return false;
        }
        rhiDevice.GetResources().DefineViewAccess(m_SRV, nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        return true;
    }

    uint64_t RHITexture::GetNativeSRVHandle() const {
        if (!IsValid() || !m_SRV) return 0;
        const auto& core = RHIDevice::Get().GetNRICore();
        return core.GetDescriptorNativeObject(m_SRV);
    }

    uint64_t RHITexture::GetNativeRTVHandle() const {
        if (!IsValid() || !m_RTV) return 0;
        const auto& core = RHIDevice::Get().GetNRICore();
        return core.GetDescriptorNativeObject(m_RTV);
    }

    uint64_t RHITexture::GetNativeDSVHandle() const {
        if (!IsValid() || !m_DSV) return 0;
        const auto& core = RHIDevice::Get().GetNRICore();
        return core.GetDescriptorNativeObject(m_DSV);
    }

    uint64_t RHITexture::GetNativeUAVHandle() const {
        if (!IsValid() || !m_UAV) return 0;
        const auto& core = RHIDevice::Get().GetNRICore();
        return core.GetDescriptorNativeObject(m_UAV);
    }

}
