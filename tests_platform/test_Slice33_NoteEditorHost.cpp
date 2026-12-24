#include "TestFramework.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "ui/FontLoader.hpp"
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

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::LineEnding;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::kInvalidNoteId;
using pin_notes::test_platform::ScopedCommandHost;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::ui::FontLoader;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::Theme;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::should_default_to_edit_mode;

NoteRecord make_note(NoteId id,
                     std::string body,
                     LineEnding eol,
                     std::uint64_t revision = 1,
                     NoteKind kind = NoteKind::Opened) {
    return pin_notes::test_platform::make_editor_note(id, std::move(body), eol, revision, kind);
}

CHARRANGE get_selection(HWND edit_hwnd) {
    return pin_notes::test_platform::get_editor_selection(edit_hwnd);
}

}  // namespace

TEST(Slice33_NoteEditorHost, CreationDpiBoundsVisibilityAndRaiiDestruction) {
    static_assert(!std::is_copy_constructible_v<NoteEditorHost>);
    static_assert(!std::is_copy_assignable_v<NoteEditorHost>);
    static_assert(!std::is_move_constructible_v<NoteEditorHost>);
    static_assert(!std::is_move_assignable_v<NoteEditorHost>);

    FontLoader fonts{};
    fonts.load_default(nullptr);

    // Invalid parent HWND fails safely.
    {
        NoteEditorHost invalid_host{};
        CHECK(!invalid_host.create(nullptr, &fonts));
        CHECK(!invalid_host.is_created());
        CHECK(invalid_host.hwnd() == nullptr);
        CHECK(!invalid_host.is_visible());
        CHECK(!invalid_host.can_undo());
        CHECK(!invalid_host.can_redo());
        CHECK_EQ(invalid_host.read_cr_text_utf8(), std::string(""));
    }

    HWND captured_child = nullptr;
    {
        NoteEditorHost editor{};
        ScopedCommandHost host(L"CreateDpi", &editor);
        REQUIRE(host.valid());

        std::size_t edit_calls = 0;
        editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
            ++edit_calls;
            return 0;
        });

        REQUIRE(editor.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 1234));
        CHECK(editor.is_created());
        CHECK(editor.hwnd() != nullptr);
        CHECK(::IsWindow(editor.hwnd()) != FALSE);
        CHECK_EQ(editor.control_id(), std::uint16_t{1234});
        captured_child = editor.hwnd();

        // Starts hidden (never WS_VISIBLE on create).
        CHECK(!editor.is_visible());

        // Plain-text mode & multi-level undo configured.
        const LRESULT text_mode = ::SendMessageW(editor.hwnd(), EM_GETTEXTMODE, 0, 0);
        CHECK((text_mode & TM_PLAINTEXT) != 0);
        CHECK((text_mode & TM_MULTILEVELUNDO) != 0);

        // Bounds update.
        const RECT target_rc{12, 24, 412, 324};
        editor.set_bounds(target_rc);
        RECT actual_rc{};
        REQUIRE(::GetWindowRect(editor.hwnd(), &actual_rc) != FALSE);
        CHECK_EQ(static_cast<int>(actual_rc.right - actual_rc.left), 400);
        CHECK_EQ(static_cast<int>(actual_rc.bottom - actual_rc.top), 300);

        // Visibility toggle.
        editor.set_visible(true);
        CHECK(editor.is_visible());
        editor.set_visible(false);
        CHECK(!editor.is_visible());

        // Font height >= 12px at 1.0x DPI, scales up cleanly at 1.5x DPI with zero false edits.
        REQUIRE(editor.font_handle() != nullptr);
        LOGFONTW lf100{};
        REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf100), &lf100) == sizeof(lf100));
        CHECK(std::abs(lf100.lfHeight) >= 12);

        // Load a note, make an edit, then scale DPI -> must NOT fire false on_user_edit or clear undo.
        const NoteRecord rec = make_note(1, "hello", LineEnding::Crlf, 1);
        REQUIRE(editor.load_note(rec));
        CHECK_EQ(edit_calls, std::size_t{0});

        simulate_user_replace(editor.hwnd(), 5, 5, L" world");
        CHECK_EQ(edit_calls, std::size_t{1});
        CHECK(editor.can_undo());

        const HFONT old_font = editor.font_handle();
        editor.set_dpi_scale(1.5f);
        CHECK_EQ(edit_calls, std::size_t{1});  // Zero false EN_CHANGE!
        CHECK(editor.can_undo());              // Undo stack preserved!
        REQUIRE(editor.font_handle() != nullptr);
        CHECK(editor.font_handle() != old_font);

        LOGFONTW lf150{};
        REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf150), &lf150) == sizeof(lf150));
        CHECK(std::abs(lf150.lfHeight) >= 18);  // 12 * 1.5 = 18px

        // Verify Win98 text_primary foreground color and surface background color are applied.
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        ::SendMessageW(editor.hwnd(), EM_GETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
        CHECK_EQ(cf.crTextColor, default_win98_theme().palette.text_primary);
        CHECK((cf.dwEffects & CFE_AUTOCOLOR) == 0);

        Theme custom_theme = default_win98_theme();
        custom_theme.palette.surface = RGB(240, 241, 242);
        custom_theme.palette.text_primary = RGB(12, 34, 56);
        editor.set_theme(&custom_theme);
        CHECK_EQ(edit_calls, std::size_t{1});  // Zero false EN_CHANGE on theme update!
        CHECK(editor.can_undo());              // Undo stack preserved!

        // EM_SETBKGNDCOLOR returns previous background color; restore custom_theme surface immediately.
        const COLORREF prev_bg = static_cast<COLORREF>(::SendMessageW(
            editor.hwnd(), EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(custom_theme.palette.surface)));
        CHECK_EQ(prev_bg, custom_theme.palette.surface);

        CHARFORMAT2W cf_sel{};
        cf_sel.cbSize = sizeof(cf_sel);
        CHARRANGE all_sel{0, -1};
        ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&all_sel));
        ::SendMessageW(editor.hwnd(), EM_GETCHARFORMAT, SCF_SELECTION,
                       reinterpret_cast<LPARAM>(&cf_sel));
        CHECK_EQ(cf_sel.crTextColor, custom_theme.palette.text_primary);
        CHECK((cf_sel.dwEffects & CFE_AUTOCOLOR) == 0);
    }

    // RAII destructor cleanly destroyed child HWND.
    CHECK(captured_child != nullptr);
    CHECK(::IsWindow(captured_child) == FALSE);
}

