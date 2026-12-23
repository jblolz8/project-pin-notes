#include "TestFramework.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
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
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::Theme;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::kMinBaseBodyFontDip;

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

TEST(Slice33_Contracts, HandleCommand_RejectsWrongNotificationControlIdHwndAndUnboundState) {
    // Arrange
    NoteEditorHost editor_a{};
    NoteEditorHost editor_b{};
    ScopedCommandHost host(L"ContractHandleCmd", &editor_a);
    REQUIRE(host.valid());

    REQUIRE(editor_a.create(host.hwnd(), nullptr, &default_win98_theme(), 1.0f, 1001, false));
    REQUIRE(editor_b.create(host.hwnd(), nullptr, &default_win98_theme(), 1.0f, 1002, false));

    std::size_t edit_calls = 0;
    std::string last_body;
    std::uint64_t rev = 1;
    editor_a.set_edit_callback([&](NoteId, std::string restored_utf8_body) -> std::uint64_t {
        ++edit_calls;
        last_body = std::move(restored_utf8_body);
        return ++rev;
    });

    REQUIRE(editor_a.load_note(make_note(1, "alpha", LineEnding::Crlf, 1)));
    REQUIRE(editor_b.load_note(make_note(2, "beta", LineEnding::Lf, 1)));

    // Mutate editor_a text without emitting EN_CHANGE so current_cr_text != loaded_cr_text_.
    ::SendMessageW(editor_a.hwnd(), EM_SETEVENTMASK, 0, static_cast<LPARAM>(0));
    simulate_user_replace(editor_a.hwnd(), 5, 5, L"!");
    CHECK_EQ(editor_a.read_cr_text_utf8(), std::string("alpha!"));

    // Act & Assert: reject wrong notification codes, control ID, and source HWND.
    const LPARAM hwnd_a = reinterpret_cast<LPARAM>(editor_a.hwnd());
    const LPARAM hwnd_b = reinterpret_cast<LPARAM>(editor_b.hwnd());
    CHECK(!editor_a.handle_command(MAKEWPARAM(1001, EN_UPDATE), hwnd_a));
    CHECK(!editor_a.handle_command(MAKEWPARAM(1001, EN_SETFOCUS), hwnd_a));
    CHECK(!editor_a.handle_command(MAKEWPARAM(1002, EN_CHANGE), hwnd_a));
    CHECK(!editor_a.handle_command(MAKEWPARAM(1001, EN_CHANGE), hwnd_b));
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(editor_a.loaded_revision(), std::uint64_t{1});

    // Restore ENM_CHANGE and deliver matching EN_CHANGE directly.
    ::SendMessageW(editor_a.hwnd(), EM_SETEVENTMASK, 0, static_cast<LPARAM>(ENM_CHANGE));
    CHECK(editor_a.handle_command(MAKEWPARAM(1001, EN_CHANGE), hwnd_a));
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK_EQ(last_body, std::string("alpha!"));
    CHECK_EQ(editor_a.loaded_revision(), std::uint64_t{2});

    // Unbound state rejects both live EN_CHANGE notifications and direct handle_command calls.
    editor_a.clear_note();
    simulate_user_replace(editor_a.hwnd(), 0, 0, L"unbound");
    const bool direct_after_clear = editor_a.handle_command(MAKEWPARAM(1001, EN_CHANGE), hwnd_a);
    CHECK_EQ(editor_a.loaded_note_id(), kInvalidNoteId);
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(!direct_after_clear);
}

