#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace pin_notes::core;

namespace {

bool rects_overlap(const RectDip& a, const RectDip& b) noexcept {
    if (a.empty() || b.empty()) {
        return false;
    }
    const float a_right = a.x + a.width;
    const float a_bottom = a.y + a.height;
    const float b_right = b.x + b.width;
    const float b_bottom = b.y + b.height;
    return a.x < b_right && b.x < a_right && a.y < b_bottom && b.y < a_bottom;
}

void check_rect_within(pin_notes::test::TestContext& _ctx,
                       const RectDip& r,
                       float max_w,
                       float max_h) {
    CHECK(std::isfinite(r.x));
    CHECK(std::isfinite(r.y));
    CHECK(std::isfinite(r.width));
    CHECK(std::isfinite(r.height));
    CHECK(r.x >= 0.0f);
    CHECK(r.y >= 0.0f);
    CHECK(r.width >= 0.0f);
    CHECK(r.height >= 0.0f);
    CHECK(r.x + r.width <= max_w);
    CHECK(r.y + r.height <= max_h);
}

void check_main_invariants(pin_notes::test::TestContext& _ctx,
                           const MainWindowLayout& layout,
                           float max_w,
                           float max_h) {
    const std::array<RectDip, 6> rects = {
        layout.title_bar,
        layout.left_panel,
        layout.left_splitter,
        layout.middle_panel,
        layout.chapters_splitter,
        layout.chapters_panel,
    };
    for (const auto& r : rects) {
        check_rect_within(_ctx, r, max_w, max_h);
    }
    for (std::size_t i = 0; i < rects.size(); ++i) {
        for (std::size_t j = i + 1; j < rects.size(); ++j) {
            CHECK(!rects_overlap(rects[i], rects[j]));
        }
    }
    if (!layout.show_left_panel) {
        CHECK_EQ(layout.left_panel.width, 0.0f);
        CHECK_EQ(layout.left_splitter.width, 0.0f);
    }
    if (!layout.show_chapters_panel) {
        CHECK_EQ(layout.chapters_panel.width, 0.0f);
        CHECK_EQ(layout.chapters_splitter.width, 0.0f);
    }
}

void check_popout_invariants(pin_notes::test::TestContext& _ctx,
                             const PopOutWindowLayout& layout,
                             float max_w,
                             float max_h) {
    const std::array<RectDip, 4> rects = {
        layout.title_bar,
        layout.middle_panel,
        layout.chapters_splitter,
        layout.chapters_panel,
    };
    for (const auto& r : rects) {
        check_rect_within(_ctx, r, max_w, max_h);
    }
    for (std::size_t i = 0; i < rects.size(); ++i) {
        for (std::size_t j = i + 1; j < rects.size(); ++j) {
            CHECK(!rects_overlap(rects[i], rects[j]));
        }
    }
    if (!layout.show_chapters_panel) {
        CHECK_EQ(layout.chapters_panel.width, 0.0f);
        CHECK_EQ(layout.chapters_splitter.width, 0.0f);
    }
}

}  // namespace

TEST(LayoutModel, ChromeHitTest_OutOfBoundsAndDegenerateSizesReturnNone) {
    const ChromeHitConfig cfg{};
    CHECK_EQ(hit_test_chrome(SizePx{0, 600}, PointPx{0, 0}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{800, 0}, PointPx{0, 0}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{-10, 600}, PointPx{0, 0}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{800, -10}, PointPx{0, 0}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{800, 600}, PointPx{-1, 10}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{800, 600}, PointPx{10, -1}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{800, 600}, PointPx{800, 10}, cfg), ChromeHitZone::None);
    CHECK_EQ(hit_test_chrome(SizePx{800, 600}, PointPx{10, 600}, cfg), ChromeHitZone::None);
}

TEST(LayoutModel, ChromeHitTest_NormalWindow_CornersBeforeEdgesThenCaptionAndClient) {
    const SizePx size{800, 600};
    const ChromeHitConfig cfg{6, 32, 1.0f, false};

    // 4 corners take precedence over edges.
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 0}, cfg), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{5, 5}, cfg), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{799, 0}, cfg), ChromeHitZone::TopRight);
    CHECK_EQ(hit_test_chrome(size, PointPx{794, 5}, cfg), ChromeHitZone::TopRight);
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 599}, cfg), ChromeHitZone::BottomLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{5, 594}, cfg), ChromeHitZone::BottomLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{799, 599}, cfg), ChromeHitZone::BottomRight);
    CHECK_EQ(hit_test_chrome(size, PointPx{794, 594}, cfg), ChromeHitZone::BottomRight);

    // 4 edges outside corner squares.
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 0}, cfg), ChromeHitZone::Top);
    CHECK_EQ(hit_test_chrome(size, PointPx{400, 5}, cfg), ChromeHitZone::Top);
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 6}, cfg), ChromeHitZone::Left);
    CHECK_EQ(hit_test_chrome(size, PointPx{5, 300}, cfg), ChromeHitZone::Left);
    CHECK_EQ(hit_test_chrome(size, PointPx{799, 6}, cfg), ChromeHitZone::Right);
    CHECK_EQ(hit_test_chrome(size, PointPx{794, 300}, cfg), ChromeHitZone::Right);
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 599}, cfg), ChromeHitZone::Bottom);
    CHECK_EQ(hit_test_chrome(size, PointPx{400, 594}, cfg), ChromeHitZone::Bottom);

    // Caption band inside resize borders.
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 6}, cfg), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{400, 31}, cfg), ChromeHitZone::Caption);

    // Below caption band -> Client.
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 32}, cfg), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{400, 300}, cfg), ChromeHitZone::Client);
}

