#include "TestFramework.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "ui/NoteEditorHost.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <richedit.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::LineEnding;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::is_valid_utf8;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::normalize_to_cr;
using pin_notes::test_platform::ScopedCommandHost;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::Theme;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::should_default_to_edit_mode;

NoteRecord make_note(NoteId id,
                     std::string body,
                     LineEnding eol,
                     std::uint64_t revision = 1,
                     NoteKind kind = NoteKind::Opened) {
    return pin_notes::test_platform::make_editor_note(
        id, std::move(body), eol, revision, kind, "boundary.md");
}

CHARRANGE get_selection(HWND edit_hwnd) {
    return pin_notes::test_platform::get_editor_selection(edit_hwnd);
}

}  // namespace

TEST(Slice33_Boundaries, ControlCharsMixedEolNewlineOnlyAndPastedRtfHtmlPayloads) {
    // Arrange
    NoteEditorHost editor{};
    ScopedCommandHost host(L"BndPayloads", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), nullptr));

    std::size_t edit_calls = 0;
    std::string last_body;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
        ++edit_calls;
        last_body = std::move(body);
        return ++rev;
    });

    struct EdgePayload {
        std::string_view body;
        LineEnding eol;
    };
    constexpr std::array<EdgePayload, 8> kPayloads = {{
        // Newline-only / doubled-break buffers.
        {"\n", LineEnding::Lf},
        {"\r\n", LineEnding::Crlf},
        {"\r", LineEnding::Mixed},
        {"\r\r\n", LineEnding::Mixed},
        {"\n\r", LineEnding::Mixed},
        {"\r\n\r\n\r\n", LineEnding::Crlf},
        // RichEdit control/separator chars (VT, FF).
        {"a\vb\fc", LineEnding::Crlf},
        // Adversarial HTML/script/format-string/template literal.
        {"<b>html</b><script>alert(1)</script>{{tpl}}%s%n", LineEnding::Lf},
    }};

    // Act & Assert: edge payloads load identically to normalize_to_cr with zero false dirties.
    NoteId next_id = 1;
    const WPARAM spurious_wparam = MAKEWPARAM(editor.control_id(), EN_CHANGE);
    const LPARAM spurious_lparam = reinterpret_cast<LPARAM>(editor.hwnd());
    for (const EdgePayload& row : kPayloads) {
        const NoteRecord rec = make_note(next_id++, std::string(row.body), row.eol, 1);
        REQUIRE(editor.load_note(rec));
        CHECK_EQ(editor.read_cr_text_utf8(), normalize_to_cr(rec.body));
        CHECK(!editor.handle_command(spurious_wparam, spurious_lparam));
        CHECK_EQ(edit_calls, std::size_t{0});
    }

    // Act & Assert: paste-style replace keeps literal RTF verbatim and normalizes mixed CRLF/LF to LF.
    REQUIRE(editor.load_note(make_note(99, "", LineEnding::Lf, 1)));
    simulate_user_replace(editor.hwnd(), 0, 0, L"{\\rtf1\\b x}\r\npasted2\npasted3");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK_EQ(last_body, std::string("{\\rtf1\\b x}\npasted2\npasted3"));
    CHECK(last_body.find('\r') == std::string::npos);
}

TEST(Slice33_Boundaries, UnicodeLineAndParagraphSeparators_MustNotTriggerFalseDirtyEdit) {
    NoteEditorHost editor{};
    ScopedCommandHost host(L"BndUniSep", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), nullptr));

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 0;
    });

    const NoteRecord rec =
        make_note(1, "a\xE2\x80\xA8" "b\xE2\x80\xA9" "c", LineEnding::Mixed, 1);
    REQUIRE(editor.load_note(rec));

    const WPARAM spurious_wparam = MAKEWPARAM(editor.control_id(), EN_CHANGE);
    const LPARAM spurious_lparam = reinterpret_cast<LPARAM>(editor.hwnd());
    CHECK(!editor.handle_command(spurious_wparam, spurious_lparam));
    CHECK_EQ(edit_calls, std::size_t{0});
}

