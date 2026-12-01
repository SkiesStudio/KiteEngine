#pragma once
#include <Kite/ApplicationUI.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>

namespace Kite {
    class RuntimeRenderContext final : public ApplicationRenderContext {
    public:
        explicit RuntimeRenderContext(const Window& window);
        bool Present(const Window& window) override;
        void RequestNextFrameCapture(FrameCaptureCallback callback) override { m_Presenter.RequestNextFrameCapture(std::move(callback)); }
        void Shutdown() override;
        uint64_t GetPresentCount() const { return m_Presenter.GetPresentCount(); }
    private:
        RHI::RHIPresentationContext m_Presenter;
    };
}
