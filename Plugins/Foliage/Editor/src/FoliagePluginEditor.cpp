#include "FoliageEditorInternal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace KiteFoliageEditor {

FoliageEditorServices& GetEditorServices() noexcept {
    static FoliageEditorServices s_Services{};
    return s_Services;
}

FoliageEditorState& GetEditorState() noexcept {
    static FoliageEditorState s_State{};
    return s_State;
}

KiteFoliage::NativeFoliageVolume* LookupFoliageVolume(std::uint64_t sceneId, std::uint64_t entityId) {
    if (sceneId == 0ull || entityId == 0ull) {
        return nullptr;
    }
    const auto& svc = GetEditorServices();
    if (svc.Runtime && svc.Runtime->GetComponent && svc.EditorOwner != 0ull) {
        if (void* p = svc.Runtime->GetComponent(
                svc.Runtime->User, svc.EditorOwner, {sceneId, entityId}, "kite.foliage/FoliageVolume")) {
            return static_cast<KiteFoliage::NativeFoliageVolume*>(p);
        }
    }
    return static_cast<KiteFoliage::NativeFoliageVolume*>(kite_foliage_find_volume(sceneId, entityId));
}

void PushFoliageCompoundUndo(std::uint64_t sceneId,
                             std::uint64_t entityId,
                             const char* label,
                             std::vector<FoliageStrokeDelta> dabs) {
    if (dabs.empty()) {
        return;
    }
    auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    std::size_t totalBytes = 0u;
    for (const auto& d : dabs) {
        totalBytes += d.EstimatedBytes();
    }
    st.LastUndoEstimatedBytes = totalBytes;
    st.LastDelta = dabs.back();
    if (!svc.ViewportTools || !svc.ViewportTools->PushPluginUndoCommand ||
        totalBytes == 0u || svc.EditorOwner == 0ull) {
        return;
    }

    struct FoliageStrokeUndoPayload {
        std::uint64_t SceneId = 0ull;
        std::uint64_t EntityId = 0ull;
        std::vector<FoliageStrokeDelta> Dabs{};
    };

    auto* payload = new FoliageStrokeUndoPayload{sceneId, entityId, std::move(dabs)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(std::min<std::size_t>(totalBytes, UINT32_MAX));
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<FoliageStrokeUndoPayload*>(d);
        if (!p || GetEditorServices().EditorOwner == 0ull) {
            return false;
        }
        auto* comp = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!comp) {
            return false;
        }
        for (auto it = p->Dabs.rbegin(); it != p->Dabs.rend(); ++it) {
            if (!it->ApplyBefore(*comp)) {
                return false;
            }
        }
        kite_foliage_sync_batches(comp);
        return true;
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<FoliageStrokeUndoPayload*>(d);
        if (!p || GetEditorServices().EditorOwner == 0ull) {
            return false;
        }
        auto* comp = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!comp) {
            return false;
        }
        for (const auto& dab : p->Dabs) {
            if (!dab.ApplyAfter(*comp)) {
                return false;
            }
        }
        kite_foliage_sync_batches(comp);
        return true;
    };
    cb.Destroy = [](void* d) {
        delete static_cast<FoliageStrokeUndoPayload*>(d);
    };
    if (svc.ViewportTools->PushPluginUndoCommand(
            svc.ViewportTools->User, svc.EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void PushFoliageDeltaUndo(std::uint64_t sceneId,
                          std::uint64_t entityId,
                          const char* label,
                          FoliageStrokeDelta delta) {
    if (delta.IsEmpty()) {
        return;
    }
    std::vector<FoliageStrokeDelta> dabs;
    dabs.push_back(std::move(delta));
    PushFoliageCompoundUndo(sceneId, entityId, label, std::move(dabs));
}

namespace {

struct EditorSurfaceQueryData {
    std::uint64_t SceneId = 0ull;
};

FoliageSurfaceHit QueryEditorSurface(void* userData,
                                     float worldX,
                                     float refY,
                                     float worldZ,
                                     bool allowTerrain,
                                     bool allowStaticMesh) {
    FoliageSurfaceHit out{};
    const auto* query = static_cast<const EditorSurfaceQueryData*>(userData);
    const auto& svc = GetEditorServices();
    if (!query || query->SceneId == 0ull) {
        return out;
    }

    if (allowTerrain && svc.WorldQuery && svc.WorldQuery->SampleTerrainSurface && svc.EditorOwner != 0ull) {
        Kite::SDK::WorldTerrainSamplePOD ws{};
        ws.StructSize = sizeof(ws);
        ws.Version = Kite::SDK::Version;
        if (svc.WorldQuery->SampleTerrainSurface(
                svc.WorldQuery->User, svc.EditorOwner, query->SceneId, worldX, worldZ, &ws) ==
                Kite::SDK::WorldQueryStatus::Ok &&
            ws.Valid != 0u) {
            out.Valid = true;
            out.IsHole = (ws.IsHole != 0u);
            out.IsMeshSurface = false;
            out.WorldPos[0] = worldX;
            out.WorldPos[1] = ws.Height;
            out.WorldPos[2] = worldZ;
            out.Normal[0] = ws.Normal[0];
            out.Normal[1] = ws.Normal[1];
            out.Normal[2] = ws.Normal[2];
            out.DominantSplatLayer = ws.DominantLayerIndex;
            out.SplatWeights.fill(0.0f);
            out.SplatWeights[std::min<std::size_t>(ws.DominantLayerIndex, out.SplatWeights.size() - 1u)] = 1.0f;
        }
    }

    if (allowStaticMesh && svc.ViewportTools && svc.ViewportTools->RaycastViewport && svc.EditorOwner != 0ull) {
        const float origin[3]{worldX, (out.Valid ? out.WorldPos[1] : refY) + 40.0f, worldZ};
        const float dir[3]{0.0f, -1.0f, 0.0f};
        Kite::SDK::ViewportRayHitPOD rh{};
        if (svc.ViewportTools->RaycastViewport(
                svc.ViewportTools->User, svc.EditorOwner, query->SceneId, origin, dir, 120.0f, &rh) ==
                Kite::SDK::EditorViewportToolStatus::Ok &&
            rh.Hit != 0u && rh.IsProceduralFallback == 0u) {
            if (!out.Valid || out.IsHole || rh.Position[1] >= out.WorldPos[1] - 0.05f) {
                out.Valid = true;
                out.IsHole = false;
                out.IsMeshSurface = true;
                std::memcpy(out.WorldPos, rh.Position, sizeof(rh.Position));
                std::memcpy(out.Normal, rh.Normal, sizeof(rh.Normal));
                out.SplatWeights.fill(1.0f);
            }
        }
    }
    return out;
}

FoliageBrushContext BuildEditorBrushContext(EditorSurfaceQueryData& storage,
                                            std::uint64_t sceneId) {
    storage.SceneId = sceneId;
    const auto& st = GetEditorState();
    FoliageBrushContext ctx{};
    ctx.QuerySurface = &QueryEditorSurface;
    ctx.UserData = &storage;
    ctx.BrushNormal = st.HoverWorldNormal;
    ctx.LassoPolygonXZ = st.LassoVerticesXZ;
    ctx.LassoEraseMode = st.LassoEraseMode;
    return ctx;
}

void CommitFoliageStroke(std::uint64_t sceneId, std::uint64_t entityId) {
    auto& st = GetEditorState();
    if (st.StrokeActive && !st.StrokeDabs.empty()) {
        PushFoliageCompoundUndo(sceneId, entityId, "Foliage Paint Stroke", std::move(st.StrokeDabs));
    }
    st.StrokeActive = false;
    st.HasLastDab = false;
    st.StrokeDabs.clear();
}

void ExecuteLassoPolygon(KiteFoliage::NativeFoliageVolume* comp,
                         std::uint64_t sceneId,
                         std::uint64_t entityId,
                         bool eraseMode) {
    auto& st = GetEditorState();
    if (!comp || st.LassoVerticesXZ.size() < 6u) {
        return;
    }
    EditorSurfaceQueryData queryStorage{};
    auto ctx = BuildEditorBrushContext(queryStorage, sceneId);
    ctx.LassoEraseMode = eraseMode;
    auto settings = st.Brush;
    settings.StrokeSalt = ++st.Brush.StrokeSalt;
    FoliageStrokeDelta delta{};
    const std::uint32_t affected = FoliageBrushes::ApplyLassoStroke(*comp, settings, ctx, &delta);
    if (affected > 0u && !delta.IsEmpty()) {
        kite_foliage_sync_batches(comp);
        PushFoliageDeltaUndo(sceneId, entityId, eraseMode ? "Foliage Lasso Erase" : "Foliage Lasso Paint",
                             std::move(delta));
    }
    st.LassoVerticesXZ.clear();
}

bool HandleSelectTool(KiteFoliage::NativeFoliageVolume* comp,
                      std::uint64_t sceneId,
                      std::uint64_t entityId,
                      const Kite::SDK::ViewportMouseStatePOD* mouse) {
    const auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    bool handled = false;

    if (st.SelectedInstance.Valid && svc.ViewportTools && svc.ViewportTools->ManipulatePointGizmo &&
        svc.ViewportTools->StructSize >= sizeof(Kite::SDK::EditorViewportToolService)) {
        std::uint8_t active = 0u;
        std::uint8_t finished = 0u;
        if (svc.ViewportTools->ManipulatePointGizmo(
                svc.ViewportTools->User, svc.EditorOwner, sceneId, 0u, st.GizmoPos.data(), &active, &finished)) {
            st.GizmoDragActive = (active != 0u);
            EditorSurfaceQueryData queryStorage{};
            const auto hit = QueryEditorSurface(
                &queryStorage, st.GizmoPos[0], st.GizmoPos[1], st.GizmoPos[2],
                st.Brush.PaintOnTerrain, st.Brush.PaintOnStaticMeshes);
            float snapPos[3]{st.GizmoPos[0], hit.Valid ? hit.WorldPos[1] : st.GizmoPos[1], st.GizmoPos[2]};
            float snapNorm[3]{hit.Valid ? hit.Normal[0] : 0.0f,
                            hit.Valid ? hit.Normal[1] : 1.0f,
                            hit.Valid ? hit.Normal[2] : 0.0f};
            if (hit.Valid) {
                st.GizmoPos[1] = hit.WorldPos[1];
            }
            if (FoliageBrushes::MoveSelectedInstance(
                    *comp, st.SelectedInstance, snapPos, snapNorm,
                    st.Brush.AlignToSurfaceNormal, hit.IsMeshSurface, &st.GizmoPendingDelta)) {
                kite_foliage_sync_batches(comp);
            }
            handled = true;
        }
        if (finished != 0u) {
            st.GizmoDragActive = false;
            if (!st.GizmoPendingDelta.IsEmpty()) {
                PushFoliageDeltaUndo(sceneId, entityId, "Move Foliage Instance", std::move(st.GizmoPendingDelta));
                st.GizmoPendingDelta = {};
            }
        }
    }

    if (mouse->LeftPressed != 0u && !st.GizmoDragActive) {
        FoliageSelectedInstance picked{};
        if (FoliageBrushes::PickNearestInstance(
                *comp, mouse->RayOrigin, mouse->RayDirection, 5000.0f,
                st.Brush.SpeciesFilterId, picked)) {
            st.SelectedInstance = std::move(picked);
            st.GizmoPos = {
                st.SelectedInstance.Instance.TransformRow0[3],
                st.SelectedInstance.Instance.TransformRow1[3],
                st.SelectedInstance.Instance.TransformRow2[3]
            };
        } else {
            st.SelectedInstance = {};
        }
        handled = true;
    }

    if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagEscapePressed) != 0u && st.SelectedInstance.Valid) {
        st.SelectedInstance = {};
        handled = true;
    }
    return handled;
}

bool FoliageToolIsActive(void*, std::uint64_t sceneId, std::uint64_t selectedEntityUUID) {
    return GetEditorState().PaintModeActive && LookupFoliageVolume(sceneId, selectedEntityUUID) != nullptr;
}

bool FoliageToolWantsCapture(void*, std::uint64_t, const Kite::SDK::ViewportMouseStatePOD* mouse) {
    return GetEditorState().PaintModeActive && mouse && mouse->Hovered != 0u && mouse->AltHeld == 0u;
}

bool FoliageToolOnViewportEvent(void*,
                                std::uint64_t sceneId,
                                std::uint64_t selectedEntityUUID,
                                const Kite::SDK::ViewportMouseStatePOD* mouse) {
    const auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    if (!st.PaintModeActive || !mouse || !svc.ViewportTools) {
        return false;
    }
    auto* comp = LookupFoliageVolume(sceneId, selectedEntityUUID);
    if (!comp) {
        CommitFoliageStroke(sceneId, selectedEntityUUID);
        st.HasHoverHit = false;
        return false;
    }

    if (mouse->LeftReleased != 0u && st.StrokeActive) {
        CommitFoliageStroke(sceneId, selectedEntityUUID);
        return true;
    }
    if (mouse->AltHeld != 0u) {
        return false;
    }

    if (st.Brush.Mode == FoliageBrushMode::Select) {
        if (HandleSelectTool(comp, sceneId, selectedEntityUUID, mouse)) {
            return true;
        }
    }

    Kite::SDK::ViewportRayHitPOD hit{};
    if (!svc.ViewportTools->RaycastViewport ||
        svc.ViewportTools->RaycastViewport(
            svc.ViewportTools->User, svc.EditorOwner, sceneId,
            mouse->RayOrigin, mouse->RayDirection, 5000.0f, &hit) !=
            Kite::SDK::EditorViewportToolStatus::Ok ||
        hit.Hit == 0u) {
        st.HasHoverHit = false;
        return false;
    }

    st.HasHoverHit = true;
    st.HoverIsMeshSurface = (hit.IsProceduralFallback == 0u);
    std::memcpy(st.HoverWorldPos.data(), hit.Position, sizeof(hit.Position));
    std::memcpy(st.HoverWorldNormal.data(), hit.Normal, sizeof(hit.Normal));

    if (st.Brush.Mode == FoliageBrushMode::Lasso) {
        if ((mouse->KeyFlags & Kite::SDK::kViewportKeyFlagEscapePressed) != 0u) {
            st.LassoVerticesXZ.clear();
            return true;
        }
        if (mouse->LeftPressed != 0u) {
            st.LassoVerticesXZ.push_back(st.HoverWorldPos[0]);
            st.LassoVerticesXZ.push_back(st.HoverWorldPos[2]);
            return true;
        }
        if (mouse->RightDown != 0u && st.LassoVerticesXZ.size() >= 6u) {
            ExecuteLassoPolygon(comp, sceneId, selectedEntityUUID, mouse->ShiftHeld != 0u);
            return true;
        }
        return false;
    }

    const float dx = st.HoverWorldPos[0] - st.LastDabPos[0];
    const float dy = st.HoverWorldPos[1] - st.LastDabPos[1];
    const float dz = st.HoverWorldPos[2] - st.LastDabPos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    const float stepDist = std::max(0.5f, st.Brush.RadiusMeters * 0.35f);

    const bool shouldDab = (mouse->LeftPressed != 0u) ||
                           (mouse->LeftDown != 0u && st.StrokeActive &&
                            (!st.HasLastDab || distSq >= stepDist * stepDist));
    if (!shouldDab) {
        return false;
    }

    if (mouse->LeftPressed != 0u) {
        st.StrokeActive = true;
        st.StrokeDabs.clear();
    }

    FoliageBrushSettings dabSettings = st.Brush;
    dabSettings.StrokeSalt = ++st.Brush.StrokeSalt;
    dabSettings.SingleHitIsMeshSurface = st.HoverIsMeshSurface;
    dabSettings.SurfaceNormalHint = st.HoverWorldNormal;
    if (dabSettings.Mode == FoliageBrushMode::DensityScale) {
        dabSettings.TargetDensity = st.UseDensityTargetInDensityMode ? st.TargetDensitySlider : -1.0f;
    }
    if (mouse->ShiftHeld != 0u && dabSettings.Mode == FoliageBrushMode::Paint) {
        dabSettings.Mode = FoliageBrushMode::Erase;
    }

    EditorSurfaceQueryData queryStorage{};
    const auto brushCtx = BuildEditorBrushContext(queryStorage, sceneId);
    FoliageStrokeDelta dabDelta{};
    const std::uint32_t affected = FoliageBrushes::ApplyStrokeEx(
        *comp, dabSettings, &brushCtx,
        st.HoverWorldPos[0], st.HoverWorldPos[1], st.HoverWorldPos[2],
        &dabDelta);
    st.LastDabPos = st.HoverWorldPos;
    st.HasLastDab = true;
    if (!dabDelta.IsEmpty()) {
        kite_foliage_sync_batches(comp);
        st.LastDelta = dabDelta;
        st.StrokeDabs.push_back(std::move(dabDelta));
    }
    return affected > 0u || mouse->LeftPressed != 0u;
}

void AppendDebugLine(std::vector<Kite::SDK::DebugLineDesc>& lines,
                     const float a[3],
                     const float b[3],
                     const float col[4]) {
    Kite::SDK::DebugLineDesc d{};
    std::memcpy(d.From, a, sizeof(d.From));
    std::memcpy(d.To, b, sizeof(d.To));
    std::memcpy(d.Color, col, sizeof(d.Color));
    d.DepthTest = 1u;
    lines.push_back(d);
}

void FoliageToolOnDrawOverlay(void*,
                              std::uint64_t sceneId,
                              std::uint64_t selectedEntityUUID,
                              const Kite::SDK::ViewportMouseStatePOD* mouse) {
    const auto& svc = GetEditorServices();
    const auto& st = GetEditorState();
    if (!st.PaintModeActive || !svc.ViewportTools) {
        return;
    }
    auto* comp = LookupFoliageVolume(sceneId, selectedEntityUUID);
    if (!comp) {
        return;
    }

    if (st.HasHoverHit && svc.ViewportTools->DrawBrushDecalRing) {
        const bool erasing = (st.Brush.Mode == FoliageBrushMode::Erase) ||
                             (mouse && mouse->ShiftHeld != 0u && st.Brush.Mode == FoliageBrushMode::Paint);
        const float paintColor[4]{0.25f, 0.85f, 0.35f, 0.9f};
        const float eraseColor[4]{0.92f, 0.28f, 0.25f, 0.9f};
        const float outerR = std::max(0.25f, st.Brush.RadiusMeters);
        const float innerR = std::max(0.1f, outerR * (1.0f - st.Brush.Falloff * 0.6f));
        svc.ViewportTools->DrawBrushDecalRing(
            svc.ViewportTools->User, svc.EditorOwner, sceneId,
            st.HoverWorldPos.data(), st.HoverWorldNormal.data(),
            innerR, outerR, erasing ? eraseColor : paintColor);
    }

    if (svc.ViewportTools->StructSize >= sizeof(Kite::SDK::EditorViewportToolService) &&
        svc.ViewportTools->DrawOverlayLines) {
        std::vector<Kite::SDK::DebugLineDesc> lines;
        if (st.Overlays.FoliageCells || st.Overlays.FoliageCollisionPool || st.Overlays.GrassBendMap) {
            std::vector<FoliageOverlayLineSegment> segs;
            FoliageBrushes::BuildOverlaySegments(
                *comp, st.Overlays, st.HoverWorldPos[0], st.HoverWorldPos[2], segs);
            lines.reserve(segs.size());
            for (const auto& s : segs) {
                AppendDebugLine(lines, s.Start, s.End, s.ColorRGBA);
            }
        }
        if (st.Brush.Mode == FoliageBrushMode::Lasso && st.LassoVerticesXZ.size() >= 2u) {
            const float lassoCol[4]{0.2f, 0.95f, 0.45f, 1.0f};
            const float y = st.HoverWorldPos[1] + 0.35f;
            const std::size_t nVerts = st.LassoVerticesXZ.size() / 2u;
            for (std::size_t i = 0; i + 1u < nVerts; ++i) {
                const float p0[3]{st.LassoVerticesXZ[i * 2u], y, st.LassoVerticesXZ[i * 2u + 1u]};
                const float p1[3]{st.LassoVerticesXZ[(i + 1u) * 2u], y, st.LassoVerticesXZ[(i + 1u) * 2u + 1u]};
                AppendDebugLine(lines, p0, p1, lassoCol);
            }
            if (st.HasHoverHit && nVerts >= 1u) {
                const float last[3]{st.LassoVerticesXZ[(nVerts - 1u) * 2u], y, st.LassoVerticesXZ[(nVerts - 1u) * 2u + 1u]};
                const float cur[3]{st.HoverWorldPos[0], y, st.HoverWorldPos[2]};
                AppendDebugLine(lines, last, cur, lassoCol);
            }
        }
        if (st.SelectedInstance.Valid) {
            const float selCol[4]{1.0f, 0.85f, 0.15f, 1.0f};
            const float px = st.SelectedInstance.Instance.TransformRow0[3];
            const float py = st.SelectedInstance.Instance.TransformRow1[3];
            const float pz = st.SelectedInstance.Instance.TransformRow2[3];
            const float a[3]{px - 0.8f, py + 0.25f, pz};
            const float b[3]{px + 0.8f, py + 0.25f, pz};
            const float c[3]{px, py + 0.25f, pz - 0.8f};
            const float d[3]{px, py + 0.25f, pz + 0.8f};
            const float top[3]{px, py + 3.0f, pz};
            const float bot[3]{px, py, pz};
            AppendDebugLine(lines, a, b, selCol);
            AppendDebugLine(lines, c, d, selCol);
            AppendDebugLine(lines, bot, top, selCol);
        }
        if (!lines.empty()) {
            svc.ViewportTools->DrawOverlayLines(
                svc.ViewportTools->User, svc.EditorOwner, sceneId,
                lines.data(), static_cast<std::uint32_t>(lines.size()));
        }
    }
}

void OnFoliageModeActivated(void*, const Kite::SDK::EditorPanelContextPOD*) {
    GetEditorState().PaintModeActive = true;
}

void OnFoliageModeDeactivated(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    auto& st = GetEditorState();
    if (ctx && st.StrokeActive) {
        CommitFoliageStroke(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    }
    st.PaintModeActive = false;
    st.HasHoverHit = false;
    st.StrokeActive = false;
    st.HasLastDab = false;
    st.StrokeDabs.clear();
    st.LassoVerticesXZ.clear();
}

void DrawFoliageLeftToolbar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    const auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    const auto* ps = svc.PanelService;
    if (!ps || svc.EditorOwner == 0ull || !ctx) {
        return;
    }

    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;
    auto* data = LookupFoliageVolume(sceneId, targetUUID);
    if (!data) {
        if (ps->ViewportToolIconButton &&
            ps->ViewportToolIconButton(
                ps->User, svc.EditorOwner, "##FoliageCreate",
                "plus", "+", "Create Foliage Volume Entity", false) &&
            ps->CreateEntityWithComponent && sceneId != 0ull) {
            std::uint64_t createdUUID = 0ull;
            ps->CreateEntityWithComponent(
                ps->User, svc.EditorOwner, sceneId, "FoliageVolume", "kite.foliage/FoliageVolume", &createdUUID);
        }
        return;
    }

    struct BrushToolItem {
        const char* Id;
        const char* IconName;
        const char* ShortLabel;
        const char* Tooltip;
    };
    static constexpr BrushToolItem kTools[9] = {
        {"##FB_Paint",   "kite.foliage/paint",   "Pt", "Paint foliage instances (Shift: Erase)"},
        {"##FB_Erase",   "kite.foliage/erase",   "Er", "Erase foliage instances"},
        {"##FB_Density", "kite.foliage/density", "Dn", "Density / Scale foliage instances"},
        {"##FB_ReSeed",  "kite.foliage/reseed",  "Rs", "Re-seed yaw/scale within brush"},
        {"##FB_Filter",  "kite.foliage/filter",  "Fl", "Filter scatter by species ID"},
        {"##FB_Single",  "kite.foliage/single",  "1x", "Place single foliage instance"},
        {"##FB_Lasso",   nullptr,                "Ls", "Lasso polygon paint/erase"},
        {"##FB_Select",  "select",               "Sl", "Select & move single instance"},
        {"##FB_Reapply", nullptr,                "Ra", "Reapply species rules & snap surface"},
    };

    for (std::int32_t i = 0; i < 9; ++i) {
        const bool active = (static_cast<std::int32_t>(st.Brush.Mode) == i);
        if (ps->ViewportToolIconButton &&
            ps->ViewportToolIconButton(
                ps->User, svc.EditorOwner, kTools[i].Id,
                kTools[i].IconName, kTools[i].ShortLabel, kTools[i].Tooltip, active)) {
            st.Brush.Mode = static_cast<FoliageBrushMode>(i);
        }
    }

    if (ps->Separator) {
        ps->Separator(ps->User, svc.EditorOwner);
    }

    if (ps->ViewportToolIconButton &&
        ps->ViewportToolIconButton(
            ps->User, svc.EditorOwner, "##FB_Studio",
            "kite.foliage/foliage", "Sp", "Toggle Species Palette Studio",
            ps->IsPanelOpen ? ps->IsPanelOpen(ps->User, svc.EditorOwner, kFoliageStudioPanelId) : false) &&
        ps->SetPanelOpen && ps->IsPanelOpen) {
        const bool isOpen = ps->IsPanelOpen(ps->User, svc.EditorOwner, kFoliageStudioPanelId);
        ps->SetPanelOpen(ps->User, svc.EditorOwner, kFoliageStudioPanelId, !isOpen);
    }

    if (ps->ViewportToolIconButton &&
        ps->ViewportToolIconButton(
            ps->User, svc.EditorOwner, "##FB_Volume",
            "settings", "Vl", "Foliage Volume Settings, Filter & Actions", false)) {
        if (ps->OpenToolPopover) {
            ps->OpenToolPopover(ps->User, svc.EditorOwner, "FoliageVolumePopover");
        }
    }
    if (ps->BeginToolPopover && ps->BeginToolPopover(ps->User, svc.EditorOwner, "FoliageVolumePopover")) {
        if (ps->TextColored) {
            ps->TextColored(ps->User, svc.EditorOwner, Kite::SDK::EditorPanelTone::Accent, "Foliage Surface & Volume");
        }
        if (ps->Separator) {
            ps->Separator(ps->User, svc.EditorOwner);
        }

        if (ps->Checkbox) {
            std::uint8_t onTerrain = st.Brush.PaintOnTerrain ? 1u : 0u;
            if (ps->Checkbox(ps->User, svc.EditorOwner, "Paint On Terrain", &onTerrain)) {
                st.Brush.PaintOnTerrain = (onTerrain != 0u);
            }
            std::uint8_t onMesh = st.Brush.PaintOnStaticMeshes ? 1u : 0u;
            if (ps->Checkbox(ps->User, svc.EditorOwner, "Paint On Static Meshes", &onMesh)) {
                st.Brush.PaintOnStaticMeshes = (onMesh != 0u);
            }
            std::uint8_t alignN = st.Brush.AlignToSurfaceNormal ? 1u : 0u;
            if (ps->Checkbox(ps->User, svc.EditorOwner, "Align To Surface Normal", &alignN)) {
                st.Brush.AlignToSurfaceNormal = (alignN != 0u);
            }
            std::uint8_t ovCells = st.Overlays.FoliageCells ? 1u : 0u;
            if (ps->Checkbox(ps->User, svc.EditorOwner, "Overlay: Cells", &ovCells)) {
                st.Overlays.FoliageCells = (ovCells != 0u);
            }
            std::uint8_t ovColl = st.Overlays.FoliageCollisionPool ? 1u : 0u;
            if (ps->Checkbox(ps->User, svc.EditorOwner, "Overlay: Trunk Collision", &ovColl)) {
                st.Overlays.FoliageCollisionPool = (ovColl != 0u);
            }
        }

        std::int32_t seedInt = static_cast<std::int32_t>(st.Brush.Seed);
        if (ps->DragInt && ps->DragInt(ps->User, svc.EditorOwner, "Random Seed", &seedInt, 1.0f, 0, 999999)) {
            st.Brush.Seed = static_cast<std::uint32_t>(std::max(0, seedInt));
        }
        std::snprintf(st.SpeciesFilterBuf, sizeof(st.SpeciesFilterBuf), "%s", st.Brush.SpeciesFilterId.c_str());
        if (ps->InputText &&
            ps->InputText(ps->User, svc.EditorOwner, "Species Filter",
                          st.SpeciesFilterBuf, static_cast<std::uint32_t>(sizeof(st.SpeciesFilterBuf)))) {
            st.Brush.SpeciesFilterId = st.SpeciesFilterBuf;
        }
        if (ps->Button && ps->Button(ps->User, svc.EditorOwner, "Open Species Studio")) {
            if (ps->SetPanelOpen) {
                ps->SetPanelOpen(ps->User, svc.EditorOwner, kFoliageStudioPanelId, true);
            }
        }
        if (ps->EndToolPopover) {
            ps->EndToolPopover(ps->User, svc.EditorOwner);
        }
    }

    if (ps->Separator) {
        ps->Separator(ps->User, svc.EditorOwner);
    }

    if (ps->ViewportToolIconButton &&
        ps->ViewportToolIconButton(
            ps->User, svc.EditorOwner, "##FB_Exit",
            "select", "EX", "Exit Foliage Paint Mode (Esc)", false)) {
        if (ps->SetActiveMode) {
            ps->SetActiveMode(ps->User, svc.EditorOwner, nullptr);
        }
    }
}

void DrawFoliageBottomBar(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    const auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    const auto* ps = svc.PanelService;
    if (!ps || svc.EditorOwner == 0ull || !ctx) {
        return;
    }
    auto* data = LookupFoliageVolume(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    if (!data) {
        if (ps->TextColored) {
            ps->TextColored(ps->User, svc.EditorOwner,
                            Kite::SDK::EditorPanelTone::Muted,
                            "Select or create a Foliage Volume entity to paint.");
        }
        return;
    }

    static constexpr const char* kBrushDisplayNames[9] = {
        "Paint", "Erase", "Density", "Re-Seed", "Species Filter", "Single Place", "Lasso", "Select", "Reapply"
    };
    const int modeIdx = std::clamp(static_cast<int>(st.Brush.Mode), 0, 8);
    if (ps->TextColored) {
        ps->TextColored(ps->User, svc.EditorOwner, Kite::SDK::EditorPanelTone::Accent, kBrushDisplayNames[modeIdx]);
    }
    if (ps->SameLine) {
        ps->SameLine(ps->User, svc.EditorOwner, 10.0f);
    }

    if (ps->CompactSliderFloat) {
        ps->CompactSliderFloat(ps->User, svc.EditorOwner, "Radius", &st.Brush.RadiusMeters, 0.5f, 64.0f, 95.0f, "%.1f m");
        if (ps->SameLine) ps->SameLine(ps->User, svc.EditorOwner, 8.0f);
        if (st.Brush.Mode == FoliageBrushMode::DensityScale) {
            ps->CompactSliderFloat(ps->User, svc.EditorOwner, "TargetDen", &st.TargetDensitySlider, 0.0f, 2.0f, 80.0f, "%.2f");
        } else {
            ps->CompactSliderFloat(ps->User, svc.EditorOwner, "Density", &st.Brush.Density, 0.05f, 5.0f, 80.0f, "%.2f");
        }
        if (ps->SameLine) ps->SameLine(ps->User, svc.EditorOwner, 8.0f);
        ps->CompactSliderFloat(ps->User, svc.EditorOwner, "Scale", &st.Brush.ScaleMultiplier, 0.1f, 4.0f, 75.0f, "%.2f");
        if (ps->SameLine) ps->SameLine(ps->User, svc.EditorOwner, 8.0f);
        ps->CompactSliderFloat(ps->User, svc.EditorOwner, "Falloff", &st.Brush.Falloff, 0.0f, 1.0f, 70.0f, "%.2f");
    }

    if (st.Brush.Mode == FoliageBrushMode::Lasso && st.LassoVerticesXZ.size() >= 6u) {
        if (ps->SameLine) ps->SameLine(ps->User, svc.EditorOwner, 8.0f);
        if (ps->Button && ps->Button(ps->User, svc.EditorOwner, "Apply Lasso")) {
            ExecuteLassoPolygon(data, ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID, st.LassoEraseMode);
        }
        if (ps->SameLine) ps->SameLine(ps->User, svc.EditorOwner, 4.0f);
        if (ps->Button && ps->Button(ps->User, svc.EditorOwner, "Clear")) {
            st.LassoVerticesXZ.clear();
        }
    } else if (st.Brush.Mode == FoliageBrushMode::Select && st.SelectedInstance.Valid) {
        if (ps->SameLine) ps->SameLine(ps->User, svc.EditorOwner, 8.0f);
        if (ps->Button && ps->Button(ps->User, svc.EditorOwner, "Deselect")) {
            st.SelectedInstance = {};
        }
    }

    if (ps->SameLine) {
        ps->SameLine(ps->User, svc.EditorOwner, 12.0f);
    }
    if (ps->TextColored) {
        const char* hint = (st.Brush.Mode == FoliageBrushMode::Lasso)
            ? "LMB: Add Vertex | RMB: Apply Lasso | Shift+RMB: Erase | Esc: Clear"
            : (st.Brush.Mode == FoliageBrushMode::Select)
                ? "LMB: Pick Instance | Drag Gizmo: Move | Esc: Deselect"
                : "LMB: Paint | Shift: Erase | Alt: Orbit | Esc: Exit";
        ps->TextColored(ps->User, svc.EditorOwner, Kite::SDK::EditorPanelTone::Muted, hint);
    }
}

struct FoliageIconAsset {
    const char* Name;
    const char* Path;
};
constexpr FoliageIconAsset kFoliageIconAssets[] = {
    {"kite.foliage/foliage", "Resources/Icons/foliage.svg"},
    {"kite.foliage/paint",   "Resources/Icons/paint.svg"},
    {"kite.foliage/erase",   "Resources/Icons/erase.svg"},
    {"kite.foliage/density", "Resources/Icons/density.svg"},
    {"kite.foliage/reseed",  "Resources/Icons/reseed.svg"},
    {"kite.foliage/filter",  "Resources/Icons/filter.svg"},
    {"kite.foliage/single",  "Resources/Icons/single.svg"},
};

} // namespace
} // namespace KiteFoliageEditor

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_editor_apply_brush(void* compPtr,
                                                                 std::uint64_t sceneId,
                                                                 std::uint64_t entityId,
                                                                 std::uint8_t mode,
                                                                 float wx,
                                                                 float wy,
                                                                 float wz,
                                                                 float radius,
                                                                 float density,
                                                                 float scaleMul,
                                                                 std::uint32_t seed,
                                                                 const char* speciesFilter,
                                                                 float minSpacing) noexcept {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(compPtr);
    if (!data) {
        return 0u;
    }
    auto& st = KiteFoliageEditor::GetEditorState();
    KiteFoliageEditor::FoliageBrushSettings settings{};
    settings.Mode = static_cast<KiteFoliageEditor::FoliageBrushMode>(mode);
    settings.RadiusMeters = radius;
    settings.Density = density;
    settings.ScaleMultiplier = scaleMul;
    settings.Seed = seed;
    settings.StrokeSalt = ++st.Brush.StrokeSalt;
    settings.SpeciesFilterId = speciesFilter ? speciesFilter : "";
    settings.MinSpacingMeters = minSpacing;
    KiteFoliageEditor::FoliageStrokeDelta delta{};
    const std::uint32_t affected = KiteFoliageEditor::FoliageBrushes::ApplyStroke(*data, settings, wx, wy, wz, &delta);
    if (!delta.IsEmpty()) {
        kite_foliage_sync_batches(data);
        KiteFoliageEditor::PushFoliageDeltaUndo(sceneId, entityId, "Foliage Brush Stroke", std::move(delta));
    }
    return affected;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_editor_get_last_undo_bytes() noexcept {
    return static_cast<std::uint32_t>(KiteFoliageEditor::GetEditorState().LastUndoEstimatedBytes);
}

KITE_PLUGIN_EXPORT bool kite_foliage_editor_apply_last_undo(void* compPtr, bool undo) noexcept {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(compPtr);
    auto& st = KiteFoliageEditor::GetEditorState();
    if (!data || st.LastDelta.IsEmpty()) {
        return false;
    }
    const bool ok = undo ? st.LastDelta.ApplyBefore(*data) : st.LastDelta.ApplyAfter(*data);
    if (ok) {
        kite_foliage_sync_batches(data);
    }
    return ok;
}

KITE_PLUGIN_EXPORT bool kite_foliage_editor_request_impostor_rebake(std::uint64_t sceneId,
                                                                   const char* speciesId) noexcept {
    const auto& svc = KiteFoliageEditor::GetEditorServices();
    if (!svc.BusService || !svc.BusService->PublishPluginEvent || svc.EditorOwner == 0ull) {
        return false;
    }
    const char* name = (speciesId && speciesId[0] != '\0') ? speciesId : "Default";
    return svc.BusService->PublishPluginEvent(
               svc.BusService->User, svc.EditorOwner, sceneId, "foliage.editor.rebake_impostor",
               name, static_cast<std::uint32_t>(std::char_traits<char>::length(name) + 1u)) ==
           Kite::SDK::PluginBusStatus::Ok;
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
        (void)kite_foliage_get_api_version();
        auto& svc = KiteFoliageEditor::GetEditorServices();
        svc.EditorOwner = host->owner_id;
        svc.Editor = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!svc.Editor || svc.Editor != KiteEditorHost_GetV1()) {
            return false;
        }
        if (!svc.Editor->RegisterInspector(
                svc.Editor->User, svc.EditorOwner, "kite.foliage/FoliageVolume",
                &KiteFoliageEditor::DrawFoliageInspectorFull, nullptr)) {
            return false;
        }
        svc.Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        svc.ViewportTools = static_cast<const Kite::SDK::EditorViewportToolService*>(
            host->get_service(host->user_data, Kite::SDK::EditorViewportToolServiceId,
                              sizeof(Kite::SDK::EditorViewportToolService)));
        svc.PanelService = static_cast<const Kite::SDK::EditorPanelService*>(
            host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId,
                              sizeof(Kite::SDK::EditorPanelService)));
        svc.BusService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId,
                              sizeof(Kite::SDK::PluginBusService)));
        svc.WorldQuery = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId,
                              Kite::SDK::kWorldQueryServiceV1Size));

        if (svc.ViewportTools && svc.ViewportTools->RegisterViewportTool) {
            Kite::SDK::ViewportToolCallbacksPOD tool{};
            tool.StructSize = sizeof(tool);
            tool.Version = Kite::SDK::Version;
            tool.ToolId = KiteFoliageEditor::kFoliageToolId;
            tool.DisplayName = "Foliage Brush Tool";
            tool.IsActive = &KiteFoliageEditor::FoliageToolIsActive;
            tool.WantsCapture = &KiteFoliageEditor::FoliageToolWantsCapture;
            tool.OnViewportEvent = &KiteFoliageEditor::FoliageToolOnViewportEvent;
            tool.OnDrawOverlay = &KiteFoliageEditor::FoliageToolOnDrawOverlay;
            svc.ViewportTools->RegisterViewportTool(svc.ViewportTools->User, svc.EditorOwner, &tool);
        }

        if (svc.PanelService && svc.PanelService->RegisterIconFile) {
            for (const auto& icon : KiteFoliageEditor::kFoliageIconAssets) {
                (void)svc.PanelService->RegisterIconFile(
                    svc.PanelService->User, svc.EditorOwner, icon.Name, icon.Path);
            }
        }
        if (svc.PanelService && svc.PanelService->RegisterPanel) {
            Kite::SDK::EditorPanelDescPOD panel{};
            panel.StructSize = sizeof(panel);
            panel.Version = Kite::SDK::Version;
            panel.PanelId = KiteFoliageEditor::kFoliagePanelId;
            panel.Title = "Foliage Paint";
            panel.ShortLabel = "Foliage";
            panel.IconName = "kite.foliage/foliage";
            panel.Tooltip = "Procedural & painted foliage scatter brush";
            panel.LinkedViewportToolId = KiteFoliageEditor::kFoliageToolId;
            panel.TargetComponentTypeId = "kite.foliage/FoliageVolume";
            panel.Kind = Kite::SDK::EditorPanelKind::ViewportMode;
            panel.DefaultSlot = Kite::SDK::EditorPanelSlot::ViewportToolbar;
            panel.SortOrder = 20;
            panel.Draw = &KiteFoliageEditor::DrawFoliageLeftToolbar;
            panel.OnActivated = &KiteFoliageEditor::OnFoliageModeActivated;
            panel.OnDeactivated = &KiteFoliageEditor::OnFoliageModeDeactivated;
            panel.DrawViewportBottomBar = &KiteFoliageEditor::DrawFoliageBottomBar;
            (void)svc.PanelService->RegisterPanel(svc.PanelService->User, svc.EditorOwner, &panel);

            Kite::SDK::EditorPanelDescPOD studioPanel{};
            studioPanel.StructSize = sizeof(studioPanel);
            studioPanel.Version = Kite::SDK::Version;
            studioPanel.PanelId = KiteFoliageEditor::kFoliageStudioPanelId;
            studioPanel.Title = "Foliage Species Studio";
            studioPanel.ShortLabel = "FoliageStudio";
            studioPanel.IconName = "kite.foliage/foliage";
            studioPanel.Tooltip = "Edit Foliage 2.0 species palette, splat rules, and scatter region";
            studioPanel.TargetComponentTypeId = "kite.foliage/FoliageVolume";
            studioPanel.Kind = Kite::SDK::EditorPanelKind::UtilityPanel;
            studioPanel.DefaultSlot = Kite::SDK::EditorPanelSlot::RightDock;
            studioPanel.SortOrder = 21;
            studioPanel.Draw = &KiteFoliageEditor::DrawSpeciesStudioPanel;
            (void)svc.PanelService->RegisterPanel(svc.PanelService->User, svc.EditorOwner, &studioPanel);
        }
        if (svc.PanelService && svc.PanelService->RegisterEntityTemplate) {
            Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
            tmpl.StructSize = sizeof(tmpl);
            tmpl.Version = Kite::SDK::Version;
            tmpl.TemplateId = KiteFoliageEditor::kFoliageTemplateId;
            tmpl.DisplayName = "Foliage Volume";
            tmpl.Category = nullptr;
            tmpl.IconName = "kite.foliage/foliage";
            tmpl.ComponentTypeId = "kite.foliage/FoliageVolume";
            tmpl.ActivatePanelId = KiteFoliageEditor::kFoliagePanelId;
            tmpl.SortOrder = 20;
            (void)svc.PanelService->RegisterEntityTemplate(svc.PanelService->User, svc.EditorOwner, &tmpl);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    auto& svc = KiteFoliageEditor::GetEditorServices();
    if (svc.PanelService && svc.PanelService->UnregisterEntityTemplate && svc.EditorOwner != 0ull) {
        svc.PanelService->UnregisterEntityTemplate(
            svc.PanelService->User, svc.EditorOwner, KiteFoliageEditor::kFoliageTemplateId);
    }
    if (svc.PanelService && svc.PanelService->UnregisterPanel && svc.EditorOwner != 0ull) {
        svc.PanelService->UnregisterPanel(svc.PanelService->User, svc.EditorOwner, KiteFoliageEditor::kFoliageStudioPanelId);
        svc.PanelService->UnregisterPanel(svc.PanelService->User, svc.EditorOwner, KiteFoliageEditor::kFoliagePanelId);
    }
    if (svc.PanelService && svc.PanelService->UnregisterIcon && svc.EditorOwner != 0ull) {
        for (const auto& icon : KiteFoliageEditor::kFoliageIconAssets) {
            svc.PanelService->UnregisterIcon(svc.PanelService->User, svc.EditorOwner, icon.Name);
        }
    }
    if (svc.ViewportTools && svc.ViewportTools->UnregisterViewportTool && svc.EditorOwner != 0ull) {
        svc.ViewportTools->UnregisterViewportTool(
            svc.ViewportTools->User, svc.EditorOwner, KiteFoliageEditor::kFoliageToolId);
    }
    KiteFoliageEditor::GetEditorState() = {};
    svc = {};
}
