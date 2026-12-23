#include "TestFramework.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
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

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::LineEnding;
using pin_notes::core::NoteEvent;
using pin_notes::core::NoteEventKind;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kInvalidSubscriptionId;
using pin_notes::test_platform::ScopedCommandHost;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::ui::FontLoader;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::Theme;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::kDefaultEditorControlId;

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

TEST(Slice33_Stateful, ReentrantCallbackAdvance_MustNotRegressRevision) {
    // Arrange
    NoteStore store{};
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"ReentrantStateA", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    std::size_t sync_count = 0;
    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteContentChanged ||
            ev.kind == NoteEventKind::NoteReloaded) {
            if (const NoteRecord* rec = store.find(ev.note_id)) {
                if (editor.sync_from_store(*rec)) {
                    ++sync_count;
                }
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    // Sub-sequence A: re-entrant revision advance must NOT regress when callback returns earlier revision.
    const auto opened = store.open_note("C:\\notes\\rev.md", "", "alpha");
    REQUIRE(opened.ok);
    const NoteId id = opened.note_id;
    REQUIRE(store.update_body(id, "alpha"));
    REQUIRE(store.find(id) != nullptr);
    CHECK_EQ(store.find(id)->line_ending, LineEnding::Crlf);
    REQUIRE(editor.load_note(*store.find(id)));

    bool ok_first = false;
    bool ok_norm = false;
    std::uint64_t my_rev = 0;
    std::uint64_t norm_rev = 0;
    editor.set_edit_callback([&](NoteId note_id, std::string restored) -> std::uint64_t {
        ok_first = store.update_body(note_id, restored);
        if (const NoteRecord* after_mine = store.find(note_id)) {
            my_rev = after_mine->content_revision;
        }
        // Re-entrant peer/normalizer mutation advancing store revision past my_rev.
        ok_norm = store.update_body(note_id, "alpha! [norm]");
        if (const NoteRecord* after_norm = store.find(note_id)) {
            norm_rev = after_norm->content_revision;
        }
        return my_rev;
    });

    // Act
    simulate_user_replace(editor.hwnd(), 5, 5, L"!");

    // Assert
    CHECK(ok_first);
    CHECK(ok_norm);
    CHECK_EQ(norm_rev, my_rev + std::uint64_t{1});
    REQUIRE(store.find(id) != nullptr);
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("alpha! [norm]"));
    CHECK_EQ(sync_count, std::size_t{1});
    CHECK_EQ(editor.loaded_revision(), norm_rev);
    CHECK_EQ(editor.loaded_revision(), store.find(id)->content_revision);
    CHECK(!editor.sync_from_store(*store.find(id)));
    CHECK_EQ(sync_count, std::size_t{1});

    store.unsubscribe(sub_id);
}

