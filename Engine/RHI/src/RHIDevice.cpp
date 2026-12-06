#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHITransientResources.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#include <cstring>
#include <algorithm>
#include <chrono>
#include <thread>
#include <atomic>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef ERROR // WinGDI macro collides with nri::Message::ERROR.
#endif

namespace Kite::RHI {
    static std::atomic<uint64_t> s_ValidationErrors{0};
    uint64_t GetRHIValidationErrorCount() noexcept { return s_ValidationErrors.load(); }

    static void NRI_CALL NriMessageCallback(nri::Message messageType, const char* file, uint32_t line, const char* message, void* userArg) {
        (void)userArg;
        if (messageType == nri::Message::ERROR) {
            s_ValidationErrors.fetch_add(1);
            KITE_CORE_ERROR("[NRI Error] ({0}:{1}) {2}", file ? file : "", line, message ? message : "");
        } else if (messageType == nri::Message::WARNING) {
            KITE_CORE_WARN("[NRI Warning] ({0}:{1}) {2}", file ? file : "", line, message ? message : "");
        } else {
            KITE_CORE_TRACE("[NRI Info] {0}", message ? message : "");
        }
    }

    static std::string GetVendorName(nri::Vendor vendor) {
        switch (vendor) {
            case nri::Vendor::NVIDIA:   return "NVIDIA";
            case nri::Vendor::AMD:      return "AMD";
            case nri::Vendor::INTEL:    return "Intel";
            default:                    return "Unknown Vendor";
        }
    }

    RHIDevice& RHIDevice::Get() {
        static RHIDevice s_Instance;
        return s_Instance;
    }

    RHIStateSnapshot RHIDevice::GetStateSnapshot() const {
        return UnpackState(m_StateSnapshot.load(std::memory_order_acquire));
    }
    void RHIDevice::SetState(RHIDeviceState state) {
        auto current = m_StateSnapshot.load(std::memory_order_acquire);
        for (;;) {
            const auto previous = UnpackState(current);
            const auto epoch = previous.State == state ? previous.StateEpoch : previous.StateEpoch + 1;
            const auto desired = PackState(state, epoch);
            if (m_StateSnapshot.compare_exchange_weak(current, desired, std::memory_order_acq_rel)) return;
        }
    }

    bool RHIDevice::TransferOwnerThread(std::thread::id newOwner) {
        if (!m_Initialized || !m_Resources.IsOwnerThread() || newOwner == std::thread::id{}) return false;
        if (IsNativeReady() && GetState() != RHIDeviceState::Lost) {
            WaitIdle();
            m_Resources.CollectAfterDrain();
        }
        return m_Resources.TransferOwnerThread(newOwner);
    }

    RHIDevice::~RHIDevice() {
        if (m_Initialized) {
            Shutdown();
        }
    }

    std::vector<RHIAdapterInfo> RHIDevice::EnumerateAdapters() {
        uint32_t adapterNum = 0;
        nri::Result res = nri::nriEnumerateAdapters(nullptr, adapterNum);
        if (res != nri::Result::SUCCESS || adapterNum == 0) {
            return {};
        }

        std::vector<nri::AdapterDesc> nriAdapters(adapterNum);
        res = nri::nriEnumerateAdapters(nriAdapters.data(), adapterNum);
        if (res != nri::Result::SUCCESS) {
            return {};
        }

        std::vector<RHIAdapterInfo> result;
        result.reserve(adapterNum);

        for (uint32_t i = 0; i < adapterNum; ++i) {
            const auto& src = nriAdapters[i];
            RHIAdapterInfo info;
            info.Name = src.name;
            info.DedicatedVideoMemory = src.videoMemorySize;
            info.SharedSystemMemory = src.sharedSystemMemorySize;
            info.DeviceId = src.deviceId;
            info.VendorId = static_cast<uint32_t>(src.vendor);
            info.VendorName = GetVendorName(src.vendor);
            info.IsDiscreteGPU = (src.architecture == nri::Architecture::DISCRETE);
            info.IsIntegrated = (src.architecture == nri::Architecture::INTEGRATED);
            info.IsSoftware = (src.architecture == nri::Architecture::SOFTWARE);
            info.SupportsD3D12 = ((src.supportedGraphicsAPIs & nri::GraphicsAPI::D3D12) != 0);
            info.SupportsVulkan = ((src.supportedGraphicsAPIs & nri::GraphicsAPI::VK) != 0);

            result.push_back(info);
        }
        return result;
    }

