#include "FoliageEditorInternal.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace KiteFoliageEditor {
namespace {

struct VolumeSnapshotUndoPayload {
    std::uint64_t SceneId = 0ull;
    std::uint64_t EntityId = 0ull;
    FoliageVolumeSnapshot Before{};
    FoliageVolumeSnapshot After{};
};

void ApplyVolumeSnapshot(KiteFoliage::NativeFoliageVolume& vol, const FoliageVolumeSnapshot& snap) {
    vol.Visible = snap.Visible;
    vol.EnableStreaming = snap.EnableStreaming;
    vol.StreamInRadius = snap.StreamInRadius;
    vol.StreamOutRadius = snap.StreamOutRadius;
    vol.CellSizeMeters = snap.CellSizeMeters;
    vol.MaxActiveTrunkColliders = snap.MaxActiveTrunkColliders;
    vol.TrunkCollisionRadiusMeters = snap.TrunkCollisionRadiusMeters;
    vol.DataPath = snap.DataPath;
    vol.SpeciesPalette = snap.SpeciesPalette;
    if (snap.IncludeCellsAndOverrides) {
        vol.Cells = snap.Cells;
        vol.Overrides = snap.Overrides;
    }
    vol.ContentRevision = snap.ContentRevision;
    kite_foliage_mark_content_dirty(&vol);
    kite_foliage_sync_batches(&vol);
}

std::size_t EstimateSnapshotBytes(const FoliageVolumeSnapshot& snap) noexcept {
    std::size_t bytes = sizeof(FoliageVolumeSnapshot) + snap.DataPath.size();
    bytes += snap.SpeciesPalette.size() * sizeof(KiteFoliage::FoliageSpeciesRuntimeDesc);
    if (snap.IncludeCellsAndOverrides) {
        for (const auto& cell : snap.Cells) {
            for (const auto& g : cell.Species) {
                bytes += g.Instances.size() * sizeof(Kite::SDK::FoliageInstancePOD);
            }
        }
        bytes += snap.Overrides.size() * 256u;
    }
    return std::max<std::size_t>(bytes, 256u);
}

bool EditStringField(const Kite::SDK::EditorPanelService* ps,
                     std::uint64_t owner,
                     const char* label,
                     std::string& value,
                     std::size_t maxLen = 256u) {
    if (!ps || !ps->InputText) {
        return false;
    }
    std::array<char, 256> buf{};
    const std::size_t copyBytes = std::min(value.size(), buf.size() - 1u);
    if (copyBytes > 0u) {
        std::memcpy(buf.data(), value.data(), copyBytes);
    }
    buf[copyBytes] = '\0';
    if (ps->InputText(ps->User, owner, label, buf.data(),
                      static_cast<std::uint32_t>(std::min(buf.size(), maxLen)))) {
        const std::string next(buf.data());
        if (next != value) {
            value = next;
            return true;
        }
    }
    return false;
}

bool EditAssetPathField(const Kite::SDK::EditorPanelService* ps,
                        std::uint64_t owner,
                        const char* label,
                        std::string& value,
                        const char* extensionFilter) {
    if (!ps) {
        return false;
    }
    std::array<char, 256> buf{};
    const std::size_t copyBytes = std::min(value.size(), buf.size() - 1u);
    if (copyBytes > 0u) {
        std::memcpy(buf.data(), value.data(), copyBytes);
    }
    buf[copyBytes] = '\0';
    bool changed = false;
    if (ps->AssetDropPicker) {
        changed = ps->AssetDropPicker(
            ps->User, owner, label, buf.data(), static_cast<std::uint32_t>(buf.size()), extensionFilter);
    } else if (ps->InputText) {
        changed = ps->InputText(
            ps->User, owner, label, buf.data(), static_cast<std::uint32_t>(buf.size()));
    }
    if (changed) {
        const std::string next(buf.data());
        if (next != value) {
            value = next;
            return true;
        }
    }
    return false;
}

std::string MakeUniqueSpeciesId(const KiteFoliage::NativeFoliageVolume& vol, const std::string& base) {
    auto exists = [&vol](const std::string& candidate) {
        for (const auto& s : vol.SpeciesPalette) {
            if (s.SpeciesId == candidate) {
                return true;
            }
        }
        return false;
    };
    if (!exists(base)) {
        return base;
    }
    for (int i = 1; i < 999; ++i) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "%s_%d", base.c_str(), i);
        if (!exists(buf)) {
            return buf;
        }
    }
    return base + "_Copy";
}