TEST(Slice33_NoteEditorHost, LoadNoteAndViewEditTogglesNeverTriggerFalseEditsOrRewriteMixedEol) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"MixedGuard", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 0;
    });

    const NoteRecord crlf_note = make_note(1, "line1\r\nline2\r\nline3", LineEnding::Crlf, 1);
    const NoteRecord lf_note = make_note(2, "alpha\nbeta\ngamma", LineEnding::Lf, 1);
    const NoteRecord mixed_note = make_note(3, "first\r\nsecond\nthird\r\n", LineEnding::Mixed, 1);

    REQUIRE(editor.load_note(crlf_note));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("line1\rline2\rline3"));
    CHECK_EQ(edit_calls, std::size_t{0});

    REQUIRE(editor.load_note(lf_note));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("alpha\rbeta\rgamma"));
    CHECK_EQ(edit_calls, std::size_t{0});

    REQUIRE(editor.load_note(mixed_note));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("first\rsecond\rthird\r"));
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);
    CHECK_EQ(edit_calls, std::size_t{0});

    // Simulate View <-> Edit toggling + re-calling load_note with same (id, revision).
    CHARRANGE mid_caret{6, 6};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&mid_caret));

    editor.set_visible(true);
    editor.set_visible(false);
    REQUIRE(editor.load_note(mixed_note));  // Must be safe no-op!
    editor.set_visible(true);

    // Caret preserved across View <-> Edit toggle, zero edits emitted!
    const CHARRANGE after_caret = get_selection(editor.hwnd());
    CHECK_EQ(after_caret.cpMin, 6);
    CHECK_EQ(after_caret.cpMax, 6);
    CHECK_EQ(edit_calls, std::size_t{0});

    // Even if a spurious EN_CHANGE arrives when content hasn't changed, Mixed note MUST NOT rewrite!
    const WPARAM spurious_wparam = MAKEWPARAM(editor.control_id(), EN_CHANGE);
    const LPARAM spurious_lparam = reinterpret_cast<LPARAM>(editor.hwnd());
    CHECK(!editor.handle_command(spurious_wparam, spurious_lparam));
    CHECK_EQ(edit_calls, std::size_t{0});
}