    int32_t RHIDevice::FindSoftwareAdapterIndex(RHIType backend) {
        uint32_t nriAdapterNum = 0;
        nri::nriEnumerateAdapters(nullptr, nriAdapterNum);
        if (nriAdapterNum == 0) return -1;
        std::vector<nri::AdapterDesc> nriAdapters(nriAdapterNum);
        nri::nriEnumerateAdapters(nriAdapters.data(), nriAdapterNum);

        nri::GraphicsAPI targetApi = nri::GraphicsAPI::NONE;
        if (backend == RHIType::Direct3D12) targetApi = nri::GraphicsAPI::D3D12;
        else if (backend == RHIType::Vulkan) targetApi = nri::GraphicsAPI::VK;

        for (uint32_t i = 0; i < nriAdapterNum; ++i) {
            if (nriAdapters[i].architecture == nri::Architecture::SOFTWARE) {
                if (targetApi == nri::GraphicsAPI::NONE || (nriAdapters[i].supportedGraphicsAPIs & targetApi) != 0) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        return -1;
    }

    int32_t RHIDevice::FindDiscreteAdapterIndex(RHIType backend) {
        uint32_t nriAdapterNum = 0;
        nri::nriEnumerateAdapters(nullptr, nriAdapterNum);
        if (nriAdapterNum == 0) return -1;
        std::vector<nri::AdapterDesc> nriAdapters(nriAdapterNum);
        nri::nriEnumerateAdapters(nriAdapters.data(), nriAdapterNum);

        nri::GraphicsAPI targetApi = nri::GraphicsAPI::NONE;
        if (backend == RHIType::Direct3D12) targetApi = nri::GraphicsAPI::D3D12;
        else if (backend == RHIType::Vulkan) targetApi = nri::GraphicsAPI::VK;

        for (uint32_t i = 0; i < nriAdapterNum; ++i) {
            if (nriAdapters[i].architecture == nri::Architecture::DISCRETE) {
                if (targetApi == nri::GraphicsAPI::NONE || (nriAdapters[i].supportedGraphicsAPIs & targetApi) != 0) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        return -1;
    }

    bool RHIDevice::Init(const RHIDeviceDesc& desc) {
        if (m_Initialized) {
            KITE_CORE_WARN("RHIDevice is already initialized. Shutting down previous instance before re-initialization.");
            if (!Shutdown()) return false;
        }

        m_FirstError.reset();
        SetState(RHIDeviceState::Uninitialized);
        m_Desc = desc;
        m_Adapters = EnumerateAdapters();

        KITE_CORE_INFO("==================================================");
        KITE_CORE_INFO(" Initializing Kite RHI Subsystem (NVIDIA NRI)");
        KITE_CORE_INFO("==================================================");
        KITE_CORE_INFO("Enumerated {0} physical GPU adapter(s):", m_Adapters.size());
        for (size_t i = 0; i < m_Adapters.size(); ++i) {
            const auto& a = m_Adapters[i];
            KITE_CORE_INFO("  [{0}] {1} (VRAM: {2} MB, Discrete: {3}, Software: {4}, D3D12: {5}, Vulkan: {6})",
                i, a.Name, a.DedicatedVideoMemory / (1024 * 1024),
                a.IsDiscreteGPU ? "Yes" : "No",
                a.IsSoftware ? "Yes" : "No",
                a.SupportsD3D12 ? "Yes" : "No",
                a.SupportsVulkan ? "Yes" : "No");
        }

        // Fetch native NRI adapter descriptors
        uint32_t nriAdapterNum = 0;
        nri::nriEnumerateAdapters(nullptr, nriAdapterNum);
        std::vector<nri::AdapterDesc> nriAdapters(nriAdapterNum);
        if (nriAdapterNum > 0) {
            nri::nriEnumerateAdapters(nriAdapters.data(), nriAdapterNum);
        }

        const nri::AdapterDesc* selectedAdapter = nullptr;
        if (!nriAdapters.empty()) {
            if (desc.AdapterIndex >= 0 && desc.AdapterIndex < static_cast<int32_t>(nriAdapters.size())) {
                selectedAdapter = &nriAdapters[desc.AdapterIndex];
            } else if (desc.PreferSoftware) {
                nri::GraphicsAPI targetApi = (desc.PreferredBackend == RHIType::Vulkan) 
                    ? nri::GraphicsAPI::VK 
                    : nri::GraphicsAPI::D3D12;
                for (size_t i = 0; i < nriAdapters.size(); ++i) {
                    if (nriAdapters[i].architecture == nri::Architecture::SOFTWARE &&
                        (nriAdapters[i].supportedGraphicsAPIs & targetApi) != 0) {
                        selectedAdapter = &nriAdapters[i];
                        break;
                    }
                }
                if (!selectedAdapter) {
                    for (size_t i = 0; i < nriAdapters.size(); ++i) {
                        if (nriAdapters[i].architecture == nri::Architecture::SOFTWARE) {
                            selectedAdapter = &nriAdapters[i];
                            break;
                        }
                    }
                }
                if (selectedAdapter) {
                    KITE_CORE_INFO("PreferSoftware active: selected software adapter [{0}]", selectedAdapter->name);
                } else {
                    KITE_CORE_WARN("PreferSoftware requested, but no software adapter available. Using default adapter.");
                }
            }
            if (!selectedAdapter) {
                selectedAdapter = &nriAdapters[0]; // Already sorted by NRI: discrete GPU with highest VRAM first
            }
        }

        // Determine fallback order based on PreferredBackend
        std::vector<RHIType> tryOrder;
        if (desc.PreferredBackend == RHIType::Direct3D12) {
            tryOrder.push_back(RHIType::Direct3D12);
            if (desc.AllowFallback) {
                tryOrder.push_back(RHIType::Vulkan);
            }
        } else if (desc.PreferredBackend == RHIType::Vulkan) {
            tryOrder.push_back(RHIType::Vulkan);
            if (desc.AllowFallback) {
                tryOrder.push_back(RHIType::Direct3D12);
            }
        } else {
            // None or unspecified default
            tryOrder = { RHIType::Direct3D12 };
            if (desc.AllowFallback) {
                tryOrder.push_back(RHIType::Vulkan);
            }
        }

        bool success = false;
        for (RHIType backend : tryOrder) {
            KITE_CORE_INFO("Attempting to initialize RHI backend: {0}...", RHITypeToString(backend));
            if (TryInitNRI(backend, desc, selectedAdapter)) {
                success = true;
                break;
            } else {
                KITE_CORE_WARN("Failed to initialize backend {0}. Trying next fallback...", RHITypeToString(backend));
            }
        }

        if (!success) {
            KITE_CORE_CRITICAL("Failed to initialize any RHI graphics backend!");
            return false;
        }

        const auto native = m_Device;
        if (!m_Resources.Open([native] { if (native) nri::nriDestroyDevice(native); })) return false;
        m_Initialized = true;
        SetState(RHIDeviceState::Ready);
        if (m_Device) {
            const std::filesystem::path cacheDir = desc.DriverPipelineCacheDirectory.empty()
                ? std::filesystem::path{}
                : PathFromUtf8(desc.DriverPipelineCacheDirectory);
            m_DriverPipelineCache.Init(m_Device, m_NRI.Core, desc.EnableDriverPipelineCache, cacheDir);
            m_LastCrashBreadcrumbReport = {};
            if (!m_BreadcrumbTracker.Init(m_Device, m_NRI.Core)) {
                KITE_CORE_WARN("RHIDevice: GPU crash breadcrumb tracker unavailable on current device");
            }
        }
        if (desc.ProbeTransientAliasingOnInit &&
            m_Capabilities.HasPlacedResourcePrimitives &&
            m_Capabilities.HasResourceAliasingFeature &&
            CanSubmit()) {
            const auto probe = RHITransientResources::ProbeAliasing();
            KITE_CORE_INFO("RHIDevice: Transient Resource Aliasing probe: {0} ({1})",
                           probe.Supported ? "SUPPORTED" : "FALLBACK", probe.Diagnostic);
        }
        return true;
    }

    bool RHIDevice::TryInitNRI(RHIType backend, const RHIDeviceDesc& desc, const nri::AdapterDesc* adapterDesc) {
        if (desc.EnableValidation && !IsGraphicsAPIValidationAvailable(backend)) {
            KITE_CORE_ERROR("Backend {0}: requested graphics API validation is unavailable", RHITypeToString(backend));
            return false;
        }
        nri::DeviceCreationDesc creationDesc = {};
        if (backend == RHIType::Direct3D12) {
            creationDesc.graphicsAPI = nri::GraphicsAPI::D3D12;
        } else if (backend == RHIType::Vulkan) {
            creationDesc.graphicsAPI = nri::GraphicsAPI::VK;
        } else {
            return false;
        }

        creationDesc.enableNRIValidation = desc.EnableValidation || desc.EnableNRIValidation;
        creationDesc.enableGraphicsAPIValidation = desc.EnableValidation;
        creationDesc.adapterDesc = adapterDesc;

        // Callback interface for diagnostic logging
        nri::CallbackInterface callbackInterface = {};
        callbackInterface.MessageCallback = NriMessageCallback;
        // NRI's default calls DebugBreak even for recoverable startup failures.
        // Keep the diagnostic callback and consume the returned operation result.
        callbackInterface.AbortExecution = [](void*) {};
        creationDesc.callbackInterface = callbackInterface;

        // Standard Vulkan binding register offsets for HLSL SPIR-V compatibility
        // Shift samplers (sRegister = 128) to prevent binding index collisions with textures (t0..t127) in shared spaces
        if (backend == RHIType::Vulkan) {
            creationDesc.vkBindingOffsets.sRegister = 128;
            creationDesc.vkBindingOffsets.tRegister = 0;
            creationDesc.vkBindingOffsets.bRegister = 0;
            creationDesc.vkBindingOffsets.uRegister = 0;
        }

        std::vector<nri::QueueFamilyDesc> queueFamilies;
        const float normalQueuePriority = 0.0f;
        queueFamilies.push_back({&normalQueuePriority, 1, nri::QueueType::GRAPHICS});
        const bool wantComputeQueue = desc.EnableAsyncComputeQueue &&
            (!adapterDesc || adapterDesc->queueNum[static_cast<size_t>(nri::QueueType::COMPUTE)] > 0);
        const bool wantCopyQueue = desc.EnableAsyncCopyQueue &&
            (!adapterDesc || adapterDesc->queueNum[static_cast<size_t>(nri::QueueType::COPY)] > 0);
        if (wantComputeQueue) {
            queueFamilies.push_back({&normalQueuePriority, 1, nri::QueueType::COMPUTE});
        }
        if (wantCopyQueue) {
            queueFamilies.push_back({&normalQueuePriority, 1, nri::QueueType::COPY});
        }
        creationDesc.queueFamilies = queueFamilies.data();
        creationDesc.queueFamilyNum = static_cast<uint32_t>(queueFamilies.size());

        nri::Device* device = nullptr;
        NRIInterfaces interfaces;
        nri::Queue* queue = nullptr;
        auto res = ScopedRHIFault::Invoke("CreateDevice", [&] { return nri::nriCreateDevice(creationDesc, device); });
        if ((res != nri::Result::SUCCESS || !device) && queueFamilies.size() > 1) {
            if (device) {
                nri::nriDestroyDevice(device);
                device = nullptr;
            }
            creationDesc.queueFamilies = nullptr;
            creationDesc.queueFamilyNum = 0;
            res = ScopedRHIFault::Invoke("CreateDevice", [&] { return nri::nriCreateDevice(creationDesc, device); });
        }
        if (res != nri::Result::SUCCESS || !device) {
            if (device) nri::nriDestroyDevice(device);
            return false;
        }
        auto reject = [&](const char* operation) {
            KITE_CORE_ERROR("Backend {0}: required {1} unavailable", RHITypeToString(backend), operation);
            nri::nriDestroyDevice(device);
            return false;
        };
        // No candidate state is visible to resource callers until every required
        // interface and queue is usable. Current upload paths require both helpers.
        res = ScopedRHIFault::Invoke("CoreInterface", [&] { return nri::nriGetInterface(*device, NRI_INTERFACE(nri::CoreInterface), &interfaces.Core); });
        if (res != nri::Result::SUCCESS || !interfaces.Core.GetQueue || !interfaces.Core.GetDeviceDesc ||
            !interfaces.Core.CreateTexture || !interfaces.Core.CreateBuffer || !interfaces.Core.QueueSubmit ||
            !interfaces.Core.CreateCommittedTexture || !interfaces.Core.CreateCommittedBuffer ||
            !interfaces.Core.CreateTextureView || !interfaces.Core.CreateBufferView ||
            !interfaces.Core.DestroyTexture || !interfaces.Core.DestroyBuffer || !interfaces.Core.DestroyDescriptor ||
            !interfaces.Core.GetFormatSupport || !interfaces.Core.GetBufferDesc ||
            !interfaces.Core.GetTextureMemoryDesc || !interfaces.Core.GetBufferMemoryDesc ||
            !interfaces.Core.AllocateMemory || !interfaces.Core.FreeMemory ||
            !interfaces.Core.BindTextureMemory || !interfaces.Core.BindBufferMemory ||
            !interfaces.Core.MapBuffer || !interfaces.Core.UnmapBuffer || !interfaces.Core.GetFenceValue || !interfaces.Core.CreateFence ||
            !interfaces.Core.GetDeviceNativeObject || !interfaces.Core.GetQueueNativeObject)
            return reject("CoreInterface");
        res = ScopedRHIFault::Invoke("HelperInterface", [&] { return nri::nriGetInterface(*device, NRI_INTERFACE(nri::HelperInterface), &interfaces.Helper); });
        if (res != nri::Result::SUCCESS || !interfaces.Helper.AllocateAndBindMemory || !interfaces.Helper.UploadData)
            return reject("HelperInterface");
        res = ScopedRHIFault::Invoke("StreamerInterface", [&] { return nri::nriGetInterface(*device, NRI_INTERFACE(nri::StreamerInterface), &interfaces.Streamer); });
        if (res != nri::Result::SUCCESS || !interfaces.Streamer.CreateStreamer)
            return reject("StreamerInterface");
        auto probeOptionalInterface = [&](std::string_view operation, auto&& query) {
            return desc.Headless ? query() : ScopedRHIFault::Invoke(operation, query);
        };
        res = probeOptionalInterface("SwapChainInterface", [&] { return nri::nriGetInterface(*device, NRI_INTERFACE(nri::SwapChainInterface), &interfaces.SwapChain); });
        if (!desc.Headless && (res != nri::Result::SUCCESS || !interfaces.SwapChain.CreateSwapChain || !interfaces.SwapChain.QueuePresent))
            return reject("SwapChainInterface");
        if (res != nri::Result::SUCCESS) interfaces.SwapChain = {};
        if (backend == RHIType::Vulkan) {
            res = probeOptionalInterface("WrapperVKInterface", [&] { return nri::nriGetInterface(*device, NRI_INTERFACE(nri::WrapperVKInterface), &interfaces.WrapperVK); });
            if (!desc.Headless && (res != nri::Result::SUCCESS || !interfaces.WrapperVK.GetInstanceVK ||
                !interfaces.WrapperVK.GetPhysicalDeviceVK || !interfaces.WrapperVK.GetInstanceProcAddrVK || !interfaces.WrapperVK.GetQueueFamilyIndexVK))
                return reject("WrapperVKInterface");
            if (res != nri::Result::SUCCESS) interfaces.WrapperVK = {};
        }
        if (interfaces.Core.GetDeviceDesc(*device).features.meshShader) {
            res = probeOptionalInterface("MeshShaderInterface", [&] {
                return nri::nriGetInterface(*device, NRI_INTERFACE(nri::MeshShaderInterface), &interfaces.MeshShader);
            });
            if (res != nri::Result::SUCCESS) {
                interfaces.MeshShader = {};
            }
        }
        res = ScopedRHIFault::Invoke("GetGraphicsQueue", [&] { return interfaces.Core.GetQueue(*device, nri::QueueType::GRAPHICS, 0, queue); });
        if (res != nri::Result::SUCCESS || !queue) return reject("GraphicsQueue");
        nri::Queue* computeQueue = nullptr;
        if (wantComputeQueue &&
            interfaces.Core.GetQueue(*device, nri::QueueType::COMPUTE, 0, computeQueue) == nri::Result::SUCCESS &&
            computeQueue) {
            m_ComputeQueue = computeQueue;
        } else {
            m_ComputeQueue = queue;
        }
        nri::Queue* copyQueue = nullptr;
        if (wantCopyQueue &&
            interfaces.Core.GetQueue(*device, nri::QueueType::COPY, 0, copyQueue) == nri::Result::SUCCESS &&
            copyQueue) {
            m_CopyQueue = copyQueue;
        } else {
            m_CopyQueue = queue;
        }
        m_Device = device;
        m_NRI = interfaces;
        m_GraphicsQueue = queue;
        m_QueueTimelines[0] = {m_GraphicsQueue, nullptr, 0, 0, {}};
        m_QueueTimelines[1] = {m_ComputeQueue, nullptr, 0, 0, {}};
        m_QueueTimelines[2] = {m_CopyQueue, nullptr, 0, 0, {}};
        m_Capabilities.ActiveBackend = backend;
        const auto& deviceDesc = interfaces.Core.GetDeviceDesc(*device);
        m_Capabilities.TimestampFrequencyHz = deviceDesc.other.timestampFrequencyHz;
        PopulateCapabilities();
        return true;
    }

    void RHIDevice::PopulateCapabilities() {
        if (!m_Device) return;

        const nri::DeviceDesc& desc = m_NRI.Core.GetDeviceDesc(*m_Device);

        m_Capabilities.AdapterName = desc.adapterDesc.name;
        m_Capabilities.DedicatedVideoMemory = desc.adapterDesc.videoMemorySize;
        m_Capabilities.IsSoftwareAdapter = (desc.adapterDesc.architecture == nri::Architecture::SOFTWARE);
        m_Capabilities.IsHeadless = m_Desc.Headless;

        // Hardware feature query
        m_Capabilities.IsRayTracingSupported = (desc.tiers.rayTracing > 0);
        m_Capabilities.RayTracingTier = desc.tiers.rayTracing;

        m_Capabilities.IsMeshShaderSupported = desc.features.meshShader;

        m_Capabilities.IsBindlessSupported = (desc.tiers.bindless > 0);
        m_Capabilities.BindlessTier = desc.tiers.bindless;

        m_Capabilities.IsConservativeRasterSupported = (desc.tiers.conservativeRaster > 0);
        m_Capabilities.ConservativeRasterTier = desc.tiers.conservativeRaster;

        m_Capabilities.IsEnhancedBarriersSupported = desc.features.enhancedBarriers;
        m_Capabilities.IsDescriptorHeapSupported = desc.features.descriptorHeap;

        m_Capabilities.RequiresOwnerThreadForNativeOperations = true;
        // Qualified when RenderWorker starts (M29B-C2.1): MarkRenderWorkerOwnershipActive(true).
        m_Capabilities.SupportsRenderWorkerOwnership = false;
        // M30-B2.2 Gate Decision (Option A - No Phantom Optimizations): empirical single-thread
        // RenderWorker recording measures p50 <= 2.86 ms (below the 3.0 ms threshold), so
        // parallel primary command batching remains disabled to avoid extra queue submit overhead.
        m_Capabilities.SupportsParallelCommandRecording = false;
        m_Capabilities.HasPlacedResourcePrimitives = m_NRI.Core.CreatePlacedBuffer &&
            m_NRI.Core.CreatePlacedTexture && m_NRI.Core.BindBufferMemory && m_NRI.Core.BindTextureMemory;
        m_Capabilities.HasResourceAliasingFeature = desc.features.resourceAliasing;
        m_Capabilities.MemoryHeapTier = desc.tiers.memory;
        m_Capabilities.BufferTextureGranularity = std::max<uint64_t>(1ull, desc.memory.bufferTextureGranularity);
        m_Capabilities.SupportsPlacedResources = false;
        m_Capabilities.SupportsTransientResourceAliasing = false;

        m_Capabilities.MaxTextureDimension2D = desc.dimensions.texture2DMaxDim;
        m_Capabilities.MaxComputeWorkGroupInvocations = desc.shaderStage.compute.workGroupInvocationMaxNum;
        m_Capabilities.MaxComputeSharedMemorySize = desc.shaderStage.compute.sharedMemoryMaxSize;
        const bool modernBackend = m_Capabilities.ActiveBackend == RHIType::Direct3D12 || m_Capabilities.ActiveBackend == RHIType::Vulkan;
        m_Capabilities.SupportsComputeShaders = modernBackend && m_Capabilities.MaxComputeWorkGroupInvocations > 0;
        m_Capabilities.SupportsStorageTextures = m_Capabilities.SupportsComputeShaders;
        m_Capabilities.SupportsTimestampQueries = modernBackend && desc.features.timestamp && m_Capabilities.TimestampFrequencyHz > 0;
        m_Capabilities.SupportsDescriptorSets = modernBackend;
        m_Capabilities.SupportsHDRFormats = modernBackend;
        m_Capabilities.SupportsMSAATargets = modernBackend;
        m_Capabilities.SupportsDrawIndirectCount = modernBackend && desc.features.drawIndirectCount;
        m_Capabilities.MaxDrawIndirectCount = modernBackend ? desc.other.drawIndirectMaxNum : 0u;
        const auto supportsColorAndSampled = [&](nri::Format fmt) {
            const auto support = m_NRI.Core.GetFormatSupport(*m_Device, fmt);
            const auto required = nri::FormatSupportBits::COLOR_ATTACHMENT | nri::FormatSupportBits::TEXTURE;
            return (static_cast<uint32_t>(support) & static_cast<uint32_t>(required)) == static_cast<uint32_t>(required);
        };
        m_Capabilities.SupportsVisibilityBufferFormats =
            modernBackend && supportsColorAndSampled(nri::Format::R32_UINT) && supportsColorAndSampled(nri::Format::RG32_UINT);
        m_Capabilities.MaxTaskWorkGroupInvocations =
            (modernBackend && desc.features.meshShader) ? desc.shaderStage.task.workGroupInvocationMaxNum : 0u;
        m_Capabilities.MaxMeshWorkGroupInvocations =
            (modernBackend && desc.features.meshShader) ? desc.shaderStage.mesh.workGroupInvocationMaxNum : 0u;
        m_Capabilities.MaxMeshOutputVertices =
            (modernBackend && desc.features.meshShader) ? desc.shaderStage.mesh.outputVerticesMaxNum : 0u;
        m_Capabilities.MaxMeshOutputPrimitives =
            (modernBackend && desc.features.meshShader) ? desc.shaderStage.mesh.outputPrimitiveMaxNum : 0u;
        m_Capabilities.MaxMeshWorkGroupTotalCount =
            (modernBackend && desc.features.meshShader) ? desc.shaderStage.mesh.dispatchWorkGroupMaxNum : 0u;
        m_Capabilities.MaxTaskPayloadSize =
            (modernBackend && desc.features.meshShader) ? desc.shaderStage.task.payloadMaxSize : 0u;

        const bool hasMeshShaderCmds =
            (m_NRI.MeshShader.CmdDrawMeshTasks != nullptr &&
             m_NRI.MeshShader.CmdDrawMeshTasksIndirect != nullptr);
        const bool meetsMeshShaderLimits =
            m_Capabilities.MaxTaskWorkGroupInvocations >= 32u &&
            m_Capabilities.MaxMeshWorkGroupInvocations >= 32u &&
            m_Capabilities.MaxMeshOutputVertices >= 64u &&
            m_Capabilities.MaxMeshOutputPrimitives >= 126u &&
            m_Capabilities.MaxTaskPayloadSize >= sizeof(uint32_t) &&
            m_Capabilities.MaxMeshWorkGroupTotalCount > 0u &&
            desc.shaderStage.task.dispatchWorkGroupMaxNum > 0u;
        m_Capabilities.SupportsMeshShaderInterface =
            modernBackend && desc.features.meshShader && hasMeshShaderCmds && meetsMeshShaderLimits;
        m_Capabilities.WaveLaneMinCount = modernBackend ? desc.wave.laneMinNum : 0u;
        m_Capabilities.WaveLaneMaxCount = modernBackend ? desc.wave.laneMaxNum : 0u;
        const bool computeWaveOps =
            (static_cast<uint32_t>(desc.wave.waveOpsStages) & static_cast<uint32_t>(nri::StageBits::COMPUTE_SHADER)) != 0u;
        m_Capabilities.SupportsWaveOpsCompute =
            modernBackend && m_Capabilities.SupportsComputeShaders && computeWaveOps &&
            m_Capabilities.WaveLaneMinCount >= 4u && m_Capabilities.WaveLaneMaxCount >= m_Capabilities.WaveLaneMinCount;
        m_Capabilities.SupportsPipelineCache = modernBackend && desc.features.pipelineCache;
        m_Capabilities.SupportsPipelineCacheControl = modernBackend && desc.features.pipelineCacheControl;
        m_Capabilities.SupportsAsyncCompute = modernBackend && HasHardwareComputeQueue();
        m_Capabilities.SupportsAsyncCopy = modernBackend && HasHardwareCopyQueue();
        m_Capabilities.SupportsShaderModel66 = modernBackend && desc.shaderModel >= 66u;
        m_Capabilities.SupportsInt64BufferAtomics = modernBackend && desc.shaderFeatures.atomicsBufferI64;
        m_Capabilities.SupportsInt64SharedAtomics = modernBackend && desc.shaderFeatures.atomicsSharedI64;
        const auto r64Support = modernBackend ? m_NRI.Core.GetFormatSupport(*m_Device, nri::Format::R64_UINT)
                                              : nri::FormatSupportBits::UNSUPPORTED;
        const auto requiredR64ImageBits =
            nri::FormatSupportBits::STORAGE_TEXTURE | nri::FormatSupportBits::STORAGE_TEXTURE_ATOMICS;
        m_Capabilities.SupportsR64UIntStorageTexture =
            modernBackend &&
            ((static_cast<uint32_t>(r64Support) & static_cast<uint32_t>(nri::FormatSupportBits::STORAGE_TEXTURE)) != 0u);
        m_Capabilities.SupportsInt64ImageAtomics =
            modernBackend && desc.shaderFeatures.atomicsImageI64 &&
            ((static_cast<uint32_t>(r64Support) & static_cast<uint32_t>(requiredR64ImageBits)) ==
             static_cast<uint32_t>(requiredR64ImageBits));
        const auto r32Support = modernBackend ? m_NRI.Core.GetFormatSupport(*m_Device, nri::Format::R32_UINT)
                                              : nri::FormatSupportBits::UNSUPPORTED;
        const auto requiredR32StorageAtomicBits =
            nri::FormatSupportBits::STORAGE_TEXTURE | nri::FormatSupportBits::STORAGE_TEXTURE_ATOMICS;
        m_Capabilities.SupportsR32UIntStorageAtomics =
            modernBackend &&
            ((static_cast<uint32_t>(r32Support) & static_cast<uint32_t>(requiredR32StorageAtomicBits)) ==
             static_cast<uint32_t>(requiredR32StorageAtomicBits));

        KITE_CORE_INFO("==================================================");
        KITE_CORE_INFO(" RHI Active Backend: {0}", RHITypeToString(m_Capabilities.ActiveBackend));
        KITE_CORE_INFO("  Active GPU: {0}", m_Capabilities.AdapterName);
        KITE_CORE_INFO("  Dedicated VRAM: {0} MB", m_Capabilities.DedicatedVideoMemory / (1024 * 1024));
        KITE_CORE_INFO("  Hardware Ray Tracing: {0} (Tier {1})",
            m_Capabilities.IsRayTracingSupported ? "YES" : "NO", m_Capabilities.RayTracingTier);
        KITE_CORE_INFO("  Hardware Mesh Shaders: {0}",
            m_Capabilities.IsMeshShaderSupported ? "YES" : "NO");
        KITE_CORE_INFO("  Bindless Resources: {0} (Tier {1})",
            m_Capabilities.IsBindlessSupported ? "YES" : "NO", m_Capabilities.BindlessTier);
        KITE_CORE_INFO("  Conservative Rasterization: {0} (Tier {1})",
            m_Capabilities.IsConservativeRasterSupported ? "YES" : "NO", m_Capabilities.ConservativeRasterTier);
        KITE_CORE_INFO("  Enhanced Resource Barriers: {0}",
            m_Capabilities.IsEnhancedBarriersSupported ? "YES" : "NO");
        KITE_CORE_INFO("  Render Worker Ownership: {0}",
            m_Capabilities.SupportsRenderWorkerOwnership ? "AVAILABLE" : "UNSUPPORTED");
        KITE_CORE_INFO("  Parallel Command Recording: {0}",
            m_Capabilities.SupportsParallelCommandRecording ? "AVAILABLE" : "PROBE REQUIRED");
        KITE_CORE_INFO("  Placed Resource Primitives: {0}; Transient Aliasing: {1}",
            m_Capabilities.HasPlacedResourcePrimitives ? "AVAILABLE" : "UNSUPPORTED",
            m_Capabilities.SupportsTransientResourceAliasing ? "AVAILABLE" : "PROBE REQUIRED");
        KITE_CORE_INFO("  Hardware Queues: Graphics=YES, AsyncCompute={0}, AsyncCopy={1}",
            m_Capabilities.SupportsAsyncCompute ? "HARDWARE" : "FALLBACK_GRAPHICS",
            m_Capabilities.SupportsAsyncCopy ? "HARDWARE" : "FALLBACK_GRAPHICS");
        KITE_CORE_INFO("  Max Texture 2D: {0}x{0}", m_Capabilities.MaxTextureDimension2D);
        KITE_CORE_INFO("  Max Compute Group Invocations: {0}", m_Capabilities.MaxComputeWorkGroupInvocations);
        KITE_CORE_INFO("  Max Compute Shared Memory: {0} KB", m_Capabilities.MaxComputeSharedMemorySize / 1024);
        KITE_CORE_INFO("  DrawIndirectCount: {0}; MaxDrawIndirectCount: {1}",
            m_Capabilities.SupportsDrawIndirectCount ? "YES" : "NO", m_Capabilities.MaxDrawIndirectCount);
        KITE_CORE_INFO("  Visibility Buffer Formats (R32_UINT/RG32_UINT): {0}; Mesh Shader Interface: {1}",
            m_Capabilities.SupportsVisibilityBufferFormats ? "YES" : "NO",
            m_Capabilities.SupportsMeshShaderInterface ? "AVAILABLE" : "UNAVAILABLE (fallback to IndexedIndirect)");
        KITE_CORE_INFO("  SM 6.6+: {0}; Int64 Atomics [Buffer={1}, Image={2}, Shared={3}, R64_UINT Storage={4}]; R32_UINT Storage Atomics={5}",
            m_Capabilities.SupportsShaderModel66 ? "YES" : "NO",
            m_Capabilities.SupportsInt64BufferAtomics ? "YES" : "NO",
            m_Capabilities.SupportsInt64ImageAtomics ? "YES" : "NO",
            m_Capabilities.SupportsInt64SharedAtomics ? "YES" : "NO",
            m_Capabilities.SupportsR64UIntStorageTexture ? "YES" : "NO",
            m_Capabilities.SupportsR32UIntStorageAtomics ? "YES" : "NO");
        if (m_Capabilities.SupportsMeshShaderInterface) {
            KITE_CORE_INFO("  Mesh Shader Limits: TaskThreads={0}, MeshThreads={1}, OutVerts={2}, OutPrims={3}, Payload={4} B",
                m_Capabilities.MaxTaskWorkGroupInvocations,
                m_Capabilities.MaxMeshWorkGroupInvocations,
                m_Capabilities.MaxMeshOutputVertices,
                m_Capabilities.MaxMeshOutputPrimitives,
                m_Capabilities.MaxTaskPayloadSize);
        }
        KITE_CORE_INFO("==================================================");
    }

    void ReportRHIFailure(nri::Result result, std::string_view operation, std::string_view resource) {
        RHIDevice::Get().ObserveResult(result, operation, resource);
    }

    bool IsRHIOperationAllowed(std::string_view operation) {
        auto& device = RHIDevice::Get();
        if (operation == "QueueDrain" || operation == "CreateIdleFence" || operation == "WaitFence") return true;
        return device.GetState() != RHIDeviceState::Lost && device.GetState() != RHIDeviceState::Stopping;
    }

    bool RHIDevice::ObserveResult(nri::Result result, std::string_view operation, std::string_view resource, bool timedOut) {
        if (result == nri::Result::SUCCESS) {
            if (operation == "QueueSubmit" || operation == "QueueDrain") m_UnresolvedWork = true;
            return true;
        }
        if (result == nri::Result::NOT_READY && !timedOut) return false;
        const bool ambiguous = operation == "QueueSubmit" || operation == "QueueDrain";
        if (ambiguous) m_UnresolvedWork = true;
        if (!m_FirstError) m_FirstError = RHIGPUError{result, GetBackend() == RHIType::None ? m_Desc.PreferredBackend : GetBackend(), std::string(operation), std::string(resource), ambiguous, timedOut, {}};
        if (m_Initialized && m_BreadcrumbTracker.IsInitialized() &&
            (result == nri::Result::DEVICE_LOST || result == nri::Result::FAILURE || timedOut)) {
            const auto report = CaptureBreadcrumbReport();
            const std::string summary = report.FormatSummary();
            if (m_FirstError && m_FirstError->BreadcrumbSummary.empty()) {
                m_FirstError->BreadcrumbSummary = summary;
            }
            if (result == nri::Result::DEVICE_LOST || !m_LastCrashBreadcrumbReport.Valid) {
                m_LastCrashBreadcrumbReport = report;
            }
            if (result == nri::Result::DEVICE_LOST) {
                KITE_CORE_ERROR("RHI DEVICE_LOST Breadcrumbs (op={0}, res={1}): {2}",
                                operation, resource, summary);
            }
        }
        if (m_Initialized) {
            if (result == nri::Result::DEVICE_LOST) SetState(RHIDeviceState::Lost);
            else if (GetState() != RHIDeviceState::Lost) {
                if (ambiguous || timedOut || operation == "QueuePresent") SetState(RHIDeviceState::Stopping);
                if (result == nri::Result::OUT_OF_DATE && (operation == "AcquireNextTexture" || operation == "QueuePresent")) SetState(RHIDeviceState::SurfaceRebuildRequired);
            }
            if (GetState() == RHIDeviceState::Lost || GetState() == RHIDeviceState::Stopping) m_ContextReady = false;
        }
        return false;
    }

    static void SleepForFencePoll(std::chrono::steady_clock::duration remaining) {
        using namespace std::chrono;
        const auto delay = std::min(remaining, steady_clock::duration(milliseconds(1)));
#ifdef _WIN32
        // Sleep(1) can round up to a full scheduler tick at each fence. A local
        // waitable timer keeps polling bounded without changing the process timer period.
        static thread_local const std::unique_ptr<void, decltype(&CloseHandle)> timer(
            CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                   TIMER_MODIFY_STATE | SYNCHRONIZE), CloseHandle);
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<int64_t>(1, duration_cast<nanoseconds>(delay).count() / 100);
        if (timer && SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE) &&
            WaitForSingleObject(timer.get(), 1) != WAIT_FAILED) return;
#endif
        std::this_thread::sleep_for(delay);
    }

    bool RHIDevice::WaitForFence(nri::Fence* fence, uint64_t value, uint32_t timeoutMilliseconds) {
        if (!value) return true;
        if (!m_Resources.IsOwnerThread()) return false;
        if (!IsNativeReady() || !fence || GetState() == RHIDeviceState::Lost) return false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMilliseconds);
        do {
            uint64_t completed = 0;
            const auto result = ScopedRHIFault::Invoke("WaitFence", [&] {
                completed = m_NRI.Core.GetFenceValue(*fence);
                return completed == UINT64_MAX ? nri::Result::DEVICE_LOST : nri::Result::SUCCESS;
            });
            if (result != nri::Result::SUCCESS) return false;
            if (completed >= value) return true;
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) break;
            SleepForFencePoll(deadline - now);
        } while (true);
        return ObserveResult(nri::Result::NOT_READY, "WaitFence", "completion deadline", true);
    }

