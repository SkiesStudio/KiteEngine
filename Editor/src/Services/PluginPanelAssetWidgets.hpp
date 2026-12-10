#pragma once

#include <imgui.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Kite {

struct ToolPopoverHostState {
    std::string ActivePopoverId;
    ImVec2 AnchorPos{0.0f, 0.0f};
    bool HasAnchor = false;
    bool JustOpened = false;
    bool ActivePushedStyle = false;
};

struct CompatibleAssetEntry {
    std::string RelativeVfsPath;
    std::string Filename;
    std::string FolderLabel;
    std::string KindTag;
};

struct AssetPickerPopupState {
    ImGuiID ActiveWidgetId = 0u;
    bool FocusSearch = false;
    char SearchBuf[128]{};
    char ManualBuf[512]{};
    std::vector<CompatibleAssetEntry> Entries;
};

bool MatchesAssetExtensionFilter(const std::filesystem::path& path, const char* extensionFilter);

void HandleOpenToolPopover(ToolPopoverHostState& state,
                           const ImVec2& anchor,
                           bool hasAnchor,
                           const char* id);

bool HandleBeginToolPopover(ToolPopoverHostState& state, const char* id);

void HandleEndToolPopover(ToolPopoverHostState& state);

bool DrawHostAssetDropPicker(AssetPickerPopupState& pickerState,
                             const char* label,
                             char* pathBuffer,
                             std::uint32_t bufferBytes,
                             const char* extensionFilter);

} // namespace Kite