TEST(Slice33_Stateful, ReentrantSameTextEolReload_MustNotDropLineEnding) {
    // Arrange
    NoteStore store{};
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"ReentrantStateB", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteContentChanged ||
            ev.kind == NoteEventKind::NoteReloaded) {
            if (const NoteRecord* rec = store.find(ev.note_id)) {
                (void)editor.sync_from_store(*rec);
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    // Sub-sequence B: re-entrant same-text EOL flip during dispatch must NOT be dropped.
    const auto eol_opened = store.open_note("C:\\notes\\eol.md", "", "a\r\nb");
    REQUIRE(eol_opened.ok);
    const NoteId eol_id = eol_opened.note_id;
    REQUIRE(store.find(eol_id) != nullptr);
    CHECK_EQ(store.find(eol_id)->line_ending, LineEnding::Crlf);
    REQUIRE(editor.load_note(*store.find(eol_id)));

    bool did_reload = false;
    bool ok_eol_first = false;
    bool ok_eol_reload = false;
    std::uint64_t eol_my_rev = 0;
    std::uint64_t eol_reload_rev = 0;
    std::string last_emitted;
    editor.set_edit_callback([&](NoteId note_id, std::string restored) -> std::uint64_t {
        if (!did_reload) {
            did_reload = true;
            ok_eol_first = store.update_body(note_id, restored);
            if (const NoteRecord* after_mine = store.find(note_id)) {
                eol_my_rev = after_mine->content_revision;
            }
            // Same '\r'-normalized text "a\rb!", switched from CRLF to LF at newer revision.
            ok_eol_reload = store.apply_external_reload(note_id, "a\nb!");
            if (const NoteRecord* after_reload = store.find(note_id)) {
                eol_reload_rev = after_reload->content_revision;
            }
            return eol_my_rev;
        }
        last_emitted = restored;
        store.update_body(note_id, restored);
        const NoteRecord* updated = store.find(note_id);
        return (updated != nullptr) ? updated->content_revision : std::uint64_t{0};
    });

    // Act: first edit triggers re-entrant LF reload with identical '\r'-normalized text.
    simulate_user_replace(editor.hwnd(), 4, 4, L"!");

    // Assert
    CHECK(ok_eol_first);
    CHECK(ok_eol_reload);
    CHECK_EQ(eol_reload_rev, eol_my_rev + std::uint64_t{1});
    REQUIRE(store.find(eol_id) != nullptr);
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
    CHECK_EQ(editor.loaded_revision(), store.find(eol_id)->content_revision);

    // Act: second edit inserts a new line and must restore LF (zero '\r' bytes).
    simulate_user_replace(editor.hwnd(), 4, 4, L"\rc");

    // Assert
    CHECK_EQ(last_emitted, std::string("a\nb!\nc"));
    CHECK(last_emitted.find('\r') == std::string::npos);

    store.unsubscribe(sub_id);
}

TEST(Slice33_Stateful, UndoRedoBranching_MidHistorySetterInvariance_AndSyncOrSwitchClearsHistory) {
    // Arrange
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"UndoBranchState", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f,
                          kDefaultEditorControlId, false));

    struct CapturedEdit {
        NoteId id = kInvalidNoteId;
        std::string body;
    };
    std::vector<CapturedEdit> edits;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId id, std::string body) -> std::uint64_t {
        edits.push_back(CapturedEdit{id, std::move(body)});
        return ++rev;
    });

    REQUIRE(editor.load_note(make_note(1, "start", LineEnding::Lf, 1)));

    // Edit A and Edit B build a 2-step undo stack.
    simulate_user_replace(editor.hwnd(), 5, 5, L"\rone");
    REQUIRE(!edits.empty());
    CHECK_EQ(edits.back().body, std::string("start\none"));

    simulate_user_replace(editor.hwnd(), 9, 9, L"\rtwo");
    CHECK_EQ(edits.back().body, std::string("start\none\ntwo"));

    REQUIRE(editor.undo());
    CHECK(editor.can_undo());
    CHECK(editor.can_redo());
    CHECK_EQ(edits.back().body, std::string("start\none"));

    CHARRANGE mid_caret{6, 6};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&mid_caret));
    const std::size_t edits_before_setters = edits.size();

    Theme custom_theme = default_win98_theme();
    custom_theme.palette.surface = RGB(240, 241, 242);
    custom_theme.palette.text_primary = RGB(12, 34, 56);

    // Act: cycle View <-> Edit and visual setters mid-history.
    editor.set_visible(false);
    REQUIRE(editor.load_note(make_note(1, "start\none", LineEnding::Lf, editor.loaded_revision())));
    editor.set_monospace(true);
    editor.set_dpi_scale(1.25f);
    editor.set_theme(&custom_theme);
    editor.set_monospace(false);
    editor.set_visible(true);

    // Assert: zero false edits, caret preserved, both undo and redo survive intact.
    CHECK_EQ(edits.size(), edits_before_setters);
    const CHARRANGE after_setters_caret = get_selection(editor.hwnd());
    CHECK_EQ(after_setters_caret.cpMin, LONG{6});
    CHECK_EQ(after_setters_caret.cpMax, LONG{6});
    CHECK(editor.can_undo());
    CHECK(editor.can_redo());

    // Branch undo stack with Edit C; old "two" redo branch must be discarded.
    simulate_user_replace(editor.hwnd(), 9, 9, L"\rbranch");
    CHECK_EQ(edits.back().body, std::string("start\none\nbranch"));
    CHECK(!editor.can_redo());
    const std::size_t edits_before_no_redo = edits.size();
    CHECK(!editor.redo());
    CHECK_EQ(edits.size(), edits_before_no_redo);

    REQUIRE(editor.undo());
    CHECK_EQ(edits.back().body, std::string("start\none"));
    REQUIRE(editor.undo());
    CHECK_EQ(edits.back().body, std::string("start"));

    REQUIRE(editor.redo());
    CHECK_EQ(edits.back().body, std::string("start\none"));
    REQUIRE(editor.redo());
    CHECK_EQ(edits.back().body, std::string("start\none\nbranch"));
    CHECK(edits.back().body.find('\r') == std::string::npos);

    // Step back once so both undo & redo are available, then sync from peer store update.
    REQUIRE(editor.undo());
    CHECK(editor.can_undo());
    CHECK(editor.can_redo());
    const std::size_t edits_before_sync = edits.size();
    REQUIRE(editor.sync_from_store(
        make_note(1, "peer\nline", LineEnding::Lf, editor.loaded_revision() + std::uint64_t{1})));

    CHECK_EQ(edits.size(), edits_before_sync);
    CHECK(!editor.can_undo());
    CHECK(!editor.can_redo());
    CHECK(!editor.undo());
    CHECK(!editor.redo());
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("peer\rline"));
    CHECK_EQ(edits.size(), edits_before_sync);

    // Build history on Note 1, then switch to CRLF Note 2.
    simulate_user_replace(editor.hwnd(), 9, 9, L"!");
    simulate_user_replace(editor.hwnd(), 10, 10, L"?");
    REQUIRE(editor.undo());

    REQUIRE(editor.load_note(make_note(2, "other", LineEnding::Crlf, 1)));
    const CHARRANGE note2_caret = get_selection(editor.hwnd());
    CHECK_EQ(note2_caret.cpMin, LONG{0});
    CHECK_EQ(note2_caret.cpMax, LONG{0});
    CHECK(!editor.can_undo());
    CHECK(!editor.can_redo());
    CHECK(!editor.undo());
    CHECK(!editor.redo());

    simulate_user_replace(editor.hwnd(), 5, 5, L"\r!");
    CHECK_EQ(edits.back().id, NoteId{2});
    CHECK_EQ(edits.back().body, std::string("other\r\n!"));
}

