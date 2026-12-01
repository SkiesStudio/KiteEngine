#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Window.hpp>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cctype>

namespace Kite {

    namespace {
        std::string TrimAscii(std::string_view sv) {
            size_t start = 0;
            while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
                ++start;
            }
            size_t end = sv.size();
            while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
                --end;
            }
            return std::string(sv.substr(start, end - start));
        }
    }

    RuntimeRenderTargetRegistry& RuntimeRenderTargetRegistry::Get() {
        static RuntimeRenderTargetRegistry instance;
        return instance;
    }

    RuntimeRenderTargetRegistry::~RuntimeRenderTargetRegistry() {
        ReleaseAll();
        m_Lifetime.reset();
    }

    bool RuntimeRenderTargetRegistry::IsRuntimeTargetPath(std::string_view path) {
        const std::string trimmed = TrimAscii(path);
        return trimmed.size() > 5 && trimmed.rfind("rt://", 0) == 0;
    }

    std::string RuntimeRenderTargetRegistry::NormalizeTargetId(std::string_view raw) {
        std::string trimmed = TrimAscii(raw);
        if (trimmed.rfind("rt://", 0) == 0) {
            trimmed = TrimAscii(std::string_view(trimmed).substr(5));
        }
        return trimmed;
    }

    std::string RuntimeRenderTargetRegistry::MakeTargetPath(std::string_view id) {
        const std::string norm = NormalizeTargetId(id);
        return norm.empty() ? std::string{} : ("rt://" + norm);
    }

    RuntimeRenderTargetRegistry::NativeTargetPair RuntimeRenderTargetRegistry::AcquireNative(
        std::string_view rawId,
        uint32_t width,
        uint32_t height,
        RHI::RHITextureFormat colorFormat,
        bool enableDepth,
        RHI::RHITextureFormat depthFormat) {
        const std::string id = NormalizeTargetId(rawId);
        if (id.empty() || width == 0 || height == 0) return {};

        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady() || !device.CanCreateResources()) return {};
        const uint64_t currentEpoch = device.GetEpoch();

        bool registerCloseHook = false;
        {
            std::lock_guard lock(m_Mutex);
            if (m_NativeDeviceEpoch != currentEpoch) {
                m_NativeTargets.clear();
                m_NativeDeviceEpoch = currentEpoch;
            }
            if (m_RegisteredCloseEpoch != currentEpoch) {
                m_RegisteredCloseEpoch = currentEpoch;
                registerCloseHook = true;
            }
        }

        if (registerCloseHook) {
            std::weak_ptr<int> alive = m_Lifetime;
            device.GetResources().BeforeDeviceClose([this, alive] {
                if (alive.lock()) ReleaseAllNative();
            });
        }

        {
            std::lock_guard lock(m_Mutex);
            const auto it = m_NativeTargets.find(id);
            if (it != m_NativeTargets.end()) {
                const auto& e = it->second;
                const bool colorOk = e.Targets.Color && e.Targets.Color->IsValid() &&
                    e.Targets.Color->GetHandle().Epoch == currentEpoch;
                const bool depthOk = !enableDepth || (e.Targets.Depth && e.Targets.Depth->IsValid() &&
                    e.Targets.Depth->GetHandle().Epoch == currentEpoch);
                if (e.Targets.DeviceEpoch == currentEpoch &&
                    e.Targets.Width == width &&
                    e.Targets.Height == height &&
                    e.Targets.ColorFormat == colorFormat &&
                    e.EnableDepth == enableDepth &&
                    (!enableDepth || e.Targets.DepthFormat == depthFormat) &&
                    colorOk && depthOk) {
                    return e.Targets;
                }
            }
        }

        RHI::RHITextureDesc colorDesc = RHI::RHITextureDesc::RenderTarget2D(
            width, height, colorFormat, "RuntimeRT_" + id + "_Color");
        colorDesc.Usage = RHI::RHITextureUsage::ShaderResource |
            RHI::RHITextureUsage::ColorAttachment |
            RHI::RHITextureUsage::CopySource |
            RHI::RHITextureUsage::CopyDest;
        auto color = std::make_shared<RHI::RHITexture>();
        if (!color->Init(colorDesc)) return {};

        std::shared_ptr<RHI::RHITexture> depth;
        if (enableDepth) {
            RHI::RHITextureDesc depthDesc = RHI::RHITextureDesc::DepthStencil2D(
                width, height, depthFormat, "RuntimeRT_" + id + "_Depth");
            depthDesc.Usage = RHI::RHITextureUsage::DepthStencil | RHI::RHITextureUsage::ShaderResource;
            depth = std::make_shared<RHI::RHITexture>();
            if (!depth->Init(depthDesc)) return {};
        }

        NativeTargetPair pair;
        pair.Color = std::move(color);
        pair.Depth = std::move(depth);
        pair.DeviceEpoch = currentEpoch;
        pair.Width = width;
        pair.Height = height;
        pair.ColorFormat = colorFormat;
        pair.DepthFormat = depthFormat;

        std::lock_guard lock(m_Mutex);
        if (m_NativeDeviceEpoch != currentEpoch) return {};
        m_NativeTargets[id] = NativeEntry{ pair, enableDepth };
        return pair;
    }

    std::shared_ptr<RHI::RHITexture> RuntimeRenderTargetRegistry::FindNativeColor(std::string_view rawId) const {
        const std::string id = NormalizeTargetId(rawId);
        if (id.empty()) return {};
        const auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) return {};
        const uint64_t currentEpoch = device.GetEpoch();

        std::lock_guard lock(m_Mutex);
        if (m_NativeDeviceEpoch != currentEpoch) return {};
        const auto it = m_NativeTargets.find(id);
        if (it == m_NativeTargets.end()) return {};
        const auto& color = it->second.Targets.Color;
        if (!color || !color->IsValid() || color->GetHandle().Epoch != currentEpoch) return {};
        return color;
    }

    std::shared_ptr<Framebuffer> RuntimeRenderTargetRegistry::AcquireGL(
        std::string_view rawId, uint32_t width, uint32_t height) {
        const std::string id = NormalizeTargetId(rawId);
        if (id.empty() || width == 0 || height == 0 || !Window::HasActiveContext()) return {};
        void* ctx = glfwGetCurrentContext();
        const uint64_t gen = Window::GetContextGeneration();
        if (!ctx) return {};

        std::lock_guard lock(m_Mutex);
        auto it = m_GLTargets.find(id);
        if (it != m_GLTargets.end()) {
            auto& entry = it->second;
            if (entry.Context == ctx && entry.ContextGeneration == gen && entry.FBO) {
                if (entry.FBO->GetWidth() != width || entry.FBO->GetHeight() != height) {
                    entry.FBO->Resize(width, height);
                }
                return entry.FBO;
            }
            m_GLTargets.erase(it);
        }

        FramebufferSpecification spec;
        spec.Width = width;
        spec.Height = height;
        spec.Samples = 1;
        spec.SwapChainTarget = false;
        auto fbo = Framebuffer::Create(spec);
        if (!fbo || fbo->GetColorAttachmentRendererID() == 0) return {};
        m_GLTargets.emplace(id, GLEntry{ fbo, ctx, gen });
        return fbo;
    }

    std::shared_ptr<Framebuffer> RuntimeRenderTargetRegistry::FindGL(std::string_view rawId) const {
        const std::string id = NormalizeTargetId(rawId);
        if (id.empty() || !Window::HasActiveContext()) return {};
        void* ctx = glfwGetCurrentContext();
        const uint64_t gen = Window::GetContextGeneration();
        if (!ctx) return {};

        std::lock_guard lock(m_Mutex);
        const auto it = m_GLTargets.find(id);
        if (it == m_GLTargets.end()) return {};
        if (it->second.Context != ctx || it->second.ContextGeneration != gen) return {};
        return it->second.FBO;
    }

    u32 RuntimeRenderTargetRegistry::FindGLColorRendererID(
        std::string_view rawId, u32* outW, u32* outH) const {
        const auto fbo = FindGL(rawId);
        if (!fbo) return 0;
        if (outW) *outW = fbo->GetWidth();
        if (outH) *outH = fbo->GetHeight();
        return fbo->GetColorAttachmentRendererID();
    }

    void RuntimeRenderTargetRegistry::Release(std::string_view rawId) {
        const std::string id = NormalizeTargetId(rawId);
        if (id.empty()) return;
        std::lock_guard lock(m_Mutex);
        m_NativeTargets.erase(id);
        m_GLTargets.erase(id);
    }

    void RuntimeRenderTargetRegistry::ReleaseAllNative() {
        std::lock_guard lock(m_Mutex);
        m_NativeTargets.clear();
        m_NativeDeviceEpoch = 0;
        m_RegisteredCloseEpoch = 0;
    }

    void RuntimeRenderTargetRegistry::ReleaseAllGL() {
        std::lock_guard lock(m_Mutex);
        m_GLTargets.clear();
    }

    void RuntimeRenderTargetRegistry::ReleaseAll() {
        std::lock_guard lock(m_Mutex);
        m_NativeTargets.clear();
        m_GLTargets.clear();
        m_NativeDeviceEpoch = 0;
        m_RegisteredCloseEpoch = 0;
    }

    void RuntimeRenderTargetRegistry::PruneUnused(const std::unordered_set<std::string>& activeNormalizedIds) {
        std::lock_guard lock(m_Mutex);
        std::erase_if(m_NativeTargets, [&](const auto& kv) {
            return activeNormalizedIds.find(kv.first) == activeNormalizedIds.end();
        });
        std::erase_if(m_GLTargets, [&](const auto& kv) {
            return activeNormalizedIds.find(kv.first) == activeNormalizedIds.end();
        });
    }

    size_t RuntimeRenderTargetRegistry::GetNativeTargetCount() const {
        std::lock_guard lock(m_Mutex);
        return m_NativeTargets.size();
    }

    size_t RuntimeRenderTargetRegistry::GetGLTargetCount() const {
        std::lock_guard lock(m_Mutex);
        return m_GLTargets.size();
    }

}
