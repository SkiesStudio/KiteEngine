#pragma once

#include <imgui.h>

/**
 * @file EditorIcons.hpp
 * @brief Verified UTF-8 icon glyph macros for bundled vector icon fonts
 *        (`Engine/Resources/Fonts/lucide.ttf` and `codicon.ttf`).
 *
 * All codepoints are verified directly against each .ttf cmap table:
 *  - Lucide range:  0xE038..0xE887 (non-PUA excluded via kLucideExcludeRanges)
 *  - Codicon range: 0xEA60..0xECE7 (non-PUA excluded via kCodiconExcludeRanges)
 */

namespace Axle::EditorIcons {
    inline constexpr ImWchar kLucideRangeMin  = 0xE038;
    inline constexpr ImWchar kLucideRangeMax  = 0xE887;
    inline constexpr ImWchar kCodiconRangeMin = 0xEA60;
    inline constexpr ImWchar kCodiconRangeMax = 0xECE7;

    // Prevent bundled icon fonts from intercepting ASCII/punctuation/Unicode text glyphs
    inline constexpr ImWchar kLucideExcludeRanges[]  = { 0x0001, 0xDFFF, 0 };
    inline constexpr ImWchar kCodiconExcludeRanges[] = { 0x0001, 0xE9FF, 0 };
} // namespace Axle::EditorIcons

// --- Common Toolbar & File Actions ---
#define AXLE_ICON_SAVE              "\xEE\x85\x8D" // Lucide save (U+E14D)
#define AXLE_ICON_SAVE_ALL          "\xEE\x90\x8F" // Lucide save-all (U+E40F)
#define AXLE_ICON_PLUS              "\xEE\x84\xBD" // Lucide plus (U+E13D)
#define AXLE_ICON_CIRCLE_PLUS       "\xEE\x82\x81" // Lucide circle-plus (U+E081)
#define AXLE_ICON_SQUARE_PLUS       "\xEE\x85\xB3" // Lucide square-plus (U+E173)
#define AXLE_ICON_HAMMER            "\xEE\x83\xAC" // Lucide hammer (U+E0EC)
#define AXLE_ICON_WRENCH            "\xEE\x86\xB1" // Lucide wrench (U+E1B1)
#define AXLE_ICON_UNDO              "\xEE\x8A\xA1" // Lucide undo-2 (U+E2A1)
#define AXLE_ICON_REDO              "\xEE\x8A\xA0" // Lucide redo-2 (U+E2A0)
#define AXLE_ICON_REFRESH           "\xEE\x85\x85" // Lucide refresh-cw (U+E145)
#define AXLE_ICON_TRASH             "\xEE\x86\x8E" // Lucide trash-2 (U+E18E)
#define AXLE_ICON_COPY              "\xEE\x82\x9E" // Lucide copy (U+E09E)
#define AXLE_ICON_CLIPBOARD         "\xEE\x82\x85" // Lucide clipboard (U+E085)

// --- Play / Transport ---
#define AXLE_ICON_PLAY              "\xEE\x84\xBC" // Lucide play (U+E13C)
#define AXLE_ICON_PAUSE             "\xEE\x84\xAE" // Lucide pause (U+E12E)
#define AXLE_ICON_STOP              "\xEE\x85\xA7" // Lucide square (U+E167)
#define AXLE_ICON_STEP_FORWARD      "\xEE\x8F\xAA" // Lucide step-forward (U+E3EA)
#define AXLE_ICON_SKIP_FORWARD      "\xEE\x85\xA0" // Lucide skip-forward (U+E160)

