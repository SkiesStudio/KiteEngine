#include "PluginServicesInternal.hpp"
#include "PluginSDKConfig.hpp"
#include <Kite/JobSystem.hpp>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Kite::PluginServicesDetail {
namespace {

bool ValidatePanelAccess(void* user,
                         std::uint64_t owner,
                         PluginServiceSession::State*& outState,
                         SDK::EditorPanelStatus& outStatus) {
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state || !state->Alive) {
        outStatus = SDK::EditorPanelStatus::InactiveScope;
        return false;
    }
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0) {
        outStatus = SDK::EditorPanelStatus::WrongThread;
        return false;
    }
    if (!state->Access(owner)) {
        outStatus = SDK::EditorPanelStatus::InactiveScope;
        return false;
    }
    outState = state;
    outStatus = SDK::EditorPanelStatus::Ok;
    return true;
}

bool ValidateWidgetAccess(void* user,
                          std::uint64_t owner,
                          PluginServiceSession::State*& outState) {
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state || !state->Alive) return false;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0) return false;
    if (!state->Access(owner)) return false;
    if (!state->EditorPanelHost.CanDraw || !state->EditorPanelHost.CanDraw(state->EditorPanelHost.User)) {
        return false;
    }
    outState = state;
    return true;
}

bool OwnsComponentType(const PluginServiceSession::State& state,
                       std::uint64_t callerOwner,
                       const std::string& typeId) {
    const auto tIt = state.Types.find(typeId);
    if (tIt == state.Types.end() || !tIt->second || !tIt->second->Active) return false;
    if (tIt->second->Owner == callerOwner) return true;
    const auto callerPlugin = Registry::PluginIdFor(state.Registrations, callerOwner);
    const auto typePlugin = Registry::PluginIdFor(state.Registrations, tIt->second->Owner);
    return !callerPlugin.empty() && callerPlugin == typePlugin;
}

SDK::EditorPanelContextPOD BuildContext(const PluginServiceSession::State& state,
                                        const RegisteredEditorPanel& panel,
                                        std::uint64_t sceneId,
                                        std::uint64_t selectedEntityUUID,
                                        bool isPlayMode) {
    SDK::EditorPanelContextPOD ctx{};
    ctx.StructSize = sizeof(ctx);
    ctx.Version = SDK::Version;
    ctx.ActiveSceneId = sceneId;
    ctx.SelectedEntityUUID = selectedEntityUUID;
    ctx.PrimaryTargetEntityUUID = ResolveEditorPanelTargetEntity(state, panel, sceneId, selectedEntityUUID);
    ctx.IsPlayMode = isPlayMode ? 1u : 0u;
    return ctx;
}

SDK::EditorPanelStatus RegisterPanelImpl(void* user,
                                         std::uint64_t owner,
                                         const SDK::EditorPanelDescPOD* desc) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!desc || !desc->PanelId || desc->PanelId[0] == '\0' || !desc->Draw) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (desc->Version != SDK::Version || desc->StructSize != sizeof(SDK::EditorPanelDescPOD)) {
        return SDK::EditorPanelStatus::UnsupportedVersion;
    }
    if (desc->User && !desc->DestroyUser) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if ((desc->Kind != SDK::EditorPanelKind::ViewportMode && desc->Kind != SDK::EditorPanelKind::UtilityPanel) ||
        static_cast<std::uint32_t>(desc->DefaultSlot) > static_cast<std::uint32_t>(SDK::EditorPanelSlot::BottomDock)) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (desc->Kind == SDK::EditorPanelKind::ViewportMode &&
        desc->DefaultSlot != SDK::EditorPanelSlot::ViewportToolbar) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (desc->Kind == SDK::EditorPanelKind::UtilityPanel &&
        desc->DefaultSlot == SDK::EditorPanelSlot::ViewportToolbar) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    const std::string pluginId = Registry::PluginIdFor(state->Registrations, owner);
    const std::string panelId = desc->PanelId;
    if (pluginId.empty() || !panelId.starts_with(pluginId + "/") || panelId.size() <= pluginId.size() + 1u) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (state->EditorPanels.contains(panelId)) {
        return SDK::EditorPanelStatus::AlreadyRegistered;
    }
    auto codeLease = Registry::LeaseFor(state->Registrations, owner);
    if (!codeLease) {
        return SDK::EditorPanelStatus::InactiveScope;
    }

    auto entry = std::make_shared<RegisteredEditorPanel>();
    entry->Owner = owner;
    entry->CodeLease = std::move(codeLease);
    entry->PanelId = panelId;
    entry->Title = (desc->Title && desc->Title[0] != '\0') ? desc->Title : panelId;
    entry->ShortLabel = (desc->ShortLabel && desc->ShortLabel[0] != '\0')
        ? desc->ShortLabel
        : entry->Title.substr(0, std::min<std::size_t>(2u, entry->Title.size()));
    entry->IconName = desc->IconName ? desc->IconName : "";
    entry->Tooltip = desc->Tooltip ? desc->Tooltip : entry->Title;
    entry->LinkedViewportToolId = desc->LinkedViewportToolId ? desc->LinkedViewportToolId : "";
    entry->TargetComponentTypeId = desc->TargetComponentTypeId ? desc->TargetComponentTypeId : "";
    entry->Desc = *desc;
    entry->Desc.PanelId = entry->PanelId.c_str();
    entry->Desc.Title = entry->Title.c_str();
    entry->Desc.ShortLabel = entry->ShortLabel.c_str();
    entry->Desc.IconName = entry->IconName.c_str();
    entry->Desc.Tooltip = entry->Tooltip.c_str();
    entry->Desc.LinkedViewportToolId = entry->LinkedViewportToolId.empty() ? nullptr : entry->LinkedViewportToolId.c_str();
    entry->Desc.TargetComponentTypeId = entry->TargetComponentTypeId.empty() ? nullptr : entry->TargetComponentTypeId.c_str();
    entry->Active = true;

    struct Token {
        std::weak_ptr<PluginServiceSession::State> Session;
        std::weak_ptr<RegisteredEditorPanel> Entry;
    };
    auto token = std::make_unique<Token>(Token{state->weak_from_this(), entry});
    const std::string regKey = "kite.native.editor_panel/" + panelId;
    if (!Registry::RegisterFor(state->Registrations, owner, regKey.c_str(), token.get(), [](void* raw) {
            std::unique_ptr<Token> tok(static_cast<Token*>(raw));
            auto panel = tok->Entry.lock();
            if (!panel) return;
            panel->Active = false;
            if (auto s = tok->Session.lock()) {
                if (s->ActiveViewportModePanelId == panel->PanelId) {
                    s->ActiveViewportModePanelId.clear();
                    s->ViewportModeSuspendedForPlay = false;
                    if (!panel->LinkedViewportToolId.empty() &&
                        s->ExplicitActiveViewportToolId == panel->LinkedViewportToolId) {
                        s->ExplicitActiveViewportToolId.clear();
                    }
                }
                const auto it = s->EditorPanels.find(panel->PanelId);
                if (it != s->EditorPanels.end() && it->second == panel) {
                    s->EditorPanels.erase(it);
                }
            }
        })) {
        return SDK::EditorPanelStatus::InactiveScope;
    }
    token.release();
    state->EditorPanels.emplace(panelId, std::move(entry));
    return SDK::EditorPanelStatus::Ok;
}