TEST(LayoutModel, ChromeHitTest_InteractiveCaptionRectsUseHalfOpenBounds) {
    const SizePx size{800, 600};
    const ChromeHitConfig cfg{6, 32, 1.0f, false};
    const std::array<RectPx, 4> buttons = {
        RectPx{700, 6, 30, 20},
        RectPx{650, 6, 0, 20},
        RectPx{600, 6, 20, -5},
        RectPx{std::numeric_limits<int>::max() - 2, 6, 100, 20},
    };

    CHECK_EQ(hit_test_chrome(size, PointPx{700, 6}, cfg, buttons), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{729, 25}, cfg, buttons), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{730, 25}, cfg, buttons), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{729, 26}, cfg, buttons), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{699, 6}, cfg, buttons), ChromeHitZone::Caption);

    // Degenerate rects do not steal caption hits.
    CHECK_EQ(hit_test_chrome(size, PointPx{650, 10}, cfg, buttons), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{605, 10}, cfg, buttons), ChromeHitZone::Caption);
}

TEST(LayoutModel, ChromeHitTest_MaximizedDisablesAllResizeZones) {
    const SizePx size{1920, 1080};
    const ChromeHitConfig cfg{6, 32, 1.0f, true};
    const std::array<RectPx, 1> close_btn = {RectPx{1880, 0, 40, 32}};

    // Outer top corners and edges must NOT return resize zones when maximized.
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 0}, cfg, close_btn), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{1879, 0}, cfg, close_btn), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{1880, 0}, cfg, close_btn), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{1919, 0}, cfg, close_btn), ChromeHitZone::Client);

    // Left, right, bottom edges and bottom corners return Client.
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 32}, cfg, close_btn), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 1079}, cfg, close_btn), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{1919, 1079}, cfg, close_btn), ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(size, PointPx{960, 1079}, cfg, close_btn), ChromeHitZone::Client);
}

TEST(LayoutModel, ChromeHitTest_DpiScalingAndSanitization) {
    const SizePx size{1200, 900};

    // 150% DPI -> border 9px, caption 48px.
    const ChromeHitConfig dpi150{6, 32, 1.5f, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{8, 8}, dpi150), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{9, 9}, dpi150), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{9, 47}, dpi150), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{9, 48}, dpi150), ChromeHitZone::Client);

    // 200% DPI -> border 12px, caption 64px.
    const ChromeHitConfig dpi200{6, 32, 2.0f, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{11, 11}, dpi200), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{12, 12}, dpi200), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{12, 63}, dpi200), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{12, 64}, dpi200), ChromeHitZone::Client);

    // Tiny positive DPI clamps positive resize_border_dip to minimum 1px.
    const ChromeHitConfig tiny_dpi{6, 32, 0.05f, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 0}, tiny_dpi), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{1, 0}, tiny_dpi), ChromeHitZone::Top);
    CHECK_EQ(hit_test_chrome(size, PointPx{1, 1}, tiny_dpi), ChromeHitZone::Caption);

    // Non-finite and non-positive dpi_scale fall back to 1.0f.
    const float bad_scales[] = {
        0.0f,
        -1.5f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (float s : bad_scales) {
        const ChromeHitConfig bad{6, 32, s, false};
        CHECK_EQ(hit_test_chrome(size, PointPx{5, 5}, bad), ChromeHitZone::TopLeft);
        CHECK_EQ(hit_test_chrome(size, PointPx{6, 31}, bad), ChromeHitZone::Caption);
        CHECK_EQ(hit_test_chrome(size, PointPx{6, 32}, bad), ChromeHitZone::Client);
    }

    // Negative border and caption heights sanitize cleanly to 0.
    const ChromeHitConfig neg_cfg{-4, -20, 1.0f, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 0}, neg_cfg), ChromeHitZone::Client);
}