// --- Viewport Gizmos & Camera / HUD ---
#define AXLE_ICON_SELECT            "\xEE\x84\x9F" // Lucide mouse-pointer (U+E11F)
#define AXLE_ICON_POINTER_CLICK     "\xEE\x87\x83" // Lucide mouse-pointer-2 (U+E1C3)
#define AXLE_ICON_MOVE              "\xEE\x84\xA1" // Lucide move (U+E121)
#define AXLE_ICON_ROTATE            "\xEE\x85\x89" // Lucide rotate-cw (U+E149)
#define AXLE_ICON_ROTATE_CCW        "\xEE\x85\x88" // Lucide rotate-ccw (U+E148)
#define AXLE_ICON_SCALE             "\xEE\x8B\xAC" // Lucide scaling (U+E2EC)
#define AXLE_ICON_MAXIMIZE          "\xEE\x84\x93" // Lucide maximize-2 (U+E113)
#define AXLE_ICON_RECT_TOOL         "\xEE\x87\x8B" // Lucide square-dashed (U+E1CB)
#define AXLE_ICON_GLOBE             "\xEE\x83\xA8" // Lucide globe (U+E0E8)
#define AXLE_ICON_AXIS_3D           "\xEE\x8B\xBE" // Lucide axis-3d (U+E2FE)
#define AXLE_ICON_BOX               "\xEE\x81\xA1" // Lucide box (U+E061)
#define AXLE_ICON_BOXES             "\xEE\x8B\x90" // Lucide boxes (U+E2D0)
#define AXLE_ICON_MAGNET            "\xEE\x8A\xB5" // Lucide magnet (U+E2B5)
#define AXLE_ICON_GRID              "\xEE\x83\xA9" // Lucide grid (U+E0E9)
#define AXLE_ICON_GRID_2X2          "\xEE\x93\xBF" // Lucide grid-2x2 (U+E4FF)
#define AXLE_ICON_EYE               "\xEE\x82\xBA" // Lucide eye (U+E0BA)
#define AXLE_ICON_EYE_OFF           "\xEE\x82\xBB" // Lucide eye-off (U+E0BB)
#define AXLE_ICON_CAMERA            "\xEE\x81\xA4" // Lucide camera (U+E064)
#define AXLE_ICON_VIDEO             "\xEE\x86\xA5" // Lucide video (U+E1A5)
#define AXLE_ICON_SPARKLES          "\xEE\x90\x92" // Lucide sparkles (U+E412)
#define AXLE_ICON_WAND              "\xEE\x8D\x97" // Lucide wand-2 (U+E357)
#define AXLE_ICON_ORBIT             "\xEE\x8F\xA7" // Lucide orbit (U+E3E7)
#define AXLE_ICON_COMPASS           "\xEE\x82\x9B" // Lucide compass (U+E09B)
#define AXLE_ICON_CROSSHAIR         "\xEE\x82\xAC" // Lucide crosshair (U+E0AC)

// --- Files, Folders & Content Browser ---
#define AXLE_ICON_FOLDER            "\xEE\x83\x97" // Lucide folder (U+E0D7)
#define AXLE_ICON_FOLDER_OPEN       "\xEE\x89\x87" // Lucide folder-open (U+E247)
#define AXLE_ICON_FOLDER_TREE       "\xEE\x8C\xBC" // Lucide folder-tree (U+E33C)
#define AXLE_ICON_FOLDER_PLUS       "\xEE\x83\x99" // Lucide folder-plus (U+E0D9)
#define AXLE_ICON_FILE              "\xEE\x83\x80" // Lucide file (U+E0C0)
#define AXLE_ICON_FILE_CODE         "\xEE\x83\x83" // Lucide file-code (U+E0C3)
#define AXLE_ICON_FILE_TEXT         "\xEE\x83\x8C" // Lucide file-text (U+E0CC)
#define AXLE_ICON_FILE_IMAGE        "\xEE\x8C\x9C" // Lucide file-image (U+E31C)
#define AXLE_ICON_IMAGE             "\xEE\x83\xB6" // Lucide image (U+E0F6)
#define AXLE_ICON_HOME              "\xEE\x83\xB5" // Lucide home (U+E0F5)
#define AXLE_ICON_PANEL_LEFT        "\xEE\x84\xAA" // Lucide panel-left (U+E12A)
#define AXLE_ICON_PANEL_LEFT_CLOSE  "\xEE\x88\x9C" // Lucide panel-left-close (U+E21C)
#define AXLE_ICON_PANEL_LEFT_OPEN   "\xEE\x88\x9D" // Lucide panel-left-open (U+E21D)
#define AXLE_ICON_LAYOUT_GRID       "\xEE\x83\xBF" // Lucide layout-grid (U+E0FF)
#define AXLE_ICON_LIST              "\xEE\x84\x86" // Lucide list (U+E106)
#define AXLE_ICON_COLUMNS           "\xEE\x82\x98" // Lucide columns-2 (U+E098)