SDK::EditorPanelStatus UnregisterPanelImpl(void* user, std::uint64_t owner, const char* panelId) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!panelId || panelId[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;

    const auto it = state->EditorPanels.find(panelId);
    if (it == state->EditorPanels.end()) return SDK::EditorPanelStatus::NotFound;
    if (it->second->Owner != owner) return SDK::EditorPanelStatus::InactiveScope;

    if (state->ActiveViewportModePanelId == panelId) {
        if (it->second->Active && it->second->Desc.OnDeactivated) {
            const auto ctx = BuildContext(*state, *it->second, 0ull, 0ull, false);
            Checked([&] { it->second->Desc.OnDeactivated(it->second->Desc.User, &ctx); return true; });
        }
        if (!it->second->LinkedViewportToolId.empty() &&
            state->ExplicitActiveViewportToolId == it->second->LinkedViewportToolId) {
            state->ExplicitActiveViewportToolId.clear();
        }
        state->ActiveViewportModePanelId.clear();
        state->ViewportModeSuspendedForPlay = false;
    }
    it->second->Active = false;
    state->EditorPanels.erase(it);
    return SDK::EditorPanelStatus::Ok;
}

SDK::EditorPanelStatus SetActiveModeImpl(void* user, std::uint64_t owner, const char* panelId) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;

    if (panelId && panelId[0] != '\0') {
        const auto it = state->EditorPanels.find(panelId);
        if (it == state->EditorPanels.end() || !it->second || !it->second->Active) {
            return SDK::EditorPanelStatus::NotFound;
        }
        if (it->second->Desc.Kind != SDK::EditorPanelKind::ViewportMode) {
            return SDK::EditorPanelStatus::InvalidArgument;
        }
    }

    std::uint64_t activeSceneId = 0ull;
    for (const auto& weak : state->Scenes) {
        if (const auto s = std::dynamic_pointer_cast<PluginScene>(weak.lock())) {
            activeSceneId = s->Scene.GetInstanceId();
            break;
        }
    }

    if (!state->ActiveViewportModePanelId.empty() &&
        (!panelId || state->ActiveViewportModePanelId != panelId)) {
        if (const auto prevIt = state->EditorPanels.find(state->ActiveViewportModePanelId);
            prevIt != state->EditorPanels.end() && prevIt->second && prevIt->second->Active) {
            if (prevIt->second->Desc.OnDeactivated) {
                const auto ctx = BuildContext(*state, *prevIt->second, activeSceneId, 0ull, false);
                Checked([&] { prevIt->second->Desc.OnDeactivated(prevIt->second->Desc.User, &ctx); return true; });
            }
            if (!prevIt->second->LinkedViewportToolId.empty() &&
                state->ExplicitActiveViewportToolId == prevIt->second->LinkedViewportToolId) {
                state->ExplicitActiveViewportToolId.clear();
            }
        }
        state->ActiveViewportModePanelId.clear();
        state->ViewportModeSuspendedForPlay = false;
    }

    if (!panelId || panelId[0] == '\0') {
        return SDK::EditorPanelStatus::Ok;
    }

    const auto nextIt = state->EditorPanels.find(panelId);
    if (nextIt == state->EditorPanels.end() || !nextIt->second || !nextIt->second->Active) {
        return SDK::EditorPanelStatus::NotFound;
    }
    auto& nextPanel = *nextIt->second;
    const bool changing = (state->ActiveViewportModePanelId != nextPanel.PanelId);
    state->ActiveViewportModePanelId = nextPanel.PanelId;
    state->ViewportModeSuspendedForPlay = false;
    nextPanel.Open = true;
    if (!nextPanel.LinkedViewportToolId.empty()) {
        state->ExplicitActiveViewportToolId = nextPanel.LinkedViewportToolId;
    } else {
        state->ExplicitActiveViewportToolId.clear();
    }
    if (changing && nextPanel.Desc.OnActivated) {
        const auto ctx = BuildContext(*state, nextPanel, activeSceneId, 0ull, false);
        Checked([&] { nextPanel.Desc.OnActivated(nextPanel.Desc.User, &ctx); return true; });
    }
    return SDK::EditorPanelStatus::Ok;
}

std::uint32_t GetActiveModeImpl(void* user, std::uint64_t owner, char* outPanelId, std::uint32_t bufferBytes) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return 0u;
    const std::uint32_t len = static_cast<std::uint32_t>(state->ActiveViewportModePanelId.size());
    if (outPanelId && bufferBytes > 0u) {
        const std::uint32_t copyLen = std::min<std::uint32_t>(len, bufferBytes - 1u);
        if (copyLen > 0u) {
            std::memcpy(outPanelId, state->ActiveViewportModePanelId.data(), copyLen);
        }
        outPanelId[copyLen] = '\0';
    }
    return len;
}

SDK::EditorPanelStatus SetPanelOpenImpl(void* user, std::uint64_t owner, const char* panelId, bool open) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!panelId || panelId[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;

    const auto it = state->EditorPanels.find(panelId);
    if (it == state->EditorPanels.end() || !it->second || !it->second->Active) {
        return SDK::EditorPanelStatus::NotFound;
    }
    if (it->second->Desc.Kind == SDK::EditorPanelKind::ViewportMode) {
        return open ? SetActiveModeImpl(user, owner, panelId)
                    : (state->ActiveViewportModePanelId == panelId ? SetActiveModeImpl(user, owner, nullptr)
                                                                   : SDK::EditorPanelStatus::Ok);
    }
    it->second->Open = open;
    return SDK::EditorPanelStatus::Ok;
}

bool IsPanelOpenImpl(void* user, std::uint64_t owner, const char* panelId) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status) || !panelId || panelId[0] == '\0') return false;
    const auto it = state->EditorPanels.find(panelId);
    if (it == state->EditorPanels.end() || !it->second || !it->second->Active) return false;
    if (it->second->Desc.Kind == SDK::EditorPanelKind::ViewportMode) {
        return state->ActiveViewportModePanelId == panelId && it->second->Open;
    }
    return it->second->Open;
}