TEST(Slice33_Contracts, SyncFromStore_AdoptsExternalReloadLineEndingAndClearsStaleUndo) {
    // Arrange
    NoteEditorHost editor{};
    ScopedCommandHost host(L"ContractExternalReload", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), nullptr));

    NoteStore store{};
    struct CapturedEdit {
        NoteId id = kInvalidNoteId;
        std::string body;
    };
    std::vector<CapturedEdit> edits;
    std::size_t sync_applied = 0;

    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteContentChanged ||
            ev.kind == NoteEventKind::NoteReloaded) {
            if (const NoteRecord* rec = store.find(ev.note_id)) {
                if (editor.sync_from_store(*rec)) {
                    ++sync_applied;
                }
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    editor.set_edit_callback([&](NoteId id, std::string body) -> std::uint64_t {
        edits.push_back(CapturedEdit{id, body});
        store.update_body(id, body);
        const NoteRecord* updated = store.find(id);
        return updated != nullptr ? updated->content_revision : 0;
    });

    const auto opened = store.open_note("C:\\notes\\a.md", "", "one\r\ntwo");
    REQUIRE(opened.ok);
    const NoteId id = opened.note_id;
    REQUIRE(editor.load_note(*store.find(id)));

    simulate_user_replace(editor.hwnd(), 7, 7, L"!");
    REQUIRE(editor.can_undo());
    REQUIRE(edits.size() == 1u);
    const CHARRANGE pre_reload_sel = get_selection(editor.hwnd());
    CHECK_EQ(pre_reload_sel.cpMin, 8);
    CHECK_EQ(pre_reload_sel.cpMax, 8);

    // Act: external reload switches the note from CRLF to LF and shrinks UTF-16 length to 5.
    REQUIRE(store.apply_external_reload(id, "x\ny\nz"));

    // Assert: sync applied with zero false edits, LF adopted, stale undo cleared, caret clamped.
    CHECK_EQ(sync_applied, std::size_t{1});
    CHECK_EQ(edits.size(), std::size_t{1});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
    CHECK_EQ(editor.loaded_revision(), store.find(id)->content_revision);
    CHECK(!editor.can_undo());
    const CHARRANGE clamped_sel = get_selection(editor.hwnd());
    CHECK_EQ(clamped_sel.cpMin, 5);
    CHECK_EQ(clamped_sel.cpMax, 5);

    // Subsequent edit must restore LF line endings strictly without any '\r'.
    simulate_user_replace(editor.hwnd(), 5, 5, L"\rw");
    REQUIRE(edits.size() == 2u);
    CHECK_EQ(edits.back().body, std::string("x\ny\nz\nw"));
    CHECK(edits.back().body.find('\r') == std::string::npos);
    CHECK_EQ(sync_applied, std::size_t{1});

    store.unsubscribe(sub_id);
}

TEST(Slice33_Contracts, ReturnZeroWithoutAcknowledge_SuppressesSynchronousEchoAndPreservesLfAndUndo) {
    // Arrange
    NoteEditorHost editor{};
    ScopedCommandHost host(L"ContractReturnZero", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), nullptr));

    NoteStore store{};
    const auto opened = store.open_note("C:\\notes\\unix.md", "", "alpha\nbeta");
    REQUIRE(opened.ok);
    const NoteId id = opened.note_id;

    std::size_t sync_applied = 0;
    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteContentChanged) {
            if (const NoteRecord* rec = store.find(ev.note_id)) {
                if (editor.sync_from_store(*rec)) {
                    ++sync_applied;
                }
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    // Intentionally return 0 without calling acknowledge_revision.
    editor.set_edit_callback([&](NoteId note_id, std::string restored) -> std::uint64_t {
        store.update_body(note_id, restored);
        return 0;
    });

    REQUIRE(editor.load_note(*store.find(id)));

    // Act: transiently delete "\nbeta" (leaves single-line "alpha", where store falls back to CRLF).
    simulate_user_replace(editor.hwnd(), 5, 10, L"");

    // Assert: synchronous echo suppressed, revision advanced, LF & undo & selection preserved.
    CHECK_EQ(sync_applied, std::size_t{0});
    CHECK_EQ(editor.loaded_revision(), store.find(id)->content_revision);
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
    CHECK(editor.can_undo());
    const CHARRANGE after_delete_sel = get_selection(editor.hwnd());
    CHECK_EQ(after_delete_sel.cpMin, 5);
    CHECK_EQ(after_delete_sel.cpMax, 5);

    // Outside dispatch, matching revision must still reject redundant sync_from_store.
    CHECK(!editor.sync_from_store(*store.find(id)));

    // Re-introducing a newline must restore LF strictly in the store.
    simulate_user_replace(editor.hwnd(), 5, 5, L"\rgamma");
    CHECK_EQ(sync_applied, std::size_t{0});
    CHECK_EQ(store.find(id)->body, std::string("alpha\ngamma"));
    CHECK_EQ(store.find(id)->line_ending, LineEnding::Lf);

    store.unsubscribe(sub_id);
}

TEST(Slice33_Contracts, PlainTextRtfRefusalSetMonospaceIdempotencyAndNullFallbacks) {
    // Arrange
    NoteEditorHost editor{};
    ScopedCommandHost host(L"ContractPlainRtfMono", &editor);
    REQUIRE(host.valid());

    Theme low_theme = default_win98_theme();
    low_theme.typography.base_body_dip = 10.0f;
    low_theme.palette.surface = RGB(230, 231, 232);
    low_theme.palette.text_primary = RGB(20, 30, 40);

    REQUIRE(editor.create(host.hwnd(), nullptr, &low_theme, 1.0f, 1001, false));

    std::size_t edit_calls = 0;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return ++rev;
    });

    // Font size clamps up from 10.0f to kMinBaseBodyFontDip (16px at 1.0x DPI).
    REQUIRE(editor.font_handle() != nullptr);
    LOGFONTW lf_initial{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_initial), &lf_initial) ==
            sizeof(lf_initial));
    CHECK(std::abs(lf_initial.lfHeight) >= static_cast<long>(kMinBaseBodyFontDip));

    REQUIRE(editor.load_note(make_note(1, "hello", LineEnding::Crlf, 1)));
    simulate_user_replace(editor.hwnd(), 5, 5, L"!");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());

    // set_theme(nullptr) falls back to default_win98_theme without false edits.
    editor.set_theme(nullptr);
    CHECK_EQ(edit_calls, std::size_t{1});
    const COLORREF prev_bg = static_cast<COLORREF>(::SendMessageW(
        editor.hwnd(), EM_SETBKGNDCOLOR, 0,
        static_cast<LPARAM>(default_win98_theme().palette.surface)));
    CHECK_EQ(prev_bg, default_win98_theme().palette.surface);

    CHARFORMAT2W cf_default{};
    cf_default.cbSize = sizeof(cf_default);
    ::SendMessageW(editor.hwnd(), EM_GETCHARFORMAT, SCF_DEFAULT,
                   reinterpret_cast<LPARAM>(&cf_default));
    CHECK_EQ(cf_default.crTextColor, default_win98_theme().palette.text_primary);

    // set_monospace(false) is an idempotent no-op preserving the exact HFONT handle.
    const HFONT h1 = editor.font_handle();
    editor.set_monospace(false);
    CHECK(editor.font_handle() == h1);

    // Switching to monospace creates a FIXED_PITCH font >= 16px, preserving undo and edit count.
    editor.set_monospace(true);
    REQUIRE(editor.font_handle() != nullptr);
    CHECK(editor.font_handle() != h1);
    LOGFONTW lf_mono{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_mono), &lf_mono) == sizeof(lf_mono));
    CHECK_EQ(static_cast<int>(lf_mono.lfPitchAndFamily & 0x03), static_cast<int>(FIXED_PITCH));
    CHECK(std::abs(lf_mono.lfHeight) >= static_cast<long>(kMinBaseBodyFontDip));
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());

    // Switching back to proportional clears FIXED_PITCH, preserving undo and edit count.
    editor.set_monospace(false);
    REQUIRE(editor.font_handle() != nullptr);
    LOGFONTW lf_sans{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_sans), &lf_sans) == sizeof(lf_sans));
    CHECK((lf_sans.lfPitchAndFamily & 0x03) != FIXED_PITCH);
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());

    // Plain-text mode refuses RTF interpretation via EM_SETTEXTEX.
    editor.clear_note();
    const LRESULT text_mode = ::SendMessageW(editor.hwnd(), EM_GETTEXTMODE, 0, 0);
    const LRESULT required_mode =
        static_cast<LRESULT>(TM_PLAINTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE);
    CHECK((text_mode & required_mode) == required_mode);

    static constexpr const char kRtfLiteral[] = "{\\rtf1\\ansi\\b bold\\b0}";
    SETTEXTEX st{};
    st.flags = ST_DEFAULT;
    st.codepage = CP_ACP;
    const LRESULT set_result = ::SendMessageW(
        editor.hwnd(), EM_SETTEXTEX, reinterpret_cast<WPARAM>(&st),
        reinterpret_cast<LPARAM>(kRtfLiteral));
    CHECK(set_result != 0);
    CHECK_EQ(editor.read_cr_text_utf8(), std::string(kRtfLiteral));

    CHARRANGE all_sel{0, -1};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&all_sel));
    CHARFORMAT2W cf_sel{};
    cf_sel.cbSize = sizeof(cf_sel);
    ::SendMessageW(editor.hwnd(), EM_GETCHARFORMAT, SCF_SELECTION,
                   reinterpret_cast<LPARAM>(&cf_sel));
    CHECK((cf_sel.dwEffects & CFE_BOLD) == 0);
}