void DrawSelectedSpeciesEditor(KiteFoliage::NativeFoliageVolume& vol,
                               std::uint64_t sceneId,
                               std::uint64_t entityId,
                               std::int32_t selectedIdx) {
    auto& svc = GetEditorServices();
    const auto* ps = svc.PanelService;
    const std::uint64_t owner = svc.EditorOwner;
    if (!ps || selectedIdx < 0 || selectedIdx >= static_cast<std::int32_t>(vol.SpeciesPalette.size())) {
        return;
    }

    const auto beforeSnap = CaptureVolumeSnapshot(vol, false);
    auto& sp = vol.SpeciesPalette[static_cast<std::size_t>(selectedIdx)];
    bool changed = false;

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "Identity & Rendering", true)) {
        changed |= EditStringField(ps, owner, "Species Id", sp.SpeciesId, 128u);
        changed |= EditAssetPathField(ps, owner, "Material", sp.MaterialPath, ".kiteasset,.kitemat,.kitematerial");
        if (ps->Combo) {
            static constexpr const char* kShadowPolicies[3] = {"Full", "NearOnly", "None"};
            std::int32_t sh = static_cast<std::int32_t>(sp.ShadowPolicy);
            if (ps->Combo(ps->User, owner, "Shadow Policy", &sh, kShadowPolicies, 3u) && sh >= 0 && sh < 3) {
                sp.ShadowPolicy = static_cast<Kite::SDK::FoliageShadowPolicy>(sh);
                changed = true;
            }
        }
    }

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "LOD Meshes (0..3)", true)) {
        std::int32_t lodCount = static_cast<std::int32_t>(std::clamp<std::uint32_t>(sp.LODCount, 1u, 4u));
        if (ps->SliderInt && ps->SliderInt(ps->User, owner, "LOD Count", &lodCount, 1, 4)) {
            sp.LODCount = static_cast<std::uint32_t>(lodCount);
            changed = true;
        }
        for (std::uint32_t l = 0u; l < sp.LODCount && l < 4u; ++l) {
            char meshLabel[32]{};
            char distLabel[32]{};
            std::snprintf(meshLabel, sizeof(meshLabel), "LOD%u Mesh", l);
            std::snprintf(distLabel, sizeof(distLabel), "LOD%u Dist (m)", l);
            changed |= EditAssetPathField(ps, owner, meshLabel, sp.MeshPaths[l], ".kiteasset,.kitemesh,.kite");
            if (ps->DragFloat) {
                changed |= ps->DragFloat(ps->User, owner, distLabel, &sp.LODDistances[l], 1.0f);
            }
        }
    }

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "Placement & Fit Rules", false)) {
        if (ps->DragFloat) {
            changed |= ps->DragFloat(ps->User, owner, "Min Spacing (m)", &sp.MinSpacingMeters, 0.1f);
            changed |= ps->DragFloat(ps->User, owner, "Density (/sqm)", &sp.DensityPerSqM, 0.005f);
            changed |= ps->DragFloat(ps->User, owner, "Min Height (m)", &sp.MinHeight, 1.0f);
            changed |= ps->DragFloat(ps->User, owner, "Max Height (m)", &sp.MaxHeight, 1.0f);
            changed |= ps->DragFloat(ps->User, owner, "Min Slope (deg)", &sp.MinSlopeDeg, 0.5f);
            changed |= ps->DragFloat(ps->User, owner, "Max Slope (deg)", &sp.MaxSlopeDeg, 0.5f);
            changed |= ps->DragFloat(ps->User, owner, "Min Scale", &sp.MinScale, 0.02f);
            changed |= ps->DragFloat(ps->User, owner, "Max Scale", &sp.MaxScale, 0.02f);
        }
        if (ps->SliderFloat) {
            changed |= ps->SliderFloat(ps->User, owner, "Align To Normal", &sp.AlignToNormalBlend, 0.0f, 1.0f);
        }
    }

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "8-Layer Splat Mask Weights", false)) {
        if (ps->SliderFloat) {
            for (std::size_t i = 0; i < sp.SplatLayerWeights.size(); ++i) {
                char label[32]{};
                std::snprintf(label, sizeof(label), "Splat Layer %zu", i);
                changed |= ps->SliderFloat(ps->User, owner, label, &sp.SplatLayerWeights[i], 0.0f, 1.0f);
            }
        }
    }

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "Procedural 2.0, Clumping & Culling", false)) {
        if (ps->DragFloat) {
            changed |= ps->DragFloat(ps->User, owner, "Cull Distance (m)", &sp.CullDistance, 2.0f);
            changed |= ps->DragFloat(ps->User, owner, "ScaleToZeroStart (m)", &sp.ScaleToZeroStart, 2.0f);
            changed |= ps->DragFloat(ps->User, owner, "Dither Width (m)", &sp.DitherTransitionWidth, 0.25f);
            changed |= ps->DragFloat(ps->User, owner, "Noise Clump Scale", &sp.NoiseClumpingScale, 0.01f);
            changed |= ps->DragFloat(ps->User, owner, "Canopy Radius (m)", &sp.CanopyRadiusMeters, 0.1f);
            changed |= ps->DragFloat(ps->User, owner, "Procedural Ring (m)", &sp.ProceduralRingRadius, 1.0f);
        }
        if (ps->SliderFloat) {
            changed |= ps->SliderFloat(ps->User, owner, "Noise Clump Strength", &sp.NoiseClumpingStrength, 0.0f, 1.0f);
            changed |= ps->SliderFloat(ps->User, owner, "Shade Tolerance", &sp.ShadeTolerance, 0.0f, 1.0f);
        }
        std::uint8_t procOnly = sp.IsProceduralOnly ? 1u : 0u;
        if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Procedural Ring Only", &procOnly)) {
            sp.IsProceduralOnly = (procOnly != 0u);
            changed = true;
        }
        changed |= EditStringField(ps, owner, "Parent Species", sp.ParentSpeciesId, 128u);
    }

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "Collision, Nav & Felling", false)) {
        std::uint8_t trunkCol = sp.EnableTrunkCollider ? 1u : 0u;
        if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Enable Trunk Collider", &trunkCol)) {
            sp.EnableTrunkCollider = (trunkCol != 0u);
            changed = true;
        }
        if (ps->DragFloat) {
            changed |= ps->DragFloat(ps->User, owner, "Trunk Radius (m)", &sp.TrunkColliderRadius, 0.05f);
            changed |= ps->DragFloat(ps->User, owner, "Trunk Height (m)", &sp.TrunkColliderHeight, 0.2f);
        }
        std::uint8_t navObs = sp.EnableNavObstacle ? 1u : 0u;
        if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Enable Nav Obstacle", &navObs)) {
            sp.EnableNavObstacle = (navObs != 0u);
            changed = true;
        }
        std::uint8_t destr = sp.Destructible ? 1u : 0u;
        if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Destructible / Felling", &destr)) {
            sp.Destructible = (destr != 0u);
            changed = true;
        }
        changed |= EditAssetPathField(ps, owner, "Felling Prefab", sp.DynamicFellingPrefabPath, ".kiteasset,.kiteprefab");
    }

    if (!ps->SectionHeader || ps->SectionHeader(ps->User, owner, "Nanite Virtualized Geometry", false)) {
        std::uint8_t naniteOn = sp.EnableNanite ? 1u : 0u;
        if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Enable Nanite", &naniteOn)) {
            sp.EnableNanite = (naniteOn != 0u);
            changed = true;
        }
        std::uint8_t preserveArea = sp.NanitePreserveArea ? 1u : 0u;
        if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Preserve Foliage Area", &preserveArea)) {
            sp.NanitePreserveArea = (preserveArea != 0u);
            changed = true;
        }
        if (ps->SliderFloat) {
            changed |= ps->SliderFloat(ps->User, owner, "Preserve Area Scale", &sp.NanitePreserveAreaScale, 0.5f, 2.0f);
        }
    }

    if (changed) {
        ++vol.ContentRevision;
        kite_foliage_mark_content_dirty(&vol);
        kite_foliage_sync_batches(&vol);
        auto afterSnap = CaptureVolumeSnapshot(vol, false);
        PushFoliageVolumeSnapshotUndo(sceneId, entityId, "Edit Foliage Species", beforeSnap, std::move(afterSnap));
    }
}