SDK::EditorPanelStatus FindEntitiesWithComponentImpl(void* user,
                                                     std::uint64_t owner,
                                                     std::uint64_t sceneId,
                                                     const char* typeId,
                                                     std::uint64_t* outEntityUUIDs,
                                                     std::uint32_t maxCount,
                                                     std::uint32_t* outTotalCount) {
    if (outTotalCount) *outTotalCount = 0u;
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (sceneId == 0ull || !typeId || typeId[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;
    PluginScene* scene = FindPluginScene(*state, sceneId);
    if (!scene) return SDK::EditorPanelStatus::InvalidScene;

    const auto bIt = scene->Buckets.find(typeId);
    if (bIt == scene->Buckets.end() || !bIt->second) {
        return SDK::EditorPanelStatus::Ok;
    }
    const TypeBucket& bucket = *bIt->second;
    const std::uint32_t total = static_cast<std::uint32_t>(bucket.Entities.size());
    if (outTotalCount) *outTotalCount = total;
    if (outEntityUUIDs && maxCount > 0u) {
        const std::uint32_t n = std::min(total, maxCount);
        for (std::uint32_t i = 0u; i < n; ++i) {
            outEntityUUIDs[i] = bucket.Entities[i].Entity;
        }
    }
    return SDK::EditorPanelStatus::Ok;
}

SDK::EditorPanelStatus SelectEntityImpl(void* user,
                                        std::uint64_t owner,
                                        std::uint64_t sceneId,
                                        std::uint64_t entityUUID) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (sceneId == 0ull) return SDK::EditorPanelStatus::InvalidArgument;
    if (!state->EditorPanelHost.SelectEntity) return SDK::EditorPanelStatus::NotAvailable;
    return Checked([&] {
        return state->EditorPanelHost.SelectEntity(state->EditorPanelHost.User, sceneId, entityUUID);
    }) ? SDK::EditorPanelStatus::Ok : SDK::EditorPanelStatus::InvalidScene;
}

SDK::EditorPanelStatus CreateEntityWithComponentImpl(void* user,
                                                     std::uint64_t owner,
                                                     std::uint64_t sceneId,
                                                     const char* displayName,
                                                     const char* typeId,
                                                     std::uint64_t* outEntityUUID) {
    if (outEntityUUID) *outEntityUUID = 0ull;
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (sceneId == 0ull || !typeId || typeId[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;
    if (!OwnsComponentType(*state, owner, typeId)) return SDK::EditorPanelStatus::InactiveScope;
    if (!state->EditorPanelHost.CreateEntityWithComponent) return SDK::EditorPanelStatus::NotAvailable;
    std::uint64_t createdUUID = 0ull;
    const bool ok = Checked([&] {
        return state->EditorPanelHost.CreateEntityWithComponent(
            state->EditorPanelHost.User, owner, sceneId, displayName, typeId, &createdUUID);
    });
    if (outEntityUUID) *outEntityUUID = createdUUID;
    return ok ? SDK::EditorPanelStatus::Ok : SDK::EditorPanelStatus::InvalidScene;
}

bool SectionHeaderImpl(void* user, std::uint64_t owner, const char* label, bool defaultOpen) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !state->EditorPanelHost.SectionHeader) return false;
    return Checked([&] { return state->EditorPanelHost.SectionHeader(state->EditorPanelHost.User, label, defaultOpen); });
}

void SeparatorImpl(void* user, std::uint64_t owner) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.Separator) return;
    Checked([&] { state->EditorPanelHost.Separator(state->EditorPanelHost.User); return true; });
}

void SameLineImpl(void* user, std::uint64_t owner, float spacing) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.SameLine) return;
    Checked([&] { state->EditorPanelHost.SameLine(state->EditorPanelHost.User, spacing); return true; });
}

void SpacingImpl(void* user, std::uint64_t owner) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.Spacing) return;
    Checked([&] { state->EditorPanelHost.Spacing(state->EditorPanelHost.User); return true; });
}

void BeginDisabledImpl(void* user, std::uint64_t owner, bool disabled) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.BeginDisabled) return;
    Checked([&] { state->EditorPanelHost.BeginDisabled(state->EditorPanelHost.User, disabled); return true; });
}

void EndDisabledImpl(void* user, std::uint64_t owner) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.EndDisabled) return;
    Checked([&] { state->EditorPanelHost.EndDisabled(state->EditorPanelHost.User); return true; });
}

bool BeginTabBarImpl(void* user, std::uint64_t owner, const char* id) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !id || !state->EditorPanelHost.BeginTabBar) return false;
    return Checked([&] { return state->EditorPanelHost.BeginTabBar(state->EditorPanelHost.User, id); });
}

bool BeginTabItemImpl(void* user, std::uint64_t owner, const char* label) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !state->EditorPanelHost.BeginTabItem) return false;
    return Checked([&] { return state->EditorPanelHost.BeginTabItem(state->EditorPanelHost.User, label); });
}

void EndTabItemImpl(void* user, std::uint64_t owner) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.EndTabItem) return;
    Checked([&] { state->EditorPanelHost.EndTabItem(state->EditorPanelHost.User); return true; });
}

void EndTabBarImpl(void* user, std::uint64_t owner) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.EndTabBar) return;
    Checked([&] { state->EditorPanelHost.EndTabBar(state->EditorPanelHost.User); return true; });
}

void TextImpl(void* user, std::uint64_t owner, const char* text) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !text || !state->EditorPanelHost.Text) return;
    Checked([&] { state->EditorPanelHost.Text(state->EditorPanelHost.User, text); return true; });
}

void TextColoredImpl(void* user, std::uint64_t owner, SDK::EditorPanelTone tone, const char* text) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !text || !state->EditorPanelHost.TextColored) return;
    Checked([&] { state->EditorPanelHost.TextColored(state->EditorPanelHost.User, tone, text); return true; });
}

void TooltipImpl(void* user, std::uint64_t owner, const char* text) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !text || !state->EditorPanelHost.Tooltip) return;
    Checked([&] { state->EditorPanelHost.Tooltip(state->EditorPanelHost.User, text); return true; });
}

bool ButtonImpl(void* user, std::uint64_t owner, const char* label) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !state->EditorPanelHost.Button) return false;
    return Checked([&] { return state->EditorPanelHost.Button(state->EditorPanelHost.User, label); });
}

bool ToggleButtonImpl(void* user, std::uint64_t owner, const char* label, std::uint8_t* inOutActive) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !inOutActive || !state->EditorPanelHost.ToggleButton) {
        return false;
    }
    return Checked([&] { return state->EditorPanelHost.ToggleButton(state->EditorPanelHost.User, label, inOutActive); });
}

bool CheckboxImpl(void* user, std::uint64_t owner, const char* label, std::uint8_t* inOutValue) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !inOutValue || !state->EditorPanelHost.Checkbox) {
        return false;
    }
    return Checked([&] { return state->EditorPanelHost.Checkbox(state->EditorPanelHost.User, label, inOutValue); });
}

bool DragFloatImpl(void* user, std::uint64_t owner, const char* label, float* value, float speed) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !value || !state->EditorPanelHost.DragFloat) {
        return false;
    }
    return Checked([&] { return state->EditorPanelHost.DragFloat(state->EditorPanelHost.User, label, value, speed); });
}

bool DragIntImpl(void* user,
                 std::uint64_t owner,
                 const char* label,
                 std::int32_t* value,
                 float speed,
                 std::int32_t minVal,
                 std::int32_t maxVal) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !value || !state->EditorPanelHost.DragInt) return false;
    return Checked([&] {
        return state->EditorPanelHost.DragInt(state->EditorPanelHost.User, label, value, speed, minVal, maxVal);
    });
}

bool SliderFloatImpl(void* user, std::uint64_t owner, const char* label, float* value, float minVal, float maxVal) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !value || !state->EditorPanelHost.SliderFloat) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.SliderFloat(state->EditorPanelHost.User, label, value, minVal, maxVal);
    });
}

bool SliderIntImpl(void* user,
                   std::uint64_t owner,
                   const char* label,
                   std::int32_t* value,
                   std::int32_t minVal,
                   std::int32_t maxVal) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !value || !state->EditorPanelHost.SliderInt) return false;
    return Checked([&] {
        return state->EditorPanelHost.SliderInt(state->EditorPanelHost.User, label, value, minVal, maxVal);
    });
}

bool ComboImpl(void* user,
               std::uint64_t owner,
               const char* label,
               std::int32_t* currentItem,
               const char* const* items,
               std::uint32_t itemCount) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !currentItem || !items || itemCount == 0u ||
        !state->EditorPanelHost.Combo) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.Combo(state->EditorPanelHost.User, label, currentItem, items, itemCount);
    });
}

bool SegmentedButtonsImpl(void* user,
                          std::uint64_t owner,
                          const char* id,
                          std::int32_t* inOutCurrentIndex,
                          const char* const* labels,
                          std::uint32_t count,
                          std::uint32_t columns) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !id || !inOutCurrentIndex || !labels || count == 0u ||
        !state->EditorPanelHost.SegmentedButtons) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.SegmentedButtons(
            state->EditorPanelHost.User, id, inOutCurrentIndex, labels, count, columns);
    });
}

