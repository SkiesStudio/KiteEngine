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

namespace KiteTerrainEditor {

void TerrainLayerPanel::Draw(const Kite::SDK::EditorServices* editor,
                             const Kite::SDK::EditorViewportToolService* viewportTools,
                             std::uint64_t owner,
                             Kite::SDK::EntityRef,
                             void* terrainComp) {
    if (!editor || !terrainComp) return;
    editor->Text(editor->User, "--- Non-Destructive Edit Layers ---");

    if (editor->Button && editor->Button(editor->User, "Select Base Layer")) {
        (void)kite_terrain_layer_set_active(terrainComp, 0u);
    }
    if (editor->Button && editor->Button(editor->User, "New Sculpt Layer")) {
        const std::uint32_t nextIdx = kite_terrain_layer_count(terrainComp) + 1u;
        char nameBuf[64]{};
        std::snprintf(nameBuf, sizeof(nameBuf), "Sculpt_%u", nextIdx);
        const std::uint32_t newId = kite_terrain_layer_create(terrainComp, nameBuf, 1u, 0u, 1.0f);
        if (newId != 0u) {
            (void)kite_terrain_layer_set_active(terrainComp, newId);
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
                if (kite_terrain_layer_set_props(terrainComp, id, blend, opacity, flags)) {
                    (void)kite_terrain_layer_recomposite_all(terrainComp);
                }
            }
        }

        if (editor->Button && i + 1u < count &&
            editor->Button(editor->User, ("MoveUp##L" + std::to_string(id)).c_str())) {
            if (kite_terrain_layer_move(terrainComp, id, i + 1u)) {
                (void)kite_terrain_layer_recomposite_all(terrainComp);
            }
        }
        if (editor->Button && (flags & 4u) == 0u &&
            editor->Button(editor->User, ("Delete##L" + std::to_string(id)).c_str())) {
            if (kite_terrain_layer_remove(terrainComp, id)) {
                (void)kite_terrain_layer_recomposite_all(terrainComp);
            }
        }
    }
}

} // namespace KiteTerrainEditor
