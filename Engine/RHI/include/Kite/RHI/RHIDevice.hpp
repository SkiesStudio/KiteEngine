#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIStatus.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIDriverPipelineCache.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>

#include <NRI.h>
#include <Extensions/NRIDeviceCreation.h>
#include <Extensions/NRIHelper.h>
#include <Extensions/NRIMeshShader.h>
#include <Extensions/NRIRayTracing.h>
#include <Extensions/NRIStreamer.h>
#include <Extensions/NRISwapChain.h>
#include <Extensions/NRIWrapperVK.h>

#include <filesystem>
#include <memory>
#include <thread>
#include <vector>
#include <functional>

namespace Kite::RHI {

    class RHICommandBuffer;

    struct NRIInterfaces {
        nri::CoreInterface Core = {};
        nri::HelperInterface Helper = {};
        nri::MeshShaderInterface MeshShader = {};
        nri::RayTracingInterface RayTracing = {};
        nri::StreamerInterface Streamer = {};
        nri::SwapChainInterface SwapChain = {};
        nri::WrapperVKInterface WrapperVK = {};
    };

    struct RHICompletionToken {
        uint64_t Epoch = 0;
        uint64_t Value = 0;
        RHIQueueType Queue = RHIQueueType::Graphics;
        explicit operator bool() const { return Epoch && Value; }
        bool operator==(const RHICompletionToken&) const = default;
    };

    struct RHIQueueWaitDesc {
        nri::Fence* Fence = nullptr;
        uint64_t Value = 0;
        nri::StageBits Stages = nri::StageBits::ALL;
    };

    class RHIDevice {
    public:
        KITE_API static RHIDevice& Get();

        RHIDevice() = default;
        KITE_API ~RHIDevice();

        // Prevent copying
        RHIDevice(const RHIDevice&) = delete;
        RHIDevice& operator=(const RHIDevice&) = delete;

        // Initialize RHI Device with preferred backend and fallback chain
        KITE_API bool Init(const RHIDeviceDesc& desc = RHIDeviceDesc());

        // Graceful shutdown
        KITE_API bool Shutdown();

        // Wait for all GPU queue operations to complete
        KITE_API bool WaitIdle(uint32_t timeoutMilliseconds = 2000);
        KITE_API bool WaitForFence(nri::Fence* fence, uint64_t value, uint32_t timeoutMilliseconds = 2000);
        KITE_API bool Submit(const nri::QueueSubmitDesc& desc, nri::Queue* queue = nullptr, RHICompletionToken* completion = nullptr,
                    RHIRecordingLease externalUses = {});
        KITE_API bool SubmitWithWaits(const std::vector<const nri::CommandBuffer*>& commandBuffers,
                             nri::Queue* queue,
                             const std::vector<RHIQueueWaitDesc>& waits,
                             RHICompletionToken* completion = nullptr,
                             RHIRecordingLease externalUses = {});
        KITE_API bool RetainExternalSubmission(RHIRecordingLease uses, RHICompletionToken* completion = nullptr);
        KITE_API nri::Result UploadData(const nri::TextureUploadDesc* textures, uint32_t textureNum,
                        const nri::BufferUploadDesc* buffers, uint32_t bufferNum);
        KITE_API bool WaitForCompletion(RHICompletionToken token, uint32_t timeoutMilliseconds = 2000);
        KITE_API uint64_t PollCompletedSubmissions();
        KITE_API bool IsCompleted(RHICompletionToken token);
        KITE_API uint64_t GetCompletedSubmissionValue(RHIQueueType type = RHIQueueType::Graphics) const;
        uint64_t GetQueueDrainCount() const { return m_QueueDrainCount; }
        KITE_API RHICompletionToken GetLastSubmittedToken(RHIQueueType type = RHIQueueType::Graphics) const;
        KITE_API nri::Fence* GetQueueTimelineFence(RHIQueueType type);
        KITE_API uint64_t GetQueueSubmittedValue(RHIQueueType type) const;
        KITE_API bool ObserveResult(nri::Result result, std::string_view operation, std::string_view resource = {}, bool timedOut = false);
        KITE_API RHIStateSnapshot GetStateSnapshot() const;
        RHIDeviceState GetState() const { return GetStateSnapshot().State; }
        const std::optional<RHIGPUError>& GetFirstError() const { return m_FirstError; }
        bool CanSubmit() const { return IsNativeReady() && m_Resources.IsOwnerThread() && GetState() == RHIDeviceState::Ready; }
        bool CanCreateResources() const { return IsNativeReady() && m_Resources.IsOwnerThread() && (GetState() == RHIDeviceState::Ready || GetState() == RHIDeviceState::SurfaceRebuildRequired); }
        RHIResourceService& GetResources() { return m_Resources; }
        const RHIResourceService& GetResources() const { return m_Resources; }
        uint64_t GetEpoch() const { return m_Resources.GetEpoch(); }
        void SurfaceRebuilt() { if (GetState() == RHIDeviceState::SurfaceRebuildRequired) SetState(RHIDeviceState::Ready); }
        KITE_API void ReleaseNative(std::function<void()> release);