bool ColorEdit4Impl(void* user, std::uint64_t owner, const char* label, float* rgba4) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !rgba4 || !state->EditorPanelHost.ColorEdit4) {
        return false;
    }
    return Checked([&] { return state->EditorPanelHost.ColorEdit4(state->EditorPanelHost.User, label, rgba4); });
}

bool InputTextImpl(void* user, std::uint64_t owner, const char* label, char* buffer, std::uint32_t bufferBytes) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !buffer || bufferBytes == 0u ||
        !state->EditorPanelHost.InputText) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.InputText(state->EditorPanelHost.User, label, buffer, bufferBytes);
    });
}

bool AssetDropPickerImpl(void* user,
                         std::uint64_t owner,
                         const char* label,
                         char* pathBuffer,
                         std::uint32_t bufferBytes,
                         const char* extensionFilter) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !pathBuffer || bufferBytes == 0u ||
        !state->EditorPanelHost.AssetDropPicker) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.AssetDropPicker(
            state->EditorPanelHost.User, label, pathBuffer, bufferBytes, extensionFilter);
    });
}

bool IsValidPluginIconName(const std::string& pluginId, std::string_view iconName) {
    if (pluginId.empty() || iconName.empty() || iconName.size() > 128u) return false;
    if (!iconName.starts_with(pluginId) || iconName.size() <= pluginId.size() + 1u ||
        iconName[pluginId.size()] != '/') {
        return false;
    }
    const std::string_view suffix = iconName.substr(pluginId.size() + 1u);
    if (suffix.empty() || suffix.front() == '/' || suffix.back() == '/') return false;
    if (suffix.find("..") != std::string_view::npos || suffix.find("//") != std::string_view::npos) return false;
    for (const char ch : suffix) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (!(std::isalnum(u) || ch == '_' || ch == '-' || ch == '.' || ch == '/')) return false;
    }
    return true;
}

bool ValidateRelativeSvgPath(std::string_view relPathStr) {
    if (relPathStr.empty() || relPathStr.size() > 512u) return false;
    if (relPathStr.find(':') != std::string_view::npos) return false;
    const std::filesystem::path rel(relPathStr);
    if (rel.is_absolute() || rel.has_root_path() || rel.has_root_name()) return false;
    for (const auto& part : rel) {
        if (part == "..") return false;
    }
    std::string ext = rel.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".svg";
}

SDK::EditorPanelStatus RegisterIconSvgInternal(PluginServiceSession::State& state,
                                               std::uint64_t owner,
                                               const char* iconNameRaw,
                                               std::string svgContent) {
    if (!iconNameRaw || iconNameRaw[0] == '\0' || svgContent.empty() || svgContent.size() > (1024u * 1024u)) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    const std::string pluginId = Registry::PluginIdFor(state.Registrations, owner);
    const std::string iconName = iconNameRaw;
    if (!IsValidPluginIconName(pluginId, iconName)) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    std::string svgLower;
    svgLower.reserve(std::min<std::size_t>(svgContent.size(), 512u));
    for (std::size_t i = 0; i < svgContent.size() && i < 512u; ++i) {
        svgLower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(svgContent[i]))));
    }
    if (svgLower.find("<svg") == std::string::npos && svgContent.find("<svg") == std::string::npos) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (state.PluginIcons.contains(iconName)) {
        return SDK::EditorPanelStatus::AlreadyRegistered;
    }
    auto codeLease = Registry::LeaseFor(state.Registrations, owner);
    if (!codeLease) {
        return SDK::EditorPanelStatus::InactiveScope;
    }

    if (!state.PluginIconCleanupOwners.contains(owner)) {
        struct Token {
            std::weak_ptr<PluginServiceSession::State> Session;
            std::uint64_t Owner = 0;
        };
        auto token = std::make_unique<Token>(Token{state.weak_from_this(), owner});
        const std::string regKey = "kite.native.editor_icons/" + std::to_string(owner);
        if (!Registry::RegisterFor(state.Registrations, owner, regKey.c_str(), token.get(), [](void* raw) {
                std::unique_ptr<Token> tok(static_cast<Token*>(raw));
                if (auto s = tok->Session.lock()) {
                    for (auto it = s->PluginIcons.begin(); it != s->PluginIcons.end();) {
                        if (it->second && it->second->Owner == tok->Owner) {
                            const std::string removedName = it->first;
                            it->second->Active = false;
                            it = s->PluginIcons.erase(it);
                            if (s->EditorPanelHost.UnregisterPluginIcon) {
                                Checked([&] {
                                    s->EditorPanelHost.UnregisterPluginIcon(
                                        s->EditorPanelHost.User, removedName.c_str());
                                    return true;
                                });
                            }
                        } else {
                            ++it;
                        }
                    }
                    s->PluginIconCleanupOwners.erase(tok->Owner);
                }
            })) {
            return SDK::EditorPanelStatus::InactiveScope;
        }
        token.release();
        state.PluginIconCleanupOwners.insert(owner);
    }

    if (state.EditorPanelHost.RegisterPluginIconSvg) {
        const bool ok = Checked([&] {
            return state.EditorPanelHost.RegisterPluginIconSvg(
                state.EditorPanelHost.User, iconName.c_str(), svgContent.c_str());
        });
        if (!ok) return SDK::EditorPanelStatus::InvalidArgument;
    }

    auto entry = std::make_shared<RegisteredPluginIcon>();
    entry->Owner = owner;
    entry->CodeLease = std::move(codeLease);
    entry->IconName = iconName;
    entry->SvgContent = std::move(svgContent);
    entry->Active = true;
    state.PluginIcons.emplace(iconName, std::move(entry));
    return SDK::EditorPanelStatus::Ok;
}

SDK::EditorPanelStatus RegisterIconFileImpl(void* user,
                                            std::uint64_t owner,
                                            const char* iconName,
                                            const char* relativePath) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!iconName || iconName[0] == '\0' || !relativePath || !ValidateRelativeSvgPath(relativePath)) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }

    const std::filesystem::path pluginRoot = Registry::PluginRootFor(state->Registrations, owner);
    if (pluginRoot.empty()) return SDK::EditorPanelStatus::NotFound;

    std::error_code ec;
    const std::filesystem::path rootCanon = std::filesystem::weakly_canonical(pluginRoot, ec);
    if (ec || rootCanon.empty()) return SDK::EditorPanelStatus::NotFound;

    const std::filesystem::path candidate = pluginRoot / std::filesystem::path(relativePath);
    const std::filesystem::path fullCanon = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) return SDK::EditorPanelStatus::NotFound;

    const auto [rootEnd, fullPos] = std::mismatch(rootCanon.begin(), rootCanon.end(), fullCanon.begin(), fullCanon.end());
    if (rootEnd != rootCanon.end() || fullPos == fullCanon.end()) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (!std::filesystem::is_regular_file(fullCanon, ec) || ec) {
        return SDK::EditorPanelStatus::NotFound;
    }

    const std::uintmax_t fileSize = std::filesystem::file_size(fullCanon, ec);
    if (ec || fileSize == 0u || fileSize > (1024u * 1024u)) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }

    std::ifstream in(fullCanon, std::ios::binary);
    if (!in) return SDK::EditorPanelStatus::NotFound;
    std::ostringstream ss;
    ss << in.rdbuf();
    return RegisterIconSvgInternal(*state, owner, iconName, ss.str());
}

