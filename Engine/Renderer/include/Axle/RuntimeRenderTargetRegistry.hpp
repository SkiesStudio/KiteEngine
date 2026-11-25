#pragma once

#include <Axle/Framebuffer.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace Axle {

    /**
     * Central registry of offscreen render targets addressed by symbolic ID
     * ("SecurityCam") or URI ("rt://SecurityCam").
     *
     * Targets are allocated lazily and automatically reclaimed across RHI
     * DeviceEpoch resets, BeforeDeviceClose callbacks, GL context changes,
     * and explicit Release/PruneUnused calls.
     */
    class RuntimeRenderTargetRegistry {
    public:
        struct NativeTargetPair {
            std::shared_ptr<RHI::RHITexture> Color;
            std::shared_ptr<RHI::RHITexture> Depth;
            uint64_t DeviceEpoch = 0;
            uint32_t Width = 0;
            uint32_t Height = 0;
            RHI::RHITextureFormat ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            RHI::RHITextureFormat DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        };

        static RuntimeRenderTargetRegistry& Get();

        static bool IsRuntimeTargetPath(std::string_view path);
        static std::string NormalizeTargetId(std::string_view raw);
        static std::string MakeTargetPath(std::string_view id);

        NativeTargetPair AcquireNative(
            std::string_view rawId,
            uint32_t width,
            uint32_t height,
            RHI::RHITextureFormat colorFormat = RHI::RHITextureFormat::RGBA8_UNORM,
            bool enableDepth = true,
            RHI::RHITextureFormat depthFormat = RHI::RHITextureFormat::D32_FLOAT);

        std::shared_ptr<RHI::RHITexture> FindNativeColor(std::string_view rawId) const;

        std::shared_ptr<Framebuffer> AcquireGL(std::string_view rawId, uint32_t width, uint32_t height);
        std::shared_ptr<Framebuffer> FindGL(std::string_view rawId) const;
        u32 FindGLColorRendererID(std::string_view rawId, u32* outW = nullptr, u32* outH = nullptr) const;

        void Release(std::string_view rawId);
        void ReleaseAllNative();
        void ReleaseAllGL();
        void ReleaseAll();
        void PruneUnused(const std::unordered_set<std::string>& activeNormalizedIds);

        size_t GetNativeTargetCount() const;
        size_t GetGLTargetCount() const;

    private:
        RuntimeRenderTargetRegistry() = default;
        ~RuntimeRenderTargetRegistry();

        RuntimeRenderTargetRegistry(const RuntimeRenderTargetRegistry&) = delete;
        RuntimeRenderTargetRegistry& operator=(const RuntimeRenderTargetRegistry&) = delete;

        struct NativeEntry {
            NativeTargetPair Targets;
            bool EnableDepth = true;
        };

        struct GLEntry {
            std::shared_ptr<Framebuffer> FBO;
            void* Context = nullptr;
            uint64_t ContextGeneration = 0;
        };

        mutable std::mutex m_Mutex;
        uint64_t m_NativeDeviceEpoch = 0;
        uint64_t m_RegisteredCloseEpoch = 0;
        std::shared_ptr<int> m_Lifetime = std::make_shared<int>(0);
        std::unordered_map<std::string, NativeEntry> m_NativeTargets;
        std::unordered_map<std::string, GLEntry> m_GLTargets;
    };

}
