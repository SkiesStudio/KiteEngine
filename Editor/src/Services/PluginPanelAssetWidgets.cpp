#include "Services/PluginPanelAssetWidgets.hpp"

#include <Kite/AssetDSL.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string_view>

namespace Kite {
namespace {

std::string ToLowerAsciiLocal(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ContainsInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    const std::string h = ToLowerAsciiLocal(haystack);
    const std::string n = ToLowerAsciiLocal(needle);
    return h.find(n) != std::string::npos;
}

const char* AssetKindShortTag(AssetKind kind) noexcept {
    switch (kind) {
        case AssetKind::Material:         return "Material";
        case AssetKind::MaterialInstance: return "MatInst";
        case AssetKind::Mesh:             return "Mesh";
        case AssetKind::Texture:          return "Texture";
        case AssetKind::Prefab:           return "Prefab";
        case AssetKind::Terrain:          return "Terrain";
        case AssetKind::FoliageSpecies:   return "Species";
        case AssetKind::PhysicsMaterial:  return "PhysMat";
        default:                          return nullptr;
    }
}

bool IsKiteAssetCompatibleWithSlot(const std::filesystem::path& path,
                                   const char* label,
                                   AssetKind* outKind = nullptr) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (outKind) *outKind = AssetKind::Unknown;
        return false;
    }
    const AssetKind kind = AssetDSL::PeekAssetKindFromFile(path);
    if (outKind) *outKind = kind;

    const std::string lowLabel = label ? ToLowerAsciiLocal(label) : std::string{};
    if (lowLabel.find("material") != std::string::npos) {
        return kind == AssetKind::Material || kind == AssetKind::MaterialInstance;
    }
    if (lowLabel.find("albedo") != std::string::npos ||
        lowLabel.find("normal") != std::string::npos ||
        lowLabel.find("orm") != std::string::npos ||
        lowLabel.find("tex") != std::string::npos) {
        return kind == AssetKind::Material ||
               kind == AssetKind::MaterialInstance ||
               kind == AssetKind::Texture;
    }
    if (lowLabel.find("mesh") != std::string::npos) {
        return kind == AssetKind::Mesh;
    }
    if (lowLabel.find("species") != std::string::npos) {
        return kind == AssetKind::FoliageSpecies;
    }
    if (lowLabel.find("prefab") != std::string::npos) {
        return kind == AssetKind::Prefab;
    }
    return true;
}

bool MatchesAssetForSlot(const std::filesystem::path& path,
                         const char* extensionFilter,
                         const char* label,
                         AssetKind* outKind = nullptr) {
    if (!MatchesAssetExtensionFilter(path, extensionFilter)) return false;
    const std::string ext = ToLowerAsciiLocal(PathToUtf8(path.extension()));
    if (ext == ".kiteasset") {
        return IsKiteAssetCompatibleWithSlot(path, label, outKind);
    }
    if (outKind) *outKind = AssetKind::Unknown;
    return true;
}