    nri::Queue* RHIDevice::GetQueue(RHIQueueType type) const {
        switch (type) {
            case RHIQueueType::AsyncCompute: return GetComputeQueue();
            case RHIQueueType::AsyncCopy:    return GetCopyQueue();
            case RHIQueueType::Graphics:
            default:                         return m_GraphicsQueue;
        }
    }

    RHIQueueType RHIDevice::ResolveQueueType(const nri::Queue* queue) const {
        if (!queue || queue == m_GraphicsQueue) return RHIQueueType::Graphics;
        if (queue == m_ComputeQueue) return RHIQueueType::AsyncCompute;
        if (queue == m_CopyQueue) return RHIQueueType::AsyncCopy;
        return RHIQueueType::Graphics;
    }

    nri::Fence* RHIDevice::GetQueueTimelineFence(RHIQueueType type) {
        if (!m_Device) return nullptr;
        const RHIQueueType resolved = ResolveQueueType(GetQueue(type));
        auto& tl = m_QueueTimelines[QueueIndex(resolved)];
        if (!tl.Fence && CanCreateResources()) {
            ScopedRHIFault::Invoke("CreateSubmissionFence", [&] {
                return m_NRI.Core.CreateFence(*m_Device, 0, tl.Fence);
            });
        }
        return tl.Fence;
    }

