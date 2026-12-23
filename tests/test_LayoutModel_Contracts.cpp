#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"
#include "core/TextUtils.hpp"

#include <array>
#include <concepts>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>

using namespace pin_notes::core;

namespace {

template <typename... Args>
concept MainLayoutCallable = requires(Args&&... args) {
    { compute_main_layout(std::forward<Args>(args)...) } noexcept
        -> std::same_as<MainWindowLayout>;
};

template <typename... Args>
concept PopOutLayoutCallable = requires(Args&&... args) {
    { compute_popout_layout(std::forward<Args>(args)...) } noexcept
        -> std::same_as<PopOutWindowLayout>;
};

}  // namespace

TEST(LayoutModel, TypedEnumSignatures_RejectSwapsBoolsIntsAndPreserveDefaultMetricsNoexcept) {
    // Scoped-enum isolation.
    static_assert(!std::is_same_v<NoteFormat, ChaptersVisibility>);
    static_assert(std::is_enum_v<NoteFormat>);
    static_assert(std::is_enum_v<ChaptersVisibility>);
    static_assert(!std::is_convertible_v<bool, NoteFormat>);
    static_assert(!std::is_convertible_v<bool, ChaptersVisibility>);
    static_assert(!std::is_convertible_v<NoteFormat, bool>);
    static_assert(!std::is_convertible_v<ChaptersVisibility, bool>);
    static_assert(!std::is_convertible_v<NoteFormat, ChaptersVisibility>);
    static_assert(!std::is_convertible_v<ChaptersVisibility, NoteFormat>);
    static_assert(!std::is_convertible_v<int, NoteFormat>);
    static_assert(!std::is_convertible_v<int, ChaptersVisibility>);

    // Positive callability: 3-arg default metrics and 4-arg explicit metrics, both noexcept.
    static_assert(MainLayoutCallable<SizeDip, NoteFormat, ChaptersVisibility>);
    static_assert(MainLayoutCallable<SizeDip, NoteFormat, ChaptersVisibility, const LayoutMetrics&>);
    static_assert(PopOutLayoutCallable<SizeDip, NoteFormat, ChaptersVisibility>);
    static_assert(
        PopOutLayoutCallable<SizeDip, NoteFormat, ChaptersVisibility, const LayoutMetrics&>);

    // Negative rejection (3-arg and 4-arg) for compute_main_layout.
    static_assert(!MainLayoutCallable<SizeDip, ChaptersVisibility, NoteFormat>);
    static_assert(
        !MainLayoutCallable<SizeDip, ChaptersVisibility, NoteFormat, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, bool, bool>);
    static_assert(!MainLayoutCallable<SizeDip, bool, bool, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, NoteFormat, bool>);
    static_assert(!MainLayoutCallable<SizeDip, NoteFormat, bool, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, bool, ChaptersVisibility>);
    static_assert(!MainLayoutCallable<SizeDip, bool, ChaptersVisibility, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, int, int>);
    static_assert(!MainLayoutCallable<SizeDip, int, int, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, NoteFormat, int>);
    static_assert(!MainLayoutCallable<SizeDip, NoteFormat, int, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, int, ChaptersVisibility>);
    static_assert(!MainLayoutCallable<SizeDip, int, ChaptersVisibility, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, NoteFormat, NoteFormat>);
    static_assert(!MainLayoutCallable<SizeDip, NoteFormat, NoteFormat, const LayoutMetrics&>);
    static_assert(!MainLayoutCallable<SizeDip, ChaptersVisibility, ChaptersVisibility>);
    static_assert(
        !MainLayoutCallable<SizeDip, ChaptersVisibility, ChaptersVisibility, const LayoutMetrics&>);

    // Negative rejection (3-arg and 4-arg) for compute_popout_layout.
    static_assert(!PopOutLayoutCallable<SizeDip, ChaptersVisibility, NoteFormat>);
    static_assert(
        !PopOutLayoutCallable<SizeDip, ChaptersVisibility, NoteFormat, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, bool, bool>);
    static_assert(!PopOutLayoutCallable<SizeDip, bool, bool, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, NoteFormat, bool>);
    static_assert(!PopOutLayoutCallable<SizeDip, NoteFormat, bool, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, bool, ChaptersVisibility>);
    static_assert(!PopOutLayoutCallable<SizeDip, bool, ChaptersVisibility, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, int, int>);
    static_assert(!PopOutLayoutCallable<SizeDip, int, int, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, NoteFormat, int>);
    static_assert(!PopOutLayoutCallable<SizeDip, NoteFormat, int, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, int, ChaptersVisibility>);
    static_assert(!PopOutLayoutCallable<SizeDip, int, ChaptersVisibility, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, NoteFormat, NoteFormat>);
    static_assert(!PopOutLayoutCallable<SizeDip, NoteFormat, NoteFormat, const LayoutMetrics&>);
    static_assert(!PopOutLayoutCallable<SizeDip, ChaptersVisibility, ChaptersVisibility>);
    static_assert(!PopOutLayoutCallable<SizeDip,
                                        ChaptersVisibility,
                                        ChaptersVisibility,
                                        const LayoutMetrics&>);

    // Runtime default-argument parity checks.
    CHECK(compute_main_layout(SizeDip{960.0f, 640.0f},
                              NoteFormat::Markdown,
                              ChaptersVisibility::Expanded) ==
          compute_main_layout(SizeDip{960.0f, 640.0f},
                              NoteFormat::Markdown,
                              ChaptersVisibility::Expanded,
                              LayoutMetrics{}));
    CHECK(compute_popout_layout(SizeDip{520.0f, 480.0f},
                                NoteFormat::Markdown,
                                ChaptersVisibility::Expanded) ==
          compute_popout_layout(SizeDip{520.0f, 480.0f},
                                NoteFormat::Markdown,
                                ChaptersVisibility::Expanded,
                                LayoutMetrics{}));
}