void DrawSpeciesTab(KiteFoliage::NativeFoliageVolume& vol,
                    std::uint64_t sceneId,
                    std::uint64_t entityId) {
    auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    const auto* ps = svc.PanelService;
    const std::uint64_t owner = svc.EditorOwner;
    if (!ps) {
        return;
    }

    if (ps->AssetDropPicker &&
        ps->AssetDropPicker(ps->User, owner, "Species Asset",
                            st.SpeciesAssetPathBuf, static_cast<std::uint32_t>(sizeof(st.SpeciesAssetPathBuf)),
                            ".kiteasset,.kitefoliagespecies")) {
    }
    if (ps->Button && ps->Button(ps->User, owner, "Load Species (.kiteasset)")) {
        const auto before = CaptureVolumeSnapshot(vol, false);
        if (kite_foliage_load_species_asset(&vol, st.SpeciesAssetPathBuf)) {
            st.SelectedSpeciesIndex = static_cast<std::int32_t>(vol.SpeciesPalette.size()) - 1;
            if (st.SelectedSpeciesIndex >= 0) {
                st.Brush.SpeciesFilterId = vol.SpeciesPalette[static_cast<std::size_t>(st.SelectedSpeciesIndex)].SpeciesId;
            }
            auto after = CaptureVolumeSnapshot(vol, false);
            PushFoliageVolumeSnapshotUndo(sceneId, entityId, "Load Foliage Species Asset", before, std::move(after));
        }
    }

    if (ps->Separator) {
        ps->Separator(ps->User, owner);
    }

    if (!vol.SpeciesPalette.empty()) {
        st.SelectedSpeciesIndex = std::clamp(
            st.SelectedSpeciesIndex, 0, static_cast<std::int32_t>(vol.SpeciesPalette.size()) - 1);
        std::vector<const char*> names;
        names.reserve(vol.SpeciesPalette.size());
        for (const auto& s : vol.SpeciesPalette) {
            names.push_back(s.SpeciesId.empty() ? "<unnamed>" : s.SpeciesId.c_str());
        }
        if (ps->Combo &&
            ps->Combo(ps->User, owner, "Active Species", &st.SelectedSpeciesIndex,
                      names.data(), static_cast<std::uint32_t>(names.size()))) {
            st.SelectedSpeciesIndex = std::clamp(
                st.SelectedSpeciesIndex, 0, static_cast<std::int32_t>(vol.SpeciesPalette.size()) - 1);
            st.Brush.SpeciesFilterId = vol.SpeciesPalette[static_cast<std::size_t>(st.SelectedSpeciesIndex)].SpeciesId;
        }
    } else if (ps->TextColored) {
        ps->TextColored(ps->User, owner, Kite::SDK::EditorPanelTone::Warning, "No species in palette yet.");
    }

    if (ps->Button && ps->Button(ps->User, owner, "+ Add Species")) {
        const auto before = CaptureVolumeSnapshot(vol, false);
        KiteFoliage::FoliageSpeciesRuntimeDesc desc{};
        desc.SpeciesId = MakeUniqueSpeciesId(vol, "NewSpecies");
        vol.SpeciesPalette.push_back(std::move(desc));
        st.SelectedSpeciesIndex = static_cast<std::int32_t>(vol.SpeciesPalette.size()) - 1;
        st.Brush.SpeciesFilterId = vol.SpeciesPalette.back().SpeciesId;
        ++vol.ContentRevision;
        kite_foliage_mark_content_dirty(&vol);
        auto after = CaptureVolumeSnapshot(vol, false);
        PushFoliageVolumeSnapshotUndo(sceneId, entityId, "Add Foliage Species", before, std::move(after));
    }
    if (!vol.SpeciesPalette.empty()) {
        if (ps->SameLine) {
            ps->SameLine(ps->User, owner, 6.0f);
        }
        if (ps->Button && ps->Button(ps->User, owner, "Duplicate")) {
            const auto before = CaptureVolumeSnapshot(vol, false);
            auto copy = vol.SpeciesPalette[static_cast<std::size_t>(st.SelectedSpeciesIndex)];
            copy.SpeciesId = MakeUniqueSpeciesId(vol, copy.SpeciesId + "_Copy");
            vol.SpeciesPalette.push_back(std::move(copy));
            st.SelectedSpeciesIndex = static_cast<std::int32_t>(vol.SpeciesPalette.size()) - 1;
            st.Brush.SpeciesFilterId = vol.SpeciesPalette.back().SpeciesId;
            ++vol.ContentRevision;
            kite_foliage_mark_content_dirty(&vol);
            auto after = CaptureVolumeSnapshot(vol, false);
            PushFoliageVolumeSnapshotUndo(sceneId, entityId, "Duplicate Foliage Species", before, std::move(after));
        }
        if (ps->SameLine) {
            ps->SameLine(ps->User, owner, 6.0f);
        }
        if (ps->Button && ps->Button(ps->User, owner, "Remove")) {
            const auto before = CaptureVolumeSnapshot(vol, false);
            vol.SpeciesPalette.erase(vol.SpeciesPalette.begin() + st.SelectedSpeciesIndex);
            st.SelectedSpeciesIndex = std::max(0, st.SelectedSpeciesIndex - 1);
            st.Brush.SpeciesFilterId =
                !vol.SpeciesPalette.empty() ? vol.SpeciesPalette[static_cast<std::size_t>(st.SelectedSpeciesIndex)].SpeciesId : "";
            ++vol.ContentRevision;
            kite_foliage_mark_content_dirty(&vol);
            auto after = CaptureVolumeSnapshot(vol, false);
            PushFoliageVolumeSnapshotUndo(sceneId, entityId, "Remove Foliage Species", before, std::move(after));
        }
    }

    if (ps->Separator) {
        ps->Separator(ps->User, owner);
    }
    DrawSelectedSpeciesEditor(vol, sceneId, entityId, st.SelectedSpeciesIndex);
}