TEST(LayoutModel, MainLayout_MarkdownPlainTextAndCollapsedExactGeometry) {
    const LayoutMetrics m{};
    const SizeDip client{960.0f, 640.0f};

    // 1. Markdown, Chapters expanded -> full 3-panel layout.
    const MainWindowLayout md =
        compute_main_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(md.show_left_panel);
    CHECK(md.show_chapters_panel);
    CHECK(md.title_bar == (RectDip{0.0f, 0.0f, 960.0f, 32.0f}));
    CHECK(md.left_panel == (RectDip{0.0f, 32.0f, 240.0f, 608.0f}));
    CHECK(md.left_splitter == (RectDip{240.0f, 32.0f, 2.0f, 608.0f}));
    CHECK(md.middle_panel == (RectDip{242.0f, 32.0f, 496.0f, 608.0f}));
    CHECK(md.chapters_splitter == (RectDip{738.0f, 32.0f, 2.0f, 608.0f}));
    CHECK(md.chapters_panel == (RectDip{740.0f, 32.0f, 220.0f, 608.0f}));
    check_main_invariants(_ctx, md, 960.0f, 640.0f);

    // 2. Plain text (.txt) -> NEVER shows Chapters Panel even when not collapsed.
    const MainWindowLayout txt =
        compute_main_layout(client, NoteFormat::PlainText, ChaptersVisibility::Expanded, m);
    CHECK(txt.show_left_panel);
    CHECK(!txt.show_chapters_panel);
    CHECK_EQ(txt.chapters_panel.width, 0.0f);
    CHECK_EQ(txt.chapters_splitter.width, 0.0f);
    CHECK(txt.middle_panel == (RectDip{242.0f, 32.0f, 718.0f, 608.0f}));
    check_main_invariants(_ctx, txt, 960.0f, 640.0f);

    // 3. Markdown with Chapters collapsed -> identical 2-panel geometry to .txt.
    const MainWindowLayout collapsed =
        compute_main_layout(client, NoteFormat::Markdown, ChaptersVisibility::Collapsed, m);
    CHECK(collapsed == txt);
}