TEST(LayoutModel, DetectNoteFormatToLayout_AdversarialPathsAndPlainTextCollapseParity) {
    // Arrange
    const SizeDip main_size{960.0f, 640.0f};
    const SizeDip pop_size{520.0f, 480.0f};

    const MainWindowLayout main_md_expanded_ref =
        compute_main_layout(main_size, NoteFormat::Markdown, ChaptersVisibility::Expanded);
    const MainWindowLayout main_md_collapsed_ref =
        compute_main_layout(main_size, NoteFormat::Markdown, ChaptersVisibility::Collapsed);
    const MainWindowLayout main_plain_ref =
        compute_main_layout(main_size, NoteFormat::PlainText, ChaptersVisibility::Expanded);
    const MainWindowLayout main_plain_collapsed_ref =
        compute_main_layout(main_size, NoteFormat::PlainText, ChaptersVisibility::Collapsed);

    const PopOutWindowLayout pop_md_expanded_ref =
        compute_popout_layout(pop_size, NoteFormat::Markdown, ChaptersVisibility::Expanded);
    const PopOutWindowLayout pop_md_collapsed_ref =
        compute_popout_layout(pop_size, NoteFormat::Markdown, ChaptersVisibility::Collapsed);
    const PopOutWindowLayout pop_plain_ref =
        compute_popout_layout(pop_size, NoteFormat::PlainText, ChaptersVisibility::Expanded);
    const PopOutWindowLayout pop_plain_collapsed_ref =
        compute_popout_layout(pop_size, NoteFormat::PlainText, ChaptersVisibility::Collapsed);

    // Baseline parity: PlainText + Collapsed == PlainText + Expanded == Markdown + Collapsed.
    CHECK_EQ(main_md_expanded_ref.show_left_panel, true);
    CHECK_EQ(main_md_expanded_ref.show_chapters_panel, true);
    CHECK_EQ(main_md_expanded_ref.chapters_panel.width, 220.0f);
    CHECK_EQ(main_md_expanded_ref.chapters_splitter.width, 2.0f);

    CHECK_EQ(main_plain_ref.show_left_panel, true);
    CHECK_EQ(main_plain_ref.show_chapters_panel, false);
    CHECK(main_plain_ref.chapters_panel == RectDip{});
    CHECK(main_plain_ref.chapters_splitter == RectDip{});
    CHECK(main_plain_collapsed_ref == main_plain_ref);
    CHECK(main_md_collapsed_ref == main_plain_ref);

    CHECK_EQ(pop_md_expanded_ref.show_chapters_panel, true);
    CHECK_EQ(pop_md_expanded_ref.chapters_panel.width, 220.0f);
    CHECK_EQ(pop_md_expanded_ref.chapters_splitter.width, 2.0f);

    CHECK_EQ(pop_plain_ref.show_chapters_panel, false);
    CHECK(pop_plain_ref.chapters_panel == RectDip{});
    CHECK(pop_plain_ref.chapters_splitter == RectDip{});
    CHECK(pop_plain_collapsed_ref == pop_plain_ref);
    CHECK(pop_md_collapsed_ref == pop_plain_ref);

    struct FormatLayoutCase {
        NoteKind kind;
        std::string_view title_or_path;
        NoteFormat expected_format;
        bool expect_chapters_when_expanded;
    };

    constexpr std::array<FormatLayoutCase, 4> kCases = {{
        {NoteKind::Temporary, "scratch.txt", NoteFormat::Markdown, true},
        {NoteKind::Opened, "C:\\Docs\\todo.md", NoteFormat::Markdown, true},
        {NoteKind::Opened, "C:\\Docs\\NOTES.TXT", NoteFormat::PlainText, false},
        {NoteKind::Opened, "README", NoteFormat::Markdown, true},
    }};

    // Act / Assert
    for (const FormatLayoutCase& row : kCases) {
        const NoteFormat fmt = detect_note_format(row.kind, row.title_or_path);
        CHECK_EQ(fmt, row.expected_format);

        const MainWindowLayout main_exp =
            compute_main_layout(main_size, fmt, ChaptersVisibility::Expanded);
        const PopOutWindowLayout pop_exp =
            compute_popout_layout(pop_size, fmt, ChaptersVisibility::Expanded);
        CHECK_EQ(main_exp.show_left_panel, true);
        CHECK_EQ(main_exp.show_chapters_panel, row.expect_chapters_when_expanded);
        CHECK_EQ(pop_exp.show_chapters_panel, row.expect_chapters_when_expanded);
        if (row.expect_chapters_when_expanded) {
            CHECK(main_exp == main_md_expanded_ref);
            CHECK(pop_exp == pop_md_expanded_ref);
        } else {
            CHECK(main_exp == main_plain_ref);
            CHECK(pop_exp == pop_plain_ref);
        }

        const MainWindowLayout main_col =
            compute_main_layout(main_size, fmt, ChaptersVisibility::Collapsed);
        const PopOutWindowLayout pop_col =
            compute_popout_layout(pop_size, fmt, ChaptersVisibility::Collapsed);
        CHECK_EQ(main_col.show_chapters_panel, false);
        CHECK_EQ(pop_col.show_chapters_panel, false);
        CHECK(main_col == main_plain_ref);
        CHECK(pop_col == pop_plain_ref);
    }
}