void DrawVolumeAndScatterTab(KiteFoliage::NativeFoliageVolume& vol,
                             std::uint64_t sceneId,
                             std::uint64_t entityId) {
    auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    const auto* ps = svc.PanelService;
    const std::uint64_t owner = svc.EditorOwner;
    if (!ps) {
        return;
    }

    const auto before = CaptureVolumeSnapshot(vol, false);
    bool cfgChanged = false;
    std::uint8_t visible = vol.Visible ? 1u : 0u;
    if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Volume Visible", &visible)) {
        vol.Visible = (visible != 0u);
        cfgChanged = true;
    }
    std::uint8_t streaming = vol.EnableStreaming ? 1u : 0u;
    if (ps->Checkbox && ps->Checkbox(ps->User, owner, "Enable Streaming", &streaming)) {
        vol.EnableStreaming = (streaming != 0u);
        cfgChanged = true;
    }
    if (ps->DragFloat) {
        cfgChanged |= ps->DragFloat(ps->User, owner, "Cell Size (m)", &vol.CellSizeMeters, 1.0f);
        cfgChanged |= ps->DragFloat(ps->User, owner, "Stream In Radius", &vol.StreamInRadius, 2.0f);
        cfgChanged |= ps->DragFloat(ps->User, owner, "Stream Out Radius", &vol.StreamOutRadius, 2.0f);
        cfgChanged |= ps->DragFloat(ps->User, owner, "Trunk Coll Radius", &vol.TrunkCollisionRadiusMeters, 0.5f);
    }
    std::int32_t maxCols = static_cast<std::int32_t>(vol.MaxActiveTrunkColliders);
    if (ps->DragInt && ps->DragInt(ps->User, owner, "Max Trunk Colliders", &maxCols, 1.0f, 0, 4096)) {
        vol.MaxActiveTrunkColliders = static_cast<std::uint32_t>(std::max(0, maxCols));
        cfgChanged = true;
    }
    cfgChanged |= EditStringField(ps, owner, "DataPath (.kitefoliage)", vol.DataPath, 256u);

    if (cfgChanged) {
        ++vol.ContentRevision;
        kite_foliage_mark_content_dirty(&vol);
        kite_foliage_sync_batches(&vol);
        auto after = CaptureVolumeSnapshot(vol, false);
        PushFoliageVolumeSnapshotUndo(sceneId, entityId, "Edit Foliage Volume", before, std::move(after));
    }

    if (ps->Separator) {
        ps->Separator(ps->User, owner);
    }

    if (ps->InputText) {
        ps->InputText(ps->User, owner, "Save Path", st.SavePathBuf, static_cast<std::uint32_t>(sizeof(st.SavePathBuf)));
    }
    if (ps->Button && ps->Button(ps->User, owner, "Save .kitefoliage")) {
        if (st.SavePathBuf[0] != '\0') {
            vol.DataPath = st.SavePathBuf;
            (void)kite_foliage_save_volume_data(&vol, st.SavePathBuf);
        }
    }

    if (ps->Separator) {
        ps->Separator(ps->User, owner);
    }
    if (ps->TextColored) {
        ps->TextColored(ps->User, owner, Kite::SDK::EditorPanelTone::Accent, "Procedural Scatter Region");
    }
    if (ps->DragInt) {
        ps->DragInt(ps->User, owner, "Min Cell X", &st.ScatterMinX, 1.0f, -256, 256);
        ps->DragInt(ps->User, owner, "Min Cell Z", &st.ScatterMinZ, 1.0f, -256, 256);
        ps->DragInt(ps->User, owner, "Max Cell X", &st.ScatterMaxX, 1.0f, -256, 256);
        ps->DragInt(ps->User, owner, "Max Cell Z", &st.ScatterMaxZ, 1.0f, -256, 256);
        ps->DragInt(ps->User, owner, "Seed Offset", &st.ScatterSeedOffset, 1.0f, 0, 999999);
    }
    if (ps->Button && ps->Button(ps->User, owner, "Scatter Region")) {
        const auto beforeScatter = CaptureVolumeSnapshot(vol, true);
        if (kite_foliage_scatter_region(&vol,
                                        std::min(st.ScatterMinX, st.ScatterMaxX),
                                        std::min(st.ScatterMinZ, st.ScatterMaxZ),
                                        std::max(st.ScatterMinX, st.ScatterMaxX),
                                        std::max(st.ScatterMinZ, st.ScatterMaxZ),
                                        static_cast<std::uint32_t>(std::max(0, st.ScatterSeedOffset)))) {
            kite_foliage_sync_batches(&vol);
            auto afterScatter = CaptureVolumeSnapshot(vol, true);
            PushFoliageVolumeSnapshotUndo(
                sceneId, entityId, "Scatter Foliage Region", beforeScatter, std::move(afterScatter));
        }
    }

    if (ps->Button && ps->Button(ps->User, owner, "Re-bake Impostor")) {
        if (svc.BusService && svc.BusService->PublishPluginEvent && owner != 0ull) {
            const char* spId = !vol.SpeciesPalette.empty() ? vol.SpeciesPalette.front().SpeciesId.c_str() : "Default";
            svc.BusService->PublishPluginEvent(
                svc.BusService->User, owner, sceneId, "foliage.editor.rebake_impostor",
                spId, static_cast<std::uint32_t>(std::char_traits<char>::length(spId) + 1u));
        }
    }

    std::size_t totalInstances = 0u;
    std::size_t manualOverrides = 0u;
    std::size_t suppressedKeys = 0u;
    for (const auto& cell : vol.Cells) {
        for (const auto& g : cell.Species) {
            totalInstances += g.Instances.size();
        }
    }
    for (const auto& ov : vol.Overrides) {
        manualOverrides += ov.ManualAdditions.size();
        suppressedKeys += ov.SuppressedKeys.size();
    }
    if (ps->TextColored) {
        char stats[192]{};
        std::snprintf(stats, sizeof(stats),
                      "Species: %zu | Cells: %zu | Inst: %zu | Overrides: +%zu/-%zu | Rev: %llu",
                      vol.SpeciesPalette.size(),
                      vol.Cells.size(),
                      totalInstances,
                      manualOverrides,
                      suppressedKeys,
                      static_cast<unsigned long long>(vol.ContentRevision));
        ps->TextColored(ps->User, owner, Kite::SDK::EditorPanelTone::Muted, stats);
    }
}

} // namespace