    uint64_t RHIDevice::GetQueueSubmittedValue(RHIQueueType type) const {
        const RHIQueueType resolved = ResolveQueueType(GetQueue(type));
        return m_QueueTimelines[QueueIndex(resolved)].SubmittedValue;
    }

    uint64_t RHIDevice::GetCompletedSubmissionValue(RHIQueueType type) const {
        const RHIQueueType resolved = ResolveQueueType(GetQueue(type));
        return m_QueueTimelines[QueueIndex(resolved)].CompletedValue;
    }

    RHICompletionToken RHIDevice::GetLastSubmittedToken(RHIQueueType type) const {
        const RHIQueueType resolved = ResolveQueueType(GetQueue(type));
        return {GetEpoch(), m_QueueTimelines[QueueIndex(resolved)].SubmittedValue, resolved};
    }

    bool RHIDevice::WaitIdle(uint32_t timeoutMilliseconds) {
        if (!m_Device) return true;
        if (!m_Resources.IsOwnerThread()) return false;
        if (!IsNativeReady() || GetState() == RHIDeviceState::Lost) return false;
        if (!m_IdleFence) {
            const auto result = ScopedRHIFault::Invoke("CreateIdleFence", [&] { return m_NRI.Core.CreateFence(*m_Device, 0, m_IdleFence); });
            if (result != nri::Result::SUCCESS || !m_IdleFence) return false;
        }
        nri::Queue* queues[3] = {m_GraphicsQueue, nullptr, nullptr};
        uint32_t queueCount = 1;
        if (m_ComputeQueue && m_ComputeQueue != m_GraphicsQueue) {
            queues[queueCount++] = m_ComputeQueue;
        }
        if (m_CopyQueue && m_CopyQueue != m_GraphicsQueue && m_CopyQueue != m_ComputeQueue) {
            queues[queueCount++] = m_CopyQueue;
        }
        ++m_QueueDrainCount;
        for (uint32_t qi = 0; qi < queueCount; ++qi) {
            nri::FenceSubmitDesc signal{};
            signal.fence = m_IdleFence;
            signal.value = m_IdleValue + 1;
            signal.stages = nri::StageBits::ALL;
            nri::QueueSubmitDesc submit{};
            submit.signalFences = &signal;
            submit.signalFenceNum = 1;
            const auto result = ScopedRHIFault::Invoke("QueueDrain", [&] { return m_NRI.Core.QueueSubmit(*queues[qi], submit); });
            if (result != nri::Result::SUCCESS) return false;
            m_IdleValue = signal.value;
            if (!WaitForFence(m_IdleFence, m_IdleValue, timeoutMilliseconds)) return false;
        }
        m_UnresolvedWork = false;
        for (auto& tl : m_QueueTimelines) {
            tl.CompletedValue = tl.SubmittedValue;
            tl.PendingSubmissions.clear();
        }
        m_AmbiguousSubmissions.clear();
        while (!m_DeferredCleanup.empty()) {
            auto releases = std::move(m_DeferredCleanup);
            m_DeferredCleanup.clear();
            for (auto& release : releases) release();
        }
        m_Resources.CollectAfterDrain();
        return true;
    }

