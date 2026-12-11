#include "TerrainEditorInternal.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

namespace KiteTerrainEditor::detail {

namespace {

bool EndsWithKiteAssetInsensitive(const char* text) noexcept {
    if (!text) return false;
    const std::size_t len = std::strlen(text);
    constexpr const char* kSuffix = ".kiteasset";
    constexpr std::size_t kSuffixLen = 10u;
    if (len < kSuffixLen) return false;
    for (std::size_t i = 0u; i < kSuffixLen; ++i) {
        if (std::tolower(static_cast<unsigned char>(text[len - kSuffixLen + i])) !=
            static_cast<unsigned char>(kSuffix[i])) {
            return false;
        }
    }
    return true;
}

void CopyCStringTrunc(char* dst, std::size_t cap, const std::string& src) noexcept {
    if (!dst || cap == 0u) return;
    const std::size_t n = std::min(cap - 1u, src.size());
    if (n > 0u) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void SyncMaterialBuffersFromRuntime(TerrainEditorState& st, const void* terrainComp, std::uint32_t layerIdx) noexcept {
    if (!terrainComp) return;
    float rgb[3]{0.38f, 0.52f, 0.28f};
    if (kite_terrain_get_layer_material(
            terrainComp, layerIdx,
            st.MatNameBuf, sizeof(st.MatNameBuf),
            st.MatTagBuf, sizeof(st.MatTagBuf),
            st.MatAlbedoBuf, sizeof(st.MatAlbedoBuf),
            st.MatNormalBuf, sizeof(st.MatNormalBuf),
            st.MatOrmBuf, sizeof(st.MatOrmBuf),
            rgb, &st.MatTiling, &st.MatRoughness, &st.MatMetallic)) {
        st.MatColorRgba4[0] = rgb[0];
        st.MatColorRgba4[1] = rgb[1];
        st.MatColorRgba4[2] = rgb[2];
        st.MatColorRgba4[3] = 1.0f;
    }
    (void)kite_terrain_get_layer_rules(
        terrainComp, layerIdx, &st.MatSlopeMin, &st.MatSlopeMax, &st.MatHeightMin, &st.MatHeightMax);
    char linkedAsset[512]{};
    bool syncFromAsset = false;
    if (kite_terrain_get_layer_material_asset(
            terrainComp, layerIdx, linkedAsset, sizeof(linkedAsset), &syncFromAsset)) {
        CopyCStringTrunc(st.MatAssetBuf, sizeof(st.MatAssetBuf), linkedAsset);
        st.MatLinkSyncEnabled = syncFromAsset && linkedAsset[0] != '\0';
    } else {
        st.MatAssetBuf[0] = '\0';
        st.MatLinkSyncEnabled = false;
    }
    if (st.LoadedMatComp != terrainComp || st.LoadedMatLayer != static_cast<std::int32_t>(layerIdx)) {
        st.MatStatusMsg.clear();
        st.MatStatusIsError = false;
    }
    st.LoadedMatLayer = static_cast<std::int32_t>(layerIdx);
    st.LoadedMatComp = terrainComp;
}

bool ApplyMaterialAssetToLayerInternal(TerrainEditorState& st,
                                       void* terrainComp,
                                       std::uint32_t layerIdx,
                                       const char* materialAssetPath,
                                       std::string& outStatus,
                                       bool& outIsError) {
    (void)st;
    outStatus.clear();
    outIsError = false;
    char statusBuf[512]{};
    const bool ok = kite_terrain_apply_material_asset_to_layer(
        terrainComp, layerIdx, materialAssetPath, true, statusBuf, sizeof(statusBuf));
    outStatus = statusBuf;
    outIsError = !ok;
    return ok;
}

} // namespace

void DrawTerrainMaterialEditorPopover(const Kite::SDK::EditorPanelService* panels,
                                      std::uint64_t owner,
                                      std::uint64_t sceneId,
                                      std::uint64_t entityId,
                                      void* terrainComp) {
    if (!panels || owner == 0ull || !terrainComp) return;
    auto& st = EdState();

    if (panels->TextColored) {
        panels->TextColored(panels->User, owner, Kite::SDK::EditorPanelTone::Accent, "8-Layer PBR Material Editor");
    }
    if (panels->Separator) panels->Separator(panels->User, owner);

    std::uint32_t w = 0u, d = 0u, cSize = 0u, sRes = 0u, layerCount = 1u;
    float sp = 1.0f, el = 0.0f;
    (void)kite_terrain_get_dimensions(terrainComp, &w, &d, &cSize, &sRes, &layerCount, &sp, &el);
    layerCount = std::clamp(layerCount, 1u, 8u);

    std::int32_t countInt = static_cast<std::int32_t>(layerCount);
    if (panels->SliderInt && panels->SliderInt(panels->User, owner, "Material Layers", &countInt, 1, 8)) {
        (void)kite_terrain_set_layer_count(terrainComp, static_cast<std::uint32_t>(countInt));
        layerCount = static_cast<std::uint32_t>(countInt);
    }

    st.SelectedMatLayer = std::clamp(st.SelectedMatLayer, 0, static_cast<std::int32_t>(layerCount) - 1);
    std::string labels[8];
    const char* ptrs[8]{};
    for (std::uint32_t i = 0u; i < layerCount; ++i) {
        char nbuf[128]{};
        (void)kite_terrain_get_layer_material(
            terrainComp, i, nbuf, sizeof(nbuf), nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u,
            nullptr, nullptr, nullptr, nullptr);
        char lbl[160]{};
        std::snprintf(lbl, sizeof(lbl), "[%u] %s", i, nbuf[0] ? nbuf : "Layer");
        labels[i] = lbl;
        ptrs[i] = labels[i].c_str();
    }
    if (panels->Combo && panels->Combo(panels->User, owner, "Edit Layer", &st.SelectedMatLayer, ptrs, layerCount)) {
        SyncMaterialBuffersFromRuntime(st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer));
    } else if (st.LoadedMatComp != terrainComp || st.LoadedMatLayer != st.SelectedMatLayer) {
        SyncMaterialBuffersFromRuntime(st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer));
    }

