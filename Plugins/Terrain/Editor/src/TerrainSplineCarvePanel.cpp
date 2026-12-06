#include "TerrainEditorInternal.hpp"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace KiteTerrainEditor::detail {

std::uint32_t PushSplineCarveSnapshotUndo(std::uint64_t sceneId,
                                          std::uint64_t terrainEntityId,
                                          const char* label,
                                          void* snap) {
    if (!snap) return 0u;
    auto& st = EdState();
    const std::uint32_t bytes = kite_terrain_carve_undo_bytes(snap);
    if (st.ViewportTools && st.ViewportTools->PushPluginUndoCommand && st.Owner != 0u) {
        struct CarveUndoPayload {
            std::uint64_t SceneId = 0u;
            std::uint64_t EntityId = 0u;
            void* Snapshot = nullptr;
        };
        auto* payload = new CarveUndoPayload{sceneId, terrainEntityId, snap};
        Kite::SDK::PluginUndoCallbacksPOD cb{};
        cb.StructSize = sizeof(cb);
        cb.Version = Kite::SDK::Version;
        cb.Data = payload;
        cb.EstimatedBytes = bytes;
        cb.Undo = [](void* d) -> bool {
            auto* p = static_cast<CarveUndoPayload*>(d);
            void* c = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
            return c && kite_terrain_carve_undo_apply(c, p->Snapshot, false);
        };
        cb.Redo = [](void* d) -> bool {
            auto* p = static_cast<CarveUndoPayload*>(d);
            void* c = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
            return c && kite_terrain_carve_undo_apply(c, p->Snapshot, true);
        };
        cb.Destroy = [](void* d) {
            auto* p = static_cast<CarveUndoPayload*>(d);
            if (p) {
                kite_terrain_carve_undo_destroy(p->Snapshot);
                delete p;
            }
        };
        if (st.ViewportTools->PushPluginUndoCommand(
                st.ViewportTools->User, st.Owner, sceneId, label, &cb) !=
            Kite::SDK::EditorViewportToolStatus::Ok) {
            kite_terrain_carve_undo_destroy(snap);
            delete payload;
        }
    } else {
        kite_terrain_carve_undo_destroy(snap);
    }
    return bytes;
}

