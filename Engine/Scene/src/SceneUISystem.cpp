#include <Axle/SceneUISystem.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/UI/UIParser.hpp>
#include <Axle/Log.hpp>

#include <algorithm>
#include <filesystem>

namespace Axle {

    namespace {

        std::filesystem::path ResolveCanvasAssetPath(const UICanvasComponent& comp) {
            if (static_cast<uint64_t>(comp.AssetHandle) != 0) {
                const auto tracked = AssetManager::GetAssetPath(comp.AssetHandle);
                if (!tracked.empty()) return tracked;
            }
            if (!comp.AssetPath.empty()) {
                return FileSystem::ResolveAssetPath(PathFromUtf8(comp.AssetPath));
            }
            if (comp.Document && !comp.Document->GetFilePath().empty()) {
                return FileSystem::ResolveAssetPath(PathFromUtf8(comp.Document->GetFilePath()));
            }
            return {};
        }

        UICanvasMapping BuildCanvasMappingForComponent(
            const UICanvasComponent& comp,
            const glm::vec2& viewportOrigin,
            const glm::vec2& viewportSize,
            float dpiScale
        ) {
            UICanvasMappingDesc desc;
            if (comp.Definition) {
                if (const auto* rootDef = comp.Definition->FindNode(comp.Definition->RootUID)) {
                    desc.ReferenceResolution = rootDef->ReferenceResolution;
                    desc.ScaleMode = rootDef->ScaleMode;
                    desc.MatchWidthOrHeight = rootDef->MatchWidthOrHeight;
                }
            }
            desc.ViewportOrigin = viewportOrigin;
            desc.ViewportSize = viewportSize;
            desc.DPIScale = (dpiScale > 0.0f) ? dpiScale : 1.0f;
            return UICanvasMapping::Build(desc);
        }

    } // namespace

    bool SceneUISystem::EnsureCanvasLoaded(UICanvasComponent& comp, bool allowHotReload) {
        if (allowHotReload && comp.Document && !comp.AssetPath.empty()) {
            if (comp.Document->CheckAndHotReload()) {
                auto reloadedDef = std::make_shared<const UIDocumentDef>(comp.Document->ToDefinition());
                comp.Definition = reloadedDef;
                comp.Instance = std::make_shared<UIInstance>(reloadedDef);
                if (reloadedDef->FileIdentityUUID != 0) {
                    comp.AssetHandle = UUID(reloadedDef->FileIdentityUUID);
                }
                return true;
            }
        }

        if (comp.Definition && comp.Instance) {
            return true;
        }

        if (comp.Definition && !comp.Instance) {
            comp.Instance = std::make_shared<UIInstance>(comp.Definition);
            return true;
        }

        // Hydrate cleanly from disk or VFS .axlepak
        const std::filesystem::path resolvedPath = ResolveCanvasAssetPath(comp);
        if (!resolvedPath.empty()) {
            UIDocumentDef loadedDef;
            UIValidationDiagnostic diag;
            bool loaded = false;

            const std::string rawText = FileSystem::ReadTextFile(resolvedPath);
            if (!rawText.empty()) {
                loaded = UIParser::ParseDefinition(rawText, loadedDef, &diag);
                if (loaded) {
                    uint64_t identity = 0;
                    if (FileSystem::ParseFileIdentity(rawText, identity) && identity != 0) {
                        loadedDef.FileIdentityUUID = identity;
                    }
                }
            } else if (!comp.AssetPath.empty()) {
                const std::string directText = FileSystem::ReadTextFile(PathFromUtf8(comp.AssetPath));
                if (!directText.empty()) {
                    loaded = UIParser::ParseDefinition(directText, loadedDef, &diag);
                    if (loaded) {
                        uint64_t identity = 0;
                        if (FileSystem::ParseFileIdentity(directText, identity) && identity != 0) {
                            loadedDef.FileIdentityUUID = identity;
                        }
                    }
                }
            }

            if (loaded) {
                auto sharedDef = std::make_shared<const UIDocumentDef>(std::move(loadedDef));
                comp.Definition = sharedDef;
                comp.Instance = std::make_shared<UIInstance>(sharedDef);
                if (sharedDef->FileIdentityUUID != 0) {
                    comp.AssetHandle = UUID(sharedDef->FileIdentityUUID);
                }
                return true;
            }
        }

        // Transitional bridge fallback for procedurally authored in-memory UIDocument fixtures
        if (comp.Document && comp.Document->GetRootNode()) {
            auto bridgedDef = std::make_shared<const UIDocumentDef>(comp.Document->ToDefinition());
            comp.Definition = bridgedDef;
            comp.Instance = std::make_shared<UIInstance>(bridgedDef);
            comp.Instance->SetDefaultFont(comp.Document->GetDefaultFont());
            return true;
        }

        return false;
    }