    bool RHIDevice::Submit(const nri::QueueSubmitDesc& desc, nri::Queue* queue, RHICompletionToken* completion, RHIRecordingLease externalUses) {
        if (completion) *completion = {};
        if (!queue) queue = m_GraphicsQueue;
        const bool knownQueue = queue && (queue == m_GraphicsQueue || queue == m_ComputeQueue || queue == m_CopyQueue);
        if (!CanSubmit() || !knownQueue ||
            (desc.commandBufferNum && !desc.commandBuffers) || (desc.signalFenceNum && !desc.signalFences) ||
            (desc.waitFenceNum && !desc.waitFences) || (!externalUses.Empty() && !externalUses.IsLive())) return false;
        const RHIQueueType qType = ResolveQueueType(queue);
        auto& timeline = m_QueueTimelines[QueueIndex(qType)];
        if (timeline.SubmittedValue == UINT64_MAX) return false;

        // D3D12 cross-queue hardening: on some D3D12 drivers (observed on NVIDIA RTX 3070
        // 32.0.16.1088 without the D3D12 Debug Layer), Graphics ExecuteCommandLists can
        // synchronously return DXGI_ERROR_DEVICE_REMOVED (0x887A0005) when submitting a
        // command list that consumes an AsyncCompute output while that AsyncCompute
        // timeline fence has not yet signaled. All dependencies of the compute batch are
        // already submitted, so waiting for the waited compute fence here is deadlock-free
        // while preserving AsyncCompute overlap with independent Graphics batches.
        if (GetBackend() == RHIType::Direct3D12 && qType == RHIQueueType::Graphics &&
            desc.waitFenceNum > 0 && desc.waitFences && m_NRI.Core.GetFenceValue) {
            auto& compTimeline = m_QueueTimelines[QueueIndex(RHIQueueType::AsyncCompute)];
            if (compTimeline.Fence && compTimeline.Queue != m_GraphicsQueue && compTimeline.Fence != timeline.Fence) {
                uint64_t requiredCompWait = 0;
                for (uint32_t i = 0; i < desc.waitFenceNum; ++i) {
                    const auto& w = desc.waitFences[i];
                    if (w.fence == compTimeline.Fence && w.value > requiredCompWait && w.value <= compTimeline.SubmittedValue) {
                        requiredCompWait = w.value;
                    }
                }
                if (requiredCompWait > 0) {
                    const uint64_t completedComp = m_NRI.Core.GetFenceValue(*compTimeline.Fence);
                    if (completedComp == UINT64_MAX) {
                        return ObserveResult(nri::Result::DEVICE_LOST, "QueueSubmit", "AsyncCompute fence lost");
                    }
                    if (completedComp < requiredCompWait) {
                        if (!WaitForFence(compTimeline.Fence, requiredCompWait, 5000u)) {
                            return false;
                        }
                        if (requiredCompWait > compTimeline.CompletedValue) {
                            compTimeline.CompletedValue = requiredCompWait;
                        }
                    }
                }
            }
        }

        std::vector<const void*> commands;
        for (uint32_t i = 0; i < desc.commandBufferNum; ++i) commands.push_back(desc.commandBuffers[i]);
        RHIRecordingLease uses = std::move(externalUses);
        if (!m_Resources.SnapshotSubmission(commands.data(), desc.commandBufferNum, uses)) return false;
        auto states = m_Resources.PrepareSubmissionStates(commands.data(), desc.commandBufferNum);
        if (!states) return ObserveResult(nri::Result::INVALID_ARGUMENT, "SubmitResourceStates", "stale recording state");
        if (!timeline.Fence) {
            const auto result = ScopedRHIFault::Invoke("CreateSubmissionFence", [&] { return m_NRI.Core.CreateFence(*m_Device, 0, timeline.Fence); });
            if (result != nri::Result::SUCCESS || !timeline.Fence) return false;
        }
        std::vector<nri::FenceSubmitDesc> signals;
        if (desc.signalFenceNum) signals.assign(desc.signalFences, desc.signalFences + desc.signalFenceNum);
        nri::FenceSubmitDesc signal{};
        signal.fence = timeline.Fence;
        signal.value = timeline.SubmittedValue + 1;
        signal.stages = nri::StageBits::ALL;
        signals.push_back(signal);
        timeline.PendingSubmissions.reserve(timeline.PendingSubmissions.size() + 1);
        m_AmbiguousSubmissions.reserve(m_AmbiguousSubmissions.size() + 1);
        auto submit = desc; submit.signalFences = signals.data(); submit.signalFenceNum = static_cast<uint32_t>(signals.size());
        const auto result = ScopedRHIFault::Invoke("QueueSubmit", [&] { return m_NRI.Core.QueueSubmit(*queue, submit); });
        if (result != nri::Result::SUCCESS) {
            m_AmbiguousSubmissions.push_back(std::move(uses));
            return false;
        }
        timeline.SubmittedValue = signal.value;
        RHICompletionToken token{GetEpoch(), signal.value, qType};
        timeline.PendingSubmissions.push_back({token, std::move(uses)});
        m_Resources.CommitSubmissionStates(states);
        m_Resources.MarkSubmitted(commands.data(), desc.commandBufferNum);
        if (completion) *completion = token;
        return true;
    }