TEST(Slice33_NoteEditorHost, RealEditsRoundTripCrlfLfUtf8AndSurrogatePairEmojis) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"RoundTrip", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    struct CapturedEdit {
        NoteId id = kInvalidNoteId;
        std::string body;
    };
    std::vector<CapturedEdit> edits;
    std::uint64_t next_rev = 10;
    editor.set_edit_callback([&](NoteId id, std::string body) -> std::uint64_t {
        edits.push_back(CapturedEdit{id, std::move(body)});
        return ++next_rev;
    });

    // 1. CRLF note with multi-byte UTF-8 and astral-plane emojis.
    const NoteRecord crlf_note =
        make_note(10, "caf\xC3\xA9\r\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", LineEnding::Crlf, 1);
    REQUIRE(editor.load_note(crlf_note));
    CHECK_EQ(edits.size(), std::size_t{0});

    // Insert "\r😀🚀" at end via EM_REPLACESEL (UTF-16: "café"(4) + "\r"(1) + "日本語"(3) = 8).
    simulate_user_replace(editor.hwnd(), 8, 8, L"\r\xD83D\xDE00\xD83D\xDE80");
    REQUIRE(edits.size() == 1u);
    CHECK_EQ(edits[0].id, NoteId{10});
    CHECK_EQ(edits[0].body,
             std::string("caf\xC3\xA9\r\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\r\n"
                         "\xF0\x9F\x98\x80\xF0\x9F\x9A\x80"));
    CHECK_EQ(editor.loaded_revision(), next_rev);

    // 2. LF note preserves '\n' strictly (never introduces '\r\n'), even across transient
    //    single-line edits when wired synchronously to NoteStore.
    NoteStore lf_store{};
    const auto opened = lf_store.open_note("C:\\notes\\unix.md", "", "one\ntwo");
    REQUIRE(opened.ok);
    const NoteId lf_id = opened.note_id;

    std::size_t lf_sync_count = 0;
    const auto lf_sub = lf_store.subscribe([&](const pin_notes::core::NoteEvent& ev) {
        if (ev.kind == pin_notes::core::NoteEventKind::NoteContentChanged) {
            if (const NoteRecord* rec = lf_store.find(ev.note_id)) {
                if (editor.sync_from_store(*rec)) {
                    ++lf_sync_count;
                }
            }
        }
    });

    edits.clear();
    editor.set_edit_callback([&](NoteId id, std::string body) -> std::uint64_t {
        edits.push_back(CapturedEdit{id, body});
        lf_store.update_body(id, body);
        const NoteRecord* updated = lf_store.find(id);
        // Exercise acknowledge_revision + return 0 path as well.
        if (updated != nullptr) {
            editor.acknowledge_revision(id, updated->content_revision);
        }
        return 0;
    });

    REQUIRE(editor.load_note(*lf_store.find(lf_id)));
    // Temporarily delete "\ntwo" -> single-line "one" (NoteStore::update_body detects Crlf).
    simulate_user_replace(editor.hwnd(), 3, 7, L"");
    REQUIRE(edits.size() == 1u);
    CHECK_EQ(edits[0].body, std::string("one"));
    CHECK_EQ(lf_sync_count, std::size_t{0});

    // Re-introduce newline -> must STILL restore LF ('\n'), NOT CRLF!
    simulate_user_replace(editor.hwnd(), 3, 3, L"\rthree");
    REQUIRE(edits.size() == 2u);
    CHECK_EQ(edits[1].id, lf_id);
    CHECK_EQ(edits[1].body, std::string("one\nthree"));
    CHECK(edits[1].body.find('\r') == std::string::npos);
    CHECK_EQ(lf_sync_count, std::size_t{0});
    CHECK_EQ(lf_store.find(lf_id)->line_ending, LineEnding::Lf);

    lf_store.unsubscribe(lf_sub);
}

