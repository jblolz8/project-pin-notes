#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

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

void check_rect_positive_zero(pin_notes::test::TestContext& _ctx, const RectDip& r) {
    CHECK(r == (RectDip{0.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!std::signbit(r.x));
    CHECK(!std::signbit(r.y));
    CHECK(!std::signbit(r.width));
    CHECK(!std::signbit(r.height));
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
        CHECK(layout.left_panel == RectDip{});
        CHECK(layout.left_splitter == RectDip{});
    }
    if (!layout.show_chapters_panel) {
        CHECK(layout.chapters_panel == RectDip{});
        CHECK(layout.chapters_splitter == RectDip{});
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
        CHECK(layout.chapters_panel == RectDip{});
        CHECK(layout.chapters_splitter == RectDip{});
    }
}

}  // namespace

TEST(LayoutModel,
     ChromeHitTest_ResizeBordersPreemptInteractiveCaptionRectsUntilMaximizedOrZeroBorder) {
    // Arrange
    const SizePx size{800, 600};
    const std::array<RectPx, 2> interactive = {
        RectPx{0, 0, 48, 32},
        RectPx{760, 0, 40, 32},
    };
    const ChromeHitConfig windowed{6, 32, 1.0f, false};
    const ChromeHitConfig maximized{6, 32, 1.0f, true};
    const ChromeHitConfig zero_border{0, 32, 1.0f, false};

    struct Probe {
        PointPx pt;
        ChromeHitZone windowed_zone;
        ChromeHitZone maximized_zone;
    };

    const std::array<Probe, 13> probes = {{
        {PointPx{0, 0}, ChromeHitZone::TopLeft, ChromeHitZone::Client},
        {PointPx{799, 0}, ChromeHitZone::TopRight, ChromeHitZone::Client},
        {PointPx{20, 2}, ChromeHitZone::Top, ChromeHitZone::Client},
        {PointPx{780, 2}, ChromeHitZone::Top, ChromeHitZone::Client},
        {PointPx{2, 16}, ChromeHitZone::Left, ChromeHitZone::Client},
        {PointPx{796, 16}, ChromeHitZone::Right, ChromeHitZone::Client},
        {PointPx{20, 16}, ChromeHitZone::Client, ChromeHitZone::Client},
        {PointPx{780, 16}, ChromeHitZone::Client, ChromeHitZone::Client},
        {PointPx{400, 2}, ChromeHitZone::Top, ChromeHitZone::Caption},
        {PointPx{400, 16}, ChromeHitZone::Caption, ChromeHitZone::Caption},
        {PointPx{0, 599}, ChromeHitZone::BottomLeft, ChromeHitZone::Client},
        {PointPx{799, 599}, ChromeHitZone::BottomRight, ChromeHitZone::Client},
        {PointPx{400, 599}, ChromeHitZone::Bottom, ChromeHitZone::Client},
    }};

    // Act & Assert
    for (const Probe& probe : probes) {
        const ChromeHitZone win_zone = hit_test_chrome(size, probe.pt, windowed, interactive);
        const ChromeHitZone max_zone = hit_test_chrome(size, probe.pt, maximized, interactive);
        const ChromeHitZone zero_zone = hit_test_chrome(size, probe.pt, zero_border, interactive);

        CHECK_EQ(win_zone, probe.windowed_zone);
        CHECK_EQ(max_zone, probe.maximized_zone);
        CHECK_EQ(zero_zone, max_zone);
    }
}