std::string FormatToolPopoverWindowTitle(const char* id) {
    if (!id || id[0] == '\0') return "Tool Panel###ToolPanel";
    std::string_view sv(id);
    std::string friendly;
    if (sv == "TerrainMaterialsPopover") friendly = "8-Layer PBR Material Editor";
    else if (sv == "TerrainLayersPopover") friendly = "Terrain Layers";
    else if (sv == "TerrainSplineCarvePopover") friendly = "Spline & River Carve";
    else if (sv == "TerrainWizardPopover") friendly = "Terrain Grid Wizard";
    else if (sv == "TerrainWorldPopover") friendly = "World, I/O & Erosion";
    else if (sv == "SplineSettingsPopover") friendly = "Spline 2.0 Settings";
    else if (sv == "FoliageVolumePopover") friendly = "Foliage Volume";
    else {
        friendly = std::string(sv);
        constexpr std::string_view kSuffix = "Popover";
        if (friendly.size() > kSuffix.size() &&
            friendly.compare(friendly.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) {
            friendly.resize(friendly.size() - kSuffix.size());
        }
        if (friendly.empty()) friendly = "Tool Panel";
    }
    return friendly + "###ToolPop_" + std::string(sv);
}

void PopulateCompatibleAssetList(const char* label,
                                 const char* extensionFilter,
                                 std::vector<CompatibleAssetEntry>& outEntries) {
    outEntries.clear();
    const std::filesystem::path& assetDir = FileSystem::GetAssetDirectory();
    if (assetDir.empty()) return;

    std::error_code ec;
    if (!std::filesystem::is_directory(assetDir, ec)) return;

    constexpr std::size_t kMaxScanned = 4096u;
    std::size_t scanned = 0u;
    for (std::filesystem::recursive_directory_iterator it(
             assetDir, std::filesystem::directory_options::skip_permission_denied, ec),
             end;
         it != end && !ec && scanned < kMaxScanned;
         it.increment(ec)) {
        if (it->is_directory(ec)) {
            const std::string dirName = ToLowerAsciiLocal(PathToUtf8(it->path().filename()));
            if (dirName == ".cache" || dirName == "intermediate" || dirName == ".git") {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        ++scanned;

        AssetKind kind = AssetKind::Unknown;
        if (!MatchesAssetForSlot(it->path(), extensionFilter, label, &kind)) {
            continue;
        }

        std::string vfsPath;
        if (!FileSystem::MakeAssetReference(it->path(), vfsPath) || vfsPath.empty()) {
            continue;
        }

        CompatibleAssetEntry entry;
        entry.RelativeVfsPath = std::move(vfsPath);
        entry.Filename = PathToUtf8(it->path().filename());
        const std::size_t slash = entry.RelativeVfsPath.find_last_of('/');
        if (slash != std::string::npos) {
            entry.FolderLabel = entry.RelativeVfsPath.substr(0u, slash);
        }
        if (const char* tag = AssetKindShortTag(kind)) {
            entry.KindTag = tag;
        }
        outEntries.push_back(std::move(entry));
    }

    std::sort(outEntries.begin(), outEntries.end(), [](const CompatibleAssetEntry& a, const CompatibleAssetEntry& b) {
        return ToLowerAsciiLocal(a.RelativeVfsPath) < ToLowerAsciiLocal(b.RelativeVfsPath);
    });
}

void CopyCStringSafe(char* dst, std::uint32_t cap, const char* src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::strncpy(dst, src, static_cast<std::size_t>(cap) - 1u);
    dst[cap - 1u] = '\0';
}

} // namespace

bool MatchesAssetExtensionFilter(const std::filesystem::path& path, const char* extensionFilter) {
    if (!extensionFilter || extensionFilter[0] == '\0') return true;
    const std::string ext = ToLowerAsciiLocal(PathToUtf8(path.extension()));
    if (ext.empty()) return false;

    std::string_view filter(extensionFilter);
    std::size_t start = 0u;
    while (start < filter.size()) {
        std::size_t sep = filter.find_first_of(";,", start);
        if (sep == std::string_view::npos) sep = filter.size();
        std::string_view token = filter.substr(start, sep - start);
        while (!token.empty() && (token.front() == ' ' || token.front() == '*')) token.remove_prefix(1u);
        while (!token.empty() && token.back() == ' ') token.remove_suffix(1u);
        if (!token.empty()) {
            const std::string lowerTok = ToLowerAsciiLocal(token);
            if (lowerTok == ".*" || lowerTok == ext) return true;
            if (lowerTok.front() != '.' && ("." + lowerTok) == ext) return true;
        }
        start = sep + 1u;
    }
    return false;
}

void HandleOpenToolPopover(ToolPopoverHostState& state,
                           const ImVec2& anchor,
                           bool hasAnchor,
                           const char* id) {
    if (!id || id[0] == '\0') return;
    if (state.ActivePopoverId == id) {
        state.ActivePopoverId.clear();
        state.JustOpened = false;
        return;
    }
    state.ActivePopoverId = id;
    if (hasAnchor) {
        state.AnchorPos = anchor;
        state.HasAnchor = true;
    }
    state.JustOpened = true;
}

bool HandleBeginToolPopover(ToolPopoverHostState& state, const char* id) {
    if (!id || state.ActivePopoverId != id) return false;

    if (state.JustOpened && state.HasAnchor) {
        ImVec2 pos = state.AnchorPos;
        if (const ImGuiViewport* vp = ImGui::GetMainViewport()) {
            const float minY = vp->WorkPos.y + 40.0f;
            const float maxY = std::max(minY, vp->WorkPos.y + vp->WorkSize.y - 520.0f);
            pos.y = std::clamp(pos.y, minY, maxY);
            const float maxX = std::max(vp->WorkPos.x, vp->WorkPos.x + vp->WorkSize.x - 440.0f);
            pos.x = std::clamp(pos.x, vp->WorkPos.x + 8.0f, maxX);
        }
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        state.JustOpened = false;
    } else if (state.HasAnchor) {
        ImGui::SetNextWindowPos(state.AnchorPos, ImGuiCond_Appearing);
    }

    ImGui::SetNextWindowSizeConstraints(ImVec2(340.0f, 80.0f), ImVec2(480.0f, 640.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::BgElevated);
    ImGui::PushStyleColor(ImGuiCol_TitleBg, EditorTheme::BgPanel);
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, EditorTheme::BgHover);
    ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::BorderStrong);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    const std::string title = FormatToolPopoverWindowTitle(id);
    bool keepOpen = true;
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoSavedSettings;
    const bool visible = ImGui::Begin(title.c_str(), &keepOpen, flags);
    if (!keepOpen || !visible) {
        if (!keepOpen) {
            state.ActivePopoverId.clear();
        }
        ImGui::End();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(4);
        state.ActivePushedStyle = false;
        return false;
    }

    state.ActivePushedStyle = true;
    return true;
}

void HandleEndToolPopover(ToolPopoverHostState& state) {
    ImGui::End();
    if (state.ActivePushedStyle) {
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(4);
        state.ActivePushedStyle = false;
    }
}

bool DrawHostAssetDropPicker(AssetPickerPopupState& pickerState,
                             const char* label,
                             char* pathBuffer,
                             std::uint32_t bufferBytes,
                             const char* extensionFilter) {
    if (!label || !pathBuffer || bufferBytes == 0u) return false;

    bool changed = false;
    ImGui::PushID(label);

    const float frameH = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float itemW = std::max(120.0f, ImGui::CalcItemWidth());
    const float clearW = (pathBuffer[0] != '\0') ? frameH : 0.0f;
    const float pickerW = std::max(72.0f, itemW - (clearW > 0.0f ? (clearW + spacing) : 0.0f));

    const ImVec2 pMin = ImGui::GetCursorScreenPos();
    const ImVec2 pMax(pMin.x + pickerW, pMin.y + frameH);
    const bool pickerClicked = ImGui::InvisibleButton("##PickAssetBtn", ImVec2(pickerW, frameH));
    const bool hovered = ImGui::IsItemHovered();

    bool dropHovered = false;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* peek = ImGui::AcceptDragDropPayload(
                "CONTENT_BROWSER_ITEM", ImGuiDragDropFlags_AcceptPeekOnly)) {
            const char* rawPath = static_cast<const char*>(peek->Data);
            if (rawPath && MatchesAssetForSlot(std::filesystem::path(rawPath), extensionFilter, label)) {
                dropHovered = true;
            }
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
            const char* rawPath = static_cast<const char*>(payload->Data);
            if (rawPath && MatchesAssetForSlot(std::filesystem::path(rawPath), extensionFilter, label)) {
                CopyCStringSafe(pathBuffer, bufferBytes, rawPath);
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 borderCol = dropHovered ? EditorTheme::AccentPrimary
                           : (hovered ? EditorTheme::BorderStrong : EditorTheme::BorderSubtle);
    EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, EditorTheme::BgInput, 3.0f, false, true, &borderCol);

    const float arrowZoneW = 20.0f;
    const float padX = ImGui::GetStyle().FramePadding.x;
    const float textMaxX = std::max(pMin.x + padX + 8.0f, pMax.x - arrowZoneW);
    const float textY = pMin.y + (frameH - ImGui::GetTextLineHeight()) * 0.5f;
    dl->PushClipRect(ImVec2(pMin.x + padX, pMin.y), ImVec2(textMaxX, pMax.y), true);
    if (pathBuffer[0] != '\0') {
        dl->AddText(ImVec2(pMin.x + padX, textY), EditorTheme::ToU32(EditorTheme::TextPrimary), pathBuffer);
    } else {
        dl->AddText(ImVec2(pMin.x + padX, textY), EditorTheme::ToU32(EditorTheme::TextMuted), "Click to pick / drop...");
    }
    dl->PopClipRect();

    const ImVec2 arrowCenter(pMax.x - arrowZoneW * 0.5f, (pMin.y + pMax.y) * 0.5f);
    const ImU32 arrowCol = EditorTheme::ToU32(hovered ? EditorTheme::TextPrimary : EditorTheme::TextSecondary);
    dl->AddTriangleFilled(
        ImVec2(arrowCenter.x - 4.0f, arrowCenter.y - 2.0f),
        ImVec2(arrowCenter.x + 4.0f, arrowCenter.y - 2.0f),
        ImVec2(arrowCenter.x, arrowCenter.y + 3.0f),
        arrowCol);

    if (hovered) {
        ImGui::BeginTooltip();
        if (pathBuffer[0] != '\0') {
            ImGui::TextUnformatted(pathBuffer);
        }
        if (extensionFilter && extensionFilter[0] != '\0') {
            ImGui::TextDisabled("Click to list compatible files (%s) or drag from Content Browser", extensionFilter);
        } else {
            ImGui::TextDisabled("Click to list compatible files or drag from Content Browser");
        }
        ImGui::EndTooltip();
    }

    const ImGuiID popupId = ImGui::GetID("##CompatibleAssetPopup");
    if (pickerClicked) {
        pickerState.ActiveWidgetId = popupId;
        pickerState.SearchBuf[0] = '\0';
        CopyCStringSafe(pickerState.ManualBuf, sizeof(pickerState.ManualBuf), pathBuffer);
        pickerState.FocusSearch = true;
        PopulateCompatibleAssetList(label, extensionFilter, pickerState.Entries);
        ImGui::OpenPopup("##CompatibleAssetPopup");
    }

    if (clearW > 0.0f) {
        ImGui::SameLine(0.0f, spacing);
        if (ImGui::Button("X##ClearAsset", ImVec2(clearW, frameH))) {
            pathBuffer[0] = '\0';
            changed = true;
        }
    }

    ImGui::SameLine(0.0f, spacing);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);

    ImGui::SetNextWindowSizeConstraints(ImVec2(290.0f, 90.0f), ImVec2(420.0f, 340.0f));
    if (ImGui::BeginPopup("##CompatibleAssetPopup")) {
        if (pickerState.FocusSearch) {
            ImGui::SetKeyboardFocusHere();
            pickerState.FocusSearch = false;
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##AssetSearch", "Filter compatible files...",
                                 pickerState.SearchBuf, sizeof(pickerState.SearchBuf));
        ImGui::Separator();

        ImGui::BeginChild("##AssetList", ImVec2(0.0f, 200.0f), false);
        std::size_t shown = 0u;
        for (const auto& entry : pickerState.Entries) {
            if (!ContainsInsensitive(entry.RelativeVfsPath, pickerState.SearchBuf) &&
                !ContainsInsensitive(entry.KindTag, pickerState.SearchBuf)) {
                continue;
            }
            ++shown;
            const bool selected = (entry.RelativeVfsPath == pathBuffer);
            const std::string itemLabel = entry.Filename + "##" + entry.RelativeVfsPath;
            if (ImGui::Selectable(itemLabel.c_str(), selected)) {
                CopyCStringSafe(pathBuffer, bufferBytes, entry.RelativeVfsPath.c_str());
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            if (!entry.FolderLabel.empty() || !entry.KindTag.empty()) {
                ImGui::SameLine();
                if (!entry.KindTag.empty() && !entry.FolderLabel.empty()) {
                    ImGui::TextDisabled("[%s] %s", entry.KindTag.c_str(), entry.FolderLabel.c_str());
                } else if (!entry.KindTag.empty()) {
                    ImGui::TextDisabled("[%s]", entry.KindTag.c_str());
                } else {
                    ImGui::TextDisabled("%s", entry.FolderLabel.c_str());
                }
            }
        }
        if (shown == 0u) {
            ImGui::TextDisabled("No compatible assets found in Content directory.");
        }
        ImGui::EndChild();

        ImGui::Separator();
        ImGui::SetNextItemWidth(-56.0f);
        const bool enterPressed = ImGui::InputTextWithHint(
            "##ManualPath", "Or enter VFS path...", pickerState.ManualBuf, sizeof(pickerState.ManualBuf),
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Apply", ImVec2(48.0f, 0.0f)) || enterPressed) && pickerState.ManualBuf[0] != '\0') {
            CopyCStringSafe(pathBuffer, bufferBytes, pickerState.ManualBuf);
            changed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::PopID();
    return changed;
}

} // namespace Kite