    bool RHIDevice::SubmitWithWaits(const std::vector<const nri::CommandBuffer*>& commandBuffers,
                                    nri::Queue* queue,
                                    const std::vector<RHIQueueWaitDesc>& waits,
                                    RHICompletionToken* completion,
                                    RHIRecordingLease externalUses) {
        if (completion) *completion = {};
        if (!queue) queue = m_GraphicsQueue;
        std::vector<nri::FenceSubmitDesc> nriWaits;
        nriWaits.reserve(waits.size());
        for (const auto& w : waits) {
            if (!w.Fence || w.Value == 0) continue;
            auto it = std::find_if(nriWaits.begin(), nriWaits.end(), [&](const nri::FenceSubmitDesc& existing) {
                return existing.fence == w.Fence;
            });
            if (it != nriWaits.end()) {
                it->value = std::max(it->value, w.Value);
                if (it->stages == nri::StageBits::ALL || w.Stages == nri::StageBits::ALL) {
                    it->stages = nri::StageBits::ALL;
                } else if (it->stages == nri::StageBits::NONE) {
                    it->stages = w.Stages;
                } else if (w.Stages != nri::StageBits::NONE) {
                    it->stages = static_cast<nri::StageBits>(
                        static_cast<uint32_t>(it->stages) | static_cast<uint32_t>(w.Stages));
                }
            } else {
                nri::FenceSubmitDesc fd{};
                fd.fence = w.Fence;
                fd.value = w.Value;
                fd.stages = w.Stages;
                nriWaits.push_back(fd);
            }
        }
        nri::QueueSubmitDesc submitDesc{};
        submitDesc.commandBuffers = commandBuffers.empty() ? nullptr : commandBuffers.data();
        submitDesc.commandBufferNum = static_cast<uint32_t>(commandBuffers.size());
        submitDesc.waitFences = nriWaits.empty() ? nullptr : nriWaits.data();
        submitDesc.waitFenceNum = static_cast<uint32_t>(nriWaits.size());
        return Submit(submitDesc, queue, completion, std::move(externalUses));
    }

