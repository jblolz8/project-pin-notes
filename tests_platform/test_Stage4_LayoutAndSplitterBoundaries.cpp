#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "ui/Theme.hpp"

#include <array>
#include <cmath>
#include <limits>

namespace {

bool is_finite_rect(const pin_notes::core::RectDip& r) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) &&
           std::isfinite(r.height);
}

bool is_finite_non_negative_rect(const pin_notes::core::RectDip& r) noexcept {
    return is_finite_rect(r) && r.width >= 0.0f && r.height >= 0.0f;
}

bool is_valid_non_empty_panel(const pin_notes::core::RectDip& r) noexcept {
    return is_finite_rect(r) && !r.empty() && r.width > 0.0f && r.height > 0.0f;
}

}  // namespace

TEST(Stage4_LayoutAndSplitter,
     SplitterDragMath_ExtremeIntAndFloatBounds_NoOverflowOrInvalidClamp) {
    using pin_notes::ui::compute_splitter_drag_width_dip;

    constexpr int kClientW = 1000;
    constexpr int kStartW = 240;
    constexpr int kMinW = 140;
    constexpr int kMaxW = 420;
    constexpr int kIntMin = std::numeric_limits<int>::min();
    constexpr int kIntMax = std::numeric_limits<int>::max();
    constexpr float kDenormMin = std::numeric_limits<float>::denorm_min();
    constexpr float kFloatMax = std::numeric_limits<float>::max();
    constexpr float kQuietNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float kPosInf = std::numeric_limits<float>::infinity();
    constexpr float kNegInf = -std::numeric_limits<float>::infinity();

    // 1. Signed int subtraction overflow inputs (current_x - start_x exceeds int32 range).
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 1, kIntMin, kStartW, 1.0f,
                                             0.0f, kMinW, kMaxW),
             kMinW);
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, -1, kIntMax, kStartW, 1.0f,
                                             0.0f, kMinW, kMaxW),
             kMaxW);

    // 2. Subnormal dpi_scale saturates cleanly to [min_width_dip, max_width_dip].
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, kDenormMin, false, 200, 201, kStartW, 1.0f,
                                             0.0f, kMinW, kMaxW),
             kMaxW);
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, kDenormMin, false, 200, 199, kStartW, 1.0f,
                                             0.0f, kMinW, kMaxW),
             kMinW);

    // 3. Huge other_panel_plus_splitter_dip saturates max_avail to lo (kMinW).
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 250, kStartW, 1.0f,
                                             kFloatMax, kMinW, kMaxW),
             kMinW);

    // 4. Extreme start_width_dip clamps cleanly without overflow.
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 300, kIntMax, 1.0f, 0.0f,
                                             kMinW, kMaxW),
             kMaxW);
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 100, kIntMin, 1.0f, 0.0f,
                                             kMinW, kMaxW),
             kMinW);

    // 5. Non-finite sign falls back to std::clamp(start_width_dip, lo, hi).
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 220, kStartW, kQuietNaN,
                                             0.0f, kMinW, kMaxW),
             kStartW);
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 220, kStartW, kPosInf,
                                             0.0f, kMinW, kMaxW),
             kStartW);
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 220, kStartW, kNegInf,
                                             0.0f, kMinW, kMaxW),
             kStartW);

    // 6. Negative zero dpi_scale, tiny client width, and inverted [min, max] bounds.
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, -0.0f, false, 200, 260, kStartW, 1.0f, 0.0f,
                                             kMinW, kMaxW),
             kStartW);
    CHECK_EQ(compute_splitter_drag_width_dip(1, 1.0f, false, 200, 260, kStartW, 1.0f, 0.0f, kMinW,
                                             kMaxW),
             kMinW);
    CHECK_EQ(compute_splitter_drag_width_dip(kClientW, 1.0f, false, 200, 260, kStartW, 1.0f, 0.0f,
                                             kMaxW, kMinW),
             300);
}