TEST(Slice33_Stateful, MixedEolCheckboxToggle_ViewEditRoundTrip_PreservesBytesAndClampsSelection) {
    // Arrange
    NoteStore store{};
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"MixedCheckboxState", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    const auto opened = store.open_note("C:\\notes\\mixed.md", "",
                                        "- [ ] first\r\n- [ ] second\nthird\r\n");
    REQUIRE(opened.ok);
    const NoteId id = opened.note_id;
    REQUIRE(store.find(id) != nullptr);
    CHECK_EQ(store.find(id)->line_ending, LineEnding::Mixed);

    std::size_t sync_count = 0;
    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteContentChanged ||
            ev.kind == NoteEventKind::NoteReloaded) {
            if (const NoteRecord* rec = store.find(ev.note_id)) {
                if (editor.sync_from_store(*rec)) {
                    ++sync_count;
                }
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    std::size_t edit_calls = 0;
    std::string last_body;
    editor.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
        ++edit_calls;
        last_body = std::move(body);
        return 0;
    });

    REQUIRE(editor.load_note(*store.find(id)));
    CHARRANGE multi_sel{14, 30};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&multi_sel));
    editor.set_visible(false);  // Simulate View Mode.

    // Act: toggle both task checkboxes using the current store revision each time.
    REQUIRE(store.find(id) != nullptr);
    const std::uint64_t r0 = store.find(id)->content_revision;
    REQUIRE(store.toggle_checkbox(id, r0, 3).patched);
    REQUIRE(store.find(id) != nullptr);
    const std::uint64_t r1 = store.find(id)->content_revision;
    REQUIRE(store.toggle_checkbox(id, r1, 16).patched);

    // Assert: exact mixed line endings preserved, synced twice, zero user edits, selection intact.
    REQUIRE(store.find(id) != nullptr);
    CHECK_EQ(store.find(id)->body, std::string("- [x] first\r\n- [x] second\nthird\r\n"));
    CHECK_EQ(sync_count, std::size_t{2});
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(editor.loaded_revision(), store.find(id)->content_revision);
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);
    const CHARRANGE after_toggles_sel = get_selection(editor.hwnd());
    CHECK_EQ(after_toggles_sel.cpMin, LONG{14});
    CHECK_EQ(after_toggles_sel.cpMax, LONG{30});

    // Re-enter Edit Mode and fire a spurious EN_CHANGE notification.
    REQUIRE(editor.load_note(*store.find(id)));
    editor.set_visible(true);
    CHECK(!editor.handle_command(MAKEWPARAM(editor.control_id(), EN_CHANGE),
                                 reinterpret_cast<LPARAM>(editor.hwnd())));

    const CHARRANGE after_reenter_sel = get_selection(editor.hwnd());
    CHECK_EQ(after_reenter_sel.cpMin, LONG{14});
    CHECK_EQ(after_reenter_sel.cpMax, LONG{30});
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(store.find(id)->body, std::string("- [x] first\r\n- [x] second\nthird\r\n"));

    // Peer shrinks note: undo cleared, EOL updated, selection clamped from {14, 30} to {5, 5}.
    REQUIRE(store.update_body(id, "short"));
    CHECK_EQ(sync_count, std::size_t{3});
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("short"));
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Crlf);
    CHECK(!editor.can_undo());
    CHECK(!editor.can_redo());
    const CHARRANGE clamped_sel = get_selection(editor.hwnd());
    CHECK_EQ(clamped_sel.cpMin, LONG{5});
    CHECK_EQ(clamped_sel.cpMax, LONG{5});

    // User edit after peer shrink uses updated CRLF line ending.
    simulate_user_replace(editor.hwnd(), 5, 5, L"\rline2");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK_EQ(last_body, std::string("short\r\nline2"));

    store.unsubscribe(sub_id);
}