FoliageVolumeSnapshot CaptureVolumeSnapshot(const KiteFoliage::NativeFoliageVolume& vol,
                                            bool includeCellsAndOverrides) {
    FoliageVolumeSnapshot snap{};
    snap.Visible = vol.Visible;
    snap.EnableStreaming = vol.EnableStreaming;
    snap.StreamInRadius = vol.StreamInRadius;
    snap.StreamOutRadius = vol.StreamOutRadius;
    snap.CellSizeMeters = vol.CellSizeMeters;
    snap.MaxActiveTrunkColliders = vol.MaxActiveTrunkColliders;
    snap.TrunkCollisionRadiusMeters = vol.TrunkCollisionRadiusMeters;
    snap.DataPath = vol.DataPath;
    snap.SpeciesPalette = vol.SpeciesPalette;
    snap.ContentRevision = vol.ContentRevision;
    snap.IncludeCellsAndOverrides = includeCellsAndOverrides;
    if (includeCellsAndOverrides) {
        snap.Cells = vol.Cells;
        snap.Overrides = vol.Overrides;
    }
    return snap;
}

void PushFoliageVolumeSnapshotUndo(std::uint64_t sceneId,
                                   std::uint64_t entityId,
                                   const char* label,
                                   FoliageVolumeSnapshot before,
                                   FoliageVolumeSnapshot after) {
    auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    const std::size_t bytes = std::max(EstimateSnapshotBytes(before), EstimateSnapshotBytes(after));
    st.LastUndoEstimatedBytes = bytes;
    if (!svc.ViewportTools || !svc.ViewportTools->PushPluginUndoCommand || svc.EditorOwner == 0ull || sceneId == 0ull) {
        return;
    }

    auto* payload = new VolumeSnapshotUndoPayload{sceneId, entityId, std::move(before), std::move(after)};
    Kite::SDK::PluginUndoCallbacksPOD cb{};
    cb.StructSize = sizeof(cb);
    cb.Version = Kite::SDK::Version;
    cb.Data = payload;
    cb.EstimatedBytes = static_cast<std::uint32_t>(std::min<std::size_t>(bytes, UINT32_MAX));
    cb.Undo = [](void* d) -> bool {
        auto* p = static_cast<VolumeSnapshotUndoPayload*>(d);
        if (!p) {
            return false;
        }
        auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!vol) {
            return false;
        }
        ApplyVolumeSnapshot(*vol, p->Before);
        return true;
    };
    cb.Redo = [](void* d) -> bool {
        auto* p = static_cast<VolumeSnapshotUndoPayload*>(d);
        if (!p) {
            return false;
        }
        auto* vol = static_cast<KiteFoliage::NativeFoliageVolume*>(
            kite_foliage_find_volume(p->SceneId, p->EntityId));
        if (!vol) {
            return false;
        }
        ApplyVolumeSnapshot(*vol, p->After);
        return true;
    };
    cb.Destroy = [](void* d) {
        delete static_cast<VolumeSnapshotUndoPayload*>(d);
    };
    if (svc.ViewportTools->PushPluginUndoCommand(svc.ViewportTools->User, svc.EditorOwner, sceneId, label, &cb) !=
        Kite::SDK::EditorViewportToolStatus::Ok) {
        delete payload;
    }
}