        bool IsInitialized() const { return m_Initialized; }
        bool IsBackendSelected() const { return m_Initialized; }
        bool IsNativeReady() const { return m_Initialized && m_Device && m_GraphicsQueue; }
        bool IsOwnerThread() const { return m_Resources.IsOwnerThread(); }
        KITE_API bool TransferOwnerThread(std::thread::id newOwner);
        void MarkRenderWorkerOwnershipSupported() { if (IsOwnerThread()) m_Capabilities.SupportsRenderWorkerOwnership = true; }
        bool IsContextReady() const { return m_ContextReady; }
        // Set by product composition only after window and entry points are ready.
        void SetContextReady(bool ready) { m_ContextReady = m_Initialized && ready; }
        RHIType GetBackend() const { return m_Capabilities.ActiveBackend; }
        const RHIDeviceCapabilities& GetCapabilities() const { return m_Capabilities; }
        const std::vector<RHIAdapterInfo>& GetAdapters() const { return m_Adapters; }
        bool IsSoftwareAdapter() const { return m_Capabilities.IsSoftwareAdapter; }
        bool IsHeadless() const { return m_Capabilities.IsHeadless; }
        bool IsValidationEnabled() const { return m_Desc.EnableValidation; }

        // Query physical adapters on the machine
        KITE_API static std::vector<RHIAdapterInfo> EnumerateAdapters();
        KITE_API static int32_t FindSoftwareAdapterIndex(RHIType backend = RHIType::None);
        KITE_API static int32_t FindDiscreteAdapterIndex(RHIType backend = RHIType::None);
        KITE_API static bool IsGraphicsAPIValidationAvailable(RHIType backend);
        KITE_API nri::FormatSupportBits GetTextureFormatSupport(nri::Format format) const;

        // Access underlying NRI device and interfaces
        nri::Device* GetNRIDevice() const { return m_Device; }
        KITE_API nri::Queue* GetQueue(RHIQueueType type) const;
        nri::Queue* GetGraphicsQueue() const { return m_GraphicsQueue; }
        nri::Queue* GetComputeQueue() const { return m_ComputeQueue ? m_ComputeQueue : m_GraphicsQueue; }
        nri::Queue* GetCopyQueue() const { return m_CopyQueue ? m_CopyQueue : m_GraphicsQueue; }
        bool HasHardwareComputeQueue() const { return m_ComputeQueue && m_ComputeQueue != m_GraphicsQueue; }
        bool HasHardwareCopyQueue() const { return m_CopyQueue && m_CopyQueue != m_GraphicsQueue; }
        KITE_API RHIQueueType ResolveQueueType(const nri::Queue* queue) const;
        const nri::CoreInterface& GetNRICore() const { return m_NRI.Core; }
        const nri::HelperInterface& GetNRIHelper() const { return m_NRI.Helper; }
        const nri::MeshShaderInterface& GetNRIMeshShader() const { return m_NRI.MeshShader; }
        const nri::RayTracingInterface& GetNRIRayTracing() const { return m_NRI.RayTracing; }
        bool HasRayTracingInterface() const {
            return m_NRI.RayTracing.CreateAccelerationStructure != nullptr &&
                   m_NRI.RayTracing.CreateAccelerationStructureDescriptor != nullptr &&
                   m_NRI.RayTracing.GetAccelerationStructureHandle != nullptr &&
                   m_NRI.RayTracing.CmdBuildBottomLevelAccelerationStructures != nullptr &&
                   m_NRI.RayTracing.CmdBuildTopLevelAccelerationStructures != nullptr;
        }
        const nri::StreamerInterface& GetNRIStreamer() const { return m_NRI.Streamer; }
        const nri::SwapChainInterface& GetNRISwapChain() const { return m_NRI.SwapChain; }
        const nri::WrapperVKInterface& GetNRIWrapperVK() const { return m_NRI.WrapperVK; }