SDK::EditorPanelStatus RegisterIconSvgImpl(void* user,
                                           std::uint64_t owner,
                                           const char* iconName,
                                           const char* svgContent) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!svgContent) return SDK::EditorPanelStatus::InvalidArgument;
    return RegisterIconSvgInternal(*state, owner, iconName, std::string(svgContent));
}

SDK::EditorPanelStatus UnregisterIconImpl(void* user,
                                          std::uint64_t owner,
                                          const char* iconName) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!iconName || iconName[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;

    const auto it = state->PluginIcons.find(iconName);
    if (it == state->PluginIcons.end()) return SDK::EditorPanelStatus::NotFound;
    if (it->second->Owner != owner) return SDK::EditorPanelStatus::InactiveScope;

    it->second->Active = false;
    state->PluginIcons.erase(it);
    if (state->EditorPanelHost.UnregisterPluginIcon) {
        Checked([&] {
            state->EditorPanelHost.UnregisterPluginIcon(state->EditorPanelHost.User, iconName);
            return true;
        });
    }
    return SDK::EditorPanelStatus::Ok;
}

SDK::EditorPanelStatus RegisterEntityTemplateImpl(void* user,
                                                  std::uint64_t owner,
                                                  const SDK::EditorEntityTemplateDescPOD* desc) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!desc || !desc->TemplateId || desc->TemplateId[0] == '\0' ||
        !desc->DisplayName || desc->DisplayName[0] == '\0' ||
        !desc->ComponentTypeId || desc->ComponentTypeId[0] == '\0') {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (desc->Version != SDK::Version || desc->StructSize != sizeof(SDK::EditorEntityTemplateDescPOD)) {
        return SDK::EditorPanelStatus::UnsupportedVersion;
    }
    const std::string pluginId = Registry::PluginIdFor(state->Registrations, owner);
    const std::string templateId = desc->TemplateId;
    if (pluginId.empty() || !templateId.starts_with(pluginId + "/") || templateId.size() <= pluginId.size() + 1u) {
        return SDK::EditorPanelStatus::InvalidArgument;
    }
    if (state->EntityTemplates.contains(templateId)) {
        return SDK::EditorPanelStatus::AlreadyRegistered;
    }
    if (!OwnsComponentType(*state, owner, desc->ComponentTypeId)) {
        return SDK::EditorPanelStatus::InactiveScope;
    }
    auto codeLease = Registry::LeaseFor(state->Registrations, owner);
    if (!codeLease) {
        return SDK::EditorPanelStatus::InactiveScope;
    }

    auto entry = std::make_shared<RegisteredEntityTemplate>();
    entry->Owner = owner;
    entry->CodeLease = std::move(codeLease);
    entry->TemplateId = templateId;
    entry->DisplayName = desc->DisplayName;
    entry->Category = desc->Category ? desc->Category : "";
    entry->IconName = desc->IconName ? desc->IconName : "";
    entry->ComponentTypeId = desc->ComponentTypeId;
    entry->ActivatePanelId = desc->ActivatePanelId ? desc->ActivatePanelId : "";
    entry->DefaultPosition = {desc->DefaultPosition[0], desc->DefaultPosition[1], desc->DefaultPosition[2]};
    entry->SortOrder = desc->SortOrder;
    entry->Active = true;

    if (!state->EntityTemplateCleanupOwners.contains(owner)) {
        struct Token {
            std::weak_ptr<PluginServiceSession::State> Session;
            std::uint64_t Owner = 0;
        };
        auto token = std::make_unique<Token>(Token{state->weak_from_this(), owner});
        const std::string regKey = "kite.native.entity_templates/" + std::to_string(owner);
        if (!Registry::RegisterFor(state->Registrations, owner, regKey.c_str(), token.get(), [](void* raw) {
                std::unique_ptr<Token> tok(static_cast<Token*>(raw));
                if (auto s = tok->Session.lock()) {
                    for (auto it = s->EntityTemplates.begin(); it != s->EntityTemplates.end();) {
                        if (it->second && it->second->Owner == tok->Owner) {
                            it->second->Active = false;
                            it = s->EntityTemplates.erase(it);
                        } else {
                            ++it;
                        }
                    }
                    s->EntityTemplateCleanupOwners.erase(tok->Owner);
                }
            })) {
            return SDK::EditorPanelStatus::InactiveScope;
        }
        token.release();
        state->EntityTemplateCleanupOwners.insert(owner);
    }
    state->EntityTemplates.emplace(templateId, std::move(entry));
    return SDK::EditorPanelStatus::Ok;
}

SDK::EditorPanelStatus UnregisterEntityTemplateImpl(void* user,
                                                    std::uint64_t owner,
                                                    const char* templateId) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!templateId || templateId[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;

    const auto it = state->EntityTemplates.find(templateId);
    if (it == state->EntityTemplates.end()) return SDK::EditorPanelStatus::NotFound;
    if (it->second->Owner != owner) return SDK::EditorPanelStatus::InactiveScope;

    it->second->Active = false;
    state->EntityTemplates.erase(it);
    return SDK::EditorPanelStatus::Ok;
}

bool ViewportToolIconButtonImpl(void* user,
                                std::uint64_t owner,
                                const char* id,
                                const char* iconName,
                                const char* shortLabel,
                                const char* tooltip,
                                bool active) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !id || id[0] == '\0' ||
        !state->EditorPanelHost.ViewportToolIconButton) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.ViewportToolIconButton(
            state->EditorPanelHost.User, id, iconName, shortLabel, tooltip, active);
    });
}

void OpenToolPopoverImpl(void* user, std::uint64_t owner, const char* id) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !id || id[0] == '\0' ||
        !state->EditorPanelHost.OpenToolPopover) {
        return;
    }
    Checked([&] {
        state->EditorPanelHost.OpenToolPopover(state->EditorPanelHost.User, id);
        return true;
    });
}

bool BeginToolPopoverImpl(void* user, std::uint64_t owner, const char* id) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !id || id[0] == '\0' ||
        !state->EditorPanelHost.BeginToolPopover) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.BeginToolPopover(state->EditorPanelHost.User, id);
    });
}

void EndToolPopoverImpl(void* user, std::uint64_t owner) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !state->EditorPanelHost.EndToolPopover) {
        return;
    }
    Checked([&] {
        state->EditorPanelHost.EndToolPopover(state->EditorPanelHost.User);
        return true;
    });
}

bool CompactSliderFloatImpl(void* user,
                            std::uint64_t owner,
                            const char* label,
                            float* value,
                            float minVal,
                            float maxVal,
                            float width,
                            const char* format) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !value ||
        !state->EditorPanelHost.CompactSliderFloat) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.CompactSliderFloat(
            state->EditorPanelHost.User, label, value, minVal, maxVal, width, format);
    });
}

bool CompactSliderIntImpl(void* user,
                          std::uint64_t owner,
                          const char* label,
                          std::int32_t* value,
                          std::int32_t minVal,
                          std::int32_t maxVal,
                          float width) {
    PluginServiceSession::State* state = nullptr;
    if (!ValidateWidgetAccess(user, owner, state) || !label || !value ||
        !state->EditorPanelHost.CompactSliderInt) {
        return false;
    }
    return Checked([&] {
        return state->EditorPanelHost.CompactSliderInt(
            state->EditorPanelHost.User, label, value, minVal, maxVal, width);
    });
}

