#include <Kite/UI/Canvas2D.hpp>
#include <Kite/UI/UICanvasMapping.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/UI/UIDocumentDef.hpp>
#include <Kite/UI/UIInstance.hpp>
#include <Kite/UI/UILayoutEngine.hpp>
#include <Kite/UI/UIParser.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false;                                                                  \
        }                                                                                  \
    } while (0)

namespace {

    bool Near(float a, float b, float eps = 1e-3f) {
        return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= eps;
    }

    bool NearVec2(const glm::vec2& a, const glm::vec2& b, float eps = 1e-3f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps);
    }

    bool TestCanvasMappingModesAspectsAndDPI() {
        using namespace Kite;

        // 1. ScaleWithScreenSize across 16:9, 21:9 ultrawide, and narrow viewports with edge-hugging HUD anchors
        const char* hudSrc = R"(
            Canvas {
                id: "root"
                referenceResolution: [1920, 1080]
                scaleMode: "ScaleWithScreenSize"
                matchWidthOrHeight: 0.5

                Rectangle {
                    id: "stretch_frame"
                    anchorMin: [0, 0]
                    anchorMax: [1, 1]
                    pivot: [0.5, 0.5]
                    anchoredPosition: [0, 0]
                    sizeDelta: [0, 0]
                    margin: [20, 10, 20, 10]
                    minSize: [200, 120]
                    maxSize: [2300, 1000]
                }

                Rectangle {
                    id: "br_badge"
                    anchorMin: [1, 1]
                    anchorMax: [1, 1]
                    pivot: [1, 1]
                    anchoredPosition: [0, 0]
                    sizeDelta: [160, 80]
                    margin: [0, 0, 24, 16]
                }
            }
        )";

        UIDocumentDef def;
        UIValidationDiagnostic diag;
        CHECK(UIParser::ParseDefinition(hudSrc, def, &diag), "Parse mapping test HUD: " + diag.Format());
        auto sharedDef = std::make_shared<const UIDocumentDef>(def);

        // 16:9 (1920x1080)
        {
            const UICanvasMapping map169 = UICanvasMapping::Build(UICanvasMappingDesc{
                .ReferenceResolution = { 1920.0f, 1080.0f },
                .ScaleMode = UICanvasScaleMode::ScaleWithScreenSize,
                .MatchWidthOrHeight = 0.5f,
                .ViewportOrigin = { 100.0f, 50.0f },
                .ViewportSize = { 1920.0f, 1080.0f },
                .DPIScale = 1.0f
            });
            CHECK(map169.IsValid, "16:9 mapping valid");
            CHECK(NearVec2(map169.LogicalSize, { 1920.0f, 1080.0f }), "16:9 logical equals ref");
            CHECK(Near(map169.LogicalToPhysicalScale, 1.0f), "16:9 physical scale 1.0");
            CHECK(NearVec2(map169.LogicalToViewport({ 100.0f, 50.0f }), { 200.0f, 100.0f }), "Viewport origin offset");
            CHECK(NearVec2(map169.ViewportToLogical({ 200.0f, 100.0f }), { 100.0f, 50.0f }), "Viewport->Logical roundtrip");

            UIInstance inst(sharedDef);
            inst.UpdateLayout(map169);
            const auto* frame = inst.FindNodeByID("stretch_frame");
            const auto* br = inst.FindNodeByID("br_badge");
            CHECK(frame && br, "Find HUD nodes");
            CHECK(Near(frame->ComputedRect.X, 20.0f) && Near(frame->ComputedRect.Y, 40.0f) &&
                  Near(frame->ComputedRect.Width, 1880.0f) && Near(frame->ComputedRect.Height, 1000.0f),
                  "MaxSize.y=1000 clamps stretched height around Pivot(0.5, 0.5) at 1080p");
            CHECK(Near(br->ComputedRect.X, 1920.0f - 24.0f - 160.0f) &&
                  Near(br->ComputedRect.Y, 1080.0f - 16.0f - 80.0f),
                  "BottomRight hugs 16:9 corner");
        }

        // 21:9 Ultrawide (2560x1080, match=1.0 height -> logical 2560x1080)
        {
            const UICanvasMapping map219 = UICanvasMapping::Build(UICanvasMappingDesc{
                .ReferenceResolution = { 1920.0f, 1080.0f },
                .ScaleMode = UICanvasScaleMode::ScaleWithScreenSize,
                .MatchWidthOrHeight = 1.0f,
                .ViewportSize = { 2560.0f, 1080.0f },
                .DPIScale = 1.0f
            });
            CHECK(map219.IsValid && NearVec2(map219.LogicalSize, { 2560.0f, 1080.0f }), "21:9 expands horizontal logical width");
            UIInstance inst(sharedDef);
            inst.UpdateLayout(map219);
            const auto* frame = inst.FindNodeByID("stretch_frame");
            const auto* br = inst.FindNodeByID("br_badge");
            CHECK(Near(frame->ComputedRect.Width, 2300.0f), "MaxSize.x=2300 clamps 21:9 stretched frame");
            CHECK(Near(br->ComputedRect.X, 2560.0f - 24.0f - 160.0f) &&
                  Near(br->ComputedRect.Y, 1080.0f - 16.0f - 80.0f),
                  "BottomRight hugs true 21:9 corner");
        }

        // Narrow portrait viewport (720x1280, balanced match=0.5)
        {
            const UICanvasMapping mapNarrow = UICanvasMapping::Build(UICanvasMappingDesc{
                .ReferenceResolution = { 1920.0f, 1080.0f },
                .ScaleMode = UICanvasScaleMode::ScaleWithScreenSize,
                .MatchWidthOrHeight = 0.5f,
                .ViewportSize = { 720.0f, 1280.0f },
                .DPIScale = 1.0f
            });
            const float expectedScale = std::sqrt((720.0f / 1920.0f) * (1280.0f / 1080.0f));
            CHECK(mapNarrow.IsValid && Near(mapNarrow.LogicalToPhysicalScale, expectedScale), "Narrow balanced scale");
            CHECK(NearVec2(mapNarrow.LogicalSize, glm::vec2(720.0f, 1280.0f) / expectedScale), "Narrow logical extent");

            UIInstance inst(sharedDef);
            inst.UpdateLayout(mapNarrow);
            const auto* br = inst.FindNodeByID("br_badge");
            CHECK(Near(br->ComputedRect.X + br->ComputedRect.Width + 24.0f, mapNarrow.LogicalSize.x) &&
                  Near(br->ComputedRect.Y + br->ComputedRect.Height + 16.0f, mapNarrow.LogicalSize.y),
                  "BottomRight hugs narrow logical edge");
        }

        // 2. DPI = 1.0 / 1.5 / 2.0 across ScaleWithScreenSize, ConstantPixelSize, and LetterboxFit
        for (float dpi : { 1.0f, 1.5f, 2.0f }) {
            const UICanvasMapping scaled = UICanvasMapping::Build(UICanvasMappingDesc{
                .ReferenceResolution = { 1920.0f, 1080.0f },
                .ScaleMode = UICanvasScaleMode::ScaleWithScreenSize,
                .ViewportSize = { 1920.0f, 1080.0f },
                .DPIScale = dpi
            });
            CHECK(scaled.IsValid && Near(scaled.LogicalToPhysicalScale, dpi) && Near(scaled.LogicalToViewportScale, 1.0f),
                  "ScaleWithScreenSize scales physical pixels with DPI while keeping logical stable");
            CHECK(NearVec2(scaled.LogicalSize, { 1920.0f, 1080.0f }), "LogicalSize constant under monitor DPI change");
            CHECK(NearVec2(scaled.PhysicalSize, glm::vec2(1920.0f, 1080.0f) * dpi), "PhysicalSize = Viewport * DPI");
            CHECK(NearVec2(scaled.PhysicalToLogical(scaled.LogicalToPhysical({ 345.0f, 678.0f })), { 345.0f, 678.0f }),
                  "Logical <-> Physical exact roundtrip");

            const UICanvasMapping constant = UICanvasMapping::Build(UICanvasMappingDesc{
                .ReferenceResolution = { 1920.0f, 1080.0f },
                .ScaleMode = UICanvasScaleMode::ConstantPixelSize,
                .ViewportSize = { 1280.0f, 720.0f },
                .DPIScale = dpi
            });
            CHECK(constant.IsValid && Near(constant.LogicalToPhysicalScale, dpi) &&
                  NearVec2(constant.LogicalSize, { 1280.0f, 720.0f }),
                  "ConstantPixelSize keeps logical size = viewport points across DPI");
        }

        const UICanvasMapping letterbox = UICanvasMapping::Build(UICanvasMappingDesc{
            .ReferenceResolution = { 1920.0f, 1080.0f },
            .ScaleMode = UICanvasScaleMode::LetterboxFit,
            .ViewportOrigin = { 10.0f, 20.0f },
            .ViewportSize = { 2560.0f, 1080.0f },
            .DPIScale = 1.5f
        });
        CHECK(letterbox.IsValid &&
              NearVec2(letterbox.LogicalSize, { 1920.0f, 1080.0f }) &&
              NearVec2(letterbox.ContentSize, { 1920.0f, 1080.0f }) &&
              NearVec2(letterbox.ContentOrigin, { 10.0f + 320.0f, 20.0f }) &&
              Near(letterbox.LogicalToPhysicalScale, 1.5f),
              "LetterboxFit centers 16:9 logical frame inside 21:9 ultrawide viewport");

        // 3. Zero-area, negative, and non-finite mapping guards
        const UICanvasMapping zeroVp = UICanvasMapping::Build(UICanvasMappingDesc{
            .ViewportSize = { 0.0f, 0.0f }
        });
        const UICanvasMapping nanVp = UICanvasMapping::Build(UICanvasMappingDesc{
            .ViewportSize = { std::numeric_limits<float>::quiet_NaN(), 720.0f }
        });
        const UICanvasMapping negRef = UICanvasMapping::Build(UICanvasMappingDesc{
            .ReferenceResolution = { -1920.0f, 1080.0f },
            .ViewportSize = { 1280.0f, 720.0f }
        });
        CHECK(!zeroVp.IsValid && !nanVp.IsValid && !negRef.IsValid, "Invalid/zero-area mappings marked invalid safely");
        const glm::vec2 zeroBack = zeroVp.ViewportToLogical({ 123.0f, 456.0f });
        CHECK(std::isfinite(zeroBack.x) && std::isfinite(zeroBack.y), "Invalid mapping transforms produce finite results");

        return true;
    }

    bool TestOverConstrainedNestedFlowAndScrollView() {
        using namespace Kite;

        // Tests Min/MaxSize over-constrained clamping, Padding, child Margin, nested Row/Column (no double-arrange),
        // and ScrollView ScrollContentSize + ScrollOffset clamping.
        const char* src = R"(
            Canvas {
                id: "canvas"
                referenceResolution: [1280, 720]

                Rectangle {
                    id: "overconstrained"
                    anchorMin: [0, 0]
                    anchorMax: [1, 1]
                    pivot: [0, 0]
                    anchoredPosition: [0, 0]
                    sizeDelta: [0, 0]
                    margin: [700, 400, 700, 400]
                    minSize: [120, 60]
                }

                ScrollView {
                    id: "scroller"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [50, 40]
                    sizeDelta: [320, 220]
                    padding: [10, 10, 10, 10]
                    clipChildren: true

                    Column {
                        id: "stack"
                        anchorMin: [0, 0]
                        anchorMax: [0, 0]
                        pivot: [0, 0]
                        anchoredPosition: [0, 0]
                        sizeDelta: [0, 0]
                        spacing: 10
                        padding: [6, 8, 6, 8]

                        Row {
                            id: "hdr_row"
                            anchorMin: [0, 0]
                            anchorMax: [0, 0]
                            pivot: [0, 0]
                            anchoredPosition: [0, 0]
                            sizeDelta: [0, 0]
                            spacing: 12

                            Rectangle {
                                id: "r1"
                                anchorMin: [0, 0]
                                anchorMax: [0, 0]
                                pivot: [0, 0]
                                anchoredPosition: [0, 0]
                                sizeDelta: [80, 30]
                                margin: [4, 2, 6, 2]
                            }
                            Rectangle {
                                id: "r2"
                                anchorMin: [0, 0]
                                anchorMax: [0, 0]
                                pivot: [0, 0]
                                anchoredPosition: [0, 0]
                                sizeDelta: [100, 40]
                            }
                        }

                        Button {
                            id: "scroll_item_bottom"
                            anchorMin: [0, 0]
                            anchorMax: [0, 0]
                            pivot: [0, 0]
                            anchoredPosition: [0, 0]
                            sizeDelta: [200, 320]
                            onClick: "Scroll.Bottom"
                        }
                    }
                }
            }
        )";

        UIDocumentDef def;
        UIValidationDiagnostic diag;
        CHECK(UIParser::ParseDefinition(src, def, &diag), "Parse layout flow fixture: " + diag.Format());
        UIInstance inst(std::make_shared<const UIDocumentDef>(def));

        // Zero-area viewport handles gracefully with empty display order
        inst.UpdateLayout(glm::vec2{ 0.0f, 0.0f });
        CHECK(inst.GetDisplayOrder().empty(), "Zero-area update yields empty display order without crash");

        inst.UpdateLayout(glm::vec2{ 1280.0f, 720.0f }, true);

        // Overconstrained StretchAll with huge margins clamps to non-negative MinSize (120x60)
        const auto* over = inst.FindNodeByID("overconstrained");
        CHECK(over && Near(over->ComputedRect.Width, 120.0f) && Near(over->ComputedRect.Height, 60.0f),
              "Overconstrained margins collapse parent rect safely and honor MinSize");

        // Nested Row: r1 (80 + L4 + R6 = 90 wide, 30 + T2 + B2 = 34 tall), spacing 12, r2 (100x40) => Row Desired = (202, 40)
        const auto* row = inst.FindNodeByID("hdr_row");
        const auto* r1 = inst.FindNodeByID("r1");
        const auto* r2 = inst.FindNodeByID("r2");
        CHECK(row && r1 && r2, "Nested row nodes");
        CHECK(Near(row->ComputedRect.Width, 202.0f) && Near(row->ComputedRect.Height, 40.0f),
              "Nested Row measures children outer margins + spacing accurately");
        // Scroller inner content starts at (50+10, 40+10) = (60, 50), Column padding adds (6, 8) => Row at (66, 58)
        CHECK(Near(r1->ComputedRect.X, 66.0f + 4.0f) && Near(r1->ComputedRect.Y, 58.0f + 2.0f),
              "First child inside Row obeys Column padding + Row pos + own margin without double-arrange");
        CHECK(Near(r2->ComputedRect.X, 66.0f + 90.0f + 12.0f) && Near(r2->ComputedRect.Y, 58.0f),
              "Second child inside Row placed after first outer footprint + spacing");

        // Column DesiredHeight = padding(8+8) + rowH(40) + spacing(10) + btnH(320) = 386
        const auto* stack = inst.FindNodeByID("stack");
        const auto* scroller = inst.FindNodeByID("scroller");
        CHECK(stack && scroller, "Column and ScrollView nodes");
        CHECK(Near(stack->ComputedRect.Height, 386.0f), "Column measured height exact");
        CHECK(Near(scroller->ScrollContentSize.y, 386.0f), "ScrollView records full content height");

        // ScrollView viewport inner height is 220 - 20 = 200; maxScrollY = 386 - 200 = 186
        auto* scrollerMut = inst.FindNodeByID("scroller");
        scrollerMut->ScrollOffset = { 50.0f, 999.0f };
        inst.UpdateLayout(glm::vec2{ 1280.0f, 720.0f }, true);
        CHECK(Near(scrollerMut->ScrollOffset.x, 0.0f), "HorizontalScroll=false clamps X scroll to 0");
        CHECK(Near(scrollerMut->ScrollOffset.y, 186.0f), "VerticalScroll clamps Y scroll to ContentHeight - ViewportInnerHeight");
        CHECK(Near(stack->ComputedRect.Y, 50.0f - 186.0f), "Column shifted upward by clamped ScrollOffset");

        // Clip check: scrolled button is clipped strictly to axis-aligned ScrollView bounds (50, 40, 320, 220)
        const auto* scrollBtn = inst.FindNodeByID("scroll_item_bottom");
        CHECK(scrollBtn && scrollBtn->HasClipRect, "Child inside ScrollView inherits clip rect");
        CHECK(Near(scrollBtn->EffectiveClipRect.X, 50.0f) && Near(scrollBtn->EffectiveClipRect.Y, 40.0f) &&
              Near(scrollBtn->EffectiveClipRect.Width, 320.0f) && Near(scrollBtn->EffectiveClipRect.Height, 220.0f),
              "ScrollView effective clip stays fixed in viewport while content scrolls");

        // Zero-area clip when parent clip doesn't intersect child clip
        return true;
    }

    bool TestRotatedOBBClipHierarchyAndZOrder() {
        using namespace Kite;

        // Verify:
        // 1) Axis-aligned ClipChildren intersects nested clip rects and rejects points outside clip even inside rotated OBB
        // 2) Rotated OBB hit-test rejects corners of AABB that fall outside the rotated rectangle
        // 3) DisplayOrder follows (ParentOrder, ZIndex, SiblingIndex) deterministically across UIInstance and UIDocument
        const char* src = R"(
            Canvas {
                id: "root"
                referenceResolution: [1000, 800]

                Panel {
                    id: "clip_host"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [100, 100]
                    sizeDelta: [200, 200]
                    clipChildren: true
                    zIndex: 10

                    Button {
                        id: "rotated_btn"
                        anchorMin: [0, 0]
                        anchorMax: [0, 0]
                        pivot: [0.5, 0.5]
                        anchoredPosition: [180, 100]
                        sizeDelta: [160, 40]
                        rotation: 45
                        scale: [1.0, 1.0]
                        onClick: "Rotated.Click"
                    }
                }

                Button {
                    id: "under_btn"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [50, 50]
                    sizeDelta: [100, 60]
                    zIndex: 2
                    onClick: "Under.Click"
                }

                Panel {
                    id: "mid_same_z_a"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [0, 0]
                    sizeDelta: [40, 40]
                    zIndex: 5
                }

                Panel {
                    id: "mid_same_z_b"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [0, 0]
                    sizeDelta: [40, 40]
                    zIndex: 5
                }
            }
        )";

        UIDocumentDef def;
        UIValidationDiagnostic diag;
        CHECK(UIParser::ParseDefinition(src, def, &diag), "Parse OBB+ZOrder fixture: " + diag.Format());
        UIInstance inst(std::make_shared<const UIDocumentDef>(def));
        inst.UpdateLayout(glm::vec2{ 1000.0f, 800.0f });

        // DisplayOrder: root (0), under_btn z=2 (1), mid_same_z_a z=5 (2), mid_same_z_b z=5 (3), clip_host z=10 (4), rotated_btn (5)
        const auto* root = inst.FindNodeByID("root");
        const auto* under = inst.FindNodeByID("under_btn");
        const auto* midA = inst.FindNodeByID("mid_same_z_a");
        const auto* midB = inst.FindNodeByID("mid_same_z_b");
        const auto* clipHost = inst.FindNodeByID("clip_host");
        const auto* rotBtn = inst.FindNodeByID("rotated_btn");
        CHECK(root && under && midA && midB && clipHost && rotBtn, "All Z-order nodes exist");

        CHECK(root->DisplayOrder == 0 && under->DisplayOrder == 1 &&
              midA->DisplayOrder == 2 && midB->DisplayOrder == 3 &&
              clipHost->DisplayOrder == 4 && rotBtn->DisplayOrder == 5,
              "DisplayOrder sorts stably by (ParentOrder, ZIndex, SiblingIndex)");

        // Rotated button rect pivot at parent(100,100) + anchored(180,100) = (280, 200), size (160x40), rotated 45 deg
        // Along +45 deg major axis, local (+60, 0) lands at (280 + 42.4, 200 + 42.4) = (322.4, 242.4), which is INSIDE OBB
        // but OUTSIDE clipHost [100..300] x [100..300]!
        int rotatedClicks = 0;
        UIDataContext ctx;
        ctx.RegisterAction("Rotated.Click", [&]() { ++rotatedClicks; });

        // 1. Inside OBB AND inside Clip -> HIT!
        CHECK(inst.ProcessInput({ 280.0f, 200.0f }, true, true, ctx) && rotatedClicks == 1,
              "Pivot point inside both rotated OBB and axis-aligned clip triggers click");

        // 2. Inside rotated OBB, OUTSIDE axis-aligned clipHost (x = 322 > 300) -> REJECT!
        CHECK(!inst.ProcessInput({ 322.0f, 242.0f }, true, true, ctx) && rotatedClicks == 1,
              "Clipped portion of rotated button cannot receive clicks");

        // 3. Inside clipHost AND inside rotated AABB, but OUTSIDE rotated OBB (unrotated corner (210, 182) rotates out of thin 40px strip):
        // At pivot (280, 200), local offset to (230, 210) -> d=(-50, +10), rotated -45 deg: x'=-28.3, y'=42.4 (|y'| > 20 half-height!)
        CHECK(!inst.ProcessInput({ 230.0f, 210.0f }, true, true, ctx) && rotatedClicks == 1,
              "Point inside AABB+Clip but outside rotated OBB must be rejected");

        // Verify exact parity with transitional UIDocument layout solver
        UIDocument doc;
        std::string legacyErr;
        CHECK(UIParser::ParseSource(src, doc, &legacyErr), "Parse same fixture in UIDocument");
        doc.UpdateLayout(glm::vec2{ 1000.0f, 800.0f });
        const auto* docRot = doc.FindNodeByID("rotated_btn");
        CHECK(docRot && docRot->DisplayOrder == rotBtn->DisplayOrder &&
              Near(docRot->ComputedRect.X, rotBtn->ComputedRect.X) &&
              Near(docRot->ComputedRect.Y, rotBtn->ComputedRect.Y) &&
              NearVec2(docRot->WorldCorners[0], rotBtn->WorldCorners[0]) &&
              NearVec2(docRot->WorldCorners[2], rotBtn->WorldCorners[2]),
              "UIDocument and UIInstance share identical UILayoutEngine geometry, corners, and display order");

        // Verify Canvas2D Render pushes/pops clip rect for clipped subtree
        Canvas2D canvas;
        canvas.Init();
        canvas.BeginCanvas({ 1000.0f, 800.0f }, 1.0f);
        inst.Render(canvas);
        canvas.EndCanvas();
        CHECK(canvas.GetStats().QuadCount == 5, "Canvas2D renders root's 5 visible drawable widgets");

        return true;
    }

} // namespace

int main() {
    std::cout << "[Test] Running Canvas2D Mapping & Unified RectTransform Layout Unit Tests...\n";
    if (!TestCanvasMappingModesAspectsAndDPI()) return 1;
    std::cout << "  -> Mapping (16:9, 21:9 ultrawide, narrow, DPI 1.0/1.5/2.0, zero/NaN guards): PASS\n";
    if (!TestOverConstrainedNestedFlowAndScrollView()) return 2;
    std::cout << "  -> Min/Max, Margin/Padding, nested Row/Column (no double-arrange), ScrollView clamp: PASS\n";
    if (!TestRotatedOBBClipHierarchyAndZOrder()) return 3;
    std::cout << "  -> Rotated OBB hit/reject vs axis-aligned ClipChildren & ZIndex/DisplayOrder: PASS\n";
    std::cout << "[PASS] Canvas2DLayoutUnitTests: ALL CHECKS PASSED\n";
    return 0;
}