    bool RHIDevice::RetainExternalSubmission(RHIRecordingLease uses, RHICompletionToken* completion) {
        if (completion) *completion = {};
        if (uses.Empty()) return true;
        // Native UI submission may already have happened even when its result or
        // subsequent present fails. Keep the pins on every failure path.
        if (!CanSubmit()) { m_AmbiguousSubmissions.push_back(std::move(uses)); return false; }
        auto retained = uses;
        nri::QueueSubmitDesc submit{};
        if (!Submit(submit, nullptr, completion, std::move(uses))) {
            m_AmbiguousSubmissions.push_back(std::move(retained));
            ObserveResult(nri::Result::FAILURE, "QueueSubmit", "external completion tracking");
            return false;
        }
        return true;
    }

    uint64_t RHIDevice::PollCompletedSubmissions() {
        const uint64_t epoch = GetEpoch();
        for (auto& tl : m_QueueTimelines) {
            if (tl.Fence && m_NRI.Core.GetFenceValue && IsNativeReady()) {
                const uint64_t value = m_NRI.Core.GetFenceValue(*tl.Fence);
                if (value != UINT64_MAX && value > tl.CompletedValue) {
                    tl.CompletedValue = value;
                }
            }
            std::erase_if(tl.PendingSubmissions, [&](const PendingSubmission& pending) {
                return pending.Token.Epoch != epoch || pending.Token.Value <= tl.CompletedValue;
            });
        }
        if (IsNativeReady() && m_Resources.IsOwnerThread()) {
            m_Resources.CollectAfterDrain();
        }
        return m_QueueTimelines[0].CompletedValue;
    }

    bool RHIDevice::IsCompleted(RHICompletionToken token) {
        if (!token) return true;
        if (token.Epoch != GetEpoch()) return true;
        auto& tl = m_QueueTimelines[QueueIndex(token.Queue)];
        if (token.Value <= tl.CompletedValue) return true;
        PollCompletedSubmissions();
        return token.Value <= tl.CompletedValue;
    }

    bool RHIDevice::WaitForCompletion(RHICompletionToken token, uint32_t timeoutMilliseconds) {
        if (!token || token.Epoch != GetEpoch()) return false;
        auto& tl = m_QueueTimelines[QueueIndex(token.Queue)];
        if (token.Value > tl.SubmittedValue || !tl.Fence) return false;
        if (!WaitForFence(tl.Fence, token.Value, timeoutMilliseconds)) return false;
        if (token.Value > tl.CompletedValue) tl.CompletedValue = token.Value;
        PollCompletedSubmissions();
        return true;
    }