    bool SceneUISystem::ValidateCanvasResources(
        const UICanvasComponent& comp,
        std::vector<UIValidationDiagnostic>* outDiagnostics
    ) {
        if (!comp.Instance) {
            return comp.Definition == nullptr;
        }
        const auto& diags = comp.Instance->GetResourceDiagnostics();
        if (outDiagnostics) {
            outDiagnostics->insert(outDiagnostics->end(), diags.begin(), diags.end());
        }
        return !comp.Instance->HasMissingRequiredResources();
    }

    std::vector<SceneUISystem::CanvasEntry> SceneUISystem::CollectSortedCanvases(
        Scene& scene,
        const glm::vec2& viewportSize,
        const glm::vec2& viewportOrigin,
        float dpiScale,
        bool isRuntimeView,
        bool allowHotReload,
        std::string_view renderTargetFilter
    ) {
        std::vector<CanvasEntry> entries;
        auto& registry = scene.GetRegistry();
        auto view = registry.view<UICanvasComponent>();

        for (auto ent : view) {
            if (!IsEntityVisible(registry, ent, isRuntimeView)) continue;
            auto& comp = view.get<UICanvasComponent>(ent);
            if (!comp.Visible) continue;
            if (comp.RenderTargetId != renderTargetFilter) continue;
            if (!EnsureCanvasLoaded(comp, allowHotReload)) continue;
            if (!comp.Instance) continue;

            UUID entityUuid = 0;
            if (registry.all_of<IDComponent>(ent)) {
                entityUuid = registry.get<IDComponent>(ent).ID;
            }

            CanvasEntry entry;
            entry.SortOrder = comp.SortOrder;
            entry.EntityUUID = entityUuid;
            entry.EntityHandle = ent;
            entry.Comp = &comp;
            entry.Mapping = BuildCanvasMappingForComponent(comp, viewportOrigin, viewportSize, dpiScale);
            if (entry.Mapping.IsValid) {
                entries.push_back(std::move(entry));
            }
        }

        std::sort(entries.begin(), entries.end(), [](const CanvasEntry& a, const CanvasEntry& b) {
            if (a.SortOrder != b.SortOrder) return a.SortOrder < b.SortOrder;
            const uint64_t au = static_cast<uint64_t>(a.EntityUUID);
            const uint64_t bu = static_cast<uint64_t>(b.EntityUUID);
            if (au != bu) return au < bu;
            return static_cast<uint32_t>(a.EntityHandle) < static_cast<uint32_t>(b.EntityHandle);
        });

        return entries;
    }

    void SceneUISystem::BuildScopedDataContext(
        Scene& scene,
        Entity canvasEntity,
        const UICanvasComponent& comp,
        UIDataContext& outScoped
    ) {
        outScoped.Clear();
        outScoped.SetParentContext(&scene.GetUIDataContext());

        Entity targetEntity = comp.GetDataSourceEntity(&scene, canvasEntity);
        if (!targetEntity || !targetEntity.HasComponent<ScriptStackComponent>()) {
            return;
        }

        auto& stack = targetEntity.GetComponent<ScriptStackComponent>();
        for (auto& slot : stack.Slots) {
            if (!slot.Enabled) continue;
            if (slot.FloatFields.empty() && slot.IntFields.empty() &&
                slot.BoolFields.empty() && slot.StringFields.empty() &&
                !slot.ScriptName.empty()) {
                slot.Bind(slot.ScriptName, false);
            }
            slot.SyncFieldsFromInstance();
            for (const auto& [name, val] : slot.FloatFields) outScoped.SetFloat(name, val);
            for (const auto& [name, val] : slot.IntFields) outScoped.SetInt(name, val);
            for (const auto& [name, val] : slot.BoolFields) outScoped.SetBool(name, val);
            for (const auto& [name, val] : slot.StringFields) outScoped.SetString(name, val);
        }
    }

