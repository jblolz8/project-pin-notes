#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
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

bool rect_within(const RectDip& r, float max_w, float max_h) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) &&
           std::isfinite(r.height) && r.x >= 0.0f && r.y >= 0.0f && r.width >= 0.0f &&
           r.height >= 0.0f && (r.x + r.width <= max_w) && (r.y + r.height <= max_h);
}

bool width_conserved(float width, double sum_d) noexcept {
    const double ulp_w =
        static_cast<double>(std::nextafter(width, std::numeric_limits<float>::infinity())) -
        static_cast<double>(width);
    const double tol = 8.0 * std::max(1e-6, ulp_w);
    return std::abs(static_cast<double>(width) - sum_d) <= tol;
}

float expected_span(float start, float end) noexcept {
    if (end <= start) {
        return 0.0f;
    }
    float span = end - start;
    if (start + span > end) {
        span = std::nextafter(span, 0.0f);
    }
    return span > 0.0f ? span : 0.0f;
}

void check_contiguous_content_band(pin_notes::test::TestContext& _ctx,
                                   const RectDip* content_rects,
                                   std::size_t count,
                                   float content_y,
                                   float content_h,
                                   float max_w) {
    bool have_prev = false;
    float prev_right = 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const RectDip& r = content_rects[i];
        if (r.width <= 0.0f) {
            continue;
        }
        CHECK_EQ(r.y, content_y);
        CHECK_EQ(r.height, content_h);
        if (!have_prev) {
            CHECK_EQ(r.x, 0.0f);
            have_prev = true;
        } else {
            CHECK(prev_right <= r.x);
            if (r.x < std::numeric_limits<float>::max()) {
                const float ulp =
                    std::nextafter(r.x, std::numeric_limits<float>::infinity()) - r.x;
                CHECK(r.x - prev_right <= 2.0f * ulp);
            }
        }
        prev_right = r.x + r.width;
    }
    if (have_prev && max_w < std::numeric_limits<float>::max()) {
        CHECK(prev_right <= max_w);
        const float ulp = std::nextafter(max_w, std::numeric_limits<float>::infinity()) - max_w;
        CHECK(max_w - prev_right <= 2.0f * ulp);
    }
}

void check_main_invariants(pin_notes::test::TestContext& _ctx,
                           const MainWindowLayout& layout,
                           SizeDip client_size,
                           bool is_markdown,
                           bool chapters_collapsed,
                           const LayoutMetrics& metrics) {
    const float max_w = client_size.width;
    const float max_h = client_size.height;
    const std::array<RectDip, 6> rects = {
        layout.title_bar,
        layout.left_panel,
        layout.left_splitter,
        layout.middle_panel,
        layout.chapters_splitter,
        layout.chapters_panel,
    };

    for (const RectDip& r : rects) {
        CHECK(rect_within(r, max_w, max_h));
    }
    for (std::size_t i = 0; i < rects.size(); ++i) {
        for (std::size_t j = i + 1; j < rects.size(); ++j) {
            CHECK(!rects_overlap(rects[i], rects[j]));
        }
    }

    if (!layout.show_left_panel) {
        CHECK_EQ(layout.left_panel.width, 0.0f);
        CHECK_EQ(layout.left_splitter.width, 0.0f);
    } else {
        CHECK(layout.left_panel.width > 0.0f);
    }

    if (!is_markdown || chapters_collapsed) {
        CHECK_EQ(layout.show_chapters_panel, false);
    }

    if (!layout.show_chapters_panel) {
        CHECK_EQ(layout.chapters_panel.width, 0.0f);
        CHECK_EQ(layout.chapters_splitter.width, 0.0f);
    } else {
        CHECK(layout.chapters_panel.width > 0.0f);
    }

    if (layout.show_left_panel || layout.show_chapters_panel) {
        CHECK(layout.middle_panel.width >= metrics.min_middle_width);
    }

    if (max_w < std::numeric_limits<float>::max()) {
        const double sum_d = static_cast<double>(layout.left_panel.width) +
                             static_cast<double>(layout.left_splitter.width) +
                             static_cast<double>(layout.middle_panel.width) +
                             static_cast<double>(layout.chapters_splitter.width) +
                             static_cast<double>(layout.chapters_panel.width);
        CHECK(width_conserved(max_w, sum_d));
    }

    const float expected_content_h = expected_span(layout.title_bar.height, max_h);
    const std::array<RectDip, 5> content_band = {
        layout.left_panel,
        layout.left_splitter,
        layout.middle_panel,
        layout.chapters_splitter,
        layout.chapters_panel,
    };
    check_contiguous_content_band(_ctx, content_band.data(), content_band.size(),
                                  layout.title_bar.height, expected_content_h, max_w);
}

