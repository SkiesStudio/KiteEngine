#pragma once

#include <Kite/RHI/RHIResource.hpp>
#include <imgui.h>
#include <functional>
#include <memory>
#include <vector>

namespace Kite {

    // Thread-safe deep copy of Dear ImGui draw data recorded on the Main Thread
    // and executed on the dedicated RenderWorker thread without touching live
    // ImGui context or ImGuiPlatformIO::Textures storage.
    struct ImGuiDrawDataSnapshot {
        ImDrawData DrawData{};
        std::vector<ImDrawList*> ClonedLists;
        std::vector<RHI::RHIResourceLease> PendingPins;
        RHI::RHIRecordingLease PinnedUses;
        std::vector<std::function<void()>> DeferredReleases;

        ImGuiDrawDataSnapshot() = default;
        ~ImGuiDrawDataSnapshot();

        ImGuiDrawDataSnapshot(const ImGuiDrawDataSnapshot&) = delete;
        ImGuiDrawDataSnapshot& operator=(const ImGuiDrawDataSnapshot&) = delete;

        ImGuiDrawDataSnapshot(ImGuiDrawDataSnapshot&& other) noexcept;
        ImGuiDrawDataSnapshot& operator=(ImGuiDrawDataSnapshot&& other) noexcept;

        void Capture(const ImDrawData& source,
                     std::vector<RHI::RHIResourceLease> pendingPins = {},
                     RHI::RHIRecordingLease pinnedUses = {},
                     std::vector<std::function<void()>> deferredReleases = {});
        void Clear() noexcept;

        bool IsValid() const noexcept { return DrawData.Valid; }
        const ImDrawData* GetDrawData() const noexcept { return DrawData.Valid ? &DrawData : nullptr; }
        ImDrawData* GetDrawData() noexcept { return DrawData.Valid ? &DrawData : nullptr; }
    };

} // namespace Kite