void DrawSpeciesStudioContent(KiteFoliage::NativeFoliageVolume* vol,
                              std::uint64_t sceneId,
                              std::uint64_t entityId) {
    auto& svc = GetEditorServices();
    const auto* ps = svc.PanelService;
    if (!vol || !ps || svc.EditorOwner == 0ull) {
        return;
    }
    if (ps->BeginTabBar && ps->BeginTabBar(ps->User, svc.EditorOwner, "##FoliageStudioTabs")) {
        if (ps->BeginTabItem && ps->BeginTabItem(ps->User, svc.EditorOwner, "Species Palette")) {
            DrawSpeciesTab(*vol, sceneId, entityId);
            if (ps->EndTabItem) {
                ps->EndTabItem(ps->User, svc.EditorOwner);
            }
        }
        if (ps->BeginTabItem && ps->BeginTabItem(ps->User, svc.EditorOwner, "Volume & Scatter")) {
            DrawVolumeAndScatterTab(*vol, sceneId, entityId);
            if (ps->EndTabItem) {
                ps->EndTabItem(ps->User, svc.EditorOwner);
            }
        }
        if (ps->EndTabBar) {
            ps->EndTabBar(ps->User, svc.EditorOwner);
        }
    } else {
        DrawSpeciesTab(*vol, sceneId, entityId);
        DrawVolumeAndScatterTab(*vol, sceneId, entityId);
    }
}