void DrawTerrainSplineCarvePopover(const Kite::SDK::EditorPanelService* panels,
                                   std::uint64_t owner,
                                   std::uint64_t sceneId,
                                   std::uint64_t entityId,
                                   void* terrainComp) {
    if (!panels || owner == 0ull || !terrainComp) return;
    auto& st = EdState();

    if (panels->TextColored) {
        panels->TextColored(panels->User, owner, Kite::SDK::EditorPanelTone::Accent, "Spline & River Carve 2.0");
    }
    if (panels->Separator) panels->Separator(panels->User, owner);

    std::vector<std::uint64_t> splineIds(64u, 0ull);
    std::uint32_t splineCount = 0u;
    std::vector<std::uint64_t> juncIds(64u, 0ull);
    std::uint32_t juncCount = 0u;

    if (st.BusService && st.BusService->QueryPluginInterface && sceneId != 0ull) {
        if (const auto* sApi = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
                st.BusService->QueryPluginInterface(
                    st.BusService->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                    sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
            sApi && sApi->ListSceneSplines) {
            splineCount = std::min<std::uint32_t>(
                64u, sApi->ListSceneSplines(sApi->User, sceneId, splineIds.data(), 64u));
        }
        if (const auto* jApi = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
                st.BusService->QueryPluginInterface(
                    st.BusService->User, owner, Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
                    sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)));
            jApi && jApi->ListSceneJunctions) {
            juncCount = std::min<std::uint32_t>(
                64u, jApi->ListSceneJunctions(jApi->User, sceneId, juncIds.data(), 64u));
        }
    }

    if (splineCount > 0u && panels->Combo) {
        std::vector<std::string> lbls(splineCount);
        std::vector<const char*> ptrs(splineCount);
        std::int32_t selIdx = 0;
        for (std::uint32_t i = 0u; i < splineCount; ++i) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "Spline #%llu", static_cast<unsigned long long>(splineIds[i]));
            lbls[i] = buf;
            ptrs[i] = lbls[i].c_str();
            if (splineIds[i] == st.SelectedSplineId) selIdx = static_cast<std::int32_t>(i);
        }
        if (panels->Combo(panels->User, owner, "Target Spline", &selIdx, ptrs.data(), splineCount) || st.SelectedSplineId == 0u) {
            st.SelectedSplineId = splineIds[static_cast<std::size_t>(std::clamp<std::int32_t>(selIdx, 0, static_cast<std::int32_t>(splineCount) - 1))];
        }
    } else if (panels->TextColored) {
        panels->TextColored(panels->User, owner, Kite::SDK::EditorPanelTone::Muted, "No Splines in scene");
    }

    static constexpr const char* kCarveModes[5] = {
        "Both (Flatten)", "Raise Only", "Lower Only", "Bridge Clearance", "River Channel"
    };
    if (panels->Combo) {
        (void)panels->Combo(panels->User, owner, "Carve Mode", &st.CarveMode, kCarveModes, 5u);
    }
    if (panels->DragFloat) {
        (void)panels->DragFloat(panels->User, owner, "Embankment Width (m)", &st.CarveEmbankment, 0.2f);
        (void)panels->DragFloat(panels->User, owner, "Height Offset (m)", &st.CarveHeightOffset, 0.1f);
    }
    if (panels->SliderInt) {
        (void)panels->SliderInt(panels->User, owner, "Road/Bed Layer (-1=None)", &st.CarveRoadLayer, -1, 7);
    }
    if (st.CarveMode == 4) {
        if (panels->SliderInt) {
            (void)panels->SliderInt(panels->User, owner, "Bank Layer (-1=None)", &st.CarveBankLayer, -1, 7);
        }
        if (panels->DragFloat) {
            (void)panels->DragFloat(panels->User, owner, "River Depth (m)", &st.CarveRiverDepth, 0.1f);
            (void)panels->DragFloat(panels->User, owner, "River Bank Slope (m)", &st.CarveRiverBankSlope, 0.2f);
        }
    } else if (st.CarveMode == 3) {
        if (panels->DragFloat) {
            (void)panels->DragFloat(panels->User, owner, "Bridge Clearance (m)", &st.CarveBridgeClearance, 0.2f);
        }
        if (panels->Checkbox) {
            (void)panels->Checkbox(panels->User, owner, "Punch Tunnel Portal Holes", &st.CarvePunchPortals);
        }
    }

    if (panels->Button && panels->Button(panels->User, owner, "Carve Selected Spline")) {
        void* snap = kite_terrain_carve_spline_ex(
            terrainComp, st.SelectedSplineId, static_cast<std::uint8_t>(std::clamp(st.CarveMode, 0, 4)),
            std::max(0.0f, st.CarveEmbankment), st.CarveRoadLayer, st.CarveBankLayer,
            st.CarveHeightOffset, st.CarveRiverDepth, st.CarveRiverBankSlope,
            st.CarveBridgeClearance, st.CarvePunchPortals);
        (void)PushSplineCarveSnapshotUndo(sceneId, entityId, "Carve Spline", snap);
    }

    if (juncCount > 0u && panels->Combo) {
        if (panels->Separator) panels->Separator(panels->User, owner);
        std::vector<std::string> jLbls(juncCount);
        std::vector<const char*> jPtrs(juncCount);
        std::int32_t jIdx = 0;
        for (std::uint32_t i = 0u; i < juncCount; ++i) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "Junction #%llu", static_cast<unsigned long long>(juncIds[i]));
            jLbls[i] = buf;
            jPtrs[i] = jLbls[i].c_str();
            if (juncIds[i] == st.SelectedJunctionId) jIdx = static_cast<std::int32_t>(i);
        }
        if (panels->Combo(panels->User, owner, "Target Junction", &jIdx, jPtrs.data(), juncCount) || st.SelectedJunctionId == 0u) {
            st.SelectedJunctionId = juncIds[static_cast<std::size_t>(std::clamp<std::int32_t>(jIdx, 0, static_cast<std::int32_t>(juncCount) - 1))];
        }
        if (panels->Button && panels->Button(panels->User, owner, "Carve Selected Junction")) {
            void* snap = kite_terrain_carve_junction_ex(
                terrainComp, st.SelectedJunctionId, static_cast<std::uint8_t>(std::clamp(st.CarveMode, 0, 4)),
                std::max(0.0f, st.CarveEmbankment), st.CarveRoadLayer, st.CarveBankLayer,
                st.CarveHeightOffset, st.CarveRiverDepth, st.CarveRiverBankSlope, st.CarveBridgeClearance);
            (void)PushSplineCarveSnapshotUndo(sceneId, entityId, "Carve Junction", snap);
        }
    }
}

} // namespace KiteTerrainEditor::detail

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_carve_spline(std::uint64_t sceneId,
                                                                   std::uint64_t terrainEntityId,
                                                                   std::uint64_t splineEntityId,
                                                                   float embankmentWidth,
                                                                   std::int32_t roadLayerIndex,
                                                                   float heightOffset) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, terrainEntityId);
    if (!comp) return 0u;
    void* snap = kite_terrain_carve_spline(comp, splineEntityId, embankmentWidth, roadLayerIndex, heightOffset);
    return KiteTerrainEditor::detail::PushSplineCarveSnapshotUndo(sceneId, terrainEntityId, "Carve Spline", snap);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_carve_spline_ex(std::uint64_t sceneId,
                                                                      std::uint64_t terrainEntityId,
                                                                      std::uint64_t splineEntityId,
                                                                      std::uint8_t mode,
                                                                      float embankmentWidth,
                                                                      std::int32_t roadLayerIndex,
                                                                      std::int32_t bankLayerIndex,
                                                                      float heightOffset,
                                                                      float riverDepth,
                                                                      float riverBankSlope,
                                                                      float bridgeClearance,
                                                                      std::uint8_t punchTunnelPortals) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, terrainEntityId);
    if (!comp) return 0u;
    void* snap = kite_terrain_carve_spline_ex(
        comp, splineEntityId, mode, embankmentWidth, roadLayerIndex, bankLayerIndex,
        heightOffset, riverDepth, riverBankSlope, bridgeClearance, punchTunnelPortals);
    return KiteTerrainEditor::detail::PushSplineCarveSnapshotUndo(sceneId, terrainEntityId, "Carve Spline", snap);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_carve_junction_ex(std::uint64_t sceneId,
                                                                        std::uint64_t terrainEntityId,
                                                                        std::uint64_t junctionEntityId,
                                                                        std::uint8_t mode,
                                                                        float embankmentWidth,
                                                                        std::int32_t roadLayerIndex,
                                                                        std::int32_t bankLayerIndex,
                                                                        float heightOffset,
                                                                        float riverDepth,
                                                                        float riverBankSlope,
                                                                        float bridgeClearance) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, terrainEntityId);
    if (!comp) return 0u;
    void* snap = kite_terrain_carve_junction_ex(
        comp, junctionEntityId, mode, embankmentWidth, roadLayerIndex, bankLayerIndex,
        heightOffset, riverDepth, riverBankSlope, bridgeClearance);
    return KiteTerrainEditor::detail::PushSplineCarveSnapshotUndo(sceneId, terrainEntityId, "Carve Junction", snap);
}