// --- Components, Scene Entities & Assets ---
#define AXLE_ICON_SUN               "\xEE\x85\xB8" // Lucide sun (U+E178)
#define AXLE_ICON_LIGHTBULB         "\xEE\x87\x82" // Lucide lightbulb (U+E1C2)
#define AXLE_ICON_AUDIO             "\xEE\x86\xAB" // Lucide volume-2 (U+E1AB)
#define AXLE_ICON_LAYERS            "\xEE\x94\xA9" // Lucide layers (U+E529)
#define AXLE_ICON_PALETTE           "\xEE\x87\x9D" // Lucide palette (U+E1DD)
#define AXLE_ICON_SLIDERS           "\xEE\x8A\x9A" // Lucide sliders-horizontal (U+E29A)
#define AXLE_ICON_SETTINGS          "\xEE\x85\x94" // Lucide settings (U+E154)
#define AXLE_ICON_COG               "\xEE\x8C\x8B" // Lucide cog (U+E30B)
#define AXLE_ICON_CUBOID            "\xEE\x94\xA4" // Lucide cuboid (U+E524)
#define AXLE_ICON_CYLINDER          "\xEE\x94\xA5" // Lucide cylinder (U+E525)
#define AXLE_ICON_SHAPES            "\xEE\x92\xB3" // Lucide shapes (U+E4B3)
#define AXLE_ICON_COMPONENT         "\xEE\x8A\xAD" // Lucide component (U+E2AD)
#define AXLE_ICON_FLAME             "\xEE\x83\x92" // Lucide flame (U+E0D2)
#define AXLE_ICON_WIND              "\xEE\x86\xB0" // Lucide wind (U+E1B0)
#define AXLE_ICON_ZAP               "\xEE\x86\xB4" // Lucide zap (U+E1B4)
#define AXLE_ICON_PACKAGE           "\xEE\x84\xA9" // Lucide package (U+E129)
#define AXLE_ICON_PLUG              "\xEE\x8D\xBF" // Lucide plug (U+E37F)
#define AXLE_ICON_PUZZLE            "\xEE\x8A\x9C" // Lucide puzzle (U+E29C)
#define AXLE_ICON_FILM              "\xEE\x83\x90" // Lucide film (U+E0D0)
#define AXLE_ICON_CLAPPERBOARD      "\xEE\x8A\x9B" // Lucide clapperboard (U+E29B)
#define AXLE_ICON_MUSIC             "\xEE\x84\xA2" // Lucide music (U+E122)
#define AXLE_ICON_GAMEPAD           "\xEE\x83\x9F" // Lucide gamepad-2 (U+E0DF)

// --- Navigation, Search & Chrome ---
#define AXLE_ICON_SEARCH            "\xEE\x85\x91" // Lucide search (U+E151)
#define AXLE_ICON_CLOSE             "\xEE\x86\xB2" // Lucide x (U+E1B2)
#define AXLE_ICON_CHEVRON_DOWN      "\xEE\x81\xAD" // Lucide chevron-down (U+E06D)
#define AXLE_ICON_CHEVRON_RIGHT     "\xEE\x81\xAF" // Lucide chevron-right (U+E06F)
#define AXLE_ICON_CHEVRON_LEFT      "\xEE\x81\xAE" // Lucide chevron-left (U+E06E)
#define AXLE_ICON_CHEVRON_UP        "\xEE\x81\xB0" // Lucide chevron-up (U+E070)
#define AXLE_ICON_CHEVRONS_UP_DOWN  "\xEE\x88\x91" // Lucide chevrons-up-down (U+E211)
#define AXLE_ICON_ARROW_LEFT        "\xEE\x81\x88" // Lucide arrow-left (U+E048)
#define AXLE_ICON_ARROW_RIGHT       "\xEE\x81\x89" // Lucide arrow-right (U+E049)
#define AXLE_ICON_ARROW_UP          "\xEE\x81\x8A" // Lucide arrow-up (U+E04A)
#define AXLE_ICON_MORE_H            "\xEE\x82\xB6" // Lucide ellipsis (U+E0B6)
#define AXLE_ICON_MORE_V            "\xEE\x82\xB7" // Lucide ellipsis-vertical (U+E0B7)
#define AXLE_ICON_CHECK             "\xEE\x81\xAC" // Lucide check (U+E06C)
#define AXLE_ICON_CIRCLE_CHECK      "\xEE\x88\xA6" // Lucide circle-check (U+E226)
#define AXLE_ICON_LOCK              "\xEE\x84\x8B" // Lucide lock (U+E10B)
#define AXLE_ICON_UNLOCK            "\xEE\x84\x8C" // Lucide unlock (U+E10C)
#define AXLE_ICON_PIN               "\xEE\x89\x99" // Lucide pin (U+E259)
#define AXLE_ICON_ZOOM_IN           "\xEE\x86\xB6" // Lucide zoom-in (U+E1B6)
#define AXLE_ICON_ZOOM_OUT          "\xEE\x86\xB7" // Lucide zoom-out (U+E1B7)
#define AXLE_ICON_FILTER            "\xEE\x91\xA0" // Lucide list-filter (U+E460)
#define AXLE_ICON_TAG               "\xEE\x85\xBF" // Lucide tag (U+E17F)
#define AXLE_ICON_TAGS              "\xEE\x8D\x9C" // Lucide tags (U+E35C)
#define AXLE_ICON_TYPE              "\xEE\x86\x98" // Lucide type (U+E198)
#define AXLE_ICON_HASH              "\xEE\x83\xAF" // Lucide hash (U+E0EF)