void check_popout_invariants(pin_notes::test::TestContext& _ctx,
                             const PopOutWindowLayout& layout,
                             SizeDip client_size,
                             bool is_markdown,
                             bool chapters_collapsed,
                             const LayoutMetrics& metrics) {
    const float max_w = client_size.width;
    const float max_h = client_size.height;
    const std::array<RectDip, 4> rects = {
        layout.title_bar,
        layout.middle_panel,
        layout.chapters_splitter,
        layout.chapters_panel,
    };

    for (const RectDip& r : rects) {
        CHECK(rect_within(r, max_w, max_h));
    }
    for (std::size_t i = 0; i < rects.size(); ++i) {
        for (std::size_t j = i + 1; j < rects.size(); ++j) {
            CHECK(!rects_overlap(rects[i], rects[j]));
        }
    }

    if (!is_markdown || chapters_collapsed) {
        CHECK_EQ(layout.show_chapters_panel, false);
    }

    if (!layout.show_chapters_panel) {
        CHECK_EQ(layout.chapters_panel.width, 0.0f);
        CHECK_EQ(layout.chapters_splitter.width, 0.0f);
    } else {
        CHECK(layout.chapters_panel.width > 0.0f);
        CHECK(layout.middle_panel.width >= metrics.min_middle_width);
    }

    if (max_w < std::numeric_limits<float>::max()) {
        const double sum_d = static_cast<double>(layout.middle_panel.width) +
                             static_cast<double>(layout.chapters_splitter.width) +
                             static_cast<double>(layout.chapters_panel.width);
        CHECK(width_conserved(max_w, sum_d));
    }

    const float expected_content_h = expected_span(layout.title_bar.height, max_h);
    const std::array<RectDip, 3> content_band = {
        layout.middle_panel,
        layout.chapters_splitter,
        layout.chapters_panel,
    };
    check_contiguous_content_band(_ctx, content_band.data(), content_band.size(),
                                  layout.title_bar.height, expected_content_h, max_w);
}

ChromeHitZone oracle_caption_hit_test(PointPx pt,
                                      const std::vector<RectPx>& rects) noexcept {
    const std::int64_t px = static_cast<std::int64_t>(pt.x);
    const std::int64_t py = static_cast<std::int64_t>(pt.y);
    for (const RectPx& r : rects) {
        if (r.width <= 0 || r.height <= 0) {
            continue;
        }
        const std::int64_t x0 = static_cast<std::int64_t>(r.x);
        const std::int64_t y0 = static_cast<std::int64_t>(r.y);
        const std::int64_t x1 = x0 + static_cast<std::int64_t>(r.width);
        const std::int64_t y1 = y0 + static_cast<std::int64_t>(r.height);
        if (px >= x0 && px < x1 && py >= y0 && py < y1) {
            return ChromeHitZone::Client;
        }
    }
    return ChromeHitZone::Caption;
}

}  // namespace