    SceneUIFrameResult SceneUISystem::ProcessInputAndQueueActions(
        Scene& scene,
        const SceneUIPointerState& input,
        const glm::vec2& viewportSize,
        float dpiScale,
        std::vector<PendingSceneUIAction>& outPendingActions,
        bool isRuntimeView,
        bool allowHotReload
    ) {
        SceneUIFrameResult result;
        if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f) return result;

        auto canvases = CollectSortedCanvases(scene, viewportSize, input.ViewportOrigin, dpiScale, isRuntimeView, allowHotReload, "");
        result.ActiveCanvasCount = canvases.size();
        if (canvases.empty()) return result;

        const uint64_t sceneEpoch = scene.GetLifetime() ? scene.GetLifetime()->Epoch.load(std::memory_order_acquire) : 0;
        const u32 sceneGen = scene.GetSceneGeneration();

        // Update bindings & layout before hit-testing so dynamic visibility/size changes take effect this frame
        for (auto& entry : canvases) {
            Entity canvasEnt{ entry.EntityHandle, &scene };
            UIDataContext scopedCtx;
            BuildScopedDataContext(scene, canvasEnt, *entry.Comp, scopedCtx);
            entry.Comp->Instance->EvaluateBindings(scopedCtx);
            entry.Comp->Instance->UpdateLayout(entry.Mapping);
        }

        // Arbitrate pointer front-to-back (highest SortOrder first)
        bool blockedLowerCanvases = false;
        for (auto it = canvases.rbegin(); it != canvases.rend(); ++it) {
            auto& entry = *it;
            auto& inst = *entry.Comp->Instance;

            if (blockedLowerCanvases || !input.PointerInsideViewport) {
                UIPointerInput clearInput;
                clearInput.LogicalPos = { -1e6f, -1e6f };
                clearInput.MouseDown = false;
                clearInput.MouseJustPressed = false;
                clearInput.MouseJustReleased = input.MouseJustReleased;
                inst.ProcessPointer(clearInput, nullptr);
                continue;
            }

            UIPointerInput ptrInput;
            ptrInput.LogicalPos = entry.Mapping.ViewportToLogical(input.ViewportPos);
            ptrInput.MouseDown = input.MouseDown;
            ptrInput.MouseJustPressed = input.MouseJustPressed;
            ptrInput.MouseJustReleased = input.MouseJustReleased;
            ptrInput.WheelDeltaY = input.WheelDeltaY;

            std::vector<QueuedUIAction> localActions;
            const bool consumed = inst.ProcessPointer(ptrInput, &localActions);
            for (const auto& act : localActions) {
                outPendingActions.push_back(PendingSceneUIAction{
                    sceneEpoch,
                    sceneGen,
                    entry.EntityUUID,
                    entry.Comp->Definition,
                    act.SourceNodeUID,
                    act.ActionName
                });
            }

            if (consumed) {
                result.ConsumedPointer = true;
                blockedLowerCanvases = true;
            }
        }