    nri::Result RHIDevice::UploadData(const nri::TextureUploadDesc* textures, uint32_t textureNum,
        const nri::BufferUploadDesc* buffers, uint32_t bufferNum) {
        if (!CanCreateResources() || (textureNum && !textures) || (bufferNum && !buffers)) return nri::Result::INVALID_ARGUMENT;
        RHIRecordingLease uses;
        for (uint32_t i = 0; i < textureNum; ++i) {
            auto lease = m_Resources.AcquireNative(textures[i].texture);
            if (!lease.IsLive() || m_Resources.IsInUse(lease) || !m_Resources.GetTextureState(lease.GetHandle())) return nri::Result::INVALID_ARGUMENT;
            if (!m_Resources.AppendPin(uses, lease)) return nri::Result::INVALID_ARGUMENT;
        }
        for (uint32_t i = 0; i < bufferNum; ++i) {
            auto lease = m_Resources.AcquireNative(buffers[i].buffer);
            if (!lease.IsLive() || m_Resources.IsInUse(lease) || !m_Resources.GetBufferState(lease.GetHandle())) return nri::Result::INVALID_ARGUMENT;
            if (!m_Resources.AppendPin(uses, lease)) return nri::Result::INVALID_ARGUMENT;
        }
        // Reserve before the helper can submit: ambiguous failure must retain pins
        // without allocating after native work may have reached the queue.
        m_AmbiguousSubmissions.reserve(m_AmbiguousSubmissions.size() + 1);
        bool nativeCalled = false;
        const auto result = ScopedRHIFault::Invoke("UploadData", [&] {
            nativeCalled = true;
            return m_NRI.Helper.UploadData(*m_GraphicsQueue, textures, textureNum, buffers, bufferNum);
        });
        if (result != nri::Result::SUCCESS) {
            if (nativeCalled) {
                m_AmbiguousSubmissions.push_back(std::move(uses));
                ObserveResult(result, "QueueSubmit", "UploadData helper failure");
            }
            return result;
        }
        uses.Reset();
        for (uint32_t i = 0; i < textureNum; ++i)
            if (!m_Resources.SetTextureState(m_Resources.AcquireNative(textures[i].texture), textures[i].after,
                0, nri::REMAINING, 0, nri::REMAINING, textures[i].planes)) return nri::Result::FAILURE;
        for (uint32_t i = 0; i < bufferNum; ++i)
            if (!m_Resources.SetBufferState(m_Resources.AcquireNative(buffers[i].buffer), buffers[i].after)) return nri::Result::FAILURE;
        return nri::Result::SUCCESS;
    }

    bool RHIDevice::SaveDriverPipelineCache(bool force) {
        if (!IsNativeReady() || GetState() == RHIDeviceState::Lost) {
            return false;
        }
        return m_DriverPipelineCache.Save(m_NRI.Core, force);
    }

    std::filesystem::path RHIDevice::GetDefaultDriverPipelineCacheDirectory() {
        return RHIDriverPipelineCache::GetDefaultDirectory();
    }

    uint32_t RHIDevice::StampBreadcrumbBegin(const RHICommandBuffer& cmd, std::string_view passName, uint64_t frameIndex) {
        if (!IsNativeReady() || !CanSubmit() || !m_BreadcrumbTracker.IsInitialized() || !cmd.IsRecording()) {
            return 0u;
        }
        nri::CommandBuffer* nativeCmd = cmd.GetNative();
        if (!nativeCmd) {
            return 0u;
        }
        return m_BreadcrumbTracker.StampPassBegin(m_NRI.Core, nativeCmd, cmd.GetQueueType(), passName, frameIndex);
    }

    uint32_t RHIDevice::StampBreadcrumbEnd(const RHICommandBuffer& cmd, std::string_view passName, uint64_t frameIndex) {
        if (!IsNativeReady() || !CanSubmit() || !m_BreadcrumbTracker.IsInitialized() || !cmd.IsRecording()) {
            return 0u;
        }
        nri::CommandBuffer* nativeCmd = cmd.GetNative();
        if (!nativeCmd) {
            return 0u;
        }
        return m_BreadcrumbTracker.StampPassEnd(m_NRI.Core, nativeCmd, cmd.GetQueueType(), passName, frameIndex);
    }

    RHIGPUBreadcrumbReport RHIDevice::CaptureBreadcrumbReport() const {
        if (!m_BreadcrumbTracker.IsInitialized()) {
            return {};
        }
        return m_BreadcrumbTracker.ReadbackReport(GetEpoch());
    }

    void RHIDevice::ReleaseNative(std::function<void()> release) {
        if (m_UnresolvedWork && GetState() == RHIDeviceState::Stopping) m_DeferredCleanup.push_back(std::move(release));
        else release();
    }

    bool RHIDevice::Shutdown() {
        if (!m_Initialized) return true;
        if (!m_Resources.IsOwnerThread()) return false;

        KITE_CORE_INFO("Shutting down RHI Device ({0})...", RHITypeToString(m_Capabilities.ActiveBackend));

        if (GetState() != RHIDeviceState::Lost && !WaitIdle()) {
            SetState(GetState() == RHIDeviceState::Lost ? RHIDeviceState::Lost : RHIDeviceState::Stopping);
            if (GetState() != RHIDeviceState::Lost) {
                KITE_CORE_ERROR("RHI shutdown retained native owners: queue completion is unresolved");
                return false;
            }
        }
        m_UnresolvedWork = false;
        for (auto& tl : m_QueueTimelines) {
            tl.CompletedValue = tl.SubmittedValue;
            tl.PendingSubmissions.clear();
        }
        m_AmbiguousSubmissions.clear();
        while (!m_DeferredCleanup.empty()) {
            auto releases = std::move(m_DeferredCleanup); m_DeferredCleanup.clear();
            for (auto& release : releases) release();
        }
        SetState(GetState() == RHIDeviceState::Lost ? RHIDeviceState::Lost : RHIDeviceState::Stopping);

        RHIPipelineCache::Get().WaitForAsyncPipelines();
        if (GetState() != RHIDeviceState::Lost && m_Device) {
            m_DriverPipelineCache.Save(m_NRI.Core, false);
        }

        m_Resources.PrepareDeviceClose();
        RHIPipelineCache::Get().Clear();

        RHIMaterial::ReleaseDefaultTextures();

        if (!WaitIdle() && GetState() != RHIDeviceState::Lost) return false;

        m_DriverPipelineCache.Shutdown(m_NRI.Core);
        m_BreadcrumbTracker.Shutdown(m_NRI.Core);

        if (m_IdleFence) { m_NRI.Core.DestroyFence(m_IdleFence); m_IdleFence = nullptr; }
        for (auto& tl : m_QueueTimelines) {
            if (tl.Fence) { m_NRI.Core.DestroyFence(tl.Fence); tl.Fence = nullptr; }
            tl.Queue = nullptr;
            tl.SubmittedValue = 0;
            tl.CompletedValue = 0;
            tl.PendingSubmissions.clear();
        }
        m_IdleValue = 0;
        m_QueueDrainCount = 0;
        m_Resources.CloseAfterDrain();
        m_Device = nullptr;

        m_GraphicsQueue = nullptr;
        m_ComputeQueue = nullptr;
        m_CopyQueue = nullptr;
        m_NRI = {};
        m_Capabilities = {};
        m_Adapters.clear();
        m_Initialized = false;
        m_ContextReady = false;
        SetState(RHIDeviceState::Uninitialized);

        KITE_CORE_INFO("RHI Device successfully shut down.");
        return true;
    }

    uint32_t ConvertNRIFormatToVK(nri::Format format) {
        return static_cast<uint32_t>(nri::nriConvertNRIFormatToVK(format));
    }

    std::string_view& ScopedRHIOperation::CurrentResource() {
        thread_local std::string_view resource;
        return resource;
    }

    ScopedRHIFault::Hook& ScopedRHIFault::CurrentHook() {
        thread_local Hook hook;
        return hook;
    }

}