TEST(Slice33_Boundaries, InvalidUtf8EmbeddedNulAndMidSurrogateSyncClamp) {
    // Arrange
    NoteEditorHost editor{};
    ScopedCommandHost host(L"BndUtf8Nul", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), nullptr));

    std::vector<std::string> emitted;
    std::uint64_t rev = 10;
    editor.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
        emitted.push_back(std::move(body));
        return ++rev;
    });

    // Part A: Invalid UTF-8 rejected cleanly without mutating active note or emitting edits.
    REQUIRE(editor.load_note(make_note(7, "keep\nme", LineEnding::Lf, 3)));
    constexpr std::array<std::string_view, 4> kBadUtf8 = {{
        "\xFF\xFE",
        "\xC0\xAF",
        "\xE6\x97",
        "\xED\xA0\x80",
    }};
    for (const std::string_view bad : kBadUtf8) {
        CHECK(!editor.load_note(make_note(8, std::string(bad), LineEnding::Crlf, 1)));
        CHECK(!editor.sync_from_store(make_note(7, std::string(bad), LineEnding::Lf, 4)));
        CHECK_EQ(editor.loaded_note_id(), NoteId{7});
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{3});
        CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
        CHECK_EQ(editor.read_cr_text_utf8(), std::string("keep\rme"));
        CHECK(emitted.empty());
    }

    // Part B: Embedded NUL truncates cleanly without false dirtying on EN_CHANGE or sync.
    const WPARAM spurious_wparam = MAKEWPARAM(editor.control_id(), EN_CHANGE);
    const LPARAM spurious_lparam = reinterpret_cast<LPARAM>(editor.hwnd());

    REQUIRE(editor.load_note(make_note(7, std::string("pre\0post", 8u), LineEnding::Crlf, 5)));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("pre"));
    CHECK(!editor.handle_command(spurious_wparam, spurious_lparam));
    CHECK(emitted.empty());

    REQUIRE(editor.load_note(make_note(7, std::string("\0leading", 8u), LineEnding::Crlf, 6)));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string(""));
    CHECK(emitted.empty());

    REQUIRE(editor.load_note(make_note(7, std::string("pre\0post", 8u), LineEnding::Crlf, 7)));
    REQUIRE(editor.sync_from_store(make_note(7, std::string("pre\0diff", 8u), LineEnding::Crlf, 8)));
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{8});
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("pre"));
    CHECK(emitted.empty());

    // Part C: Mid-surrogate-pair caret clamp in sync_from_store never splits 😀 or swallows edits.
    REQUIRE(editor.load_note(make_note(9, "abXYZ", LineEnding::Crlf, 1)));
    CHARRANGE mid_caret{2, 2};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&mid_caret));
    REQUIRE(editor.sync_from_store(make_note(9, "a\xF0\x9F\x98\x80Z", LineEnding::Crlf, 2)));
    CHECK(emitted.empty());

    const CHARRANGE clamped_sel = get_selection(editor.hwnd());
    simulate_user_replace(editor.hwnd(), clamped_sel.cpMin, clamped_sel.cpMax, L"!");
    REQUIRE(emitted.size() == 1u);
    CHECK(is_valid_utf8(emitted.back()));
    CHECK((emitted.back() == "a!\xF0\x9F\x98\x80Z") || (emitted.back() == "a\xF0\x9F\x98\x80!Z"));

    // Part D: Direct lone surrogate insertion never crashes or emits invalid UTF-8.
    REQUIRE(editor.load_note(make_note(10, "ok", LineEnding::Crlf, 1)));
    const std::size_t before_count = emitted.size();
    simulate_user_replace(editor.hwnd(), 2, 2, L"\xD83D");
    CHECK_EQ(emitted.size(), before_count);
}

