#include <Kite/PluginSDK.hpp>
#include <KiteTerrainEditor/TerrainAutoSplat.hpp>
#include <KiteTerrainEditor/TerrainBrushes.hpp>
#include <KiteTerrainEditor/TerrainLayerPanel.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif

MODULE_IMPORT float* kite_terrain_elevation(void*) noexcept;
MODULE_IMPORT float* kite_terrain_spacing(void*) noexcept;
MODULE_IMPORT bool kite_terrain_save_ktdc(void*, const char*) noexcept;
MODULE_IMPORT bool kite_terrain_get_dimensions(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                               std::uint32_t*, std::uint32_t*, float*, float*) noexcept;
MODULE_IMPORT void* kite_terrain_carve_spline(void*, std::uint64_t, float, std::int32_t, float) noexcept;
MODULE_IMPORT bool kite_terrain_carve_undo_apply(void*, void*, bool) noexcept;
MODULE_IMPORT void kite_terrain_carve_undo_destroy(void*) noexcept;
MODULE_IMPORT std::uint32_t kite_terrain_carve_undo_bytes(const void*) noexcept;
MODULE_IMPORT bool kite_terrain_run_erosion_async(void*, std::uint32_t, std::uint32_t, std::uint32_t, float) noexcept;

namespace {

const Kite::SDK::EditorServices* editor = nullptr;
const Kite::SDK::RuntimeServices* runtime = nullptr;
const Kite::SDK::EditorViewportToolService* viewportTools = nullptr;
const Kite::SDK::AssetIOService* assetIO = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
std::uint64_t g_EditorOwner = 0u;

struct TerrainEditorToolState {
    std::uint8_t SculptEnabled = 0u;
    std::uint8_t BrushModeIdx = 0u;
    KiteTerrainEditor::TerrainBrushSettings Brush{};
    KiteTerrainEditor::AlphaStampBuffer AlphaStamp{};
    bool HasAlphaStamp = false;

    std::uint64_t ActiveSceneId = 0u;
    std::uint64_t ActiveEntityId = 0u;
    bool StrokeActive = false;
    KiteTerrainEditor::TerrainStrokeDelta ActiveDelta{};

