#include "PluginEditorServices.hpp"
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/JobSystem.hpp>
#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <thread>

namespace Kite {
namespace {
using Registry = PluginRuntime::RegistrationRegistry;

template<class F>
bool Checked(F&& fn) noexcept {
    try {
        return fn();
    } catch (...) {
        return false;
    }
}

struct Inspector {
    std::shared_ptr<void> Code;
    std::uint64_t Owner = 0;
    std::string Type;
    SDK::InspectorDraw Draw = nullptr;
    void* User = nullptr;
    bool Active = true;
};

std::string ToLowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool MatchesExtensionFilter(const std::filesystem::path& path, const char* extensionFilter) {
    if (!extensionFilter || extensionFilter[0] == '\0') return true;
    const std::string ext = ToLowerAscii(path.extension().string());
    if (ext.empty()) return false;

    std::string_view filter(extensionFilter);
    std::size_t start = 0;
    while (start < filter.size()) {
        std::size_t sep = filter.find_first_of(";,", start);
        if (sep == std::string_view::npos) sep = filter.size();
        std::string_view token = filter.substr(start, sep - start);
        while (!token.empty() && (token.front() == ' ' || token.front() == '*')) token.remove_prefix(1);
        while (!token.empty() && token.back() == ' ') token.remove_suffix(1);
        if (!token.empty()) {
            const std::string lowerTok = ToLowerAscii(token);
            if (lowerTok == ".*" || lowerTok == ext) return true;
            if (lowerTok.front() != '.' && ("." + lowerTok) == ext) return true;
        }
        start = sep + 1;
    }
    return false;
}

ImVec4 ToneToColor(SDK::EditorPanelTone tone) {
    switch (tone) {
        case SDK::EditorPanelTone::Muted:   return EditorTheme::TextMuted;
        case SDK::EditorPanelTone::Accent:  return EditorTheme::AccentPrimaryHover;
        case SDK::EditorPanelTone::Success: return EditorTheme::PlayGreen;
        case SDK::EditorPanelTone::Warning: return EditorTheme::WarningAmber;
        case SDK::EditorPanelTone::Error:   return EditorTheme::ErrorRed;
        case SDK::EditorPanelTone::Default:
        default:                            return EditorTheme::TextPrimary;
    }
}

bool DrawVectorIconPrimitives(ImDrawList* dl,
                              ImVec2 center,
                              float size,
                              const SDK::EditorIconPrimitivePOD* ops,
                              std::uint32_t opCount,
                              ImU32 col) {
    if (!dl || !ops || opCount == 0u) return false;
    const std::uint32_t clampedCount = std::min<std::uint32_t>(opCount, 64u);
    const float h = size * 0.5f;
    auto pt = [&](float nx, float ny) -> ImVec2 {
        return ImVec2(center.x + nx * h, center.y + ny * h);
    };
    auto finiteN = [](const float* vals, std::size_t n) -> bool {
        for (std::size_t i = 0u; i < n; ++i) {
            if (!std::isfinite(vals[i])) return false;
        }
        return true;
    };

    bool anyDrawn = false;
    for (std::uint32_t i = 0u; i < clampedCount; ++i) {
        const auto& op = ops[i];
        const float thickness = std::isfinite(op.Thickness) ? std::clamp(op.Thickness, 0.5f, 6.0f) : 1.6f;
        const float rounding = std::isfinite(op.Rounding) ? std::clamp(op.Rounding, 0.0f, 12.0f) : 0.0f;
        switch (op.Kind) {
            case SDK::EditorIconPrimitiveKind::Line:
                if (finiteN(op.P, 4u)) {
                    dl->AddLine(pt(op.P[0], op.P[1]), pt(op.P[2], op.P[3]), col, thickness);
                    anyDrawn = true;
                }
                break;
            case SDK::EditorIconPrimitiveKind::Rect:
                if (finiteN(op.P, 4u)) {
                    dl->AddRect(pt(op.P[0], op.P[1]), pt(op.P[2], op.P[3]), col, rounding, 0, thickness);
                    anyDrawn = true;
                }
                break;
            case SDK::EditorIconPrimitiveKind::RectFilled:
                if (finiteN(op.P, 4u)) {
                    dl->AddRectFilled(pt(op.P[0], op.P[1]), pt(op.P[2], op.P[3]), col, rounding);
                    anyDrawn = true;
                }
                break;
            case SDK::EditorIconPrimitiveKind::Circle:
                if (finiteN(op.P, 3u) && op.P[2] > 0.0f) {
                    dl->AddCircle(pt(op.P[0], op.P[1]), op.P[2] * h, col, 16, thickness);
                    anyDrawn = true;
                }
                break;
            case SDK::EditorIconPrimitiveKind::CircleFilled:
                if (finiteN(op.P, 3u) && op.P[2] > 0.0f) {
                    dl->AddCircleFilled(pt(op.P[0], op.P[1]), op.P[2] * h, col, 16);
                    anyDrawn = true;
                }
                break;
            case SDK::EditorIconPrimitiveKind::TriangleFilled:
                if (finiteN(op.P, 6u)) {
                    dl->AddTriangleFilled(pt(op.P[0], op.P[1]), pt(op.P[2], op.P[3]), pt(op.P[4], op.P[5]), col);
                    anyDrawn = true;
                }
                break;
            case SDK::EditorIconPrimitiveKind::QuadFilled:
                if (finiteN(op.P, 8u)) {
                    dl->AddQuadFilled(pt(op.P[0], op.P[1]), pt(op.P[2], op.P[3]),
                                      pt(op.P[4], op.P[5]), pt(op.P[6], op.P[7]), col);
                    anyDrawn = true;
                }
                break;
            default:
                break;
        }
    }
    return anyDrawn;
}

} // namespace

struct PluginEditorServices::State : std::enable_shared_from_this<State> {
    std::shared_ptr<Registry::State> RegistryState;
    std::map<std::string, std::shared_ptr<Inspector>> Inspectors;
    PluginSceneHostCallbacks SceneHostCallbacks{};
    std::thread::id Thread = std::this_thread::get_id();
    bool Alive = false;
    bool Changed = false;
    std::uint64_t DrawingOwner = 0;
    ImVec2 LastPopoverAnchor{0.0f, 0.0f};
    bool HasPopoverAnchor = false;
    bool ActivePopoverPushedStyle = false;
    bool Access() const {
        return Thread == std::this_thread::get_id() && JobSystem::GetActiveTaskDepth() == 0 && Alive && ImGui::GetCurrentContext();
    }
    bool CanDraw() const {
        return Access() && DrawingOwner != 0u && Registry::OwnerIsActive(RegistryState, DrawingOwner);
    }
};

PluginEditorServices::PluginEditorServices(PluginServiceSession& runtime, Registry& registry)
    : m_Runtime(runtime), m_State(std::make_shared<State>()) {
    m_State->RegistryState = registry.GetState();
}

PluginEditorServices::~PluginEditorServices() { Stop(); }

void PluginEditorServices::SetSceneHostCallbacks(PluginSceneHostCallbacks callbacks) {
    if (!m_State || m_State->Thread != std::this_thread::get_id()) return;
    m_State->SceneHostCallbacks = std::move(callbacks);
}

bool PluginEditorServices::Bind(std::string& error) {
    if (m_State->Alive || m_State->Thread != std::this_thread::get_id() || !ImGui::GetCurrentContext()) {
        error = "Editor services require the host GUI context and owner thread";
        return false;
    }
    if (!m_Runtime.Services().SdkFingerprint ||
        std::strcmp(m_Runtime.Services().SdkFingerprint, KiteEditorHost_SdkFingerprint()) != 0) {
        error = "Editor host SDK does not match the Runtime host";
        return false;
    }

    SDK::EditorServices api{};
    api.StructSize = sizeof(api);
    api.Version = SDK::Version;
    api.User = m_State.get();
    api.Context = [](void* user) -> const void* {
        const auto* state = static_cast<State*>(user);
        return state->Access() ? ImGui::GetCurrentContext() : nullptr;
    };
    api.RegisterInspector = [](void* user, std::uint64_t owner, const char* type, SDK::InspectorDraw draw, void* context) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state->Access() || !type || !draw || !Registry::OwnerIsActive(state->RegistryState, owner) ||
                state->Inspectors.contains(type)) {
                return false;
            }
            const auto id = Registry::PluginIdFor(state->RegistryState, owner);
            if (id.empty() || !std::string(type).starts_with(id + "/")) return false;
            auto inspector = std::make_shared<Inspector>();
            inspector->Code = Registry::LeaseFor(state->RegistryState, owner);
            if (!inspector->Code) return false;
            inspector->Owner = owner;
            inspector->Type = type;
            inspector->Draw = draw;
            inspector->User = context;
            struct Token {
                std::weak_ptr<State> State;
                std::shared_ptr<Inspector> Entry;
            };
            auto token = std::make_unique<Token>(Token{state->weak_from_this(), inspector});
            if (!Registry::RegisterFor(state->RegistryState, owner, ("kite.native.inspector/" + inspector->Type).c_str(),
                                       token.get(), [](void* resource) {
                std::unique_ptr<Token> token(static_cast<Token*>(resource));
                token->Entry->Active = false;
                if (auto state = token->State.lock()) {
                    const auto entry = state->Inspectors.find(token->Entry->Type);
                    if (entry != state->Inspectors.end() && entry->second == token->Entry) {
                        state->Inspectors.erase(entry);
                    }
                }
            })) {
                return false;
            }
            token.release();
            state->Inspectors.emplace(inspector->Type, inspector);
            return true;
        });
    };
    api.Text = [](void* user, const char* text) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state->CanDraw() && text) ImGui::TextUnformatted(text);
            return true;
        });
    };
    api.DragFloat = [](void* user, const char* label, float* value, float speed) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state->CanDraw() || !label || !value) return false;
            const bool changed = ImGui::DragFloat(label, value, speed);
            state->Changed |= changed;
            return changed;
        });
    };
    api.Button = [](void* user, const char* label) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state->CanDraw() || !label) return false;
            const bool changed = ImGui::Button(label);
            state->Changed |= changed;
            return changed;
        });
    };

    m_State->Alive = true;
    if (!KiteEditorHost_BindV1(&api)) {
        m_State->Alive = false;
        error = "Could not bind canonical Editor services";
        return false;
    }

    EditorViewportToolHostCallbacks toolHost{};
    toolHost.User = m_State.get();
    toolHost.CanDraw = [](void* user) -> bool {
        const auto* state = static_cast<State*>(user);
        return state && state->CanDraw();
    };
    toolHost.DragVec3 = [](void* user, const char* label, float* values3, float speed) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !values3) return false;
            const bool changed = ImGui::DragFloat3(label, values3, speed);
            state->Changed |= changed;
            return changed;
        });
    };
    toolHost.SliderFloat = [](void* user, const char* label, float* value, float minValue, float maxValue) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            const bool changed = ImGui::SliderFloat(label, value, minValue, maxValue);
            state->Changed |= changed;
            return changed;
        });
    };
    toolHost.Checkbox = [](void* user, const char* label, std::uint8_t* value) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            bool checked = (*value != 0u);
            const bool changed = ImGui::Checkbox(label, &checked);
            if (changed) {
                *value = checked ? 1u : 0u;
                state->Changed = true;
            }
            return changed;
        });
    };
    toolHost.Combo = [](void* user, const char* label, std::int32_t* currentItem, const char* const* items, std::uint32_t itemCount) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !currentItem || (!items && itemCount) || itemCount == 0u) return false;
            const bool changed = ImGui::Combo(label, currentItem, items, static_cast<int>(itemCount));
            state->Changed |= changed;
            return changed;
        });
    };
    toolHost.AssetPicker = [](void* user, const char* label, char* pathBuffer, std::uint32_t bufferBytes, const char* extensionFilter) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !pathBuffer || bufferBytes == 0u) return false;
            bool changed = ImGui::InputText(label, pathBuffer, static_cast<std::size_t>(bufferBytes));
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* rawPath = static_cast<const char*>(payload->Data);
                    if (rawPath && MatchesExtensionFilter(std::filesystem::path(rawPath), extensionFilter)) {
                        std::strncpy(pathBuffer, rawPath, static_cast<std::size_t>(bufferBytes) - 1u);
                        pathBuffer[bufferBytes - 1u] = '\0';
                        changed = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (extensionFilter && extensionFilter[0] != '\0' && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Drop asset from Content Browser (%s)", extensionFilter);
            }
            state->Changed |= changed;
            return changed;
        });
    };

    EditorPanelHostCallbacks panelHost{};
    panelHost.User = m_State.get();
    panelHost.CanDraw = [](void* user) -> bool {
        const auto* state = static_cast<State*>(user);
        return state && state->CanDraw();
    };
    panelHost.BeginPanelDrawScope = [](void* user, std::uint64_t owner) {
        auto* state = static_cast<State*>(user);
        if (state && state->Access()) {
            state->DrawingOwner = owner;
        }
    };
    panelHost.EndPanelDrawScope = [](void* user) {
        auto* state = static_cast<State*>(user);
        if (state) {
            state->DrawingOwner = 0;
        }
    };
    panelHost.SelectEntity = [](void* user, std::uint64_t sceneId, std::uint64_t entityUUID) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->Access() || !state->SceneHostCallbacks.SelectEntity) return false;
            return state->SceneHostCallbacks.SelectEntity(sceneId, entityUUID);
        });
    };
    panelHost.CreateEntityWithComponent = [](void* user,
                                             std::uint64_t owner,
                                             std::uint64_t sceneId,
                                             const char* displayName,
                                             const char* typeId,
                                             std::uint64_t* outEntityUUID) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->Access() || !state->SceneHostCallbacks.CreateEntityWithComponent) return false;
            return state->SceneHostCallbacks.CreateEntityWithComponent(owner, sceneId, displayName, typeId, outEntityUUID);
        });
    };
    panelHost.SectionHeader = [](void* user, const char* label, bool defaultOpen) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label) return false;
            const ImGuiTreeNodeFlags flags = defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0;
            return ImGui::CollapsingHeader(label, flags);
        });
    };
    panelHost.Separator = [](void* user) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::Separator();
            return true;
        });
    };
    panelHost.SameLine = [](void* user, float spacing) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::SameLine(0.0f, spacing);
            return true;
        });
    };
    panelHost.Spacing = [](void* user) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::Spacing();
            return true;
        });
    };
    panelHost.BeginDisabled = [](void* user, bool disabled) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::BeginDisabled(disabled);
            return true;
        });
    };
    panelHost.EndDisabled = [](void* user) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::EndDisabled();
            return true;
        });
    };
    panelHost.BeginTabBar = [](void* user, const char* id) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !id) return false;
            return ImGui::BeginTabBar(id, ImGuiTabBarFlags_FittingPolicyResizeDown);
        });
    };
    panelHost.BeginTabItem = [](void* user, const char* label) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label) return false;
            return ImGui::BeginTabItem(label);
        });
    };
    panelHost.EndTabItem = [](void* user) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::EndTabItem();
            return true;
        });
    };
    panelHost.EndTabBar = [](void* user) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw()) ImGui::EndTabBar();
            return true;
        });
    };
    panelHost.Text = [](void* user, const char* text) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw() && text) ImGui::TextWrapped("%s", text);
            return true;
        });
    };
    panelHost.TextColored = [](void* user, SDK::EditorPanelTone tone, const char* text) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !text) return false;
            ImGui::PushStyleColor(ImGuiCol_Text, ToneToColor(tone));
            ImGui::TextWrapped("%s", text);
            ImGui::PopStyleColor();
            return true;
        });
    };
    panelHost.Tooltip = [](void* user, const char* text) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (state && state->CanDraw() && text && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", text);
            }
            return true;
        });
    };
    panelHost.Button = [](void* user, const char* label) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label) return false;
            const bool clicked = ImGui::Button(label);
            state->Changed |= clicked;
            return clicked;
        });
    };
    panelHost.ToggleButton = [](void* user, const char* label, std::uint8_t* inOutActive) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !inOutActive) return false;
            const bool wasActive = (*inOutActive != 0u);
            if (wasActive) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::AccentPrimarySoft);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::AccentPrimarySoft);
                ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::AccentPrimary);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            }
            const bool clicked = ImGui::Button(label);
            if (wasActive) {
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(3);
            }
            if (clicked) {
                *inOutActive = wasActive ? 0u : 1u;
                state->Changed = true;
            }
            return clicked;
        });
    };
    panelHost.Checkbox = [](void* user, const char* label, std::uint8_t* inOutValue) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !inOutValue) return false;
            bool checked = (*inOutValue != 0u);
            const bool changed = ImGui::Checkbox(label, &checked);
            if (changed) {
                *inOutValue = checked ? 1u : 0u;
                state->Changed = true;
            }
            return changed;
        });
    };
    panelHost.DragFloat = [](void* user, const char* label, float* value, float speed) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            const bool changed = ImGui::DragFloat(label, value, speed);
            state->Changed |= changed;
            return changed;
        });
    };
    panelHost.DragInt = [](void* user,
                           const char* label,
                           std::int32_t* value,
                           float speed,
                           std::int32_t minVal,
                           std::int32_t maxVal) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            int v = static_cast<int>(*value);
            const bool changed = ImGui::DragInt(label, &v, speed, static_cast<int>(minVal), static_cast<int>(maxVal));
            if (changed) {
                *value = static_cast<std::int32_t>(v);
                state->Changed = true;
            }
            return changed;
        });
    };
    panelHost.SliderFloat = [](void* user, const char* label, float* value, float minVal, float maxVal) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            const bool changed = ImGui::SliderFloat(label, value, minVal, maxVal);
            state->Changed |= changed;
            return changed;
        });
    };
    panelHost.SliderInt = [](void* user,
                             const char* label,
                             std::int32_t* value,
                             std::int32_t minVal,
                             std::int32_t maxVal) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            int v = static_cast<int>(*value);
            const bool changed = ImGui::SliderInt(label, &v, static_cast<int>(minVal), static_cast<int>(maxVal));
            if (changed) {
                *value = static_cast<std::int32_t>(v);
                state->Changed = true;
            }
            return changed;
        });
    };
    panelHost.Combo = [](void* user,
                         const char* label,
                         std::int32_t* currentItem,
                         const char* const* items,
                         std::uint32_t itemCount) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !currentItem || !items || itemCount == 0u) return false;
            int idx = static_cast<int>(*currentItem);
            const bool changed = ImGui::Combo(label, &idx, items, static_cast<int>(itemCount));
            if (changed) {
                *currentItem = static_cast<std::int32_t>(idx);
                state->Changed = true;
            }
            return changed;
        });
    };
    panelHost.SegmentedButtons = [](void* user,
                                    const char* id,
                                    std::int32_t* inOutCurrentIndex,
                                    const char* const* labels,
                                    std::uint32_t count,
                                    std::uint32_t columns) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !id || !inOutCurrentIndex || !labels || count == 0u) return false;
            const std::uint32_t cols = std::max(1u, std::min(columns == 0u ? count : columns, count));
            const float availW = std::max(60.0f, ImGui::GetContentRegionAvail().x);
            const float gap = 4.0f;
            const float cellW = std::max(36.0f, (availW - gap * static_cast<float>(cols - 1u)) / static_cast<float>(cols));
            const float cellH = 26.0f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            bool changed = false;

            ImGui::PushID(id);
            for (std::uint32_t i = 0u; i < count; ++i) {
                if ((i % cols) != 0u) {
                    ImGui::SameLine(0.0f, gap);
                }
                const char* text = labels[i] ? labels[i] : "";
                const bool active = (*inOutCurrentIndex == static_cast<std::int32_t>(i));
                const ImVec2 pMin = ImGui::GetCursorScreenPos();
                const ImVec2 pMax(pMin.x + cellW, pMin.y + cellH);
                ImGui::PushID(static_cast<int>(i));
                const bool clicked = ImGui::InvisibleButton("##seg", ImVec2(cellW, cellH));
                ImGui::PopID();
                const bool hovered = ImGui::IsItemHovered();
                const ImVec4 bg = active ? EditorTheme::AccentPrimarySoft
                                         : (hovered ? EditorTheme::BgHover : EditorTheme::BgElevated);
                const ImVec4 border = active ? EditorTheme::AccentPrimary
                                             : (hovered ? EditorTheme::BorderStrong : EditorTheme::BorderSubtle);
                EditorWidgets::DrawElevatedSurface(dl, pMin, pMax, bg, 4.0f, false, true, &border);
                const ImVec2 txtSz = ImGui::CalcTextSize(text);
                const float textX = pMin.x + std::max(4.0f, (cellW - txtSz.x) * 0.5f);
                const float textY = pMin.y + (cellH - txtSz.y) * 0.5f;
                const ImVec4 txtCol = active ? EditorTheme::AccentPrimaryHover
                                             : (hovered ? EditorTheme::TextPrimary : EditorTheme::TextSecondary);
                dl->PushClipRect(pMin, pMax, true);
                dl->AddText(ImVec2(textX, textY), EditorTheme::ToU32(txtCol), text);
                dl->PopClipRect();
                if (clicked && *inOutCurrentIndex != static_cast<std::int32_t>(i)) {
                    *inOutCurrentIndex = static_cast<std::int32_t>(i);
                    changed = true;
                    state->Changed = true;
                }
            }
            ImGui::PopID();
            return changed;
        });
    };
    panelHost.ColorEdit4 = [](void* user, const char* label, float* rgba4) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !rgba4) return false;
            const bool changed = ImGui::ColorEdit4(label, rgba4);
            state->Changed |= changed;
            return changed;
        });
    };
    panelHost.InputText = [](void* user, const char* label, char* buffer, std::uint32_t bufferBytes) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !buffer || bufferBytes == 0u) return false;
            const bool changed = ImGui::InputText(label, buffer, static_cast<std::size_t>(bufferBytes));
            state->Changed |= changed;
            return changed;
        });
    };
    panelHost.AssetDropPicker = [](void* user,
                                   const char* label,
                                   char* pathBuffer,
                                   std::uint32_t bufferBytes,
                                   const char* extensionFilter) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !pathBuffer || bufferBytes == 0u) return false;
            ImGui::PushID(label);
            const float avail = std::max(80.0f, ImGui::GetContentRegionAvail().x);
            const float clearW = (pathBuffer[0] != '\0') ? 24.0f : 0.0f;
            ImGui::SetNextItemWidth(std::max(60.0f, avail - clearW - (clearW > 0.0f ? 4.0f : 0.0f)));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::BgInput);
            bool changed = ImGui::InputText(label, pathBuffer, static_cast<std::size_t>(bufferBytes));
            ImGui::PopStyleColor();
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* rawPath = static_cast<const char*>(payload->Data);
                    if (rawPath && MatchesExtensionFilter(std::filesystem::path(rawPath), extensionFilter)) {
                        std::strncpy(pathBuffer, rawPath, static_cast<std::size_t>(bufferBytes) - 1u);
                        pathBuffer[bufferBytes - 1u] = '\0';
                        changed = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (extensionFilter && extensionFilter[0] != '\0' && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Drop asset from Content Browser (%s)", extensionFilter);
            }
            if (clearW > 0.0f) {
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button("X##ClearAsset", ImVec2(clearW, 0.0f))) {
                    pathBuffer[0] = '\0';
                    changed = true;
                }
            }
            ImGui::PopID();
            state->Changed |= changed;
            return changed;
        });
    };
    panelHost.ViewportToolIconButton = [](void* user,
                                          const char* id,
                                          const char* iconName,
                                          const char* shortLabel,
                                          const char* tooltip,
                                          bool active,
                                          const SDK::EditorIconPrimitivePOD* customGlyphOps,
                                          std::uint32_t customGlyphOpCount) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !id) return false;
            constexpr float kBtnSize = 30.0f;
            const ImVec2 pMin = ImGui::GetCursorScreenPos();
            const ImVec2 pMax(pMin.x + kBtnSize, pMin.y + kBtnSize);
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(kBtnSize, kBtnSize));
            const bool hovered = ImGui::IsItemHovered();

            ImDrawList* dl = ImGui::GetWindowDrawList();
            if (active) {
                dl->AddRectFilled(pMin, pMax, EditorTheme::ToU32(EditorTheme::AccentPrimarySoft), 5.0f);
                dl->AddRect(pMin, pMax, EditorTheme::ToU32(EditorTheme::AccentPrimary), 5.0f, 0, 1.0f);
                dl->AddRectFilled(ImVec2(pMin.x - 4.0f, pMin.y + 4.0f),
                                  ImVec2(pMin.x - 1.5f, pMax.y - 4.0f),
                                  EditorTheme::ToU32(EditorTheme::AccentPrimary), 1.0f);
            } else if (hovered) {
                dl->AddRectFilled(pMin, pMax, EditorTheme::ToU32(EditorTheme::BgHover), 5.0f);
                dl->AddRect(pMin, pMax, EditorTheme::ToU32(EditorTheme::BorderStrong), 5.0f, 0, 1.0f);
            }

            const ImVec2 center((pMin.x + pMax.x) * 0.5f, (pMin.y + pMax.y) * 0.5f);
            const ImVec4 tint = active
                ? EditorTheme::AccentPrimaryHover
                : (hovered ? EditorTheme::TextPrimary : EditorTheme::IconNeutral);
            const ImU32 tintU32 = EditorTheme::ToU32(tint);
            const std::string_view iconView = iconName ? std::string_view(iconName) : std::string_view{};
            bool drawn = DrawVectorIconPrimitives(dl, center, 18.0f, customGlyphOps, customGlyphOpCount, tintU32);
            if (!drawn && !iconView.empty()) {
                drawn = EditorIconAtlas::Get().DrawCentered(
                    dl, center, 18.0f, ResolveEditorIconByName(iconView), tintU32);
            }
            if (!drawn) {
                const char* txt = (shortLabel && shortLabel[0] != '\0') ? shortLabel : "?";
                const ImVec2 txtSz = ImGui::CalcTextSize(txt);
                dl->AddText(ImVec2(center.x - txtSz.x * 0.5f, center.y - txtSz.y * 0.5f), tintU32, txt);
            }

            if (clicked) {
                state->LastPopoverAnchor = ImVec2(pMax.x + 8.0f, pMin.y);
                state->HasPopoverAnchor = true;
            }
            if (hovered && tooltip && tooltip[0] != '\0') {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted(tooltip);
                ImGui::EndTooltip();
            }
            return clicked;
        });
    };
    panelHost.OpenToolPopover = [](void* user, const char* id) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !id) return false;
            ImGui::OpenPopup(id);
            return true;
        });
    };
    panelHost.BeginToolPopover = [](void* user, const char* id) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !id) return false;
            if (state->HasPopoverAnchor) {
                ImGui::SetNextWindowPos(state->LastPopoverAnchor, ImGuiCond_Appearing);
            }
            ImGui::SetNextWindowSizeConstraints(ImVec2(270.0f, 80.0f), ImVec2(340.0f, 520.0f));
            ImGui::PushStyleColor(ImGuiCol_PopupBg, EditorTheme::BgElevated);
            ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::BorderStrong);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
            const bool open = ImGui::BeginPopup(id, ImGuiWindowFlags_AlwaysAutoResize);
            if (!open) {
                ImGui::PopStyleVar(2);
                ImGui::PopStyleColor(2);
                state->ActivePopoverPushedStyle = false;
                return false;
            }
            state->ActivePopoverPushedStyle = true;
            return true;
        });
    };
    panelHost.EndToolPopover = [](void* user) {
        Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw()) return false;
            ImGui::EndPopup();
            if (state->ActivePopoverPushedStyle) {
                ImGui::PopStyleVar(2);
                ImGui::PopStyleColor(2);
                state->ActivePopoverPushedStyle = false;
            }
            return true;
        });
    };
    panelHost.CompactSliderFloat = [](void* user,
                                      const char* label,
                                      float* value,
                                      float minVal,
                                      float maxVal,
                                      float width,
                                      const char* format) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            ImGui::PushID(label);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(EditorTheme::TextSecondary, "%s", label);
            ImGui::SameLine(0.0f, 5.0f);
            ImGui::SetNextItemWidth(std::max(48.0f, width));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::BgInput);
            const bool changed = ImGui::SliderFloat("##compact", value, minVal, maxVal, format ? format : "%.2f");
            ImGui::PopStyleColor();
            ImGui::PopID();
            state->Changed |= changed;
            return changed;
        });
    };
    panelHost.CompactSliderInt = [](void* user,
                                    const char* label,
                                    std::int32_t* value,
                                    std::int32_t minVal,
                                    std::int32_t maxVal,
                                    float width) -> bool {
        return Checked([&] {
            auto* state = static_cast<State*>(user);
            if (!state || !state->CanDraw() || !label || !value) return false;
            int v = static_cast<int>(*value);
            ImGui::PushID(label);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(EditorTheme::TextSecondary, "%s", label);
            ImGui::SameLine(0.0f, 5.0f);
            ImGui::SetNextItemWidth(std::max(48.0f, width));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorTheme::BgInput);
            const bool changed = ImGui::SliderInt("##compact", &v, static_cast<int>(minVal), static_cast<int>(maxVal));
            ImGui::PopStyleColor();
            ImGui::PopID();
            if (changed) {
                *value = static_cast<std::int32_t>(v);
                state->Changed = true;
            }
            return changed;
        });
    };

    m_Runtime.SetEditorViewportToolHost(&toolHost, m_State);
    m_Runtime.SetEditorPanelHost(&panelHost, m_State);
    m_Runtime.SetEditorServices(KiteEditorHost_GetV1(), m_State);
    error.clear();
    return true;
}