    if (panels->AssetDropPicker) {
        const bool matPicked = panels->AssetDropPicker(
            panels->User, owner, "Material (.kiteasset)", st.MatAssetBuf, sizeof(st.MatAssetBuf), ".kiteasset");
        if (panels->Tooltip) {
            panels->Tooltip(
                panels->User, owner,
                "Drop Material / MaterialInstance (.kiteasset) to auto-fill Albedo, Normal, ORM, Tiling (0.25*uvTiling), Roughness & Metallic. SeparateMaps AO/Roughness auto-pack to _ORM.png.");
        }
        if (matPicked) {
            if (st.MatAssetBuf[0] == '\0') {
                (void)kite_terrain_set_layer_material_asset(
                    terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer), "", false);
                st.MatLinkSyncEnabled = false;
                st.MatStatusMsg.clear();
                st.MatStatusIsError = false;
            } else if (EndsWithKiteAssetInsensitive(st.MatAssetBuf)) {
                if (ApplyMaterialAssetToLayerInternal(
                        st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer),
                        st.MatAssetBuf, st.MatStatusMsg, st.MatStatusIsError)) {
                    SyncMaterialBuffersFromRuntime(st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer));
                }
            }
        }
        const std::uint32_t activeLayerIdx = static_cast<std::uint32_t>(st.SelectedMatLayer);
        if (panels->TextColored) {
            if (st.MatAssetBuf[0] != '\0') {
                const char* slash = std::strrchr(st.MatAssetBuf, '/');
                const char* bslash = std::strrchr(st.MatAssetBuf, '\\');
                const char* base = (slash && bslash) ? (slash > bslash ? slash + 1 : bslash + 1)
                                   : (slash ? slash + 1 : (bslash ? bslash + 1 : st.MatAssetBuf));
                char badge[600]{};
                std::snprintf(badge, sizeof(badge), "%s: %s",
                              st.MatLinkSyncEnabled ? "Linked" : "Local Override", base);
                panels->TextColored(
                    panels->User, owner,
                    st.MatLinkSyncEnabled ? Kite::SDK::EditorPanelTone::Accent : Kite::SDK::EditorPanelTone::Warning,
                    badge);
            } else {
                panels->TextColored(panels->User, owner, Kite::SDK::EditorPanelTone::Muted, "Local Override (unlinked)");
            }
        }
        if (st.MatAssetBuf[0] != '\0' && panels->Button) {
            if (panels->BeginDisabled) panels->BeginDisabled(panels->User, owner, panels->SelectAsset == nullptr);
            if (panels->Button(panels->User, owner, "Open Material Asset")) {
                if (panels->SelectAsset &&
                    panels->SelectAsset(panels->User, owner, st.MatAssetBuf) != Kite::SDK::EditorPanelStatus::Ok) {
                    st.MatStatusMsg = "Could not locate Material asset in project browser";
                    st.MatStatusIsError = true;
                }
            }
            if (panels->EndDisabled) panels->EndDisabled(panels->User, owner);
            if (panels->SameLine) panels->SameLine(panels->User, owner, 6.0f);
            if (panels->Button(panels->User, owner, "Sync Now")) {
                std::string syncStatus;
                bool syncErr = false;
                if (ApplyMaterialAssetToLayerInternal(
                        st, terrainComp, activeLayerIdx, st.MatAssetBuf, syncStatus, syncErr)) {
                    SyncMaterialBuffersFromRuntime(st, terrainComp, activeLayerIdx);
                    st.MatStatusMsg = syncStatus.empty() ? "Synced linked Material asset into layer" : syncStatus;
                    st.MatStatusIsError = syncErr;
                } else {
                    st.MatStatusMsg = syncStatus.empty() ? "Failed syncing linked Material asset" : syncStatus;
                    st.MatStatusIsError = true;
                }
            }
            if (st.MatLinkSyncEnabled) {
                if (panels->SameLine) panels->SameLine(panels->User, owner, 6.0f);
                if (panels->Button(panels->User, owner, "Override Locally")) {
                    if (kite_terrain_set_layer_material_asset(terrainComp, activeLayerIdx, st.MatAssetBuf, false)) {
                        st.MatLinkSyncEnabled = false;
                        st.MatStatusMsg = "Switched layer to Local Override";
                        st.MatStatusIsError = false;
                    }
                }
            }
        }
        if (!st.MatStatusMsg.empty() && panels->TextColored) {
            const auto tone = st.MatStatusIsError
                ? Kite::SDK::EditorPanelTone::Error
                : Kite::SDK::EditorPanelTone::Success;
            panels->TextColored(panels->User, owner, tone, st.MatStatusMsg.c_str());
        }
    }

    bool changed = false;
    bool appliedMaterialViaAlbedoDrop = false;
    if (panels->InputText) {
        changed |= panels->InputText(panels->User, owner, "Layer Name", st.MatNameBuf, sizeof(st.MatNameBuf));
        changed |= panels->InputText(panels->User, owner, "SurfaceTag", st.MatTagBuf, sizeof(st.MatTagBuf));
    }
    if (panels->ColorEdit4) {
        changed |= panels->ColorEdit4(panels->User, owner, "Fallback Albedo", st.MatColorRgba4);
    }
    if (panels->AssetDropPicker) {
        const bool albChanged = panels->AssetDropPicker(
            panels->User, owner, "Albedo Tex", st.MatAlbedoBuf, sizeof(st.MatAlbedoBuf), ".png;.jpg;.tga;.kitetex;.kiteasset");
        if (albChanged && EndsWithKiteAssetInsensitive(st.MatAlbedoBuf)) {
            CopyCStringTrunc(st.MatAssetBuf, sizeof(st.MatAssetBuf), st.MatAlbedoBuf);
            if (ApplyMaterialAssetToLayerInternal(
                    st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer),
                    st.MatAssetBuf, st.MatStatusMsg, st.MatStatusIsError)) {
                SyncMaterialBuffersFromRuntime(st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer));
            } else {
                // Restore previous texture buffer on invalid/non-material drop instead of storing .kiteasset as Albedo.
                SyncMaterialBuffersFromRuntime(st, terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer));
            }
            appliedMaterialViaAlbedoDrop = true;
        } else {
            changed |= albChanged;
        }
        changed |= panels->AssetDropPicker(panels->User, owner, "Normal Tex", st.MatNormalBuf, sizeof(st.MatNormalBuf), ".png;.jpg;.tga;.kitetex");
        changed |= panels->AssetDropPicker(panels->User, owner, "ORM Tex", st.MatOrmBuf, sizeof(st.MatOrmBuf), ".png;.jpg;.tga;.kitetex");
    }
    if (panels->DragFloat) {
        changed |= panels->DragFloat(panels->User, owner, "Tiling Scale", &st.MatTiling, 0.01f);
        changed |= panels->DragFloat(panels->User, owner, "Roughness Scale", &st.MatRoughness, 0.02f);
        changed |= panels->DragFloat(panels->User, owner, "Metallic Scale", &st.MatMetallic, 0.02f);
    }
    if (changed && !appliedMaterialViaAlbedoDrop) {
        if (st.MatLinkSyncEnabled) {
            (void)kite_terrain_set_layer_material_asset(
                terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer), st.MatAssetBuf, false);
            st.MatLinkSyncEnabled = false;
        }
        (void)kite_terrain_set_layer_material(
            terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer),
            st.MatNameBuf, st.MatTagBuf, st.MatAlbedoBuf, st.MatNormalBuf, st.MatOrmBuf,
            st.MatColorRgba4, st.MatTiling, st.MatRoughness, st.MatMetallic);
    }

    bool rulesChanged = false;
    if (panels->DragFloat) {
        rulesChanged |= panels->DragFloat(panels->User, owner, "Slope Min (deg)", &st.MatSlopeMin, 0.5f);
        rulesChanged |= panels->DragFloat(panels->User, owner, "Slope Max (deg)", &st.MatSlopeMax, 0.5f);
        rulesChanged |= panels->DragFloat(panels->User, owner, "Height Min (m)", &st.MatHeightMin, 0.5f);
        rulesChanged |= panels->DragFloat(panels->User, owner, "Height Max (m)", &st.MatHeightMax, 0.5f);
    }
    if (rulesChanged) {
        (void)kite_terrain_set_layer_rules(
            terrainComp, static_cast<std::uint32_t>(st.SelectedMatLayer),
            st.MatSlopeMin, st.MatSlopeMax, st.MatHeightMin, st.MatHeightMax);
    }
    if (panels->Button && panels->Button(panels->User, owner, "Apply Auto-Splat Rules")) {
        KiteTerrainEditor::TerrainStrokeDelta delta{};
        delta.SceneId = sceneId;
        delta.EntityId = entityId;
        if (KiteTerrainEditor::TerrainAutoSplat::GenerateFromHeightAndSlope(terrainComp, delta)) {
            PushDeltaUndo(sceneId, entityId, "Terrain Auto-Splat", std::move(delta));
        }
    }
}