TEST(Stage4_LayoutAndSplitter,
     Win98Layout_RestoredVsMaximizedAndTxtPanelOmission_ExactChromeInsets) {
    using pin_notes::core::ChaptersVisibility;
    using pin_notes::core::MainWindowLayout;
    using pin_notes::core::NoteFormat;
    using pin_notes::core::PopOutWindowLayout;
    using pin_notes::core::SizeDip;
    using pin_notes::ui::Win98ChromeMetrics;
    using pin_notes::ui::compute_win98_main_layout;
    using pin_notes::ui::compute_win98_popout_layout;
    using pin_notes::ui::win98_chrome_metrics;

    // Chrome metrics for restored vs maximized windows.
    const Win98ChromeMetrics restored_cm = win98_chrome_metrics(false);
    CHECK_EQ(restored_cm.outer_inset_dip, 4.0f);
    CHECK_EQ(restored_cm.caption_height_dip, 22);

    const Win98ChromeMetrics max_cm = win98_chrome_metrics(true);
    CHECK_EQ(max_cm.outer_inset_dip, 0.0f);
    CHECK_EQ(max_cm.caption_height_dip, 18);

    constexpr SizeDip kClientDip{960.0f, 640.0f};
    constexpr std::array<bool, 2> kMaxStates{false, true};

    for (const bool maximized : kMaxStates) {
        const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
        const float inset = cm.outer_inset_dip;
        const float content_y = inset + cm.title_strip_dip + cm.title_gap_dip;
        const float content_bottom = kClientDip.height - inset;
        const float right_edge = kClientDip.width - inset;

        // Markdown + Expanded + left panel open: all 3 panels and 2 splitters visible and exact.
        const MainWindowLayout md_main = compute_win98_main_layout(
            kClientDip, NoteFormat::Markdown, ChaptersVisibility::Expanded, maximized, false);
        CHECK(md_main.show_left_panel);
        CHECK(md_main.show_chapters_panel);
        CHECK(is_valid_non_empty_panel(md_main.title_bar));
        CHECK_EQ(md_main.title_bar.x, inset);
        CHECK_EQ(md_main.title_bar.y, inset);
        CHECK_EQ(md_main.title_bar.width, kClientDip.width - inset * 2.0f);
        CHECK_EQ(md_main.title_bar.height, cm.title_strip_dip);
        CHECK(md_main.title_bar.y + md_main.title_bar.height <= content_y);

        const std::array<pin_notes::core::RectDip, 5> panels{
            md_main.left_panel,
            md_main.left_splitter,
            md_main.middle_panel,
            md_main.chapters_splitter,
            md_main.chapters_panel,
        };
        for (const auto& panel : panels) {
            CHECK(is_valid_non_empty_panel(panel));
            CHECK_EQ(panel.y, content_y);
            CHECK_EQ(panel.y + panel.height, content_bottom);
        }

        CHECK_EQ(md_main.left_panel.x, inset);
        CHECK(md_main.left_panel.x + md_main.left_panel.width <= md_main.left_splitter.x);
        CHECK(md_main.left_splitter.x + md_main.left_splitter.width <= md_main.middle_panel.x);
        CHECK(md_main.middle_panel.x + md_main.middle_panel.width <=
              md_main.chapters_splitter.x);
        CHECK(md_main.chapters_splitter.x + md_main.chapters_splitter.width <=
              md_main.chapters_panel.x);
        CHECK_EQ(md_main.chapters_panel.x + md_main.chapters_panel.width, right_edge);

        // PlainText + Expanded: chapters panel and splitter omitted in both main and pop-out.
        const MainWindowLayout txt_main = compute_win98_main_layout(
            kClientDip, NoteFormat::PlainText, ChaptersVisibility::Expanded, maximized);
        CHECK(!txt_main.show_chapters_panel);
        CHECK(txt_main.chapters_panel.empty());
        CHECK(txt_main.chapters_splitter.empty());
        CHECK_EQ(txt_main.middle_panel.x + txt_main.middle_panel.width, right_edge);

        const PopOutWindowLayout txt_popout = compute_win98_popout_layout(
            kClientDip, NoteFormat::PlainText, ChaptersVisibility::Expanded, maximized);
        CHECK(!txt_popout.show_chapters_panel);
        CHECK(txt_popout.chapters_panel.empty());
        CHECK(txt_popout.chapters_splitter.empty());
        CHECK_EQ(txt_popout.title_bar.x, inset);
        CHECK_EQ(txt_popout.title_bar.y, inset);
        CHECK_EQ(txt_popout.middle_panel.x, inset);
        CHECK_EQ(txt_popout.middle_panel.x + txt_popout.middle_panel.width, right_edge);

        // Left panel collapsed on Markdown: left panel and splitter omitted cleanly.
        const MainWindowLayout collapsed_left = compute_win98_main_layout(
            kClientDip, NoteFormat::Markdown, ChaptersVisibility::Expanded, maximized, true);
        CHECK(!collapsed_left.show_left_panel);
        CHECK(collapsed_left.left_panel.empty());
        CHECK(collapsed_left.left_splitter.empty());
        CHECK(collapsed_left.show_chapters_panel);
        CHECK_EQ(collapsed_left.middle_panel.x, inset);
    }

    // Extreme tiny dimensions: every rect field stays finite with non-negative size.
    constexpr std::array<SizeDip, 3> kTinySizes{
        SizeDip{0.0f, 0.0f},
        SizeDip{1.0f, 1.0f},
        SizeDip{100.0f, 50.0f},
    };
    for (const SizeDip& sz : kTinySizes) {
        for (const bool maximized : kMaxStates) {
            const MainWindowLayout main = compute_win98_main_layout(
                sz, NoteFormat::Markdown, ChaptersVisibility::Expanded, maximized, false);
            CHECK(is_finite_non_negative_rect(main.title_bar));
            CHECK(is_finite_non_negative_rect(main.left_panel));
            CHECK(is_finite_non_negative_rect(main.left_splitter));
            CHECK(is_finite_non_negative_rect(main.middle_panel));
            CHECK(is_finite_non_negative_rect(main.chapters_splitter));
            CHECK(is_finite_non_negative_rect(main.chapters_panel));

            const PopOutWindowLayout popout = compute_win98_popout_layout(
                sz, NoteFormat::Markdown, ChaptersVisibility::Expanded, maximized);
            CHECK(is_finite_non_negative_rect(popout.title_bar));
            CHECK(is_finite_non_negative_rect(popout.middle_panel));
            CHECK(is_finite_non_negative_rect(popout.chapters_splitter));
            CHECK(is_finite_non_negative_rect(popout.chapters_panel));
        }
    }
}