TEST(LayoutModel, OutOfRangeEnumValues_NoteFormatFailsClosedAndChaptersFollowsLiteralContract) {
    // Arrange
    const SizeDip wide_main{960.0f, 640.0f};
    const SizeDip wide_pop{520.0f, 480.0f};
    const SizeDip narrow_main{743.0f, 600.0f};
    const SizeDip narrow_pop{501.0f, 480.0f};

    const MainWindowLayout main_plain_ref =
        compute_main_layout(wide_main, NoteFormat::PlainText, ChaptersVisibility::Expanded);
    const PopOutWindowLayout pop_plain_ref =
        compute_popout_layout(wide_pop, NoteFormat::PlainText, ChaptersVisibility::Expanded);
    const MainWindowLayout main_md_expanded_ref =
        compute_main_layout(wide_main, NoteFormat::Markdown, ChaptersVisibility::Expanded);
    const PopOutWindowLayout pop_md_expanded_ref =
        compute_popout_layout(wide_pop, NoteFormat::Markdown, ChaptersVisibility::Expanded);

    CHECK_EQ(main_plain_ref.show_left_panel, true);
    CHECK_EQ(main_plain_ref.show_chapters_panel, false);
    CHECK(main_plain_ref.chapters_panel == RectDip{});
    CHECK(main_plain_ref.chapters_splitter == RectDip{});
    CHECK_EQ(pop_plain_ref.show_chapters_panel, false);
    CHECK(pop_plain_ref.chapters_panel == RectDip{});
    CHECK(pop_plain_ref.chapters_splitter == RectDip{});

    CHECK_EQ(main_md_expanded_ref.show_chapters_panel, true);
    CHECK_EQ(main_md_expanded_ref.chapters_panel.width, 220.0f);
    CHECK_EQ(main_md_expanded_ref.chapters_splitter.width, 2.0f);
    CHECK_EQ(pop_md_expanded_ref.show_chapters_panel, true);
    CHECK_EQ(pop_md_expanded_ref.chapters_panel.width, 220.0f);
    CHECK_EQ(pop_md_expanded_ref.chapters_splitter.width, 2.0f);

    const std::array<int, 5> raw_values = {{
        std::numeric_limits<int>::min(),
        -1,
        2,
        99,
        std::numeric_limits<int>::max(),
    }};

    // Act / Assert
    for (int raw : raw_values) {
        const auto bad_fmt = static_cast<NoteFormat>(raw);
        const auto bad_vis = static_cast<ChaptersVisibility>(raw);

        // 1. Out-of-range NoteFormat fails closed regardless of ChaptersVisibility.
        const std::array<ChaptersVisibility, 3> vis_cases = {{
            ChaptersVisibility::Expanded,
            ChaptersVisibility::Collapsed,
            bad_vis,
        }};
        for (ChaptersVisibility vis : vis_cases) {
            CHECK(compute_main_layout(wide_main, bad_fmt, vis) == main_plain_ref);
            CHECK(compute_popout_layout(wide_pop, bad_fmt, vis) == pop_plain_ref);
        }

        // 2. PlainText with out-of-range ChaptersVisibility still omits Chapters.
        CHECK(compute_main_layout(wide_main, NoteFormat::PlainText, bad_vis) == main_plain_ref);
        CHECK(compute_popout_layout(wide_pop, NoteFormat::PlainText, bad_vis) == pop_plain_ref);

        // 3. Markdown with out-of-range ChaptersVisibility fails closed symmetrically at wide sizes.
        CHECK(compute_main_layout(wide_main, NoteFormat::Markdown, bad_vis) == main_plain_ref);
        CHECK(compute_popout_layout(wide_pop, NoteFormat::Markdown, bad_vis) == pop_plain_ref);

        // 4. Width collapse still wins at 1 DIP below threshold.
        const MainWindowLayout narrow_main_l =
            compute_main_layout(narrow_main, NoteFormat::Markdown, bad_vis);
        CHECK_EQ(narrow_main_l.show_left_panel, true);
        CHECK_EQ(narrow_main_l.show_chapters_panel, false);
        CHECK(narrow_main_l.chapters_panel == RectDip{});
        CHECK(narrow_main_l.chapters_splitter == RectDip{});

        const PopOutWindowLayout narrow_pop_l =
            compute_popout_layout(narrow_pop, NoteFormat::Markdown, bad_vis);
        CHECK_EQ(narrow_pop_l.show_chapters_panel, false);
        CHECK(narrow_pop_l.chapters_panel == RectDip{});
        CHECK(narrow_pop_l.chapters_splitter == RectDip{});
    }
}

