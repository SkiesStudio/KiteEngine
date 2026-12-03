#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHISwapChain.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace Kite::RHI {
    class RHICommandBuffer;
    enum class RHIPresentOutcome { Presented, Skipped, RebuildRequired, Failed };
    // Application composition owns this object. UI and views only record through
    // callbacks; they never acquire, submit, or present the window themselves.
    class RHIPresentationContext {
    public:
        using Recorder = std::function<bool(RHICommandBuffer&, nri::Format)>;
        using FrameCaptureCallback = std::function<void(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba8)>;
        KITE_API RHIPresentationContext();
        KITE_API ~RHIPresentationContext();
        KITE_API bool Init(GLFWwindow* window, const RHISwapChainDesc& desc = {});
        KITE_API bool Shutdown();
        KITE_API void RequestNextFrameCapture(FrameCaptureCallback callback);
        KITE_API RHIPresentOutcome RenderFrame(uint32_t width, uint32_t height, bool vsync,
            const Recorder& prepare = {}, const Recorder& draw = {}, nri::Texture* blitSource = nullptr);
        KITE_API uint64_t GetPresentCount() const;
        KITE_API bool IsVSync() const;
        KITE_API static const char* GetBlitShaderSource();
    private:
        struct Storage;
        std::unique_ptr<Storage> m_Storage;
    };
}