void PluginEditorServices::Stop() {
    if (!m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    m_State->Alive = false;
    m_Runtime.SetEditorPanelHost(nullptr, {});
    m_Runtime.SetEditorViewportToolHost(nullptr, {});
    m_Runtime.SetEditorServices(nullptr, {});
    for (auto& [id, inspector] : m_State->Inspectors) {
        inspector->Active = false;
    }
    m_State->Inspectors.clear();
    KiteEditorHost_UnbindV1(m_State.get());
}

bool PluginEditorServices::DrawComponents(Entity entity) {
    if (!m_State->Access() || !entity) return false;
    const auto entries = m_State->Inspectors;
    auto& runtime = m_Runtime.Services();
    m_State->Changed = false;
    const SDK::EntityRef ref{entity.GetSceneData()->GetInstanceId(), static_cast<std::uint64_t>(entity.GetUUID())};
    for (const auto& [id, entry] : entries) {
        if (!entry->Active || !Registry::OwnerIsActive(m_State->RegistryState, entry->Owner) || !runtime.GetComponent) {
            continue;
        }
        auto* component = runtime.GetComponent(runtime.User, entry->Owner, ref, id.c_str());
        if (!component) continue;
        ImGui::PushID(id.c_str());
        if (ImGui::CollapsingHeader(id.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            m_State->DrawingOwner = entry->Owner;
            Checked([&] {
                entry->Draw(entry->User, ref, component);
                return true;
            });
            m_State->DrawingOwner = 0;
            if (entry->Active && ImGui::SmallButton("Remove component")) {
                m_State->Changed |= runtime.RemoveComponent(runtime.User, entry->Owner, ref, id.c_str());
            }
        }
        ImGui::PopID();
    }
    return m_State->Changed;
}

bool PluginEditorServices::DrawAddComponents(Entity entity) {
    if (!m_State->Access() || !entity) return false;
    const auto entries = m_State->Inspectors;
    auto& runtime = m_Runtime.Services();
    bool changed = false;
    const SDK::EntityRef ref{entity.GetSceneData()->GetInstanceId(), static_cast<std::uint64_t>(entity.GetUUID())};
    for (const auto& [id, entry] : entries) {
        if (!entry->Active || !Registry::OwnerIsActive(m_State->RegistryState, entry->Owner) || !runtime.GetComponent) {
            continue;
        }
        if (!runtime.GetComponent(runtime.User, entry->Owner, ref, id.c_str()) && ImGui::MenuItem(id.c_str())) {
            changed |= runtime.SetComponent(runtime.User, entry->Owner, ref, id.c_str(), nullptr, 0);
        }
    }
    return changed;
}

} // namespace Kite