SDK::EditorPanelStatus SelectAssetImpl(void* user,
                                       std::uint64_t owner,
                                       const char* assetPath) {
    SDK::EditorPanelStatus status = SDK::EditorPanelStatus::Ok;
    PluginServiceSession::State* state = nullptr;
    if (!ValidatePanelAccess(user, owner, state, status)) return status;
    if (!assetPath || assetPath[0] == '\0') return SDK::EditorPanelStatus::InvalidArgument;
    if (!state->EditorPanelHost.SelectAsset) return SDK::EditorPanelStatus::NotAvailable;
    return Checked([&] {
        return state->EditorPanelHost.SelectAsset(state->EditorPanelHost.User, assetPath);
    }) ? SDK::EditorPanelStatus::Ok : SDK::EditorPanelStatus::NotFound;
}

} // namespace

std::uint64_t ResolveEditorPanelTargetEntity(const PluginServiceSession::State& state,
                                             const RegisteredEditorPanel& panel,
                                             std::uint64_t sceneId,
                                             std::uint64_t selectedEntityUUID) {
    if (sceneId == 0ull || panel.TargetComponentTypeId.empty()) {
        return selectedEntityUUID;
    }
    PluginScene* scene = FindPluginScene(const_cast<PluginServiceSession::State&>(state), sceneId);
    if (!scene) return 0ull;

    const auto bIt = scene->Buckets.find(panel.TargetComponentTypeId);
    if (bIt == scene->Buckets.end() || !bIt->second || bIt->second->Entities.empty()) {
        panel.LastTargetEntityUUID = 0ull;
        return 0ull;
    }
    const TypeBucket& bucket = *bIt->second;

    if (selectedEntityUUID != 0ull) {
        const Entity selEnt = scene->Scene.GetEntityByUUID(UUID(selectedEntityUUID));
        if (selEnt && bucket.EntityToSlot.contains(static_cast<entt::entity>(selEnt))) {
            panel.LastTargetEntityUUID = selectedEntityUUID;
            return selectedEntityUUID;
        }
    }

    if (panel.LastTargetEntityUUID != 0ull) {
        const Entity cachedEnt = scene->Scene.GetEntityByUUID(UUID(panel.LastTargetEntityUUID));
        if (cachedEnt && bucket.EntityToSlot.contains(static_cast<entt::entity>(cachedEnt))) {
            return panel.LastTargetEntityUUID;
        }
    }

    panel.LastTargetEntityUUID = bucket.Entities.front().Entity;
    return panel.LastTargetEntityUUID;
}

void InitEditorPanelService(PluginServiceSession::State& state) {
    state.EditorPanelApi = {};
    state.EditorPanelApi.StructSize = sizeof(SDK::EditorPanelService);
    state.EditorPanelApi.Version = SDK::Version;
    state.EditorPanelApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    state.EditorPanelApi.User = &state;
    state.EditorPanelApi.RegisterPanel = &RegisterPanelImpl;
    state.EditorPanelApi.UnregisterPanel = &UnregisterPanelImpl;
    state.EditorPanelApi.SetActiveMode = &SetActiveModeImpl;
    state.EditorPanelApi.GetActiveMode = &GetActiveModeImpl;
    state.EditorPanelApi.SetPanelOpen = &SetPanelOpenImpl;
    state.EditorPanelApi.IsPanelOpen = &IsPanelOpenImpl;
    state.EditorPanelApi.FindEntitiesWithComponent = &FindEntitiesWithComponentImpl;
    state.EditorPanelApi.SelectEntity = &SelectEntityImpl;
    state.EditorPanelApi.CreateEntityWithComponent = &CreateEntityWithComponentImpl;
    state.EditorPanelApi.SectionHeader = &SectionHeaderImpl;
    state.EditorPanelApi.Separator = &SeparatorImpl;
    state.EditorPanelApi.SameLine = &SameLineImpl;
    state.EditorPanelApi.Spacing = &SpacingImpl;
    state.EditorPanelApi.BeginDisabled = &BeginDisabledImpl;
    state.EditorPanelApi.EndDisabled = &EndDisabledImpl;
    state.EditorPanelApi.BeginTabBar = &BeginTabBarImpl;
    state.EditorPanelApi.BeginTabItem = &BeginTabItemImpl;
    state.EditorPanelApi.EndTabItem = &EndTabItemImpl;
    state.EditorPanelApi.EndTabBar = &EndTabBarImpl;
    state.EditorPanelApi.Text = &TextImpl;
    state.EditorPanelApi.TextColored = &TextColoredImpl;
    state.EditorPanelApi.Tooltip = &TooltipImpl;
    state.EditorPanelApi.Button = &ButtonImpl;
    state.EditorPanelApi.ToggleButton = &ToggleButtonImpl;
    state.EditorPanelApi.Checkbox = &CheckboxImpl;
    state.EditorPanelApi.DragFloat = &DragFloatImpl;
    state.EditorPanelApi.DragInt = &DragIntImpl;
    state.EditorPanelApi.SliderFloat = &SliderFloatImpl;
    state.EditorPanelApi.SliderInt = &SliderIntImpl;
    state.EditorPanelApi.Combo = &ComboImpl;
    state.EditorPanelApi.SegmentedButtons = &SegmentedButtonsImpl;
    state.EditorPanelApi.ColorEdit4 = &ColorEdit4Impl;
    state.EditorPanelApi.InputText = &InputTextImpl;
    state.EditorPanelApi.AssetDropPicker = &AssetDropPickerImpl;
    state.EditorPanelApi.RegisterIconFile = &RegisterIconFileImpl;
    state.EditorPanelApi.RegisterIconSvg = &RegisterIconSvgImpl;
    state.EditorPanelApi.UnregisterIcon = &UnregisterIconImpl;
    state.EditorPanelApi.RegisterEntityTemplate = &RegisterEntityTemplateImpl;
    state.EditorPanelApi.UnregisterEntityTemplate = &UnregisterEntityTemplateImpl;
    state.EditorPanelApi.ViewportToolIconButton = &ViewportToolIconButtonImpl;
    state.EditorPanelApi.OpenToolPopover = &OpenToolPopoverImpl;
    state.EditorPanelApi.BeginToolPopover = &BeginToolPopoverImpl;
    state.EditorPanelApi.EndToolPopover = &EndToolPopoverImpl;
    state.EditorPanelApi.CompactSliderFloat = &CompactSliderFloatImpl;
    state.EditorPanelApi.CompactSliderInt = &CompactSliderIntImpl;
    state.EditorPanelApi.SelectAsset = &SelectAssetImpl;
}

void ClearOwnerEditorPanels(PluginServiceSession::State& state, std::uint64_t owner) {
    for (auto it = state.EditorPanels.begin(); it != state.EditorPanels.end();) {
        if (it->second && it->second->Owner == owner) {
            if (state.ActiveViewportModePanelId == it->first) {
                if (!it->second->LinkedViewportToolId.empty() &&
                    state.ExplicitActiveViewportToolId == it->second->LinkedViewportToolId) {
                    state.ExplicitActiveViewportToolId.clear();
                }
                state.ActiveViewportModePanelId.clear();
                state.ViewportModeSuspendedForPlay = false;
            }
            it->second->Active = false;
            it = state.EditorPanels.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = state.EntityTemplates.begin(); it != state.EntityTemplates.end();) {
        if (it->second && it->second->Owner == owner) {
            it->second->Active = false;
            it = state.EntityTemplates.erase(it);
        } else {
            ++it;
        }
    }
    state.EntityTemplateCleanupOwners.erase(owner);
    for (auto it = state.PluginIcons.begin(); it != state.PluginIcons.end();) {
        if (it->second && it->second->Owner == owner) {
            const std::string removedName = it->first;
            it->second->Active = false;
            it = state.PluginIcons.erase(it);
            if (state.EditorPanelHost.UnregisterPluginIcon) {
                Checked([&] {
                    state.EditorPanelHost.UnregisterPluginIcon(state.EditorPanelHost.User, removedName.c_str());
                    return true;
                });
            }
        } else {
            ++it;
        }
    }
    state.PluginIconCleanupOwners.erase(owner);
}

} // namespace Kite::PluginServicesDetail