void DrawTerrainIoAndErosionSection(const Kite::SDK::EditorPanelService* panels,
                                    std::uint64_t owner,
                                    std::uint64_t sceneId,
                                    std::uint64_t entityId,
                                    void* terrainComp) {
    if (!panels || owner == 0ull || !terrainComp) return;
    auto& st = EdState();

    if (panels->SectionHeader && panels->SectionHeader(panels->User, owner, "Heightmap & Splatmap I/O", false)) {
        if (panels->InputText) {
            (void)panels->InputText(panels->User, owner, "Heightmap Path", st.HeightmapPathBuf, sizeof(st.HeightmapPathBuf));
        }
        if (panels->DragFloat) {
            (void)panels->DragFloat(panels->User, owner, "H Min (m)", &st.HeightmapMin, 0.5f);
            (void)panels->DragFloat(panels->User, owner, "H Max (m)", &st.HeightmapMax, 0.5f);
        }
        if (panels->Button && panels->Button(panels->User, owner, "Import PNG16 Heightmap")) {
            (void)kite_terrain_import_heightmap_png16(terrainComp, st.HeightmapPathBuf, st.HeightmapMin, st.HeightmapMax);
        }
        if (panels->SameLine) panels->SameLine(panels->User, owner, 6.0f);
        if (panels->Button && panels->Button(panels->User, owner, "Export PNG16 Heightmap")) {
            (void)kite_terrain_export_heightmap_png16(terrainComp, st.HeightmapPathBuf);
        }
        if (panels->DragInt) {
            (void)panels->DragInt(panels->User, owner, "RAW Width", &st.RawWidth, 1.0f, 2, 4097);
            (void)panels->DragInt(panels->User, owner, "RAW Depth", &st.RawDepth, 1.0f, 2, 4097);
        }
        if (panels->Checkbox) {
            (void)panels->Checkbox(panels->User, owner, "RAW16 Big Endian", &st.RawBigEndian);
        }
        if (panels->Button && panels->Button(panels->User, owner, "Import RAW16")) {
            (void)kite_terrain_import_heightmap_raw16(
                terrainComp, st.HeightmapPathBuf, static_cast<std::uint32_t>(st.RawWidth),
                static_cast<std::uint32_t>(st.RawDepth), st.RawBigEndian != 0u, st.HeightmapMin, st.HeightmapMax);
        }
        if (panels->SameLine) panels->SameLine(panels->User, owner, 6.0f);
        if (panels->Button && panels->Button(panels->User, owner, "Export RAW16")) {
            (void)kite_terrain_export_heightmap_raw16(terrainComp, st.HeightmapPathBuf, st.RawBigEndian != 0u);
        }
        if (panels->InputText) {
            (void)panels->InputText(panels->User, owner, "Splatmap Path", st.SplatmapPathBuf, sizeof(st.SplatmapPathBuf));
        }
        if (panels->DragInt) {
            (void)panels->DragInt(panels->User, owner, "Splat W", &st.SplatWidth, 1.0f, 8, 4096);
            (void)panels->DragInt(panels->User, owner, "Splat H", &st.SplatHeight, 1.0f, 8, 4096);
        }
        if (panels->Checkbox) {
            (void)panels->Checkbox(panels->User, owner, "Splat Bank 1 (Layers 4-7)", &st.SplatSecondBank);
        }
        if (panels->Button && panels->Button(panels->User, owner, "Import Splat RGBA8")) {
            (void)kite_terrain_import_splatmap_rgba8(
                terrainComp, st.SplatmapPathBuf, static_cast<std::uint32_t>(st.SplatWidth),
                static_cast<std::uint32_t>(st.SplatHeight), st.SplatSecondBank != 0u);
        }
        if (panels->SameLine) panels->SameLine(panels->User, owner, 6.0f);
        if (panels->Button && panels->Button(panels->User, owner, "Export Splat RGBA8")) {
            (void)kite_terrain_export_splatmap_rgba8(
                terrainComp, st.SplatmapPathBuf, st.SplatSecondBank != 0u, nullptr, nullptr);
        }
    }

    if (panels->SectionHeader && panels->SectionHeader(panels->User, owner, "Hydraulic / Thermal Erosion", false)) {
        if (panels->DragInt) {
            (void)panels->DragInt(panels->User, owner, "Erosion Seed", &st.ErosionSeed, 1.0f, 1, 999999);
            (void)panels->DragInt(panels->User, owner, "Droplets", &st.ErosionDroplets, 100.0f, 500, 200000);
            (void)panels->DragInt(panels->User, owner, "Thermal Iters", &st.ErosionThermalIters, 1.0f, 0, 128);
        }
        if (panels->DragFloat) {
            (void)panels->DragFloat(panels->User, owner, "Talus Angle (deg)", &st.ErosionTalusDeg, 0.5f);
        }
        if (panels->Button && panels->Button(panels->User, owner, "Run Hydraulic/Thermal Erosion")) {
            (void)kite_terrain_run_erosion_async(
                terrainComp, static_cast<std::uint32_t>(std::max(1, st.ErosionSeed)),
                static_cast<std::uint32_t>(std::max(100, st.ErosionDroplets)),
                static_cast<std::uint32_t>(std::max(0, st.ErosionThermalIters)),
                std::clamp(st.ErosionTalusDeg, 5.0f, 80.0f));
        }
        (void)KiteTerrainEditor::TerrainLayerPanel::FlushPendingErosionUndo(
            st.Runtime, st.ViewportTools, owner, {sceneId, entityId}, terrainComp);
    }
}

} // namespace KiteTerrainEditor::detail

KITE_PLUGIN_EXPORT bool kite_terrain_editor_apply_layer_material_asset(std::uint64_t sceneId,
                                                                       std::uint64_t entityId,
                                                                       std::uint32_t layerIdx,
                                                                       const char* materialAssetPath) noexcept {
    try {
        auto& st = KiteTerrainEditor::detail::EdState();
        void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
        if (!comp) return false;
        std::string status;
        bool isError = false;
        const bool ok = KiteTerrainEditor::detail::ApplyMaterialAssetToLayerInternal(
            st, comp, layerIdx, materialAssetPath, status, isError);
        if (ok && st.LoadedMatComp == comp && st.LoadedMatLayer == static_cast<std::int32_t>(layerIdx)) {
            KiteTerrainEditor::detail::CopyCStringTrunc(
                st.MatAssetBuf, sizeof(st.MatAssetBuf), materialAssetPath ? materialAssetPath : "");
            st.MatStatusMsg = std::move(status);
            st.MatStatusIsError = isError;
            KiteTerrainEditor::detail::SyncMaterialBuffersFromRuntime(st, comp, layerIdx);
        }
        return ok;
    } catch (...) {
        return false;
    }
}