void DrawSpeciesStudioPanel(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    auto& svc = GetEditorServices();
    const auto* ps = svc.PanelService;
    if (!ctx || !ps || svc.EditorOwner == 0ull) {
        return;
    }
    auto* vol = LookupFoliageVolume(ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
    if (!vol) {
        if (ps->TextColored) {
            ps->TextColored(ps->User, svc.EditorOwner, Kite::SDK::EditorPanelTone::Muted,
                            "Select a Foliage Volume entity to configure species and scatter settings.");
        }
        return;
    }
    DrawSpeciesStudioContent(vol, ctx->ActiveSceneId, ctx->PrimaryTargetEntityUUID);
}

void DrawFoliageInspectorFull(void*, Kite::SDK::EntityRef entity, void* component) {
    auto* data = static_cast<KiteFoliage::NativeFoliageVolume*>(component);
    auto& svc = GetEditorServices();
    auto& st = GetEditorState();
    const auto* ed = svc.Editor;
    if (!data || !ed) {
        return;
    }
    if (svc.PanelService && svc.EditorOwner != 0ull) {
        DrawSpeciesStudioContent(data, entity.Scene, entity.Entity);
        if (svc.PanelService->SetActiveMode && svc.PanelService->Button &&
            svc.PanelService->Button(svc.PanelService->User, svc.EditorOwner, "Open Foliage Paint Mode")) {
            svc.PanelService->SetActiveMode(svc.PanelService->User, svc.EditorOwner, kFoliagePanelId);
        }
        return;
    }

    if (ed->DragFloat) {
        ed->DragFloat(ed->User, "Cell Size (m)", &data->CellSizeMeters, 1.0f);
        ed->DragFloat(ed->User, "Stream In Radius", &data->StreamInRadius, 1.0f);
        ed->DragFloat(ed->User, "Trunk Collision Radius", &data->TrunkCollisionRadiusMeters, 0.5f);
        ed->DragFloat(ed->User, "Brush Radius (m)", &st.Brush.RadiusMeters, 0.5f);
        ed->DragFloat(ed->User, "Brush Density", &st.Brush.Density, 0.05f);
        ed->DragFloat(ed->User, "Brush Scale Mul", &st.Brush.ScaleMultiplier, 0.05f);
    }
    if (ed->Text) {
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "Cells: %zu | LastUndoBytes: %zu | DataPath: %s",
                      data->Cells.size(),
                      st.LastUndoEstimatedBytes,
                      data->DataPath.empty() ? "<unset>" : data->DataPath.c_str());
        ed->Text(ed->User, buf);
    }
    if (ed->Button && ed->Button(ed->User, "Apply Foliage Stroke")) {
        FoliageStrokeDelta delta{};
        if (FoliageBrushes::ApplyStroke(*data, st.Brush, 0.0f, 0.0f, 0.0f, &delta) > 0u) {
            kite_foliage_sync_batches(data);
            PushFoliageDeltaUndo(entity.Scene, entity.Entity, "Foliage Brush Stroke", std::move(delta));
        }
    }
    if (ed->Button && ed->Button(ed->User, "Re-bake Impostor")) {
        if (svc.BusService && svc.BusService->PublishPluginEvent && svc.EditorOwner != 0ull) {
            const char* spId = !data->SpeciesPalette.empty() ? data->SpeciesPalette.front().SpeciesId.c_str() : "Default";
            svc.BusService->PublishPluginEvent(
                svc.BusService->User, svc.EditorOwner, entity.Scene, "foliage.editor.rebake_impostor",
                spId, static_cast<std::uint32_t>(std::char_traits<char>::length(spId) + 1u));
        }
    }
}

} // namespace KiteFoliageEditor