namespace Kite {
using namespace Kite::PluginServicesDetail;

void PluginServiceSession::SetEditorPanelHost(const EditorPanelHostCallbacks* host, std::shared_ptr<void> lifetime) {
    if (!m_State || m_State->Thread != std::this_thread::get_id()) return;
    if (host) {
        m_State->EditorPanelHost = *host;
        m_State->EditorPanelHostLifetime = std::move(lifetime);
        if (m_State->EditorPanelHost.RegisterPluginIconSvg) {
            for (const auto& [name, icon] : m_State->PluginIcons) {
                if (!icon || !icon->Active || !m_State->Access(icon->Owner)) continue;
                Checked([&] {
                    return m_State->EditorPanelHost.RegisterPluginIconSvg(
                        m_State->EditorPanelHost.User, name.c_str(), icon->SvgContent.c_str());
                });
            }
        }
    } else {
        m_State->EditorPanelHost = {};
        m_State->EditorPanelHostLifetime.reset();
    }
}

void PluginServiceSession::GetRegisteredEditorPanels(std::vector<RegisteredEditorPanelInfo>& outPanels) const {
    outPanels.clear();
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    outPanels.reserve(m_State->EditorPanels.size());
    for (const auto& [id, panel] : m_State->EditorPanels) {
        if (!panel || !panel->Active || !m_State->Access(panel->Owner)) continue;
        RegisteredEditorPanelInfo info{};
        info.PanelId = id;
        info.Title = panel->Title;
        info.ShortLabel = panel->ShortLabel;
        info.IconName = panel->IconName;
        info.Tooltip = panel->Tooltip;
        info.LinkedViewportToolId = panel->LinkedViewportToolId;
        info.TargetComponentTypeId = panel->TargetComponentTypeId;
        info.Kind = panel->Desc.Kind;
        info.DefaultSlot = panel->Desc.DefaultSlot;
        info.SortOrder = panel->Desc.SortOrder;
        info.Owner = panel->Owner;
        info.ActiveMode = (info.Kind == SDK::EditorPanelKind::ViewportMode) &&
                          (m_State->ActiveViewportModePanelId == id);
        info.Open = (info.Kind == SDK::EditorPanelKind::ViewportMode) ? (info.ActiveMode && panel->Open) : panel->Open;
        info.HasViewportBottomBar = (panel->Desc.DrawViewportBottomBar != nullptr);
        outPanels.push_back(std::move(info));
    }
    std::sort(outPanels.begin(), outPanels.end(), [](const RegisteredEditorPanelInfo& a, const RegisteredEditorPanelInfo& b) {
        if (a.SortOrder != b.SortOrder) return a.SortOrder < b.SortOrder;
        return a.PanelId < b.PanelId;
    });
}

std::string PluginServiceSession::GetActiveViewportModePanelId() const {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id()) return {};
    return m_State->ActiveViewportModePanelId;
}

std::string PluginServiceSession::GetActiveViewportModeTitle() const {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        m_State->ActiveViewportModePanelId.empty()) {
        return {};
    }
    const auto it = m_State->EditorPanels.find(m_State->ActiveViewportModePanelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active) return {};
    return it->second->Title;
}

bool PluginServiceSession::SetActiveViewportModePanel(const char* panelId,
                                                      std::uint64_t sceneId,
                                                      std::uint64_t selectedEntityUUID,
                                                      bool isPlayMode) {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        JobSystem::GetActiveTaskDepth() != 0) {
        return false;
    }
    if (panelId && panelId[0] != '\0') {
        const auto it = m_State->EditorPanels.find(panelId);
        if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active ||
            it->second->Desc.Kind != SDK::EditorPanelKind::ViewportMode) {
            return false;
        }
    }

    if (!m_State->ActiveViewportModePanelId.empty() &&
        (!panelId || m_State->ActiveViewportModePanelId != panelId)) {
        if (const auto prevIt = m_State->EditorPanels.find(m_State->ActiveViewportModePanelId);
            prevIt != m_State->EditorPanels.end() && prevIt->second && prevIt->second->Active) {
            if (prevIt->second->Desc.OnDeactivated && m_State->Access(prevIt->second->Owner)) {
                const auto ctx = BuildContext(*m_State, *prevIt->second, sceneId, selectedEntityUUID, isPlayMode);
                Checked([&] { prevIt->second->Desc.OnDeactivated(prevIt->second->Desc.User, &ctx); return true; });
            }
            if (!prevIt->second->LinkedViewportToolId.empty() &&
                m_State->ExplicitActiveViewportToolId == prevIt->second->LinkedViewportToolId) {
                m_State->ExplicitActiveViewportToolId.clear();
            }
        }
        m_State->ActiveViewportModePanelId.clear();
        m_State->ViewportModeSuspendedForPlay = false;
    }

    if (!panelId || panelId[0] == '\0') {
        return true;
    }

    const auto nextIt = m_State->EditorPanels.find(panelId);
    if (nextIt == m_State->EditorPanels.end() || !nextIt->second || !nextIt->second->Active) return false;
    auto& nextPanel = *nextIt->second;
    const bool changing = (m_State->ActiveViewportModePanelId != nextPanel.PanelId);
    m_State->ActiveViewportModePanelId = nextPanel.PanelId;
    m_State->ViewportModeSuspendedForPlay = isPlayMode;
    nextPanel.Open = true;
    if (!nextPanel.LinkedViewportToolId.empty()) {
        m_State->ExplicitActiveViewportToolId = nextPanel.LinkedViewportToolId;
    } else {
        m_State->ExplicitActiveViewportToolId.clear();
    }
    if (changing && !isPlayMode && nextPanel.Desc.OnActivated && m_State->Access(nextPanel.Owner)) {
        const auto ctx = BuildContext(*m_State, nextPanel, sceneId, selectedEntityUUID, isPlayMode);
        Checked([&] { nextPanel.Desc.OnActivated(nextPanel.Desc.User, &ctx); return true; });
    }
    return true;
}

bool PluginServiceSession::SetEditorPanelOpen(const char* panelId, bool open) {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        !panelId || panelId[0] == '\0') {
        return false;
    }
    const auto it = m_State->EditorPanels.find(panelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active) return false;
    if (it->second->Desc.Kind == SDK::EditorPanelKind::ViewportMode) {
        return open ? SetActiveViewportModePanel(panelId, 0ull, 0ull, false)
                    : (m_State->ActiveViewportModePanelId == panelId
                           ? SetActiveViewportModePanel(nullptr, 0ull, 0ull, false)
                           : true);
    }
    it->second->Open = open;
    return true;
}

bool PluginServiceSession::IsEditorPanelOpen(const char* panelId) const {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        !panelId || panelId[0] == '\0') {
        return false;
    }
    const auto it = m_State->EditorPanels.find(panelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active) return false;
    if (it->second->Desc.Kind == SDK::EditorPanelKind::ViewportMode) {
        return m_State->ActiveViewportModePanelId == panelId && it->second->Open;
    }
    return it->second->Open;
}