TEST(Stage4_LayoutAndSplitter, SplitterHitRectPx_ExtremeDpiAndTightClampBounds_StaysWithinClamp) {
    using pin_notes::core::RectDip;
    using pin_notes::ui::compute_splitter_hit_rect_px;

    struct ClampBounds {
        int min_left;
        int max_right;
    };

    const RectDip splitter_dip{244.0f, 23.0f, 3.0f, 600.0f};
    const std::array<float, 9> kDpiScales{
        0.5f,
        1.0f,
        1.25f,
        1.5f,
        2.0f,
        3.0f,
        0.0f,
        -1.0f,
        std::numeric_limits<float>::quiet_NaN(),
    };
    constexpr std::array<ClampBounds, 3> kBounds{
        ClampBounds{240, 260},
        ClampBounds{245, 245},
        ClampBounds{0, 2000},
    };

    for (const float dpi_scale : kDpiScales) {
        const bool valid_dpi = std::isfinite(dpi_scale) && dpi_scale > 0.0f;
        for (const ClampBounds& bounds : kBounds) {
            const RECT rc = compute_splitter_hit_rect_px(splitter_dip, dpi_scale, bounds.min_left,
                                                         bounds.max_right);
            if (!valid_dpi || bounds.max_right <= bounds.min_left) {
                CHECK_EQ(rc.left, LONG{0});
                CHECK_EQ(rc.top, LONG{0});
                CHECK_EQ(rc.right, LONG{0});
                CHECK_EQ(rc.bottom, LONG{0});
            } else {
                CHECK(rc.left >= static_cast<LONG>(bounds.min_left));
                CHECK(rc.right <= static_cast<LONG>(bounds.max_right));
                CHECK(rc.left <= rc.right);
                CHECK(rc.top <= rc.bottom);
            }
        }
    }
}