TEST(Slice33_Boundaries, DpiThemeInvalidFloatsDegenerateBoundsAndInvalidNoteGuards) {
    // Arrange
    NoteEditorHost editor{};
    ScopedCommandHost host(L"BndDpiBounds", &editor);
    REQUIRE(host.valid());

    std::size_t edit_calls = 0;
    std::uint64_t rev = 2;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return ++rev;
    });

    constexpr std::array<float, 6> kBadDpis = {
        0.0f,
        -0.0f,
        -1.5f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };

    // Act & Assert: invalid DPI passed to create() sanitizes cleanly to +1.0f with >= 16px font.
    for (const float bad_dpi : kBadDpis) {
        REQUIRE(editor.create(host.hwnd(), nullptr, nullptr, bad_dpi, 2002));
        CHECK_EQ(editor.dpi_scale(), 1.0f);
        CHECK(!std::signbit(editor.dpi_scale()));
        REQUIRE(editor.font_handle() != nullptr);
        LOGFONTW lf{};
        REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf), &lf) == sizeof(lf));
        CHECK(std::abs(lf.lfHeight) >= 16);
    }

    // Load note 5 at rev 2 and make one edit -> edit_calls == 1, loaded_revision == 3, undo ready.
    REQUIRE(editor.load_note(make_note(5, "alpha", LineEnding::Lf, 2)));
    simulate_user_replace(editor.hwnd(), 5, 5, L"!");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{3});
    CHECK(editor.can_undo());

    // Invalid DPI passed to set_dpi_scale() sanitizes without dirtying or clearing undo.
    for (const float bad_dpi : kBadDpis) {
        editor.set_dpi_scale(bad_dpi);
        CHECK_EQ(editor.dpi_scale(), 1.0f);
        CHECK(!std::signbit(editor.dpi_scale()));
        REQUIRE(editor.font_handle() != nullptr);
        LOGFONTW lf{};
        REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf), &lf) == sizeof(lf));
        CHECK(std::abs(lf.lfHeight) >= 16);
        CHECK_EQ(edit_calls, std::size_t{1});
        CHECK(editor.can_undo());
    }

    // Invalid/sub-floor base_body_dip passed via set_theme() clamps to >= 16px cleanly.
    constexpr std::array<float, 5> kBadFontDips = {
        0.0f,
        8.0f,
        -5.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
    };
    Theme bad_theme = default_win98_theme();
    for (const float bad_dip : kBadFontDips) {
        bad_theme.typography.base_body_dip = bad_dip;
        editor.set_theme(&bad_theme);
        REQUIRE(editor.font_handle() != nullptr);
        LOGFONTW lf{};
        REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf), &lf) == sizeof(lf));
        CHECK(std::abs(lf.lfHeight) >= 16);
        CHECK_EQ(edit_calls, std::size_t{1});
        CHECK(editor.can_undo());
    }
    editor.set_theme(nullptr);

    // Degenerate bounds (zero-area, inverted, negative-origin) clamp without UB.
    {
        editor.set_bounds(RECT{10, 10, 10, 10});
        RECT rc{};
        REQUIRE(::GetWindowRect(editor.hwnd(), &rc) != FALSE);
        CHECK_EQ(static_cast<int>(rc.right - rc.left), 0);
        CHECK_EQ(static_cast<int>(rc.bottom - rc.top), 0);
    }
    {
        editor.set_bounds(RECT{200, 150, 50, 10});
        RECT rc{};
        REQUIRE(::GetWindowRect(editor.hwnd(), &rc) != FALSE);
        CHECK_EQ(static_cast<int>(rc.right - rc.left), 0);
        CHECK_EQ(static_cast<int>(rc.bottom - rc.top), 0);
    }
    {
        editor.set_bounds(RECT{-20, -10, 80, 40});
        RECT rc{};
        REQUIRE(::GetWindowRect(editor.hwnd(), &rc) != FALSE);
        CHECK_EQ(static_cast<int>(rc.right - rc.left), 100);
        CHECK_EQ(static_cast<int>(rc.bottom - rc.top), 50);
    }

    // Invalid note id & mismatched acknowledge_revision leave active note intact.
    CHECK(!editor.load_note(make_note(kInvalidNoteId, "nope", LineEnding::Crlf, 1)));
    CHECK_EQ(editor.loaded_note_id(), NoteId{5});
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{3});
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("alpha!"));

    editor.acknowledge_revision(kInvalidNoteId, 99);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{3});
    editor.acknowledge_revision(999, 99);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{3});

    // Switching to a different NoteId with the same revision replaces buffer, resets caret, clears undo.
    REQUIRE(editor.load_note(make_note(6, "beta", LineEnding::Crlf, 3)));
    CHECK_EQ(editor.loaded_note_id(), NoteId{6});
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{3});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Crlf);
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("beta"));
    const CHARRANGE reset_sel = get_selection(editor.hwnd());
    CHECK_EQ(reset_sel.cpMin, LONG{0});
    CHECK_EQ(reset_sel.cpMax, LONG{0});
    CHECK(!editor.can_undo());
    CHECK_EQ(edit_calls, std::size_t{1});
}

TEST(Slice33_Boundaries, ShouldDefaultToEditMode_TruncatedUtf8AndLookalikeBytes) {
    // Arrange
    struct BlankCase {
        std::string_view input;
        bool expected;
    };
    constexpr std::array<BlankCase, 22> kCases = {{
        // Accepted ASCII & UTF-8 whitespace.
        {" ", true},
        {"\t", true},
        {"\r", true},
        {"\n", true},
        {"\f", true},
        {"\v", true},
        {"\xC2\xA0\xE3\x80\x80\xC2\xA0", true},
        // Truncated multi-byte whitespace prefixes.
        {std::string_view("\xC2", 1u), false},
        {std::string_view("\xE3", 1u), false},
        {std::string_view("\xE3\x80", 2u), false},
        {std::string_view("\xC2\xA0\xC2", 3u), false},
        // Off-by-one UTF-8 lookalikes.
        {"\xC2\xA1", false},
        {"\xE3\x80\x81", false},
        {"\xE3\x81\x80", false},
        // Adjacent ASCII controls/printables.
        {"\x08", false},
        {"\x0E", false},
        {"\x1F", false},
        {"\x21", false},
        // Embedded NULs & non-contract tokens (ZWSP U+200B, raw UTF-8 BOM).
        {std::string_view("\0", 1u), false},
        {std::string_view("  \0  ", 5u), false},
        {"\xE2\x80\x8B", false},
        {"\xEF\xBB\xBF", false},
    }};

    // Act & Assert
    for (const BlankCase& row : kCases) {
        CHECK_EQ(should_default_to_edit_mode(row.input), row.expected);
    }
}
