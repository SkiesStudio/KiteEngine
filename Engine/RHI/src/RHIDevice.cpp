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
        if (interfaces.Core.GetDeviceDesc(*device).tiers.rayTracing > 0u) {
            res = probeOptionalInterface("RayTracingInterface", [&] {
                return nri::nriGetInterface(*device, NRI_INTERFACE(nri::RayTracingInterface), &interfaces.RayTracing);
            });
            if (res != nri::Result::SUCCESS) {
                interfaces.RayTracing = {};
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
        const bool modernBackend = m_Capabilities.ActiveBackend == RHIType::Direct3D12 || m_Capabilities.ActiveBackend == RHIType::Vulkan;
        m_Capabilities.IsRayTracingSupported = (desc.tiers.rayTracing > 0);
        m_Capabilities.RayTracingTier = desc.tiers.rayTracing;
        const bool hasRtIface = HasRayTracingInterface();
        m_Capabilities.SupportsShaderModel66 = modernBackend && desc.shaderModel >= 66u;
        m_Capabilities.SupportsRayQuery =
            modernBackend && desc.tiers.rayTracing >= 2u && hasRtIface && m_Capabilities.SupportsShaderModel66;
        m_Capabilities.SupportsRayTracingPipeline =
            modernBackend && desc.tiers.rayTracing >= 1u && hasRtIface &&
            (m_NRI.RayTracing.CreateRayTracingPipeline != nullptr) &&
            (m_NRI.RayTracing.WriteShaderGroupIdentifiers != nullptr) &&
            (m_NRI.RayTracing.CmdDispatchRays != nullptr);
        m_Capabilities.SupportsOpacityMicromap =
            modernBackend && desc.tiers.rayTracing >= 3u && hasRtIface &&
            (m_NRI.RayTracing.CreateMicromap != nullptr);
        m_Capabilities.SupportsRayTracingPositionFetch =
            modernBackend && hasRtIface && desc.shaderFeatures.rayTracingPositionFetch;
        m_Capabilities.RayTracingShaderGroupIdentifierSize =
            m_Capabilities.SupportsRayTracingPipeline ? desc.shaderStage.rayTracing.shaderGroupIdentifierSize : 0u;
        m_Capabilities.RayTracingSBTMaxStride =
            m_Capabilities.SupportsRayTracingPipeline ? desc.shaderStage.rayTracing.shaderBindingTableMaxStride : 0u;
        m_Capabilities.RayTracingMaxRecursionDepth =
            m_Capabilities.SupportsRayTracingPipeline ? desc.shaderStage.rayTracing.recursionMaxDepth : 0u;
        m_Capabilities.ASMaxPrimitives = hasRtIface ? desc.accelerationStructure.primitiveMaxNum : 0u;
        m_Capabilities.ASMaxGeometries = hasRtIface ? desc.accelerationStructure.geometryMaxNum : 0u;
        m_Capabilities.ASMaxInstances = hasRtIface ? desc.accelerationStructure.instanceMaxNum : 0u;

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
        KITE_CORE_INFO("  Hardware Ray Tracing: {0} (Tier {1}; RayQuery={2}, Pipeline={3}, OMM={4})",
            m_Capabilities.IsRayTracingSupported ? "YES" : "NO",
            m_Capabilities.RayTracingTier,
            m_Capabilities.SupportsRayQuery ? "YES" : "NO",
            m_Capabilities.SupportsRayTracingPipeline ? "YES" : "NO",
            m_Capabilities.SupportsOpacityMicromap ? "YES" : "NO");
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

} // namespace Kite::RHI