TEST(Slice33_NoteEditorHost, SelfEchoSuppressionVsPeerWindowSyncAndCaretClamping) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"SyncEcho", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    NoteStore store{};
    const NoteId id = store.create_temporary_note();
    REQUIRE(store.update_body(id, "hello world"));

    std::size_t edit_calls = 0;
    std::size_t peer_sync_applied = 0;

    // Subscribe synchronously to NoteStore just like MainWindow/PopOutWindow will in Slice 3.4!
    const auto sub_id = store.subscribe([&](const pin_notes::core::NoteEvent& ev) {
        if (ev.kind == pin_notes::core::NoteEventKind::NoteContentChanged ||
            ev.kind == pin_notes::core::NoteEventKind::NoteReloaded) {
            if (const NoteRecord* rec = store.find(ev.note_id)) {
                if (editor.sync_from_store(*rec)) {
                    ++peer_sync_applied;
                }
            }
        }
    });
    REQUIRE(sub_id != pin_notes::core::kInvalidSubscriptionId);

    editor.set_edit_callback([&](NoteId note_id, std::string restored) -> std::uint64_t {
        ++edit_calls;
        store.update_body(note_id, restored);
        const NoteRecord* updated = store.find(note_id);
        return updated != nullptr ? updated->content_revision : 0;
    });

    REQUIRE(editor.load_note(*store.find(id)));
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(peer_sync_applied, std::size_t{0});

    // User types "!" at end -> synchronous NoteStore observer MUST be suppressed as self-echo,
    // preserving caret at 12 AND preserving undo stack!
    simulate_user_replace(editor.hwnd(), 11, 11, L"!");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK_EQ(peer_sync_applied, std::size_t{0});  // Self-echo suppressed!
    CHECK(editor.can_undo());                     // Undo stack intact!
    const CHARRANGE after_edit_sel = get_selection(editor.hwnd());
    CHECK_EQ(after_edit_sel.cpMin, 12);
    CHECK_EQ(after_edit_sel.cpMax, 12);

    // Explicit redundant sync_from_store with matching revision also returns false.
    CHECK(!editor.sync_from_store(*store.find(id)));

    // Different NoteId is ignored by sync_from_store.
    const NoteId other_id = store.create_temporary_note();
    REQUIRE(store.update_body(other_id, "unrelated note"));
    CHECK(!editor.sync_from_store(*store.find(other_id)));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("hello world!"));

    // Peer-window / external update shrinks buffer to "hi" -> sync_from_store refreshes buffer,
    // clamps caret from 12 down to 2, and emits ZERO false on_user_edit!
    REQUIRE(store.update_body(id, "hi"));
    CHECK_EQ(peer_sync_applied, std::size_t{1});
    CHECK_EQ(edit_calls, std::size_t{1});  // No echo callback back into store!
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("hi"));
    const CHARRANGE clamped_sel = get_selection(editor.hwnd());
    CHECK_EQ(clamped_sel.cpMin, 2);
    CHECK_EQ(clamped_sel.cpMax, 2);

    store.unsubscribe(sub_id);
}

TEST(Slice33_NoteEditorHost, MultiLevelUndoRedoAndLargeDocumentOver64Kb) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"UndoLarge", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    std::string latest_body;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
        latest_body = std::move(body);
        return ++rev;
    });

    // 1. Multi-level undo/redo.
    REQUIRE(editor.load_note(make_note(1, "base", LineEnding::Lf, 1)));
    CHECK(!editor.can_undo());
    CHECK(!editor.can_redo());

    simulate_user_replace(editor.hwnd(), 4, 4, L" one");
    simulate_user_replace(editor.hwnd(), 8, 8, L" two");
    CHECK_EQ(latest_body, std::string("base one two"));
    CHECK(editor.can_undo());

    REQUIRE(editor.undo());
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("base one"));
    CHECK_EQ(latest_body, std::string("base one"));
    CHECK(editor.can_undo());
    CHECK(editor.can_redo());

    REQUIRE(editor.undo());
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("base"));
    CHECK_EQ(latest_body, std::string("base"));

    REQUIRE(editor.redo());
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("base one"));
    REQUIRE(editor.redo());
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("base one two"));

    // 2. >64 KB document round-trip (proving legacy 32 KB limit is removed).
    std::string big_body;
    big_body.reserve(80 * 1024);
    for (int i = 0; i < 2000; ++i) {
        big_body.append("0123456789abcdef0123456789abcdef01234567\r\n");  // 42 bytes * 2000 = 84 KB
    }
    REQUIRE(big_body.size() > 64u * 1024u);

    REQUIRE(editor.load_note(make_note(2, big_body, LineEnding::Crlf, 1)));
    const std::string read_back = editor.read_cr_text_utf8();
    CHECK_EQ(read_back.size(), big_body.size() - 2000u);  // "\r\n" -> "\r"

    // Edit at the very end of the >80 KB document and confirm full CRLF round-trip.
    const LONG end_pos = static_cast<LONG>(read_back.size());
    simulate_user_replace(editor.hwnd(), end_pos, end_pos, L"END");
    CHECK_EQ(latest_body.size(), big_body.size() + 3u);
    CHECK_EQ(latest_body.substr(latest_body.size() - 5u), std::string("\r\nEND"));

    // 3. clear_note unbinds cleanly without firing callback.
    const std::string body_before_clear = latest_body;
    editor.clear_note();
    CHECK_EQ(editor.loaded_note_id(), kInvalidNoteId);
    CHECK_EQ(editor.read_cr_text_utf8(), std::string(""));
    CHECK(!editor.can_undo());
    CHECK_EQ(latest_body, body_before_clear);
}