        // Keyboard / Gamepad focus navigation targets topmost interactive canvas with focus or enabled buttons
        const bool hasNavCmd = input.NavUp || input.NavDown || input.NavLeft || input.NavRight || input.NavActivate;
        if (hasNavCmd) {
            CanvasEntry* focusTarget = nullptr;
            for (auto it = canvases.rbegin(); it != canvases.rend(); ++it) {
                if (it->Comp->Instance->GetFocusedNodeUID() != kInvalidNodeUID) {
                    focusTarget = &(*it);
                    break;
                }
            }
            if (!focusTarget) {
                for (auto it = canvases.rbegin(); it != canvases.rend(); ++it) {
                    focusTarget = &(*it);
                    break;
                }
            }

            if (focusTarget && focusTarget->Comp && focusTarget->Comp->Instance) {
                auto& inst = *focusTarget->Comp->Instance;
                if (input.NavUp) result.HandledKeyboardNav |= inst.NavigateFocus("up");
                if (input.NavDown) result.HandledKeyboardNav |= inst.NavigateFocus("down");
                if (input.NavLeft) result.HandledKeyboardNav |= inst.NavigateFocus("left");
                if (input.NavRight) result.HandledKeyboardNav |= inst.NavigateFocus("right");
                if (input.NavActivate) {
                    std::vector<QueuedUIAction> localActions;
                    if (inst.ActivateFocusedButton(&localActions)) {
                        result.HandledKeyboardNav = true;
                        for (const auto& act : localActions) {
                            outPendingActions.push_back(PendingSceneUIAction{
                                sceneEpoch,
                                sceneGen,
                                focusTarget->EntityUUID,
                                focusTarget->Comp->Definition,
                                act.SourceNodeUID,
                                act.ActionName
                            });
                        }
                    }
                }
            }
        }

        return result;
    }

    size_t SceneUISystem::DrainUIActions(Scene& scene, std::vector<PendingSceneUIAction>& queue) {
        if (queue.empty()) return 0;

        std::vector<PendingSceneUIAction> localQueue;
        localQueue.swap(queue);

        size_t executed = 0;
        for (const auto& item : localQueue) {
            if (item.ActionName.empty()) continue;

            const uint64_t currentEpoch = scene.GetLifetime()
                ? scene.GetLifetime()->Epoch.load(std::memory_order_acquire)
                : 0;
            if (item.SceneLifetimeEpoch != 0 && currentEpoch != item.SceneLifetimeEpoch) {
                continue;
            }
            if (scene.GetSceneGeneration() != item.SceneGeneration) {
                continue;
            }

            Entity canvasEnt = scene.GetEntityByUUID(item.CanvasEntityUUID);
            if (!canvasEnt || !canvasEnt.HasComponent<UICanvasComponent>()) {
                continue;
            }
            const auto& comp = canvasEnt.GetComponent<UICanvasComponent>();
            if (!comp.Visible || !comp.Instance) {
                continue;
            }
            if (item.SourceDef && comp.Definition && item.SourceDef != comp.Definition) {
                continue;
            }

            if (scene.GetUIDataContext().TriggerAction(item.ActionName)) {
                ++executed;
            }
        }
        return executed;
    }

    bool SceneUISystem::EvaluateAndRender(
        Scene& scene,
        Canvas2D& canvas,
        const glm::vec2& viewportSize,
        float dpiScale,
        bool isRuntimeView,
        bool allowHotReload,
        std::string_view renderTargetFilter
    ) {
        if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f) return false;

        auto canvases = CollectSortedCanvases(
            scene, viewportSize, { 0.0f, 0.0f }, dpiScale, isRuntimeView, allowHotReload, renderTargetFilter);
        if (canvases.empty()) return false;

        canvas.Init();
        const glm::vec2 physicalExtent = viewportSize * ((dpiScale > 0.0f) ? dpiScale : 1.0f);
        canvas.BeginCanvas(physicalExtent, 1.0f);

        bool renderedAny = false;
        for (auto& entry : canvases) {
            Entity canvasEnt{ entry.EntityHandle, &scene };
            UIDataContext scopedCtx;
            BuildScopedDataContext(scene, canvasEnt, *entry.Comp, scopedCtx);

            auto& inst = *entry.Comp->Instance;
            inst.EvaluateBindings(scopedCtx);
            inst.UpdateLayout(entry.Mapping);
            canvas.SetDPIScale(inst.GetComputedDPIScale());
            inst.Render(canvas);
            renderedAny = true;
        }

        canvas.EndCanvas();
        return renderedAny;
    }

} // namespace Axle