    bool HasHoverHit = false;
    std::array<float, 3> HoverWorldPos{0.0f, 0.0f, 0.0f};
    std::array<float, 3> HoverWorldNormal{0.0f, 1.0f, 0.0f};
    std::string KtdcSavePath = "terrain/edited_terrain.kiteterrain";
    char StampPathBuf[260]{};
} g_ToolState{};

struct TerrainStrokeUndoPayload {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    KiteTerrainEditor::TerrainStrokeDelta Delta{};
};

void PushDeltaUndo(std::uint64_t sceneId,
                   std::uint64_t entityId,
                   const char* label,
                   KiteTerrainEditor::TerrainStrokeDelta delta) {
    if (!viewportTools || !viewportTools->PushPluginUndoCommand || delta.IsEmpty() || g_EditorOwner == 0u) {
        return;
    }
    auto* payload = new TerrainStrokeUndoPayload{sceneId, entityId, std::move(delta)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = payload->Delta.EstimatedBytes();
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<TerrainStrokeUndoPayload*>(d);
        if (!p || !runtime || !runtime->GetComponent || g_EditorOwner == 0u) return false;
        void* comp = runtime->GetComponent(
            runtime->User, g_EditorOwner, {p->SceneId, p->EntityId}, "kite.terrain/Terrain");
        return comp && p->Delta.ApplyBefore(comp);
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<TerrainStrokeUndoPayload*>(d);
        if (!p || !runtime || !runtime->GetComponent || g_EditorOwner == 0u) return false;
        void* comp = runtime->GetComponent(
            runtime->User, g_EditorOwner, {p->SceneId, p->EntityId}, "kite.terrain/Terrain");
        return comp && p->Delta.ApplyAfter(comp);
    };
    cb.Destroy = [](void* d) {
        delete static_cast<TerrainStrokeUndoPayload*>(d);
    };
    if (viewportTools->PushPluginUndoCommand(viewportTools->User, g_EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void GetEntityTransform(std::uint64_t sceneId, std::uint64_t entityId, Kite::SDK::Transform& outXf) {
    outXf = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (runtime && runtime->GetTransform && g_EditorOwner != 0u) {
        (void)runtime->GetTransform(runtime->User, g_EditorOwner, {sceneId, entityId}, &outXf);
    }
}

void WorldToLocal(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) {
    const float v[3]{world3[0] - t.Position[0], world3[1] - t.Position[1], world3[2] - t.Position[2]};
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{
        2.0f * (qy * v[2] - qz * v[1]),
        2.0f * (qz * v[0] - qx * v[2]),
        2.0f * (qx * v[1] - qy * v[0]),
    };
    const float unrot[3]{
        v[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        v[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        v[2] + qw * cross[2] + qx * cross[1] - qy * cross[0],
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-6f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-6f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-6f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void* LookupTerrainComp(std::uint64_t sceneId, std::uint64_t entityId) {
    if (!runtime || !runtime->GetComponent || g_EditorOwner == 0u || sceneId == 0u || entityId == 0u) {
        return nullptr;
    }
    return runtime->GetComponent(runtime->User, g_EditorOwner, {sceneId, entityId}, "kite.terrain/Terrain");
}

bool ToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    if (g_ToolState.SculptEnabled == 0u || sceneId == 0u || selectedEntityUUID == 0u) {
        return false;
    }
    return LookupTerrainComp(sceneId, selectedEntityUUID) != nullptr;
}

bool ToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (g_ToolState.SculptEnabled == 0u || !mouse) {
        return false;
    }
    return mouse->Hovered != 0u && mouse->AltHeld == 0u;
}

bool ToolOnViewportEvent(void*,
                         std::uint64_t sceneId,
                         std::uint64_t selectedEntityUUID,
                         const Kite::SDK::ViewportMouseStatePOD* mouse) {
    if (!mouse || !viewportTools || g_ToolState.SculptEnabled == 0u) return false;
    void* comp = LookupTerrainComp(sceneId, selectedEntityUUID);
    if (!comp) return false;

    if (mouse->LeftReleased != 0u && g_ToolState.StrokeActive) {
        if (KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, g_ToolState.ActiveDelta)) {
            PushDeltaUndo(sceneId, selectedEntityUUID, "Terrain Sculpt Stroke", std::move(g_ToolState.ActiveDelta));
        }
        g_ToolState.StrokeActive = false;
        g_ToolState.ActiveDelta = {};
        return true;
    }

    if (mouse->AltHeld != 0u) return false;

    Kite::SDK::ViewportRayHitPOD hit{};
    if (viewportTools->RaycastViewport &&
        viewportTools->RaycastViewport(
            viewportTools->User, g_EditorOwner, sceneId,
            mouse->RayOrigin, mouse->RayDirection, 5000.0f, &hit) ==
            Kite::SDK::EditorViewportToolStatus::Ok &&
        hit.Hit != 0u && hit.EntityUUID == selectedEntityUUID) {
        g_ToolState.HasHoverHit = true;
        std::memcpy(g_ToolState.HoverWorldPos.data(), hit.Position, sizeof(hit.Position));
        std::memcpy(g_ToolState.HoverWorldNormal.data(), hit.Normal, sizeof(hit.Normal));
    } else {
        g_ToolState.HasHoverHit = false;
        return false;
    }

    Kite::SDK::Transform xf{};
    GetEntityTransform(sceneId, selectedEntityUUID, xf);
    float localHit[3]{};
    WorldToLocal(xf, g_ToolState.HoverWorldPos.data(), localHit);

    const bool invert = (mouse->ShiftHeld != 0u);
    if (mouse->LeftPressed != 0u) {
        g_ToolState.ActiveSceneId = sceneId;
        g_ToolState.ActiveEntityId = selectedEntityUUID;
        g_ToolState.StrokeActive = true;
        g_ToolState.ActiveDelta = {};
        g_ToolState.ActiveDelta.SceneId = sceneId;
        g_ToolState.ActiveDelta.EntityId = selectedEntityUUID;
        if (g_ToolState.Brush.Mode == KiteTerrainEditor::TerrainBrushMode::Ramp && !g_ToolState.Brush.HasRampStart) {
            g_ToolState.Brush.HasRampStart = true;
            g_ToolState.Brush.RampStartLocal = {localHit[0], localHit[1], localHit[2]};
        }
        return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
            comp, g_ToolState.Brush, g_ToolState.HasAlphaStamp ? &g_ToolState.AlphaStamp : nullptr,
            localHit[0], localHit[2], 0.016f, invert, g_ToolState.ActiveDelta);
    }

    if (mouse->LeftDown != 0u && g_ToolState.StrokeActive) {
        return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
            comp, g_ToolState.Brush, g_ToolState.HasAlphaStamp ? &g_ToolState.AlphaStamp : nullptr,
            localHit[0], localHit[2], 0.016f, invert, g_ToolState.ActiveDelta);
    }
    return false;
}

void ToolOnDrawOverlay(void*,
                       std::uint64_t sceneId,
                       std::uint64_t selectedEntityUUID,
                       const Kite::SDK::ViewportMouseStatePOD*) {
    if (!viewportTools || !viewportTools->DrawBrushDecalRing || g_ToolState.SculptEnabled == 0u || !g_ToolState.HasHoverHit) {
        return;
    }
    if (!LookupTerrainComp(sceneId, selectedEntityUUID)) return;
    const float color[4]{0.2f, 0.9f, 0.4f, 0.9f};
    const float innerR = std::max(0.1f, g_ToolState.Brush.Radius * (1.0f - g_ToolState.Brush.Falloff));
    viewportTools->DrawBrushDecalRing(
        viewportTools->User, g_EditorOwner, sceneId,
        g_ToolState.HoverWorldPos.data(), g_ToolState.HoverWorldNormal.data(),
        innerR, g_ToolState.Brush.Radius, color);
}

void Draw(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!editor || !value) return;
    editor->Text(editor->User, "Terrain authored heightfield & viewport sculpt tools");
    editor->DragFloat(editor->User, "Elevation", kite_terrain_elevation(value), 0.1f);
    editor->DragFloat(editor->User, "Grid spacing", kite_terrain_spacing(value), 0.05f);

    if (viewportTools) {
        if (viewportTools->Checkbox) {
            viewportTools->Checkbox(viewportTools->User, g_EditorOwner, "Sculpt Tool Active", &g_ToolState.SculptEnabled);
        }
        if (viewportTools->Combo) {
            static const char* const kBrushNames[] = {
                "Raise / Lower", "Smooth", "Flatten", "Ramp", "Paint Layer", "Paint Holes", "Noise", "Alpha Stamp"
            };
            std::int32_t modeIdx = static_cast<std::int32_t>(g_ToolState.Brush.Mode);
            if (viewportTools->Combo(viewportTools->User, g_EditorOwner, "Brush Mode", &modeIdx, kBrushNames, 8u)) {
                g_ToolState.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(std::clamp(modeIdx, 0, 7));
            }
        }
        if (viewportTools->SliderFloat) {
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Brush Radius", &g_ToolState.Brush.Radius, 0.5f, 64.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Brush Strength", &g_ToolState.Brush.Strength, 0.05f, 20.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Brush Falloff", &g_ToolState.Brush.Falloff, 0.0f, 1.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Flatten Height", &g_ToolState.Brush.FlattenHeight, -100.0f, 200.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Noise Frequency", &g_ToolState.Brush.NoiseFrequency, 0.005f, 1.0f);
            viewportTools->SliderFloat(viewportTools->User, g_EditorOwner, "Stamp Rotation", &g_ToolState.Brush.StampRotationDeg, -180.0f, 180.0f);
        }
        if (viewportTools->AssetPicker &&
            viewportTools->AssetPicker(viewportTools->User, g_EditorOwner, "Alpha Stamp",
                                       g_ToolState.StampPathBuf, sizeof(g_ToolState.StampPathBuf), ".png;.r16;.raw")) {
            g_ToolState.HasAlphaStamp = KiteTerrainEditor::TerrainBrushEngine::LoadAlphaStamp(
                assetIO, g_EditorOwner, g_ToolState.StampPathBuf, g_ToolState.AlphaStamp);
        }
    }
    if (editor->Button && editor->Button(editor->User, "Auto-Splat (Height/Slope)")) {
        KiteTerrainEditor::TerrainStrokeDelta delta{};
        delta.SceneId = entity.Scene;
        delta.EntityId = entity.Entity;
        if (KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(value, delta)) {
            PushDeltaUndo(entity.Scene, entity.Entity, "Terrain Auto-Splat", std::move(delta));
        }
    }
    if (editor->Button && editor->Button(editor->User, "Carve Spline")) {
        void* snap = kite_terrain_carve_spline(
            value, 0ull, 4.0f, g_ToolState.Brush.TargetLayerIndex, 0.0f);
        if (snap && viewportTools && viewportTools->PushPluginUndoCommand && g_EditorOwner != 0u) {
            struct SplineCarveUndoPayload {
                std::uint64_t SceneId = 0u;
                std::uint64_t EntityId = 0u;
                void* Snapshot = nullptr;
            };
            auto* payload = new SplineCarveUndoPayload{entity.Scene, entity.Entity, snap};
            Kite::SDK::PluginUndoCallbacksPOD cb{};
            cb.StructSize = sizeof(cb);
            cb.Version = Kite::SDK::Version;
            cb.Data = payload;
            cb.EstimatedBytes = kite_terrain_carve_undo_bytes(snap);
            cb.Undo = [](void* d) -> bool {
                auto* p = static_cast<SplineCarveUndoPayload*>(d);
                void* comp = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
                return comp && kite_terrain_carve_undo_apply(comp, p->Snapshot, false);
            };
            cb.Redo = [](void* d) -> bool {
                auto* p = static_cast<SplineCarveUndoPayload*>(d);
                void* comp = p ? LookupTerrainComp(p->SceneId, p->EntityId) : nullptr;
                return comp && kite_terrain_carve_undo_apply(comp, p->Snapshot, true);
            };
            cb.Destroy = [](void* d) {
                auto* p = static_cast<SplineCarveUndoPayload*>(d);
                if (p) {
                    kite_terrain_carve_undo_destroy(p->Snapshot);
                    delete p;
                }
            };
            if (viewportTools->PushPluginUndoCommand(
                    viewportTools->User, g_EditorOwner, entity.Scene, "Carve Spline", &cb) !=
                Kite::SDK::EditorViewportToolStatus::Ok) {
                kite_terrain_carve_undo_destroy(snap);
                delete payload;
            }
        } else if (snap) {
            kite_terrain_carve_undo_destroy(snap);
        }
    }
    if (editor->Button && editor->Button(editor->User, "Save KTDC Terrain")) {
        (void)kite_terrain_save_ktdc(value, g_ToolState.KtdcSavePath.c_str());
    }
    if (editor->Button && editor->Button(editor->User, "Run Hydraulic/Thermal Erosion")) {
        (void)kite_terrain_run_erosion_async(value, 1337u, 12000u, 12u, 38.0f);
    }
    KiteTerrainEditor::TerrainLayerPanel::Draw(editor, viewportTools, g_EditorOwner, entity, value);
}

} // namespace

// Editor C-ABI hooks for automated M33-D1 viewport & stroke verification
KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_mode(std::int32_t mode) noexcept {
    g_ToolState.SculptEnabled = 1u;
    g_ToolState.Brush.Mode = static_cast<KiteTerrainEditor::TerrainBrushMode>(std::clamp(mode, 0, 7));
}

KITE_PLUGIN_EXPORT void kite_terrain_editor_set_brush_params(float radius,
                                                             float strength,
                                                             float falloff,
                                                             float flattenHeight,
                                                             std::int32_t targetLayer,
                                                             float noiseFreq,
                                                             float stampRotDeg) noexcept {
    g_ToolState.Brush.Radius = std::max(0.25f, radius);
    g_ToolState.Brush.Strength = strength;
    g_ToolState.Brush.Falloff = std::clamp(falloff, 0.0f, 1.0f);
    g_ToolState.Brush.FlattenHeight = flattenHeight;
    g_ToolState.Brush.TargetLayerIndex = std::clamp(targetLayer, 0, 7);
    g_ToolState.Brush.NoiseFrequency = std::max(0.001f, noiseFreq);
    g_ToolState.Brush.StampRotationDeg = stampRotDeg;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_apply_dab_local(std::uint64_t sceneId,
                                                            std::uint64_t entityId,
                                                            float localX,
                                                            float localZ,
                                                            float dt,
                                                            bool invert) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    if (!g_ToolState.StrokeActive || g_ToolState.ActiveSceneId != sceneId || g_ToolState.ActiveEntityId != entityId) {
        g_ToolState.ActiveSceneId = sceneId;
        g_ToolState.ActiveEntityId = entityId;
        g_ToolState.StrokeActive = true;
        g_ToolState.ActiveDelta = {};
        g_ToolState.ActiveDelta.SceneId = sceneId;
        g_ToolState.ActiveDelta.EntityId = entityId;
    }
    return KiteTerrainEditor::TerrainBrushEngine::ApplyDab(
        comp,
        g_ToolState.Brush,
        g_ToolState.HasAlphaStamp ? &g_ToolState.AlphaStamp : nullptr,
        localX,
        localZ,
        dt,
        invert,
        g_ToolState.ActiveDelta);
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_end_stroke(std::uint64_t sceneId,
                                                                 std::uint64_t entityId) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp || !g_ToolState.StrokeActive || g_ToolState.ActiveDelta.IsEmpty()) {
        g_ToolState.StrokeActive = false;
        g_ToolState.ActiveDelta = {};
        return 0u;
    }
    if (!KiteTerrainEditor::TerrainBrushEngine::EndStrokeCommit(comp, g_ToolState.ActiveDelta)) {
        g_ToolState.StrokeActive = false;
        g_ToolState.ActiveDelta = {};
        return 0u;
    }
    const std::uint32_t bytes = g_ToolState.ActiveDelta.EstimatedBytes();
    PushDeltaUndo(sceneId, entityId, "Terrain Sculpt Stroke", std::move(g_ToolState.ActiveDelta));
    g_ToolState.StrokeActive = false;
    g_ToolState.ActiveDelta = {};
    return bytes;
}