void PluginServiceSession::SetViewportModeSuspendedForPlay(bool suspended,
                                                           std::uint64_t sceneId,
                                                           std::uint64_t selectedEntityUUID) {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        m_State->ViewportModeSuspendedForPlay == suspended) {
        return;
    }
    m_State->ViewportModeSuspendedForPlay = suspended;
    if (m_State->ActiveViewportModePanelId.empty()) return;
    const auto it = m_State->EditorPanels.find(m_State->ActiveViewportModePanelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active ||
        !m_State->Access(it->second->Owner)) {
        return;
    }
    if (suspended) {
        if (it->second->Desc.OnDeactivated) {
            const auto ctx = BuildContext(*m_State, *it->second, sceneId, selectedEntityUUID, true);
            Checked([&] { it->second->Desc.OnDeactivated(it->second->Desc.User, &ctx); return true; });
        }
    } else {
        if (it->second->Desc.OnActivated) {
            const auto ctx = BuildContext(*m_State, *it->second, sceneId, selectedEntityUUID, false);
            Checked([&] { it->second->Desc.OnActivated(it->second->Desc.User, &ctx); return true; });
        }
    }
}

bool PluginServiceSession::IsViewportModeSuspendedForPlay() const {
    return m_State && m_State->ViewportModeSuspendedForPlay;
}

std::uint64_t PluginServiceSession::ResolveActiveModeTargetEntity(std::uint64_t sceneId,
                                                                  std::uint64_t selectedEntityUUID) const {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        m_State->ActiveViewportModePanelId.empty()) {
        return selectedEntityUUID;
    }
    const auto it = m_State->EditorPanels.find(m_State->ActiveViewportModePanelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active) {
        return selectedEntityUUID;
    }
    return ResolveEditorPanelTargetEntity(*m_State, *it->second, sceneId, selectedEntityUUID);
}

bool PluginServiceSession::DrawRegisteredEditorPanel(const char* panelId,
                                                     std::uint64_t sceneId,
                                                     std::uint64_t selectedEntityUUID,
                                                     bool isPlayMode) {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        JobSystem::GetActiveTaskDepth() != 0 || !panelId || panelId[0] == '\0') {
        return false;
    }
    const auto it = m_State->EditorPanels.find(panelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active ||
        !m_State->Access(it->second->Owner) || !it->second->Desc.Draw) {
        return false;
    }
    auto panel = it->second;
    const auto ctx = BuildContext(*m_State, *panel, sceneId, selectedEntityUUID, isPlayMode);

    const std::uint64_t prevOwner = m_State->ActivePanelDrawingOwner;
    m_State->ActivePanelDrawingOwner = panel->Owner;
    if (m_State->EditorPanelHost.BeginPanelDrawScope) {
        Checked([&] {
            m_State->EditorPanelHost.BeginPanelDrawScope(m_State->EditorPanelHost.User, panel->Owner);
            return true;
        });
    }
    Checked([&] {
        panel->Desc.Draw(panel->Desc.User, &ctx);
        return true;
    });
    if (m_State->EditorPanelHost.EndPanelDrawScope) {
        Checked([&] {
            m_State->EditorPanelHost.EndPanelDrawScope(m_State->EditorPanelHost.User);
            return true;
        });
    }
    m_State->ActivePanelDrawingOwner = prevOwner;
    return true;
}

bool PluginServiceSession::DrawRegisteredEditorPanelBottomBar(const char* panelId,
                                                               std::uint64_t sceneId,
                                                               std::uint64_t selectedEntityUUID,
                                                               bool isPlayMode) {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        JobSystem::GetActiveTaskDepth() != 0 || !panelId || panelId[0] == '\0') {
        return false;
    }
    const auto it = m_State->EditorPanels.find(panelId);
    if (it == m_State->EditorPanels.end() || !it->second || !it->second->Active ||
        !m_State->Access(it->second->Owner) || !it->second->Desc.DrawViewportBottomBar) {
        return false;
    }
    auto panel = it->second;
    const auto ctx = BuildContext(*m_State, *panel, sceneId, selectedEntityUUID, isPlayMode);

    const std::uint64_t prevOwner = m_State->ActivePanelDrawingOwner;
    m_State->ActivePanelDrawingOwner = panel->Owner;
    if (m_State->EditorPanelHost.BeginPanelDrawScope) {
        Checked([&] {
            m_State->EditorPanelHost.BeginPanelDrawScope(m_State->EditorPanelHost.User, panel->Owner);
            return true;
        });
    }
    Checked([&] {
        panel->Desc.DrawViewportBottomBar(panel->Desc.User, &ctx);
        return true;
    });
    if (m_State->EditorPanelHost.EndPanelDrawScope) {
        Checked([&] {
            m_State->EditorPanelHost.EndPanelDrawScope(m_State->EditorPanelHost.User);
            return true;
        });
    }
    m_State->ActivePanelDrawingOwner = prevOwner;
    return true;
}

void PluginServiceSession::GetRegisteredEntityTemplates(std::vector<RegisteredEntityTemplateInfo>& outTemplates) const {
    outTemplates.clear();
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    outTemplates.reserve(m_State->EntityTemplates.size());
    for (const auto& [id, tmpl] : m_State->EntityTemplates) {
        if (!tmpl || !tmpl->Active || !m_State->Access(tmpl->Owner)) continue;
        RegisteredEntityTemplateInfo info{};
        info.TemplateId = id;
        info.DisplayName = tmpl->DisplayName;
        info.Category = tmpl->Category;
        info.IconName = tmpl->IconName;
        info.ComponentTypeId = tmpl->ComponentTypeId;
        info.ActivatePanelId = tmpl->ActivatePanelId;
        info.DefaultPosition = tmpl->DefaultPosition;
        info.SortOrder = tmpl->SortOrder;
        info.Owner = tmpl->Owner;
        outTemplates.push_back(std::move(info));
    }
    std::sort(outTemplates.begin(), outTemplates.end(), [](const RegisteredEntityTemplateInfo& a, const RegisteredEntityTemplateInfo& b) {
        if (a.SortOrder != b.SortOrder) return a.SortOrder < b.SortOrder;
        if (a.DisplayName != b.DisplayName) return a.DisplayName < b.DisplayName;
        return a.TemplateId < b.TemplateId;
    });
}

void PluginServiceSession::GetRegisteredPluginIcons(std::vector<RegisteredPluginIconInfo>& outIcons) const {
    outIcons.clear();
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id()) return;
    outIcons.reserve(m_State->PluginIcons.size());
    for (const auto& [name, icon] : m_State->PluginIcons) {
        if (!icon || !icon->Active || !m_State->Access(icon->Owner)) continue;
        RegisteredPluginIconInfo info{};
        info.IconName = name;
        info.SvgContent = icon->SvgContent;
        info.Owner = icon->Owner;
        outIcons.push_back(std::move(info));
    }
}

bool PluginServiceSession::HasComponentOnEntity(std::uint64_t sceneId,
                                                std::uint64_t entityUUID,
                                                const char* typeId) const {
    if (!m_State || !m_State->Alive || m_State->Thread != std::this_thread::get_id() ||
        sceneId == 0ull || entityUUID == 0ull || !typeId || typeId[0] == '\0') {
        return false;
    }
    PluginScene* scene = FindPluginScene(*m_State, sceneId);
    if (!scene) return false;
    const auto bIt = scene->Buckets.find(typeId);
    if (bIt == scene->Buckets.end() || !bIt->second) return false;
    const Entity ent = scene->Scene.GetEntityByUUID(UUID(entityUUID));
    if (!ent) return false;
    return bIt->second->EntityToSlot.contains(static_cast<entt::entity>(ent));
}

} // namespace Kite