TEST(Slice33_AutoEditPolicy, EmptyAndWhitespaceOnlyNotesDefaultToEditMode) {
    CHECK(should_default_to_edit_mode(""));
    CHECK(should_default_to_edit_mode("   \t\r\n\f\v  "));
    CHECK(should_default_to_edit_mode("\xC2\xA0"));                  // UTF-8 NBSP (U+00A0)
    CHECK(should_default_to_edit_mode("\xE3\x80\x80"));              // Ideographic space (U+3000)
    CHECK(should_default_to_edit_mode(" \xC2\xA0\t\xE3\x80\x80\n")); // Mixed whitespace

    CHECK(!should_default_to_edit_mode("a"));
    CHECK(!should_default_to_edit_mode("  # Heading\n"));
    CHECK(!should_default_to_edit_mode("\xC2\xA0x"));
    CHECK(!should_default_to_edit_mode("\xF0\x9F\x98\x80"));  // Emoji is non-empty
}

TEST(Slice33_NoteEditorHost, ReentrantCrossNoteSwitchRevertClearDestroyAndCallbackSwap) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"ReentrantScoped", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    // (a) Re-entrant cross-note switch to Note 2 followed by sync_from_store(Note 2, body="hi!")
    //     matching Note 1's dispatched body MUST NOT be suppressed as a false self-echo.
    {
        REQUIRE(editor.load_note(make_note(1, "hi", LineEnding::Crlf, 1)));
        bool note2_loaded = false;
        bool note2_synced = false;
        editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
            note2_loaded = editor.load_note(make_note(2, "other", LineEnding::Crlf, 1));
            note2_synced = editor.sync_from_store(make_note(2, "hi!", LineEnding::Crlf, 2));
            return 99;  // Must not apply to Note 2!
        });
        simulate_user_replace(editor.hwnd(), 2, 2, L"!");
        CHECK(note2_loaded);
        CHECK(note2_synced);
        CHECK_EQ(editor.loaded_note_id(), NoteId{2});
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{2});
        CHECK_EQ(editor.read_cr_text_utf8(), std::string("hi!"));
    }

    // (b) Re-entrant intervening sync_from_store("norm") then revert sync_from_store("hi!")
    //     MUST NOT suppress the second sync even though its body matches the initial dispatch.
    {
        REQUIRE(editor.load_note(make_note(1, "hi", LineEnding::Crlf, 1)));
        bool sync1 = false;
        bool sync2 = false;
        editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
            sync1 = editor.sync_from_store(make_note(1, "norm", LineEnding::Crlf, 3));
            sync2 = editor.sync_from_store(make_note(1, "hi!", LineEnding::Crlf, 4));
            return 2;  // Must not regress from rev 4!
        });
        simulate_user_replace(editor.hwnd(), 2, 2, L"!");
        CHECK(sync1);
        CHECK(sync2);
        CHECK_EQ(editor.loaded_note_id(), NoteId{1});
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{4});
        CHECK_EQ(editor.read_cr_text_utf8(), std::string("hi!"));
    }

    // (c1) Re-entrant clear_note() inside callback unwinds cleanly without applying return rev.
    {
        REQUIRE(editor.load_note(make_note(1, "hi", LineEnding::Crlf, 1)));
        editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
            editor.clear_note();
            return 77;
        });
        simulate_user_replace(editor.hwnd(), 2, 2, L"!");
        CHECK_EQ(editor.loaded_note_id(), kInvalidNoteId);
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{0});
        CHECK_EQ(editor.read_cr_text_utf8(), std::string(""));
    }

    // (c2) Re-entrant set_edit_callback({}) inside callback unwinds cleanly without UAF.
    {
        REQUIRE(editor.load_note(make_note(1, "hi", LineEnding::Crlf, 1)));
        editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
            editor.set_edit_callback({});
            return 5;
        });
        simulate_user_replace(editor.hwnd(), 2, 2, L"!");
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{5});
    }

    // (c3) Re-entrant destroy() inside callback unwinds cleanly without crashing or touching hwnd.
    {
        REQUIRE(editor.load_note(make_note(1, "hi", LineEnding::Crlf, 1)));
        editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
            editor.destroy();
            return 88;
        });
        simulate_user_replace(editor.hwnd(), 2, 2, L"!");
        CHECK(!editor.is_created());
        CHECK(editor.hwnd() == nullptr);
        CHECK_EQ(editor.loaded_note_id(), kInvalidNoteId);
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{0});
    }
}