TEST(LayoutModel, ChromeHitTest_ExtremeDimensionsIntBoundsAndEdgeScales) {
    // Arrange
    constexpr int kMax = std::numeric_limits<int>::max();
    constexpr int kMin = std::numeric_limits<int>::min();
    constexpr float kFltMax = std::numeric_limits<float>::max();
    constexpr float kDenorm = std::numeric_limits<float>::denorm_min();

    // 1x1 window
    const SizePx one_px{1, 1};
    const std::array<RectPx, 1> full_one_px = {RectPx{0, 0, 1, 1}};
    CHECK_EQ(hit_test_chrome(one_px, PointPx{0, 0}, ChromeHitConfig{6, 32, 1.0f, false}),
             ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(one_px, PointPx{0, 0}, ChromeHitConfig{6, 32, 1.0f, true}),
             ChromeHitZone::Caption);
    CHECK_EQ(
        hit_test_chrome(one_px, PointPx{0, 0}, ChromeHitConfig{6, 32, 1.0f, true}, full_one_px),
        ChromeHitZone::Client);

    // Narrow 10x100 window (< 2 * border_px)
    const SizePx narrow{10, 100};
    const ChromeHitConfig std_cfg{6, 32, 1.0f, false};
    CHECK_EQ(hit_test_chrome(narrow, PointPx{5, 50}, std_cfg), ChromeHitZone::Left);
    CHECK_EQ(hit_test_chrome(narrow, PointPx{5, 5}, std_cfg), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(narrow, PointPx{5, 95}, std_cfg), ChromeHitZone::BottomLeft);

    // INT_MAX x INT_MAX window and signed integer overflow guards in contains_px
    const SizePx max_win{kMax, kMax};
    const std::array<RectPx, 1> right_overflow_rect = {RectPx{kMax - 10, 6, 100, 20}};
    const std::array<RectPx, 1> min_plus_max_rect = {RectPx{kMin, kMin, kMax, kMax}};
    CHECK_EQ(hit_test_chrome(max_win, PointPx{kMax - 1, kMax - 1}, std_cfg),
             ChromeHitZone::BottomRight);
    CHECK_EQ(hit_test_chrome(max_win, PointPx{kMax - 7, kMax - 1}, std_cfg), ChromeHitZone::Bottom);
    CHECK_EQ(hit_test_chrome(max_win, PointPx{kMax - 7, 10}, std_cfg, right_overflow_rect),
             ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(max_win, PointPx{10, 10}, std_cfg, min_plus_max_rect),
             ChromeHitZone::Caption);

    // Extreme scale_dip_to_px inputs on 800x600 window
    const SizePx size{800, 600};

    const ChromeHitConfig neg_zero_dpi{6, 32, -0.0f, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{5, 5}, neg_zero_dpi), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 31}, neg_zero_dpi), ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 32}, neg_zero_dpi), ChromeHitZone::Client);

    const ChromeHitConfig denorm_dpi{6, 32, kDenorm, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{0, 0}, denorm_dpi), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{1, 0}, denorm_dpi), ChromeHitZone::Top);
    CHECK_EQ(hit_test_chrome(size, PointPx{1, 1}, denorm_dpi), ChromeHitZone::Client);

    CHECK_EQ(hit_test_chrome(size, PointPx{400, 300}, ChromeHitConfig{6, 32, kFltMax, false}),
             ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{400, 300}, ChromeHitConfig{6, 32, kFltMax, true}),
             ChromeHitZone::Caption);

    CHECK_EQ(hit_test_chrome(size, PointPx{400, 300}, ChromeHitConfig{kMax, kMax, 2.0f, false}),
             ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{400, 300}, ChromeHitConfig{kMax, kMax, 2.0f, true}),
             ChromeHitZone::Caption);

    const ChromeHitConfig zero_caption{6, 0, 1.0f, false};
    CHECK_EQ(hit_test_chrome(size, PointPx{5, 5}, zero_caption), ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(size, PointPx{6, 6}, zero_caption), ChromeHitZone::Client);
}