TEST(Slice33_Stateful, ClearDestroyRecreateLifecycle_RejectsStaleIdsAndResetsSnapshot) {
    // Arrange
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host1(L"ClearLifeHost1", &editor);
    REQUIRE(host1.valid());

    std::size_t edit_calls = 0;
    std::uint64_t next_rev = 10;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return ++next_rev;
    });

    REQUIRE(editor.create(host1.hwnd(), &fonts, &default_win98_theme(), 1.0f,
                          std::uint16_t{1111}, false));
    const HWND old_hwnd = editor.hwnd();
    REQUIRE(old_hwnd != nullptr);

    const NoteRecord note1 = make_note(1, "alpha\nbeta", LineEnding::Lf, 5);
    REQUIRE(editor.load_note(note1));
    simulate_user_replace(editor.hwnd(), 10, 10, L"!");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());

    // Act: clear active note and verify snapshot reset plus stale-op rejection.
    editor.clear_note();

    // Assert
    CHECK_EQ(editor.loaded_note_id(), kInvalidNoteId);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{0});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Crlf);
    CHECK(editor.read_cr_text_utf8().empty());
    CHECK(!editor.can_undo());
    CHECK(!editor.can_redo());

    CHECK(!editor.sync_from_store(make_note(1, "newer", LineEnding::Lf, 6)));
    editor.acknowledge_revision(1, 99);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{0});
    CHECK(!editor.handle_command(MAKEWPARAM(1111, EN_CHANGE),
                                 reinterpret_cast<LPARAM>(old_hwnd)));
    CHECK_EQ(edit_calls, std::size_t{1});

    // Re-loading the exact same note1 (id=1, rev=5) MUST reload, not skip as stale no-op.
    REQUIRE(editor.load_note(note1));
    CHECK_EQ(editor.read_cr_text_utf8(), std::string("alpha\rbeta"));
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
    CHECK_EQ(editor.loaded_note_id(), NoteId{1});
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{5});

    // Stale acknowledge_revision for note 1 while note 2 is loaded must be ignored.
    const NoteRecord note2 = make_note(2, "two", LineEnding::Crlf, 1);
    REQUIRE(editor.load_note(note2));
    editor.acknowledge_revision(1, 42);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{1});

    // Double destroy is idempotent and releases HWND, font, and snapshot cleanly.
    editor.destroy();
    editor.destroy();
    CHECK(::IsWindow(old_hwnd) == FALSE);
    CHECK(!editor.is_created());
    CHECK(editor.hwnd() == nullptr);
    CHECK(editor.font_handle() == nullptr);
    CHECK_EQ(editor.loaded_note_id(), kInvalidNoteId);

    // Recreate on a second hidden parent reusing the same NoteEditorHost instance.
    ScopedCommandHost host2(L"ClearLifeHost2", &editor);
    REQUIRE(host2.valid());
    REQUIRE(editor.create(host2.hwnd(), &fonts, &default_win98_theme(), 1.5f,
                          std::uint16_t{2222}, true));
    const HWND second_hwnd = editor.hwnd();
    REQUIRE(second_hwnd != nullptr);
    CHECK_EQ(editor.control_id(), std::uint16_t{2222});
    CHECK(!editor.is_visible());
    REQUIRE(editor.load_note(note1));

    // Reject notifications with stale control ID or stale HWND.
    CHECK(!editor.handle_command(MAKEWPARAM(1111, EN_CHANGE),
                                 reinterpret_cast<LPARAM>(second_hwnd)));
    CHECK(!editor.handle_command(MAKEWPARAM(2222, EN_CHANGE),
                                 reinterpret_cast<LPARAM>(old_hwnd)));
    CHECK_EQ(edit_calls, std::size_t{1});

    // Failed create(nullptr, &fonts) on live editor tears down prior live state cleanly.
    CHECK(!editor.create(nullptr, &fonts));
    CHECK(!editor.is_created());
    CHECK(editor.hwnd() == nullptr);
    CHECK(editor.font_handle() == nullptr);
    CHECK_EQ(editor.loaded_note_id(), kInvalidNoteId);
    CHECK(::IsWindow(second_hwnd) == FALSE);
}