TEST(Slice33_NoteEditorHost, ConcurrentEditorsStaggeredTeardownZeroHandleDrift) {
    FontLoader fonts{};
    fonts.load_default(nullptr);

    // Warmup one-time OS/Msftedit/COM caches before measuring handle baseline.
    {
        NoteEditorHost warm_a{};
        NoteEditorHost warm_b{};
        ScopedCommandHost warm_host(L"ConcurrentWarm", &warm_a, &warm_b);
        REQUIRE(warm_host.valid());
        REQUIRE(warm_a.create(warm_host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 3001, false));
        REQUIRE(warm_b.create(warm_host.hwnd(), &fonts, &default_win98_theme(), 1.5f, 3002, true));
        warm_a.set_dpi_scale(1.5f);
        warm_b.destroy();
        warm_a.destroy();
    }

    const HANDLE proc = ::GetCurrentProcess();
    const DWORD gdi_base = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_base = ::GetGuiResources(proc, GR_USEROBJECTS);

    {
        NoteEditorHost editor_a{};
        NoteEditorHost editor_b{};
        ScopedCommandHost host(L"ConcurrentPair", &editor_a, &editor_b);
        REQUIRE(host.valid());

        REQUIRE(editor_a.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 3101, false));
        REQUIRE(editor_b.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 3102, true));

        std::string last_a;
        std::string last_b;
        std::uint64_t rev_a = 1;
        std::uint64_t rev_b = 1;
        editor_a.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
            last_a = std::move(body);
            return ++rev_a;
        });
        editor_b.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
            last_b = std::move(body);
            return ++rev_b;
        });

        REQUIRE(editor_a.load_note(make_note(1, "a1\r\na2", LineEnding::Crlf, 1)));
        REQUIRE(editor_b.load_note(make_note(2, "b1\nb2", LineEnding::Lf, 1)));

        simulate_user_replace(editor_a.hwnd(), 5, 5, L"\r\xD83D\xDE00");
        simulate_user_replace(editor_b.hwnd(), 5, 5, L"\r\x65E5\x672C\x8A9E");
        CHECK_EQ(last_a, std::string("a1\r\na2\r\n\xF0\x9F\x98\x80"));
        CHECK_EQ(last_b, std::string("b1\nb2\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"));

        // Destroy editor_b first; editor_a must remain fully functional (shared Msftedit + STA COM).
        editor_b.destroy();
        CHECK(!editor_b.is_created());
        CHECK(editor_a.is_created());

        editor_a.set_dpi_scale(1.5f);
        simulate_user_replace(editor_a.hwnd(), 0, 0, L"HEAD\r");
        CHECK_EQ(last_a, std::string("HEAD\r\na1\r\na2\r\n\xF0\x9F\x98\x80"));

        editor_a.destroy();
        CHECK(!editor_a.is_created());
    }

    CHECK_EQ(::GetGuiResources(proc, GR_GDIOBJECTS), gdi_base);
    CHECK_EQ(::GetGuiResources(proc, GR_USEROBJECTS), user_base);
}

