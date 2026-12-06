#include "TerrainEditorInternal.hpp"
#include <algorithm>
#include <cstdint>

namespace KiteTerrainEditor::detail {

void DrawTerrainCreationWizardPopover(const Kite::SDK::EditorPanelService* panels,
                                      std::uint64_t owner,
                                      std::uint64_t,
                                      void* terrainComp) {
    if (!panels || owner == 0ull || !terrainComp) return;
    auto& st = EdState();

    if (panels->TextColored) {
        panels->TextColored(panels->User, owner, Kite::SDK::EditorPanelTone::Accent, "Terrain Creation Wizard");
    }
    if (panels->Separator) panels->Separator(panels->User, owner);

    static constexpr const char* kPresets[] = {
        "129 x 129", "257 x 257", "513 x 513", "1025 x 1025", "2049 x 2049", "4097 x 4097"
    };
    static constexpr std::uint32_t kPresetSides[6]{129u, 257u, 513u, 1025u, 2049u, 4097u};
    static constexpr const char* kChunkOpts[] = {"33 (32 quads)", "65 (64 quads)"};
    static constexpr std::uint32_t kChunkVals[2]{33u, 65u};
    static constexpr const char* kSplatOpts[] = {"32 px/chunk", "64 px/chunk", "128 px/chunk"};
    static constexpr std::uint32_t kSplatVals[3]{32u, 64u, 128u};

    if (panels->Combo) {
        (void)panels->Combo(panels->User, owner, "Resolution Preset", &st.WizardPresetIdx, kPresets, 6u);
        (void)panels->Combo(panels->User, owner, "Chunk Size", &st.WizardChunkIdx, kChunkOpts, 2u);
        (void)panels->Combo(panels->User, owner, "Splat Res", &st.WizardSplatIdx, kSplatOpts, 3u);
    }
    if (panels->DragFloat) {
        (void)panels->DragFloat(panels->User, owner, "Wizard Spacing (m)", &st.WizardSpacing, 0.1f);
        (void)panels->DragFloat(panels->User, owner, "Wizard Elevation (m)", &st.WizardElevation, 0.5f);
    }
    if (panels->Checkbox) {
        (void)panels->Checkbox(panels->User, owner, "Enable Multi-Tile Streaming", &st.WizardEnableStreaming);
        (void)panels->Checkbox(panels->User, owner, "Procedural Infinite Generator", &st.WizardProcedural);
    }
    if (st.WizardProcedural != 0u) {
        if (panels->DragInt) {
            (void)panels->DragInt(panels->User, owner, "Procedural Seed", &st.WizardSeed, 1.0f, 1, 9999999);
        }
        if (panels->DragFloat) {
            (void)panels->DragFloat(panels->User, owner, "Noise Amplitude (m)", &st.WizardAmplitude, 1.0f);
            (void)panels->DragFloat(panels->User, owner, "Noise Frequency", &st.WizardFrequency, 0.0002f);
        }
    }

    if (panels->Separator) panels->Separator(panels->User, owner);
    if (panels->Button && panels->Button(panels->User, owner, "Rebuild / Apply Grid")) {
        const std::uint32_t side = kPresetSides[static_cast<std::size_t>(std::clamp(st.WizardPresetIdx, 0, 5))];
        const std::uint32_t cSize = kChunkVals[static_cast<std::size_t>(std::clamp(st.WizardChunkIdx, 0, 1))];
        const std::uint32_t sRes = kSplatVals[static_cast<std::size_t>(std::clamp(st.WizardSplatIdx, 0, 2))];
        (void)kite_terrain_recreate_grid(
            terrainComp, side, side, cSize, sRes,
            std::max(0.1f, st.WizardSpacing), st.WizardElevation,
            st.WizardEnableStreaming != 0u, st.WizardProcedural != 0u,
            static_cast<std::uint64_t>(std::max(1, st.WizardSeed)),
            st.WizardAmplitude, st.WizardFrequency);
    }
}

} // namespace KiteTerrainEditor::detail

KITE_PLUGIN_EXPORT bool kite_terrain_editor_recreate_grid(std::uint64_t sceneId,
                                                         std::uint64_t entityId,
                                                         std::uint32_t width,
                                                         std::uint32_t depth,
                                                         std::uint32_t chunkSize,
                                                         std::uint32_t splatRes,
                                                         float spacing,
                                                         float elevation,
                                                         bool enableStreaming,
                                                         bool proceduralEnabled,
                                                         std::uint64_t seed,
                                                         float amplitude,
                                                         float frequency) noexcept {
    void* comp = KiteTerrainEditor::detail::LookupTerrainComp(sceneId, entityId);
    if (!comp) return false;
    return kite_terrain_recreate_grid(
        comp, width, depth, chunkSize, splatRes, spacing, elevation,
        enableStreaming, proceduralEnabled, seed, amplitude, frequency);
}