TEST(LayoutModel, CustomMetricsZeroPanelsAndSplitters_TileContiguouslyAndMatchPopOutParity) {
    // Arrange
    const SizeDip client{600.0f, 400.0f};

    // Case 1: Disabled Left panel with non-zero splitter -> exact Main <-> Pop-Out parity.
    {
        const LayoutMetrics m{28.0f, 0.0f, 200.0f, 250.0f, 2.0f};
        const MainWindowLayout main_l =
            compute_main_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
        const PopOutWindowLayout pop_l =
            compute_popout_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);

        CHECK_EQ(main_l.show_left_panel, false);
        CHECK_EQ(main_l.show_chapters_panel, true);
        CHECK(main_l.left_panel == RectDip{});
        CHECK(main_l.left_splitter == RectDip{});
        CHECK(main_l.title_bar == (RectDip{0.0f, 0.0f, 600.0f, 28.0f}));
        CHECK(main_l.middle_panel == (RectDip{0.0f, 28.0f, 398.0f, 372.0f}));
        CHECK(main_l.chapters_splitter == (RectDip{398.0f, 28.0f, 2.0f, 372.0f}));
        CHECK(main_l.chapters_panel == (RectDip{400.0f, 28.0f, 200.0f, 372.0f}));

        CHECK_EQ(pop_l.show_chapters_panel, true);
        CHECK(pop_l.title_bar == main_l.title_bar);
        CHECK(pop_l.middle_panel == main_l.middle_panel);
        CHECK(pop_l.chapters_splitter == main_l.chapters_splitter);
        CHECK(pop_l.chapters_panel == main_l.chapters_panel);

        check_main_invariants(_ctx, main_l, client.width, client.height);
        check_popout_invariants(_ctx, pop_l, client.width, client.height);
    }

    // Case 2: Disabled Chapters panel with non-zero splitter.
    {
        const LayoutMetrics m{28.0f, 180.0f, 0.0f, 250.0f, 2.0f};
        const MainWindowLayout main_l =
            compute_main_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
        const PopOutWindowLayout pop_l =
            compute_popout_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);

        CHECK_EQ(main_l.show_left_panel, true);
        CHECK_EQ(main_l.show_chapters_panel, false);
        CHECK(main_l.chapters_panel == RectDip{});
        CHECK(main_l.chapters_splitter == RectDip{});
        CHECK(main_l.left_panel == (RectDip{0.0f, 28.0f, 180.0f, 372.0f}));
        CHECK(main_l.left_splitter == (RectDip{180.0f, 28.0f, 2.0f, 372.0f}));
        CHECK(main_l.middle_panel == (RectDip{182.0f, 28.0f, 418.0f, 372.0f}));

        CHECK_EQ(pop_l.show_chapters_panel, false);
        CHECK(pop_l.middle_panel == (RectDip{0.0f, 28.0f, 600.0f, 372.0f}));
        CHECK(pop_l.chapters_splitter == RectDip{});
        CHECK(pop_l.chapters_panel == RectDip{});

        check_main_invariants(_ctx, main_l, client.width, client.height);
        check_popout_invariants(_ctx, pop_l, client.width, client.height);
    }

    // Case 3: Zero-thickness splitters.
    {
        const LayoutMetrics m{28.0f, 200.0f, 150.0f, 250.0f, 0.0f};
        const MainWindowLayout main_l =
            compute_main_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
        const PopOutWindowLayout pop_l =
            compute_popout_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);

        CHECK_EQ(main_l.show_left_panel, true);
        CHECK_EQ(main_l.show_chapters_panel, true);
        CHECK(main_l.left_splitter == RectDip{});
        CHECK(main_l.chapters_splitter == RectDip{});
        CHECK(main_l.left_panel == (RectDip{0.0f, 28.0f, 200.0f, 372.0f}));
        CHECK(main_l.middle_panel == (RectDip{200.0f, 28.0f, 250.0f, 372.0f}));
        CHECK(main_l.chapters_panel == (RectDip{450.0f, 28.0f, 150.0f, 372.0f}));

        CHECK_EQ(pop_l.show_chapters_panel, true);
        CHECK(pop_l.chapters_splitter == RectDip{});
        CHECK(pop_l.middle_panel == (RectDip{0.0f, 28.0f, 450.0f, 372.0f}));
        CHECK(pop_l.chapters_panel == (RectDip{450.0f, 28.0f, 150.0f, 372.0f}));

        check_main_invariants(_ctx, main_l, client.width, client.height);
        check_popout_invariants(_ctx, pop_l, client.width, client.height);
    }

    // Case 4: Zero title-bar height.
    {
        const LayoutMetrics m{0.0f, 180.0f, 150.0f, 200.0f, 2.0f};
        const MainWindowLayout main_l =
            compute_main_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);
        const PopOutWindowLayout pop_l =
            compute_popout_layout(client, NoteFormat::Markdown, ChaptersVisibility::Expanded, m);

        CHECK_EQ(main_l.show_left_panel, true);
        CHECK_EQ(main_l.show_chapters_panel, true);
        CHECK(main_l.title_bar == (RectDip{0.0f, 0.0f, 600.0f, 0.0f}));
        const std::array<RectDip, 5> main_content = {
            main_l.left_panel,
            main_l.left_splitter,
            main_l.middle_panel,
            main_l.chapters_splitter,
            main_l.chapters_panel,
        };
        for (const RectDip& r : main_content) {
            CHECK_EQ(r.y, 0.0f);
            CHECK_EQ(r.height, 400.0f);
        }

        CHECK_EQ(pop_l.show_chapters_panel, true);
        CHECK(pop_l.title_bar == (RectDip{0.0f, 0.0f, 600.0f, 0.0f}));
        const std::array<RectDip, 3> pop_content = {
            pop_l.middle_panel,
            pop_l.chapters_splitter,
            pop_l.chapters_panel,
        };
        for (const RectDip& r : pop_content) {
            CHECK_EQ(r.y, 0.0f);
            CHECK_EQ(r.height, 400.0f);
        }

        check_main_invariants(_ctx, main_l, client.width, client.height);
        check_popout_invariants(_ctx, pop_l, client.width, client.height);
    }
}