// --- Diagnostics, Code, Studios & System ---
#define AXLE_ICON_INFO              "\xEE\x83\xB9" // Lucide info (U+E0F9)
#define AXLE_ICON_WARNING           "\xEE\x86\x93" // Lucide triangle-alert (U+E193)
#define AXLE_ICON_ERROR_CIRCLE      "\xEE\x81\xB7" // Lucide circle-alert (U+E077)
#define AXLE_ICON_ERROR             "\xEE\x84\xA8" // Lucide octagon-x (U+E128)
#define AXLE_ICON_SHIELD_ALERT      "\xEE\x87\xBE" // Lucide shield-alert (U+E1FE)
#define AXLE_ICON_BUG               "\xEE\x88\x8C" // Lucide bug (U+E20C)
#define AXLE_ICON_TERMINAL          "\xEE\x86\x81" // Lucide terminal (U+E181)
#define AXLE_ICON_CODE              "\xEE\x88\x86" // Lucide code-2 (U+E206)
#define AXLE_ICON_BRACES            "\xEE\x8D\xAA" // Lucide braces (U+E36A)
#define AXLE_ICON_CPU               "\xEE\x82\xA9" // Lucide cpu (U+E0A9)
#define AXLE_ICON_GAUGE             "\xEE\x86\xBF" // Lucide gauge (U+E1BF)
#define AXLE_ICON_ACTIVITY          "\xEE\x80\xB8" // Lucide activity (U+E038)
#define AXLE_ICON_NETWORK           "\xEE\x84\xA5" // Lucide network (U+E125)
#define AXLE_ICON_DATABASE          "\xEE\x82\xAD" // Lucide database (U+E0AD)

// --- Codicon Technical / IDE Glyphs ---
#define AXLE_ICON_CODICON_PROPERTY  "\xEE\xAD\xA5" // Codicon symbol-property (U+EB65)
#define AXLE_ICON_CODICON_FIELD     "\xEE\xAD\x9F" // Codicon symbol-field (U+EB5F)
#define AXLE_ICON_CODICON_EVENT     "\xEE\xAA\x86" // Codicon symbol-event (U+EA86)
#define AXLE_ICON_CODICON_METHOD    "\xEE\xAA\x8C" // Codicon symbol-method (U+EA8C)
#define AXLE_ICON_CODICON_CLASS     "\xEE\xAD\x9B" // Codicon symbol-class (U+EB5B)
#define AXLE_ICON_CODICON_STRUCT    "\xEE\xAA\x91" // Codicon symbol-struct (U+EA91)
#define AXLE_ICON_CODICON_ENUM      "\xEE\xAA\x95" // Codicon symbol-enum (U+EA95)
#define AXLE_ICON_CODICON_COLOR     "\xEE\xAD\x9C" // Codicon symbol-color (U+EB5C)
#define AXLE_ICON_CODICON_WARNING   "\xEE\xA9\xAC" // Codicon warning (U+EA6C)
#define AXLE_ICON_CODICON_ERROR     "\xEE\xAA\x87" // Codicon error (U+EA87)
#define AXLE_ICON_CODICON_INFO      "\xEE\xA9\xB4" // Codicon info (U+EA74)
#define AXLE_ICON_CODICON_EXT       "\xEE\xAB\xA6" // Codicon extensions (U+EAE6)
#define AXLE_ICON_CODICON_GEAR      "\xEE\xAB\xB8" // Codicon gear (U+EAF8)
#define AXLE_ICON_CODICON_TOOLS     "\xEE\xAD\xAD" // Codicon tools (U+EB6D)
#define AXLE_ICON_CODICON_DEBUG     "\xEE\xAB\x98" // Codicon debug (U+EAD8)
#define AXLE_ICON_CODICON_LAYERS    "\xEE\xAF\x92" // Codicon layers (U+EBD2)
#define AXLE_ICON_CODICON_COLLAPSE  "\xEE\xAB\x85" // Codicon collapse-all (U+EAC5)
#define AXLE_ICON_CODICON_EXPAND    "\xEE\xAE\x95" // Codicon expand-all (U+EB95)
#define AXLE_ICON_CODICON_CLEAR     "\xEE\xAA\xBF" // Codicon clear-all (U+EABF)
#define AXLE_ICON_CODICON_TREE      "\xEE\xAE\x86" // Codicon list-tree (U+EB86)
#define AXLE_ICON_CODICON_PREVIEW   "\xEE\xAC\xAF" // Codicon preview (U+EB2F)
#define AXLE_ICON_CODICON_OUTPUT    "\xEE\xAE\x9D" // Codicon output (U+EB9D)
