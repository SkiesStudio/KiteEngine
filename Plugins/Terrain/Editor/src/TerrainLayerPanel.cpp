#include <KiteTerrainEditor/TerrainLayerPanel.hpp>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#if defined(_WIN32)
#define KITE_TERRAIN_IMPORT extern "C" __declspec(dllimport)
#else
#define KITE_TERRAIN_IMPORT extern "C"
#endif

KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_layer_create(void*, const char*, std::uint8_t, std::uint8_t, float) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_remove(void*, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_layer_count(const void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_get_info(const void*, std::uint32_t, std::uint32_t*, std::uint8_t*,
                                                     std::uint8_t*, float*, std::uint32_t*, std::uint64_t*,
                                                     char*, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_set_props(void*, std::uint32_t, std::uint8_t, float, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_set_active(void*, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_layer_get_active(const void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_move(void*, std::uint32_t, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_recomposite_all(void*) noexcept;
KITE_TERRAIN_IMPORT void* kite_terrain_layer_stack_snapshot_capture(const void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_layer_stack_snapshot_restore(void*, const void*) noexcept;
KITE_TERRAIN_IMPORT void kite_terrain_layer_stack_snapshot_destroy(void*) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_layer_stack_snapshot_bytes(const void*) noexcept;
KITE_TERRAIN_IMPORT void* kite_terrain_take_last_erosion_undo_pair(void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_erosion_undo_apply(void*, const void*, bool) noexcept;
KITE_TERRAIN_IMPORT void kite_terrain_erosion_undo_destroy(void*) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_erosion_undo_bytes(const void*) noexcept;

namespace KiteTerrainEditor {

bool TerrainLayerPanel::PushSnapshotUndo(const Kite::SDK::RuntimeServices* runtime,
                                         const Kite::SDK::EditorViewportToolService* viewportTools,
                                         std::uint64_t owner,
                                         Kite::SDK::EntityRef entity,
                                         const char* label,
                                         void* beforeSnap,
                                         void* afterSnap) {
    auto destroyBoth = [&]() {
        if (beforeSnap) kite_terrain_layer_stack_snapshot_destroy(beforeSnap);
        if (afterSnap) kite_terrain_layer_stack_snapshot_destroy(afterSnap);
    };
    if (!runtime || !runtime->GetComponent || !viewportTools || !viewportTools->PushPluginUndoCommand ||
        owner == 0u || entity.Scene == 0u || entity.Entity == 0u || !beforeSnap || !afterSnap) {
        destroyBoth();
        return false;
    }
    struct LayerSnapshotUndoPayload {
        const Kite::SDK::RuntimeServices* Runtime = nullptr;
        std::uint64_t Owner = 0u;
        Kite::SDK::EntityRef Entity{};
        void* BeforeSnap = nullptr;
        void* AfterSnap = nullptr;
    };
    auto* payload = new LayerSnapshotUndoPayload{runtime, owner, entity, beforeSnap, afterSnap};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = kite_terrain_layer_stack_snapshot_bytes(beforeSnap) +
                        kite_terrain_layer_stack_snapshot_bytes(afterSnap);
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<LayerSnapshotUndoPayload*>(d);
        if (!p || !p->Runtime || !p->Runtime->GetComponent) return false;
        void* comp = p->Runtime->GetComponent(
            p->Runtime->User, p->Owner, p->Entity, "kite.terrain/Terrain");
        return comp && kite_terrain_layer_stack_snapshot_restore(comp, p->BeforeSnap);
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<LayerSnapshotUndoPayload*>(d);
        if (!p || !p->Runtime || !p->Runtime->GetComponent) return false;
        void* comp = p->Runtime->GetComponent(
            p->Runtime->User, p->Owner, p->Entity, "kite.terrain/Terrain");
        return comp && kite_terrain_layer_stack_snapshot_restore(comp, p->AfterSnap);
    };
    cb.Destroy = [](void* d) {
        auto* p = static_cast<LayerSnapshotUndoPayload*>(d);
        if (p) {
            if (p->BeforeSnap) kite_terrain_layer_stack_snapshot_destroy(p->BeforeSnap);
            if (p->AfterSnap) kite_terrain_layer_stack_snapshot_destroy(p->AfterSnap);
            delete p;
        }
    };
    if (viewportTools->PushPluginUndoCommand(
            viewportTools->User, owner, entity.Scene, label ? label : "Terrain Layer Edit", &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        destroyBoth();
        delete payload;
        return false;
    }
    return true;
}

std::uint32_t TerrainLayerPanel::FlushPendingErosionUndo(const Kite::SDK::RuntimeServices* runtime,
                                                         const Kite::SDK::EditorViewportToolService* viewportTools,
                                                         std::uint64_t owner,
                                                         Kite::SDK::EntityRef entity,
                                                         void* terrainComp) {
    if (!terrainComp) return 0u;
    void* pair = kite_terrain_take_last_erosion_undo_pair(terrainComp);
    if (!pair) return 0u;
    const std::uint32_t bytes = kite_terrain_erosion_undo_bytes(pair);
    if (!runtime || !runtime->GetComponent || !viewportTools || !viewportTools->PushPluginUndoCommand ||
        owner == 0u || entity.Scene == 0u || entity.Entity == 0u) {
        kite_terrain_erosion_undo_destroy(pair);
        return 0u;
    }
    struct ErosionUndoPayload {
        const Kite::SDK::RuntimeServices* Runtime = nullptr;
        std::uint64_t Owner = 0u;
        Kite::SDK::EntityRef Entity{};
        void* Pair = nullptr;
    };
    auto* payload = new ErosionUndoPayload{runtime, owner, entity, pair};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = bytes;
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<ErosionUndoPayload*>(d);
        if (!p || !p->Runtime || !p->Runtime->GetComponent) return false;
        void* comp = p->Runtime->GetComponent(
            p->Runtime->User, p->Owner, p->Entity, "kite.terrain/Terrain");
        return comp && kite_terrain_erosion_undo_apply(comp, p->Pair, false);
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<ErosionUndoPayload*>(d);
        if (!p || !p->Runtime || !p->Runtime->GetComponent) return false;
        void* comp = p->Runtime->GetComponent(
            p->Runtime->User, p->Owner, p->Entity, "kite.terrain/Terrain");
        return comp && kite_terrain_erosion_undo_apply(comp, p->Pair, true);
    };
    cb.Destroy = [](void* d) {
        auto* p = static_cast<ErosionUndoPayload*>(d);
        if (p) {
            if (p->Pair) kite_terrain_erosion_undo_destroy(p->Pair);
            delete p;
        }
    };
    if (viewportTools->PushPluginUndoCommand(
            viewportTools->User, owner, entity.Scene, "Terrain Erosion", &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        kite_terrain_erosion_undo_destroy(pair);
        delete payload;
        return 0u;
    }
    return bytes;
}

void TerrainLayerPanel::Draw(const Kite::SDK::EditorServices* editor,
                             const Kite::SDK::RuntimeServices* runtime,
                             const Kite::SDK::EditorViewportToolService* viewportTools,
                             std::uint64_t owner,
                             Kite::SDK::EntityRef entity,
                             void* terrainComp) {
    if (!editor || !terrainComp) return;
    editor->Text(editor->User, "--- Non-Destructive Edit Layers ---");

    if (editor->Button && editor->Button(editor->User, "Select Base Layer")) {
        (void)kite_terrain_layer_set_active(terrainComp, 0u);
    }
    if (editor->Button && editor->Button(editor->User, "New Sculpt Layer")) {
        void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
        const std::uint32_t nextIdx = kite_terrain_layer_count(terrainComp) + 1u;
        char nameBuf[64]{};
        std::snprintf(nameBuf, sizeof(nameBuf), "Sculpt_%u", nextIdx);
        const std::uint32_t newId = kite_terrain_layer_create(terrainComp, nameBuf, 1u, 0u, 1.0f);
        if (newId != 0u) {
            (void)kite_terrain_layer_set_active(terrainComp, newId);
            void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
            (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Create Terrain Layer", before, after);
        } else if (before) {
            kite_terrain_layer_stack_snapshot_destroy(before);
        }
    }

    const std::uint32_t activeId = kite_terrain_layer_get_active(terrainComp);
    const std::uint32_t count = kite_terrain_layer_count(terrainComp);
    for (std::uint32_t i = 0u; i < count; ++i) {
        std::uint32_t id = 0u, flags = 0u;
        std::uint8_t kind = 0u, blend = 0u;
        float opacity = 1.0f;
        std::uint64_t splineId = 0u;
        char nameBuf[96]{};
        if (!kite_terrain_layer_get_info(terrainComp, i, &id, &kind, &blend, &opacity, &flags, &splineId,
                                         nameBuf, sizeof(nameBuf))) {
            continue;
        }
        char header[160]{};
        std::snprintf(header, sizeof(header), "%s%s [%u]",
                      (id == activeId) ? "* " : "  ", nameBuf, id);
        editor->Text(editor->User, header);

        if (editor->Button && id != activeId && editor->Button(editor->User, ("Activate " + std::to_string(id)).c_str())) {
            (void)kite_terrain_layer_set_active(terrainComp, id);
        }

        if (viewportTools && owner != 0u) {
            static const char* kBlendNames[] = {"Add", "Max", "Min", "Alpha"};
            std::int32_t blendIdx = static_cast<std::int32_t>(blend);
            bool changed = false;
            if (viewportTools->Combo &&
                viewportTools->Combo(viewportTools->User, owner,
                                     ("Blend##L" + std::to_string(id)).c_str(), &blendIdx, kBlendNames, 4u)) {
                blend = static_cast<std::uint8_t>(std::clamp(blendIdx, 0, 3));
                changed = true;
            }
            if (viewportTools->SliderFloat &&
                viewportTools->SliderFloat(viewportTools->User, owner,
                                           ("Opacity##L" + std::to_string(id)).c_str(), &opacity, 0.0f, 1.0f)) {
                changed = true;
            }
            std::uint8_t vis = (flags & 1u) ? 1u : 0u;
            if (viewportTools->Checkbox &&
                viewportTools->Checkbox(viewportTools->User, owner,
                                        ("Visible##L" + std::to_string(id)).c_str(), &vis)) {
                flags = vis ? (flags | 1u) : (flags & ~1u);
                changed = true;
            }
            std::uint8_t solo = (flags & 2u) ? 1u : 0u;
            if (viewportTools->Checkbox &&
                viewportTools->Checkbox(viewportTools->User, owner,
                                        ("Solo##L" + std::to_string(id)).c_str(), &solo)) {
                flags = solo ? (flags | 2u) : (flags & ~2u);
                changed = true;
            }
            std::uint8_t locked = (flags & 4u) ? 1u : 0u;
            if (viewportTools->Checkbox &&
                viewportTools->Checkbox(viewportTools->User, owner,
                                        ("Locked##L" + std::to_string(id)).c_str(), &locked)) {
                flags = locked ? (flags | 4u) : (flags & ~4u);
                changed = true;
            }
            if (changed) {
                void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                if (kite_terrain_layer_set_props(terrainComp, id, blend, opacity, flags)) {
                    (void)kite_terrain_layer_recomposite_all(terrainComp);
                    void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                    (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Edit Terrain Layer Props", before, after);
                } else if (before) {
                    kite_terrain_layer_stack_snapshot_destroy(before);
                }
            }
        }

        if (editor->Button && i + 1u < count &&
            editor->Button(editor->User, ("MoveUp##L" + std::to_string(id)).c_str())) {
            void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
            if (kite_terrain_layer_move(terrainComp, id, i + 1u)) {
                (void)kite_terrain_layer_recomposite_all(terrainComp);
                void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Reorder Terrain Layer", before, after);
            } else if (before) {
                kite_terrain_layer_stack_snapshot_destroy(before);
            }
        }
        if (editor->Button && (flags & 4u) == 0u &&
            editor->Button(editor->User, ("Delete##L" + std::to_string(id)).c_str())) {
            void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
            if (kite_terrain_layer_remove(terrainComp, id)) {
                (void)kite_terrain_layer_recomposite_all(terrainComp);
                void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Delete Terrain Layer", before, after);
            } else if (before) {
                kite_terrain_layer_stack_snapshot_destroy(before);
            }
        }
    }
}

void TerrainLayerPanel::DrawInPanel(const Kite::SDK::EditorPanelService* panels,
                                    const Kite::SDK::RuntimeServices* runtime,
                                    const Kite::SDK::EditorViewportToolService* viewportTools,
                                    std::uint64_t owner,
                                    Kite::SDK::EntityRef entity,
                                    void* terrainComp) {
    if (!panels || owner == 0ull || !terrainComp) return;

    if (panels->Button && panels->Button(panels->User, owner, "Base Layer")) {
        (void)kite_terrain_layer_set_active(terrainComp, 0u);
    }
    if (panels->SameLine) {
        panels->SameLine(panels->User, owner, 6.0f);
    }
    if (panels->Button && panels->Button(panels->User, owner, "+ New Sculpt Layer")) {
        void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
        const std::uint32_t nextIdx = kite_terrain_layer_count(terrainComp) + 1u;
        char nameBuf[64]{};
        std::snprintf(nameBuf, sizeof(nameBuf), "Sculpt_%u", nextIdx);
        const std::uint32_t newId = kite_terrain_layer_create(terrainComp, nameBuf, 1u, 0u, 1.0f);
        if (newId != 0u) {
            (void)kite_terrain_layer_set_active(terrainComp, newId);
            void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
            (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Create Terrain Layer", before, after);
        } else if (before) {
            kite_terrain_layer_stack_snapshot_destroy(before);
        }
    }

    if (panels->Separator) {
        panels->Separator(panels->User, owner);
    }

    const std::uint32_t activeId = kite_terrain_layer_get_active(terrainComp);
    const std::uint32_t count = kite_terrain_layer_count(terrainComp);
    if (count == 0u) {
        if (panels->TextColored) {
            panels->TextColored(panels->User, owner, Kite::SDK::EditorPanelTone::Muted,
                                "No non-destructive edit layers yet.");
        }
        return;
    }

    for (std::uint32_t i = 0u; i < count; ++i) {
        std::uint32_t id = 0u, flags = 0u;
        std::uint8_t kind = 0u, blend = 0u;
        float opacity = 1.0f;
        std::uint64_t splineId = 0u;
        char nameBuf[96]{};
        if (!kite_terrain_layer_get_info(terrainComp, i, &id, &kind, &blend, &opacity, &flags, &splineId,
                                         nameBuf, sizeof(nameBuf))) {
            continue;
        }
        char header[160]{};
        std::snprintf(header, sizeof(header), "%s [%u]%s##LayerSec_%u",
                      nameBuf, id, (id == activeId) ? " (Active)" : "", id);
        if (panels->SectionHeader &&
            !panels->SectionHeader(panels->User, owner, header, id == activeId)) {
            continue;
        }

        if (id != activeId && panels->Button &&
            panels->Button(panels->User, owner, ("Set Active##L" + std::to_string(id)).c_str())) {
            (void)kite_terrain_layer_set_active(terrainComp, id);
        }

        static const char* const kBlendNames[] = {"Add", "Max", "Min", "Alpha"};
        std::int32_t blendIdx = static_cast<std::int32_t>(blend);
        bool changed = false;
        if (panels->Combo &&
            panels->Combo(panels->User, owner, ("Blend##L" + std::to_string(id)).c_str(),
                          &blendIdx, kBlendNames, 4u)) {
            blend = static_cast<std::uint8_t>(std::clamp(blendIdx, 0, 3));
            changed = true;
        }
        if (panels->SliderFloat &&
            panels->SliderFloat(panels->User, owner, ("Opacity##L" + std::to_string(id)).c_str(),
                                &opacity, 0.0f, 1.0f)) {
            changed = true;
        }

        std::uint8_t vis = (flags & 1u) ? 1u : 0u;
        if (panels->Checkbox &&
            panels->Checkbox(panels->User, owner, ("Visible##L" + std::to_string(id)).c_str(), &vis)) {
            flags = vis ? (flags | 1u) : (flags & ~1u);
            changed = true;
        }
        std::uint8_t solo = (flags & 2u) ? 1u : 0u;
        if (panels->Checkbox &&
            panels->Checkbox(panels->User, owner, ("Solo##L" + std::to_string(id)).c_str(), &solo)) {
            flags = solo ? (flags | 2u) : (flags & ~2u);
            changed = true;
        }
        std::uint8_t locked = (flags & 4u) ? 1u : 0u;
        if (panels->Checkbox &&
            panels->Checkbox(panels->User, owner, ("Locked##L" + std::to_string(id)).c_str(), &locked)) {
            flags = locked ? (flags | 4u) : (flags & ~4u);
            changed = true;
        }

        if (changed) {
            void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
            if (kite_terrain_layer_set_props(terrainComp, id, blend, opacity, flags)) {
                (void)kite_terrain_layer_recomposite_all(terrainComp);
                void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Edit Terrain Layer Props", before, after);
            } else if (before) {
                kite_terrain_layer_stack_snapshot_destroy(before);
            }
        }

        if (i + 1u < count && panels->Button &&
            panels->Button(panels->User, owner, ("Move Up##L" + std::to_string(id)).c_str())) {
            void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
            if (kite_terrain_layer_move(terrainComp, id, i + 1u)) {
                (void)kite_terrain_layer_recomposite_all(terrainComp);
                void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Reorder Terrain Layer", before, after);
            } else if (before) {
                kite_terrain_layer_stack_snapshot_destroy(before);
            }
        }
        if ((flags & 4u) == 0u && panels->Button) {
            if (i + 1u < count && panels->SameLine) {
                panels->SameLine(panels->User, owner, 6.0f);
            }
            if (panels->Button(panels->User, owner, ("Delete##L" + std::to_string(id)).c_str())) {
                void* before = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                if (kite_terrain_layer_remove(terrainComp, id)) {
                    (void)kite_terrain_layer_recomposite_all(terrainComp);
                    void* after = kite_terrain_layer_stack_snapshot_capture(terrainComp);
                    (void)PushSnapshotUndo(runtime, viewportTools, owner, entity, "Delete Terrain Layer", before, after);
                } else if (before) {
                    kite_terrain_layer_stack_snapshot_destroy(before);
                }
            }
        }
    }
}

} // namespace KiteTerrainEditor