TEST(LayoutModel, MainLayout_NarrowWidthThresholdsCollapseChaptersThenLeftMonotonically) {
    const LayoutMetrics m{};  // 240 + 2 + 280 + 2 + 220 = 744; 240 + 2 + 280 = 522.

    // Exact 3-panel boundary: 744 DIPs -> both panels visible, middle == min_middle_width (280).
    const MainWindowLayout at_744 = compute_main_layout(
        SizeDip{744.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(at_744.show_left_panel);
    CHECK(at_744.show_chapters_panel);
    CHECK_EQ(at_744.middle_panel.width, 280.0f);
    check_main_invariants(_ctx, at_744, 744.0f, 600.0f);

    // 1 DIP below 3-panel boundary -> Chapters collapses first, Left remains.
    const MainWindowLayout at_743 = compute_main_layout(
        SizeDip{743.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(at_743.show_left_panel);
    CHECK(!at_743.show_chapters_panel);
    CHECK_EQ(at_743.middle_panel.width, 501.0f);
    check_main_invariants(_ctx, at_743, 743.0f, 600.0f);

    // Exact 2-panel boundary: 522 DIPs -> Left visible, middle == 280.
    const MainWindowLayout at_522 = compute_main_layout(
        SizeDip{522.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(at_522.show_left_panel);
    CHECK(!at_522.show_chapters_panel);
    CHECK_EQ(at_522.middle_panel.width, 280.0f);
    check_main_invariants(_ctx, at_522, 522.0f, 600.0f);

    // Below 522 DIPs -> Left collapses too; Chapters does NOT pop back open at 510 DIPs.
    const MainWindowLayout at_510 = compute_main_layout(
        SizeDip{510.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(!at_510.show_left_panel);
    CHECK(!at_510.show_chapters_panel);
    CHECK(at_510.middle_panel == (RectDip{0.0f, 32.0f, 510.0f, 568.0f}));
    check_main_invariants(_ctx, at_510, 510.0f, 600.0f);

    // Very narrow window (below min_middle_width) -> middle takes full available width without overflow.
    const MainWindowLayout at_100 = compute_main_layout(
        SizeDip{100.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(!at_100.show_left_panel);
    CHECK(!at_100.show_chapters_panel);
    CHECK(at_100.middle_panel == (RectDip{0.0f, 32.0f, 100.0f, 568.0f}));
    check_main_invariants(_ctx, at_100, 100.0f, 600.0f);
}

TEST(LayoutModel, PopOutLayout_MarkdownPlainTextCollapsedAndNarrowThresholds) {
    const LayoutMetrics m{};  // 280 + 2 + 220 = 502.

    // Default pop-out size (520x480) fits Middle + Chapters for .md.
    const PopOutWindowLayout md = compute_popout_layout(
        SizeDip{520.0f, 480.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(md.show_chapters_panel);
    CHECK(md.title_bar == (RectDip{0.0f, 0.0f, 520.0f, 32.0f}));
    CHECK(md.middle_panel == (RectDip{0.0f, 32.0f, 298.0f, 448.0f}));
    CHECK(md.chapters_splitter == (RectDip{298.0f, 32.0f, 2.0f, 448.0f}));
    CHECK(md.chapters_panel == (RectDip{300.0f, 32.0f, 220.0f, 448.0f}));
    check_popout_invariants(_ctx, md, 520.0f, 480.0f);

    // .txt pop-out NEVER shows Chapters Panel.
    const PopOutWindowLayout txt = compute_popout_layout(
        SizeDip{520.0f, 480.0f}, NoteFormat::PlainText, ChaptersVisibility::Expanded, m);
    CHECK(!txt.show_chapters_panel);
    CHECK(txt.middle_panel == (RectDip{0.0f, 32.0f, 520.0f, 448.0f}));
    check_popout_invariants(_ctx, txt, 520.0f, 480.0f);

    // Collapsed .md pop-out matches .txt geometry.
    const PopOutWindowLayout collapsed = compute_popout_layout(
        SizeDip{520.0f, 480.0f}, NoteFormat::Markdown, ChaptersVisibility::Collapsed, m);
    CHECK(collapsed == txt);

    // Exact threshold 502 vs 501 DIPs.
    const PopOutWindowLayout at_502 = compute_popout_layout(
        SizeDip{502.0f, 480.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(at_502.show_chapters_panel);
    CHECK_EQ(at_502.middle_panel.width, 280.0f);
    check_popout_invariants(_ctx, at_502, 502.0f, 480.0f);

    const PopOutWindowLayout at_501 = compute_popout_layout(
        SizeDip{501.0f, 480.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
    CHECK(!at_501.show_chapters_panel);
    CHECK_EQ(at_501.middle_panel.width, 501.0f);
    check_popout_invariants(_ctx, at_501, 501.0f, 480.0f);
}

TEST(LayoutModel, Layout_SanitizesNaNInfNegativeAndShortHeights) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    const SizeDip bad_sizes[] = {
        SizeDip{-100.0f, 500.0f},
        SizeDip{500.0f, -100.0f},
        SizeDip{nan, 500.0f},
        SizeDip{500.0f, nan},
        SizeDip{inf, 500.0f},
        SizeDip{500.0f, -inf},
        SizeDip{0.0f, 0.0f},
    };
    for (const auto& sz : bad_sizes) {
        const float safe_w = (std::isfinite(sz.width) && sz.width > 0.0f) ? sz.width : 0.0f;
        const float safe_h = (std::isfinite(sz.height) && sz.height > 0.0f) ? sz.height : 0.0f;
        const MainWindowLayout main_l =
            compute_main_layout(sz, NoteFormat::Markdown, ChaptersVisibility::Expanded);
        check_main_invariants(_ctx, main_l, safe_w, safe_h);
        const PopOutWindowLayout pop_l =
            compute_popout_layout(sz, NoteFormat::Markdown, ChaptersVisibility::Expanded);
        check_popout_invariants(_ctx, pop_l, safe_w, safe_h);
    }

    // Bad metrics (NaN / Inf / negative) sanitize safely without NaN propagation or overflow.
    const LayoutMetrics bad_metrics{nan, -50.0f, inf, -10.0f, nan};
    const MainWindowLayout main_bad_m = compute_main_layout(
        SizeDip{800.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, bad_metrics);
    check_main_invariants(_ctx, main_bad_m, 800.0f, 600.0f);
    const PopOutWindowLayout pop_bad_m = compute_popout_layout(
        SizeDip{800.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, bad_metrics);
    check_popout_invariants(_ctx, pop_bad_m, 800.0f, 600.0f);

    // Height shorter than title bar clamps title bar cleanly and leaves zero content height.
    const MainWindowLayout short_main = compute_main_layout(
        SizeDip{800.0f, 16.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded);
    CHECK(short_main.title_bar == (RectDip{0.0f, 0.0f, 800.0f, 16.0f}));
    CHECK_EQ(short_main.middle_panel.height, 0.0f);
    check_main_invariants(_ctx, short_main, 800.0f, 16.0f);

    const PopOutWindowLayout short_pop = compute_popout_layout(
        SizeDip{600.0f, 16.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded);
    CHECK(short_pop.title_bar == (RectDip{0.0f, 0.0f, 600.0f, 16.0f}));
    CHECK_EQ(short_pop.middle_panel.height, 0.0f);
    check_popout_invariants(_ctx, short_pop, 600.0f, 16.0f);
}