        nri::PipelineCache* GetDriverPipelineCache() const { return m_DriverPipelineCache.GetNative(); }
        const RHIDriverPipelineCacheStats& GetDriverPipelineCacheStats() const { return m_DriverPipelineCache.GetStats(); }
        void MarkDriverPipelineCacheDirty() { m_DriverPipelineCache.MarkDirty(); }
        KITE_API bool SaveDriverPipelineCache(bool force = false);
        KITE_API static std::filesystem::path GetDefaultDriverPipelineCacheDirectory();

        // GPU Crash Breadcrumbs (C29B-12): ring-buffered per-queue marker copy + recovery attribution
        KITE_API uint32_t StampBreadcrumbBegin(const RHICommandBuffer& cmd, std::string_view passName, uint64_t frameIndex = 0);
        KITE_API uint32_t StampBreadcrumbEnd(const RHICommandBuffer& cmd, std::string_view passName, uint64_t frameIndex = 0);
        KITE_API RHIGPUBreadcrumbReport CaptureBreadcrumbReport() const;
        const RHIGPUBreadcrumbReport& GetLastCrashBreadcrumbReport() const { return m_LastCrashBreadcrumbReport; }

    private:
        friend class RHITransientResources;
        static constexpr uint64_t PackState(RHIDeviceState state, uint64_t epoch) {
            return (epoch << 8u) | (static_cast<uint64_t>(state) & 0xffu);
        }
        static constexpr RHIStateSnapshot UnpackState(uint64_t packed) {
            return {static_cast<RHIDeviceState>(packed & 0xffu), packed >> 8u};
        }
        KITE_API void SetState(RHIDeviceState state);
        KITE_API bool TryInitNRI(RHIType backend, const RHIDeviceDesc& desc, const nri::AdapterDesc* adapterDesc);
        KITE_API void PopulateCapabilities();

    private:
        bool m_Initialized = false;
        bool m_ContextReady = false;
        std::atomic<uint64_t> m_StateSnapshot{PackState(RHIDeviceState::Uninitialized, 1)};
        std::optional<RHIGPUError> m_FirstError;
        nri::Fence* m_IdleFence = nullptr;
        uint64_t m_IdleValue = 0;
        bool m_UnresolvedWork = false;
        std::vector<std::function<void()>> m_DeferredCleanup;
        RHIDeviceDesc m_Desc;
        RHIDeviceCapabilities m_Capabilities;
        std::vector<RHIAdapterInfo> m_Adapters;

        nri::Device* m_Device = nullptr;
        nri::Queue* m_GraphicsQueue = nullptr;
        nri::Queue* m_ComputeQueue = nullptr;
        nri::Queue* m_CopyQueue = nullptr;
        NRIInterfaces m_NRI;
        RHIResourceService m_Resources;
        struct PendingSubmission { RHICompletionToken Token; RHIRecordingLease Uses; };
        struct QueueTimelineState {
            nri::Queue* Queue = nullptr;
            nri::Fence* Fence = nullptr;
            uint64_t SubmittedValue = 0;
            uint64_t CompletedValue = 0;
            std::vector<PendingSubmission> PendingSubmissions;
        };
        static constexpr size_t QueueIndex(RHIQueueType type) { return static_cast<size_t>(type); }
        QueueTimelineState m_QueueTimelines[3]{};
        uint64_t m_QueueDrainCount = 0;
        std::vector<RHIRecordingLease> m_AmbiguousSubmissions;
        RHIDriverPipelineCache m_DriverPipelineCache;
        RHIGPUBreadcrumbTracker m_BreadcrumbTracker;
        RHIGPUBreadcrumbReport m_LastCrashBreadcrumbReport{};
    };

    KITE_API uint32_t ConvertNRIFormatToVK(nri::Format format);

}