TEST(LayoutModel, Layout_OneUlpThresholdsHugeWidthsAndNegativeZeroSanitization) {
    constexpr float kFltMax = std::numeric_limits<float>::max();
    const LayoutMetrics defaults{};

    // 1-ULP below Main 3-panel boundary (744 DIPs)
    const float below_744 = std::nextafter(744.0f, 0.0f);
    const MainWindowLayout main_below_744 = compute_main_layout(
        SizeDip{below_744, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(main_below_744.show_left_panel, true);
    CHECK_EQ(main_below_744.show_chapters_panel, false);
    check_main_invariants(_ctx, main_below_744, below_744, 600.0f);

    // 1-ULP below Main 2-panel boundary (522 DIPs)
    const float below_522 = std::nextafter(522.0f, 0.0f);
    const MainWindowLayout main_below_522 = compute_main_layout(
        SizeDip{below_522, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(main_below_522.show_left_panel, false);
    CHECK_EQ(main_below_522.show_chapters_panel, false);
    check_main_invariants(_ctx, main_below_522, below_522, 600.0f);

    // 1-ULP below Pop-Out boundary (502 DIPs)
    const float below_502 = std::nextafter(502.0f, 0.0f);
    const PopOutWindowLayout pop_below_502 = compute_popout_layout(
        SizeDip{below_502, 480.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(pop_below_502.show_chapters_panel, false);
    check_popout_invariants(_ctx, pop_below_502, below_502, 480.0f);

    // Narrow Pop-Out below min_middle_width
    const PopOutWindowLayout pop_narrow = compute_popout_layout(
        SizeDip{100.0f, 480.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(pop_narrow.show_chapters_panel, false);
    CHECK(pop_narrow.middle_panel == (RectDip{0.0f, 32.0f, 100.0f, 448.0f}));
    check_popout_invariants(_ctx, pop_narrow, 100.0f, 480.0f);

    // Exact title-bar height leaves zero content height cleanly
    const MainWindowLayout main_exact_title = compute_main_layout(
        SizeDip{600.0f, 32.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(main_exact_title.middle_panel.height, 0.0f);
    check_main_invariants(_ctx, main_exact_title, 600.0f, 32.0f);

    const PopOutWindowLayout pop_exact_title = compute_popout_layout(
        SizeDip{600.0f, 32.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(pop_exact_title.middle_panel.height, 0.0f);
    check_popout_invariants(_ctx, pop_exact_title, 600.0f, 32.0f);

    // Huge float32 width (ULP at 1e8f is 8.0f > 2.0f splitter thickness -> splitter collapses)
    const MainWindowLayout main_1e8 = compute_main_layout(
        SizeDip{1.0e8f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    const PopOutWindowLayout pop_1e8 = compute_popout_layout(
        SizeDip{1.0e8f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(main_1e8.show_chapters_panel, true);
    CHECK(main_1e8.chapters_splitter == RectDip{});
    CHECK(main_1e8.chapters_panel.width > 0.0f);
    check_main_invariants(_ctx, main_1e8, 1.0e8f, 600.0f);

    CHECK_EQ(pop_1e8.show_chapters_panel, true);
    CHECK(pop_1e8.chapters_splitter == RectDip{});
    CHECK(pop_1e8.chapters_panel.width > 0.0f);
    check_popout_invariants(_ctx, pop_1e8, 1.0e8f, 600.0f);

    // FLT_MAX client dimensions with default metrics
    const MainWindowLayout main_flt_max = compute_main_layout(
        SizeDip{kFltMax, kFltMax}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    const PopOutWindowLayout pop_flt_max = compute_popout_layout(
        SizeDip{kFltMax, kFltMax}, NoteFormat::Markdown, ChaptersVisibility::Expanded, defaults);
    CHECK_EQ(main_flt_max.show_left_panel, true);
    CHECK_EQ(main_flt_max.show_chapters_panel, false);
    check_main_invariants(_ctx, main_flt_max, kFltMax, kFltMax);

    CHECK_EQ(pop_flt_max.show_chapters_panel, false);
    check_popout_invariants(_ctx, pop_flt_max, kFltMax, kFltMax);

    // All-FLT_MAX metrics on normal window
    const LayoutMetrics max_metrics{kFltMax, kFltMax, kFltMax, kFltMax, kFltMax};
    const MainWindowLayout main_max_m = compute_main_layout(
        SizeDip{800.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, max_metrics);
    const PopOutWindowLayout pop_max_m = compute_popout_layout(
        SizeDip{800.0f, 600.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, max_metrics);
    CHECK(main_max_m.title_bar == (RectDip{0.0f, 0.0f, 800.0f, 600.0f}));
    CHECK_EQ(main_max_m.middle_panel.height, 0.0f);
    CHECK_EQ(main_max_m.show_left_panel, false);
    CHECK_EQ(main_max_m.show_chapters_panel, false);
    check_main_invariants(_ctx, main_max_m, 800.0f, 600.0f);

    CHECK(pop_max_m.title_bar == (RectDip{0.0f, 0.0f, 800.0f, 600.0f}));
    CHECK_EQ(pop_max_m.middle_panel.height, 0.0f);
    CHECK_EQ(pop_max_m.show_chapters_panel, false);
    check_popout_invariants(_ctx, pop_max_m, 800.0f, 600.0f);

    // Negative zero inputs sanitize cleanly to +0.0f
    const SizeDip neg_zero_size{-0.0f, -0.0f};
    const LayoutMetrics neg_zero_metrics{-0.0f, -0.0f, -0.0f, -0.0f, -0.0f};
    const MainWindowLayout main_nz = compute_main_layout(
        neg_zero_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, neg_zero_metrics);
    const PopOutWindowLayout pop_nz = compute_popout_layout(
        neg_zero_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, neg_zero_metrics);

    CHECK_EQ(main_nz.show_left_panel, false);
    CHECK_EQ(main_nz.show_chapters_panel, false);
    check_rect_positive_zero(_ctx, main_nz.title_bar);
    check_rect_positive_zero(_ctx, main_nz.left_panel);
    check_rect_positive_zero(_ctx, main_nz.left_splitter);
    check_rect_positive_zero(_ctx, main_nz.middle_panel);
    check_rect_positive_zero(_ctx, main_nz.chapters_splitter);
    check_rect_positive_zero(_ctx, main_nz.chapters_panel);
    check_main_invariants(_ctx, main_nz, 0.0f, 0.0f);

    CHECK_EQ(pop_nz.show_chapters_panel, false);
    check_rect_positive_zero(_ctx, pop_nz.title_bar);
    check_rect_positive_zero(_ctx, pop_nz.middle_panel);
    check_rect_positive_zero(_ctx, pop_nz.chapters_splitter);
    check_rect_positive_zero(_ctx, pop_nz.chapters_panel);
    check_popout_invariants(_ctx, pop_nz, 0.0f, 0.0f);
}
