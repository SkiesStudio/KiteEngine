#pragma once

#include <Kite/ImGuiLayer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/ViewRequest.hpp>

namespace Kite {
    // Reserve a separate view key for each live panel. Key zero belongs to the main scene.
    inline uint64_t PreviewShadowKey(const void* panel) {
        return uint64_t(reinterpret_cast<uintptr_t>(panel)) | (1ull << 63);
    }

    inline void ConfigurePreviewShadows(ViewRequest& request, const void* panel, bool physical) {
        if (physical && request.Settings.EnableNaniteTessellation && request.Settings.EnableVirtualShadowMaps) {
            request.ViewInstanceKey = PreviewShadowKey(panel);
            request.Settings.VSMPhysicalPoolBudgetMB = 16;
        }
    }

    inline void RetirePreviewShadows(const void* panel) {
        if (!RenderService::Get().IsInitialized()) return;
        auto release = [key = PreviewShadowKey(panel)] {
            auto& service = RenderService::Get();
            service.RetireView(key);
            service.RetireView(key ^ (uint64_t(RenderViewKind::AssetPreview) << 56));
        };
        if (!ImGuiLayer::ExecuteOnActiveOwnerThread(release)) release();
    }
}