TEST(LayoutModel, FloatPrecisionAndHugeCoordinateSweep_MaintainsContainmentNonOverlapAndBudget) {
    constexpr float kFltMax = std::numeric_limits<float>::max();

    // Phase 1: Non-dyadic fractional metrics swept across threshold neighborhoods.
    const LayoutMetrics frac_metrics{31.7f, 239.3f, 219.7f, 279.9f, 1.1f};
    const std::array<float, 3> thresholds = {741.1f, 520.3f, 500.7f};
    const std::array<bool, 2> bool_vals = {false, true};

    for (float t : thresholds) {
        const std::array<float, 3> sweep_widths = {
            std::nextafter(t, 0.0f),
            t,
            std::nextafter(t, 1000.0f),
        };
        for (float w : sweep_widths) {
            const SizeDip sz{w, 600.0f};
            for (bool is_md : bool_vals) {
                const NoteFormat fmt = is_md ? NoteFormat::Markdown : NoteFormat::PlainText;
                for (bool collapsed : bool_vals) {
                    const ChaptersVisibility vis =
                        collapsed ? ChaptersVisibility::Collapsed : ChaptersVisibility::Expanded;
                    const MainWindowLayout main_l =
                        compute_main_layout(sz, fmt, vis, frac_metrics);
                    check_main_invariants(_ctx, main_l, sz, is_md, collapsed, frac_metrics);

                    const PopOutWindowLayout pop_l =
                        compute_popout_layout(sz, fmt, vis, frac_metrics);
                    check_popout_invariants(_ctx, pop_l, sz, is_md, collapsed, frac_metrics);
                }
            }
        }
    }

    // Tiny sub-ULP splitter disappears cleanly without collapsing adjacent panels.
    const LayoutMetrics sub_ulp_metrics{32.0f, 240.0f, 220.0f, 280.0f, 1e-7f};
    const SizeDip sub_ulp_size{1000.0f, 600.0f};
    const MainWindowLayout sub_ulp_main = compute_main_layout(
        sub_ulp_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, sub_ulp_metrics);
    CHECK_EQ(sub_ulp_main.show_left_panel, true);
    CHECK_EQ(sub_ulp_main.show_chapters_panel, true);
    CHECK(sub_ulp_main.left_splitter == RectDip{});
    CHECK(sub_ulp_main.chapters_splitter == RectDip{});
    check_main_invariants(_ctx, sub_ulp_main, sub_ulp_size, true, false, sub_ulp_metrics);

    const PopOutWindowLayout sub_ulp_pop = compute_popout_layout(
        sub_ulp_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, sub_ulp_metrics);
    CHECK_EQ(sub_ulp_pop.show_chapters_panel, true);
    CHECK(sub_ulp_pop.chapters_splitter == RectDip{});
    check_popout_invariants(_ctx, sub_ulp_pop, sub_ulp_size, true, false, sub_ulp_metrics);

    // Phase 2: Powers-of-two large widths and double-to-float overflow guard.
    const LayoutMetrics default_metrics{};
    const std::array<float, 5> large_widths = {
        8388608.0f,
        16777216.0f,
        33554432.0f,
        67108864.0f,
        kFltMax,
    };
    for (float lw : large_widths) {
        const SizeDip large_sz{lw, 600.0f};
        const MainWindowLayout main_large = compute_main_layout(
            large_sz, NoteFormat::Markdown, ChaptersVisibility::Expanded, default_metrics);
        const PopOutWindowLayout pop_large = compute_popout_layout(
            large_sz, NoteFormat::Markdown, ChaptersVisibility::Expanded, default_metrics);
        if (lw == kFltMax) {
            CHECK_EQ(main_large.show_chapters_panel, false);
            CHECK_EQ(pop_large.show_chapters_panel, false);
        }
        check_main_invariants(_ctx, main_large, large_sz, true, false, default_metrics);
        check_popout_invariants(_ctx, pop_large, large_sz, true, false, default_metrics);
    }

    const LayoutMetrics overflow_metrics{32.0f, 1e38f, 220.0f, 1e30f, 3e38f};
    const SizeDip flt_max_size{kFltMax, 600.0f};
    const MainWindowLayout overflow_main = compute_main_layout(
        flt_max_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, overflow_metrics);
    CHECK_EQ(overflow_main.show_left_panel, false);
    check_main_invariants(_ctx, overflow_main, flt_max_size, true, false, overflow_metrics);

    const PopOutWindowLayout overflow_pop = compute_popout_layout(
        flt_max_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, overflow_metrics);
    check_popout_invariants(_ctx, overflow_pop, flt_max_size, true, false, overflow_metrics);

    // Phase 3: Seeded 2,000-step resize-drag micro-soak mixing small and huge widths.
    std::mt19937_64 rng(0x4C41594F555401ULL);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_int_distribution<int> special_pick(0, 9);
    std::uniform_real_distribution<float> small_dim(0.0f, 1200.0f);
    std::uniform_real_distribution<float> huge_dim(8000000.0f, 16777216.0f);
    std::uniform_real_distribution<float> title_dist(0.0f, 80.0f);
    std::uniform_real_distribution<float> panel_dist(0.0f, 400.0f);
    std::uniform_real_distribution<float> min_mid_dist(0.0f, 500.0f);
    std::uniform_real_distribution<float> split_dist(0.0f, 8.0f);

    const std::size_t failures_before_soak = _ctx.failures.size();
    for (int step = 0; step < 2000; ++step) {
        const float w = (coin(rng) == 0) ? small_dim(rng) : huge_dim(rng);
        const float h = (coin(rng) == 0) ? small_dim(rng) : huge_dim(rng);
        const SizeDip sz{w, h};
        const bool is_md = (coin(rng) != 0);
        const bool collapsed = (coin(rng) != 0);
        const NoteFormat fmt = is_md ? NoteFormat::Markdown : NoteFormat::PlainText;
        const ChaptersVisibility vis =
            collapsed ? ChaptersVisibility::Collapsed : ChaptersVisibility::Expanded;
        const int special = special_pick(rng);
        const float left_w = (special == 0) ? 0.0f : panel_dist(rng);
        const float split_w = (special == 1) ? 0.0f : split_dist(rng);
        const LayoutMetrics m{
            title_dist(rng),
            left_w,
            panel_dist(rng),
            min_mid_dist(rng),
            split_w,
        };

        const MainWindowLayout main_step = compute_main_layout(sz, fmt, vis, m);
        check_main_invariants(_ctx, main_step, sz, is_md, collapsed, m);

        const PopOutWindowLayout pop_step = compute_popout_layout(sz, fmt, vis, m);
        check_popout_invariants(_ctx, pop_step, sz, is_md, collapsed, m);

        if (_ctx.failures.size() != failures_before_soak) {
            break;
        }
    }
}