TEST(Slice33_NoteEditorHost, LoadNoteSameIdDifferentRevisionResetsCaretAndClearsUndo) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"LoadSameIdDiffRev", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 1;
    });

    REQUIRE(editor.load_note(make_note(1, "hello\nworld", LineEnding::Lf, 1)));
    simulate_user_replace(editor.hwnd(), 5, 5, L"!");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());
    const CHARRANGE before_reload = get_selection(editor.hwnd());
    CHECK_EQ(before_reload.cpMin, LONG{6});

    // Load same NoteId with a different revision and different EOL -> must reload, reset caret,
    // clear undo history, and emit zero on_user_edit callbacks.
    REQUIRE(editor.load_note(make_note(1, "fresh\r\ncontent", LineEnding::Crlf, 2)));
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK_EQ(editor.loaded_note_id(), NoteId{1});
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{2});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Crlf);
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("fresh\rcontent"));
    CHECK(!editor.can_undo());
    CHECK(!editor.can_redo());
    const CHARRANGE after_reload = get_selection(editor.hwnd());
    CHECK_EQ(after_reload.cpMin, LONG{0});
    CHECK_EQ(after_reload.cpMax, LONG{0});
}

TEST(Slice33_NoteEditorHost, TryReadFallibleSurrogateRecoveryAndThemeFontParityByValue) {
    FontLoader fonts{};
    fonts.load_default(nullptr);
    NoteEditorHost editor{};

    // Uncreated host returns std::nullopt from try_read_cr_text_utf8().
    CHECK(!editor.try_read_cr_text_utf8().has_value());

    ScopedCommandHost host(L"TryReadThemeParity", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 3201, false));

    // Empty created host returns engaged empty string (distinct from std::nullopt error).
    const auto empty_read = editor.try_read_cr_text_utf8();
    REQUIRE(empty_read.has_value());
    CHECK(empty_read->empty());

    // Lone high surrogate causes try_read_cr_text_utf8() -> std::nullopt and suppresses emission;
    // completing the surrogate pair resumes valid UTF-8 emission.
    std::vector<std::string> emitted;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
        emitted.push_back(std::move(body));
        return ++rev;
    });

    REQUIRE(editor.load_note(make_note(1, "ok", LineEnding::Crlf, 1)));
    simulate_user_replace(editor.hwnd(), 2, 2, L"\xD83D");
    CHECK(!editor.try_read_cr_text_utf8().has_value());
    CHECK(emitted.empty());

    simulate_user_replace(editor.hwnd(), 3, 3, L"\xDE00");
    const auto recovered = editor.try_read_cr_text_utf8();
    REQUIRE(recovered.has_value());
    CHECK_EQ(*recovered, std::string("ok\xF0\x9F\x98\x80"));
    REQUIRE(emitted.size() == 1u);
    CHECK_EQ(emitted[0], std::string("ok\xF0\x9F\x98\x80"));

    // Theme font parity with MarkdownRenderer + safe by-value storage after temporary Theme dies.
    LOGFONTW lf_default{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_default), &lf_default) == sizeof(lf_default));
    const LONG base_height_16 = std::abs(lf_default.lfHeight);

    {
        Theme local_theme = default_win98_theme();
        local_theme.typography.base_body_dip = 22.0f;
        local_theme.typography.code_dip = 20.0f;
        editor.set_theme(&local_theme);
        // local_theme goes out of scope immediately at '}'!
    }

    LOGFONTW lf_body_22{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_body_22), &lf_body_22) == sizeof(lf_body_22));
    CHECK(std::abs(lf_body_22.lfHeight) > base_height_16);
    CHECK(std::abs(lf_body_22.lfHeight) >= 22);

    // Switching to monospace uses stored theme_.typography.code_dip (20.0f) safely after local_theme died.
    editor.set_monospace(true);
    LOGFONTW lf_code_20{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_code_20), &lf_code_20) == sizeof(lf_code_20));
    CHECK(std::abs(lf_code_20.lfHeight) >= 20);
    CHECK(std::abs(lf_code_20.lfHeight) < std::abs(lf_body_22.lfHeight));

    // Subsequent set_dpi_scale(1.5f) reads by-value theme_ cleanly (20 * 1.5 = 30px) with zero UAF.
    editor.set_dpi_scale(1.5f);
    LOGFONTW lf_code_20_150{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_code_20_150), &lf_code_20_150) ==
            sizeof(lf_code_20_150));
    CHECK(std::abs(lf_code_20_150.lfHeight) >= 30);
}