KITE_PLUGIN_EXPORT bool kite_terrain_editor_load_alpha_stamp(const char* virtualPath) noexcept {
    g_ToolState.HasAlphaStamp = KiteTerrainEditor::TerrainBrushEngine::LoadAlphaStamp(
        assetIO, g_EditorOwner, virtualPath, g_ToolState.AlphaStamp);
    return g_ToolState.HasAlphaStamp;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_run_autosplat(std::uint64_t sceneId,
                                                                    std::uint64_t entityId) noexcept {
    void* comp = LookupTerrainComp(sceneId, entityId);
    if (!comp) return 0u;
    KiteTerrainEditor::TerrainStrokeDelta delta{};
    delta.SceneId = sceneId;
    delta.EntityId = entityId;
    if (!KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(comp, delta)) {
        return 0u;
    }
    const std::uint32_t bytes = delta.EstimatedBytes();
    PushDeltaUndo(sceneId, entityId, "Terrain Auto-Splat", std::move(delta));
    return bytes;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_editor_carve_spline(std::uint64_t sceneId,
                                                                   std::uint64_t terrainEntityId,
                                                                   std::uint64_t splineEntityId,
                                                                   float embankmentWidth,
                                                                   std::int32_t roadLayerIndex,
                                                                   float heightOffset) noexcept {
    void* comp = LookupTerrainComp(sceneId, terrainEntityId);
    if (!comp) return 0u;
    void* snap = kite_terrain_carve_spline(comp, splineEntityId, embankmentWidth, roadLayerIndex, heightOffset);
    if (!snap) return 0u;
    const std::uint32_t bytes = kite_terrain_carve_undo_bytes(snap);
    if (viewportTools && viewportTools->PushPluginUndoCommand && g_EditorOwner != 0u) {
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
        if (viewportTools->PushPluginUndoCommand(
                viewportTools->User, g_EditorOwner, sceneId, "Carve Spline", &cb) !=
            Kite::SDK::EditorViewportToolStatus::Ok) {
            kite_terrain_carve_undo_destroy(snap);
            delete payload;
        }
    } else {
        kite_terrain_carve_undo_destroy(snap);
    }
    return bytes;
}

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        g_EditorOwner = host->owner_id;
        editor = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!editor || editor != KiteEditorHost_GetV1()) return false;
        if (!editor->RegisterInspector(editor->User, g_EditorOwner, "kite.terrain/Terrain", Draw, nullptr)) {
            return false;
        }

        runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        viewportTools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId, sizeof(Kite::SDK::EditorViewportToolService)));
        assetIO = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));

        if (viewportTools && viewportTools->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool);
            tool.Version = Kite::SDK::Version;
            tool.ToolId = "kite.terrain/SculptTool";
            tool.DisplayName = "Terrain Sculpt Tool";
            tool.IsActive = &ToolIsActive;
            tool.WantsCapture = &ToolWantsCapture;
            tool.OnViewportEvent = &ToolOnViewportEvent;
            tool.OnDrawOverlay = &ToolOnDrawOverlay;
            viewportTools->RegisterViewportTool(viewportTools->User, g_EditorOwner, &tool);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (viewportTools && viewportTools->UnregisterViewportTool && g_EditorOwner != 0u) {
        viewportTools->UnregisterViewportTool(viewportTools->User, g_EditorOwner, "kite.terrain/SculptTool");
    }
    g_ToolState = {};
    busService = nullptr;
    assetIO = nullptr;
    viewportTools = nullptr;
    runtime = nullptr;
    editor = nullptr;
    g_EditorOwner = 0u;
}