TEST(LayoutModel, ChromeHitTest_ExhaustiveGridDpiIntMaxAndCaptionOrderIndependence) {
    // Phase 1: Exhaustive pixel grids across standard Windows DPI scales.
    const std::array<SizePx, 8> grid_sizes = {
        SizePx{1, 1},
        SizePx{2, 2},
        SizePx{11, 11},
        SizePx{12, 12},
        SizePx{13, 13},
        SizePx{10, 40},
        SizePx{40, 10},
        SizePx{48, 48},
    };
    const std::array<float, 8> dpi_scales = {
        1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 3.0f,
    };
    const std::array<bool, 2> max_states = {false, true};

    for (const SizePx& sz : grid_sizes) {
        for (float dpi : dpi_scales) {
            for (bool is_max : max_states) {
                const ChromeHitConfig cfg{6, 32, dpi, is_max};
                bool saw_none = false;
                bool saw_invalid_max_zone = false;
                int count_top_left = 0;
                int count_top_right = 0;
                int count_bottom_left = 0;
                int count_bottom_right = 0;
                int count_left = 0;
                int count_right = 0;
                int count_top = 0;
                int count_bottom = 0;

                for (int y = 0; y < sz.height; ++y) {
                    for (int x = 0; x < sz.width; ++x) {
                        const ChromeHitZone zone = hit_test_chrome(sz, PointPx{x, y}, cfg);
                        if (zone == ChromeHitZone::None) {
                            saw_none = true;
                        }
                        if (is_max && zone != ChromeHitZone::Caption &&
                            zone != ChromeHitZone::Client) {
                            saw_invalid_max_zone = true;
                        }
                        if (sz.width == 48 && sz.height == 48 && !is_max) {
                            switch (zone) {
                                case ChromeHitZone::TopLeft:
                                    ++count_top_left;
                                    break;
                                case ChromeHitZone::TopRight:
                                    ++count_top_right;
                                    break;
                                case ChromeHitZone::BottomLeft:
                                    ++count_bottom_left;
                                    break;
                                case ChromeHitZone::BottomRight:
                                    ++count_bottom_right;
                                    break;
                                case ChromeHitZone::Left:
                                    ++count_left;
                                    break;
                                case ChromeHitZone::Right:
                                    ++count_right;
                                    break;
                                case ChromeHitZone::Top:
                                    ++count_top;
                                    break;
                                case ChromeHitZone::Bottom:
                                    ++count_bottom;
                                    break;
                                default:
                                    break;
                            }
                        }
                    }
                }

                CHECK_EQ(saw_none, false);
                CHECK_EQ(saw_invalid_max_zone, false);

                if (sz.width == 48 && sz.height == 48 && !is_max) {
                    const int border_px =
                        static_cast<int>(std::round(6.0 * static_cast<double>(dpi)));
                    const int expected_corner = border_px * border_px;
                    const int expected_edge = border_px * (48 - 2 * border_px);
                    CHECK_EQ(count_top_left, expected_corner);
                    CHECK_EQ(count_top_right, expected_corner);
                    CHECK_EQ(count_bottom_left, expected_corner);
                    CHECK_EQ(count_bottom_right, expected_corner);
                    CHECK_EQ(count_left, expected_edge);
                    CHECK_EQ(count_right, expected_edge);
                    CHECK_EQ(count_top, expected_edge);
                    CHECK_EQ(count_bottom, expected_edge);
                }
            }
        }
    }

    // Exact half-way rounding checks at 125%, 175%, and 225% DPI.
    struct DpiProbe {
        float dpi;
        int border;
        int caption;
    };
    const std::array<DpiProbe, 3> dpi_probes = {
        DpiProbe{1.25f, 8, 40},
        DpiProbe{1.75f, 11, 56},
        DpiProbe{2.25f, 14, 72},
    };
    const SizePx probe_size{200, 200};
    for (const DpiProbe& p : dpi_probes) {
        const ChromeHitConfig cfg{6, 32, p.dpi, false};
        CHECK_EQ(hit_test_chrome(probe_size, PointPx{p.border - 1, p.border - 1}, cfg),
                 ChromeHitZone::TopLeft);
        CHECK_EQ(hit_test_chrome(probe_size, PointPx{p.border, p.border}, cfg),
                 ChromeHitZone::Caption);
        CHECK_EQ(hit_test_chrome(probe_size, PointPx{p.border, p.caption - 1}, cfg),
                 ChromeHitZone::Caption);
        CHECK_EQ(hit_test_chrome(probe_size, PointPx{p.border, p.caption}, cfg),
                 ChromeHitZone::Client);
    }

    // Phase 2: INT_MAX window/rect overflow safety and FLT_MAX DPI clamping.
    constexpr int kIntMax = std::numeric_limits<int>::max();
    constexpr int kIntMin = std::numeric_limits<int>::min();
    const SizePx huge_win{kIntMax, kIntMax};
    const std::array<RectPx, 2> huge_rects = {
        RectPx{kIntMax - 2, 0, 100, 40},
        RectPx{kIntMin, 0, kIntMax, 40},
    };

    const ChromeHitConfig huge_max_cfg{6, 32, 1.0f, true};
    CHECK_EQ(hit_test_chrome(huge_win, PointPx{kIntMax - 1, 10}, huge_max_cfg, huge_rects),
             ChromeHitZone::Client);
    CHECK_EQ(hit_test_chrome(huge_win, PointPx{kIntMax - 3, 10}, huge_max_cfg, huge_rects),
             ChromeHitZone::Caption);

    const ChromeHitConfig huge_norm_cfg{6, 32, 1.0f, false};
    CHECK_EQ(hit_test_chrome(huge_win, PointPx{kIntMax - 7, 10}, huge_norm_cfg, huge_rects),
             ChromeHitZone::Caption);
    CHECK_EQ(hit_test_chrome(huge_win, PointPx{kIntMax - 6, 10}, huge_norm_cfg, huge_rects),
             ChromeHitZone::Right);

    const ChromeHitConfig flt_max_dpi_cfg{6, 32, std::numeric_limits<float>::max(), false};
    CHECK_EQ(hit_test_chrome(huge_win, PointPx{0, 0}, flt_max_dpi_cfg, huge_rects),
             ChromeHitZone::TopLeft);
    CHECK_EQ(hit_test_chrome(huge_win, PointPx{kIntMax - 1, kIntMax - 1}, flt_max_dpi_cfg,
                             huge_rects),
             ChromeHitZone::TopLeft);

    // Phase 3: 256-rect caption band order-independence and int64 reference oracle.
    std::mt19937_64 rng(0x4348524F4D4501ULL);
    std::uniform_int_distribution<int> x_dist(-20, 819);
    std::uniform_int_distribution<int> y_dist(-5, 44);
    std::uniform_int_distribution<int> w_dist(1, 60);
    std::uniform_int_distribution<int> h_dist(1, 12);
    std::uniform_int_distribution<int> neg_dist(-10, 0);
    std::uniform_int_distribution<int> kind_dist(0, 9);

    std::vector<RectPx> rects;
    rects.reserve(256);
    for (int i = 0; i < 256; ++i) {
        const int kind = kind_dist(rng);
        const int rx = x_dist(rng);
        const int ry = y_dist(rng);
        const int rw = (kind == 0) ? neg_dist(rng) : w_dist(rng);
        const int rh = (kind == 1) ? neg_dist(rng) : h_dist(rng);
        rects.push_back(RectPx{rx, ry, rw, rh});
    }
    const std::vector<RectPx> rev_rects(rects.rbegin(), rects.rend());

    const SizePx band_win{800, 600};
    const ChromeHitConfig band_cfg{6, 40, 1.0f, true};
    int client_hits = 0;
    int caption_hits = 0;
    bool all_match = true;

    for (int by = 0; by < 40 && all_match; ++by) {
        for (int bx = 0; bx < 800; ++bx) {
            const PointPx pt{bx, by};
            const ChromeHitZone fwd_zone = hit_test_chrome(band_win, pt, band_cfg, rects);
            const ChromeHitZone rev_zone = hit_test_chrome(band_win, pt, band_cfg, rev_rects);
            const ChromeHitZone ref_zone = oracle_caption_hit_test(pt, rects);

            if (fwd_zone != rev_zone || fwd_zone != ref_zone) {
                CHECK_EQ(fwd_zone, rev_zone);
                CHECK_EQ(fwd_zone, ref_zone);
                all_match = false;
                break;
            }
            if (ref_zone == ChromeHitZone::Client) {
                ++client_hits;
            } else {
                ++caption_hits;
            }
        }
    }

    CHECK(all_match);
    CHECK(client_hits > 0);
    CHECK(caption_hits > 0);
}