TEST(LayoutModel, SubUlpChaptersPanel_SuppressesEmptyPanelAndPhantomSplitter) {
    // Arrange
    struct SubUlpCase {
        float chapters_w;
        float split_w;
    };

    constexpr std::array<SubUlpCase, 4> kCases = {{
        {1e-7f, 2.0f},
        {1e-7f, 0.0f},
        {std::numeric_limits<float>::denorm_min(), 2.0f},
        {std::numeric_limits<float>::denorm_min(), 0.0f},
    }};
    const SizeDip client{1000.0f, 600.0f};

    // Act / Assert
    for (const SubUlpCase& row : kCases) {
        const LayoutMetrics metrics{32.0f, 240.0f, row.chapters_w, 280.0f, row.split_w};

        const MainWindowLayout main_l = compute_main_layout(
            client, NoteFormat::Markdown, ChaptersVisibility::Expanded, metrics);
        CHECK_EQ(main_l.show_left_panel, true);
        CHECK(main_l.left_panel == (RectDip{0.0f, 32.0f, 240.0f, 568.0f}));
        CHECK(main_l.left_splitter ==
              (row.split_w > 0.0f ? RectDip{240.0f, 32.0f, 2.0f, 568.0f} : RectDip{}));
        CHECK_EQ(main_l.show_chapters_panel, false);
        CHECK(main_l.chapters_splitter == RectDip{});
        CHECK(main_l.chapters_panel == RectDip{});
        CHECK(main_l.middle_panel ==
              (RectDip{240.0f + row.split_w, 32.0f, 760.0f - row.split_w, 568.0f}));

        const PopOutWindowLayout pop_l = compute_popout_layout(
            client, NoteFormat::Markdown, ChaptersVisibility::Expanded, metrics);
        CHECK_EQ(pop_l.show_chapters_panel, false);
        CHECK(pop_l.chapters_splitter == RectDip{});
        CHECK(pop_l.chapters_panel == RectDip{});
        CHECK(pop_l.middle_panel == (RectDip{0.0f, 32.0f, 1000.0f, 568.0f}));
    }
}
