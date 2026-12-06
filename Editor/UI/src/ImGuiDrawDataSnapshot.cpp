#include <Kite/ImGuiDrawDataSnapshot.hpp>
#include <cstring>
#include <utility>

namespace Kite {

    ImGuiDrawDataSnapshot::~ImGuiDrawDataSnapshot() {
        Clear();
    }

    ImGuiDrawDataSnapshot::ImGuiDrawDataSnapshot(ImGuiDrawDataSnapshot&& other) noexcept {
        *this = std::move(other);
    }

    ImGuiDrawDataSnapshot& ImGuiDrawDataSnapshot::operator=(ImGuiDrawDataSnapshot&& other) noexcept {
        if (this == &other) return *this;
        Clear();
        DrawData = other.DrawData;
        DrawData.CmdLists.Data = nullptr;
        DrawData.CmdLists.Size = 0;
        DrawData.CmdLists.Capacity = 0;
        DrawData.CmdLists.swap(other.DrawData.CmdLists);
        ClonedLists = std::move(other.ClonedLists);
        PendingPins = std::move(other.PendingPins);
        PinnedUses = std::move(other.PinnedUses);
        DeferredReleases = std::move(other.DeferredReleases);
        other.DrawData.Clear();
        return *this;
    }

    void ImGuiDrawDataSnapshot::Clear() noexcept {
        DrawData.Clear();
        for (ImDrawList* list : ClonedLists) {
            IM_DELETE(list);
        }
        ClonedLists.clear();
        PendingPins.clear();
        PinnedUses.Reset();
        for (auto& release : DeferredReleases) {
            if (release) {
                release();
            }
        }
        DeferredReleases.clear();
    }

    void ImGuiDrawDataSnapshot::Capture(const ImDrawData& source,
                                        std::vector<RHI::RHIResourceLease> pendingPins,
                                        RHI::RHIRecordingLease pinnedUses,
                                        std::vector<std::function<void()>> deferredReleases) {
        Clear();
        PendingPins = std::move(pendingPins);
        PinnedUses = std::move(pinnedUses);
        DeferredReleases = std::move(deferredReleases);

        if (!source.Valid) {
            return;
        }

        DrawData.Valid = source.Valid;
        DrawData.FrameCount = source.FrameCount;
        DrawData.TotalIdxCount = source.TotalIdxCount;
        DrawData.TotalVtxCount = source.TotalVtxCount;
        DrawData.DisplayPos = source.DisplayPos;
        DrawData.DisplaySize = source.DisplaySize;
        DrawData.FramebufferScale = source.FramebufferScale;
        DrawData.OwnerViewport = source.OwnerViewport;
        // Textures are updated before Capture(); worker backends must never read live ImTextureData*.
        DrawData.Textures = nullptr;

        ClonedLists.reserve(static_cast<size_t>(source.CmdLists.Size));
        for (int i = 0; i < source.CmdLists.Size; ++i) {
            const ImDrawList* src = source.CmdLists[i];
            if (!src) continue;

            ImDrawList* dst = IM_NEW(ImDrawList)(nullptr);
            dst->Flags = src->Flags;
            dst->_OwnerName = nullptr;

            dst->CmdBuffer.resize(src->CmdBuffer.Size);
            if (src->CmdBuffer.Size > 0) {
                std::memcpy(dst->CmdBuffer.Data, src->CmdBuffer.Data,
                            static_cast<size_t>(src->CmdBuffer.Size) * sizeof(ImDrawCmd));
                if (src->_CallbacksDataBuf.Size > 0) {
                    dst->_CallbacksDataBuf.resize(src->_CallbacksDataBuf.Size);
                    std::memcpy(dst->_CallbacksDataBuf.Data, src->_CallbacksDataBuf.Data,
                                static_cast<size_t>(src->_CallbacksDataBuf.Size));
                }
                for (int c = 0; c < dst->CmdBuffer.Size; ++c) {
                    ImDrawCmd& dstCmd = dst->CmdBuffer[c];
                    const ImDrawCmd& srcCmd = src->CmdBuffer[c];
                    dstCmd.TexRef = ImTextureRef(srcCmd.GetTexID());
                    if (srcCmd.UserCallback != nullptr &&
                        srcCmd.UserCallbackData != nullptr &&
                        srcCmd.UserCallbackDataOffset >= 0 &&
                        srcCmd.UserCallbackDataOffset + srcCmd.UserCallbackDataSize <= dst->_CallbacksDataBuf.Size) {
                        dstCmd.UserCallbackData = dst->_CallbacksDataBuf.Data + srcCmd.UserCallbackDataOffset;
                    }
                }
            }

            dst->IdxBuffer.resize(src->IdxBuffer.Size);
            if (src->IdxBuffer.Size > 0) {
                std::memcpy(dst->IdxBuffer.Data, src->IdxBuffer.Data,
                            static_cast<size_t>(src->IdxBuffer.Size) * sizeof(ImDrawIdx));
            }

            dst->VtxBuffer.resize(src->VtxBuffer.Size);
            if (src->VtxBuffer.Size > 0) {
                std::memcpy(dst->VtxBuffer.Data, src->VtxBuffer.Data,
                            static_cast<size_t>(src->VtxBuffer.Size) * sizeof(ImDrawVert));
            }

            ClonedLists.push_back(dst);
            DrawData.CmdLists.push_back(dst);
        }
#ifndef IMGUI_DISABLE_OBSOLETE_FUNCTIONS
        DrawData.CmdListsCount = DrawData.CmdLists.Size;
#endif
    }

} // namespace Kite
