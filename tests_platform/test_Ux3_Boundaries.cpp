#include "PlatformTestHelpers.hpp"
#include "TestFramework.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace ui = pin_notes::ui;
namespace tp = pin_notes::test_platform;

std::string to_utf8_or_empty(std::wstring_view wide) {
    auto conv = platform::wide_to_utf8(wide);
    return conv.has_value() ? std::move(*conv) : std::string{};
}

std::string to_upper_slash_variant(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    for (char c : path) {
        if (c == '\\') {
            out.push_back('/');
        } else if (c >= 'a' && c <= 'z') {
            out.push_back(static_cast<char>(c - 'a' + 'A'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool is_empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

bool rects_overlap(const RECT& a, const RECT& b) noexcept {
    if (is_empty_rect(a) || is_empty_rect(b)) {
        return false;
    }
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

ui::CoordinatorServices make_sandboxed_services(core::SessionIO session_io) {
    ui::CoordinatorServices services{};
    services.session_io = std::move(session_io);
    services.enable_tray = false;
    services.enable_file_watcher = false;
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return false; };
    return services;
}

ui::CoordinatorServices make_sandboxed_services(const std::wstring& appdata_dir) {
    return make_sandboxed_services(platform::make_session_io(appdata_dir));
}

class OffscreenDib {
public:
    OffscreenDib() noexcept = default;
    ~OffscreenDib() noexcept { reset(); }

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;

    bool create(int width, int height) noexcept {
        reset();
        if (width <= 0 || height <= 0) {
            return false;
        }
        dc_.reset(::CreateCompatibleDC(nullptr));
        if (!dc_) {
            return false;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        dib_.reset(::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!dib_ || bits == nullptr) {
            reset();
            return false;
        }
        HGDIOBJ prev = ::SelectObject(dc_.get(), dib_.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            reset();
            return false;
        }
        old_bmp_ = prev;
        return true;
    }

    HDC dc() const noexcept { return dc_.get(); }

    void reset() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
        dib_.reset();
        dc_.reset();
    }

private:
    platform::UniqueMemoryDc dc_{};
    platform::UniqueGdiObject<HBITMAP> dib_{};
    HGDIOBJ old_bmp_ = nullptr;
};

}  // namespace

TEST(Ux3_Boundaries, SaveNoteAsReadOnlyTarget_BlocksSelfMissingAndCanonicalPathVariants) {
    // Arrange
    tp::ScopedTempDir temp(L"Ux3_SaveAsRo");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    const std::wstring sub = temp.create_subdir(L"docs\\sub");
    REQUIRE(!appdata.empty() && !docs.empty() && !sub.empty());

    const std::wstring locked_src_w = docs + L"\\locked_src.md";
    const std::wstring locked_dst_w = docs + L"\\locked_dst.md";
    const std::wstring view_dst_w = docs + L"\\view_dst.md";
    const std::wstring valid_new_w = docs + L"\\brand_new.md";

    REQUIRE(tp::write_file_bytes(locked_src_w, "# Locked Src\r\n"));
    REQUIRE(tp::write_file_bytes(locked_dst_w, "# Locked Dst\r\n"));
    REQUIRE(tp::write_file_bytes(view_dst_w, "# View Dst\r\n"));

    const std::string docs_u8 = to_utf8_or_empty(docs);
    const std::string locked_src_u8 = to_utf8_or_empty(locked_src_w);
    const std::string locked_dst_u8 = to_utf8_or_empty(locked_dst_w);
    const std::string view_dst_u8 = to_utf8_or_empty(view_dst_w);
    const std::string valid_new_u8 = to_utf8_or_empty(valid_new_w);
    REQUIRE(!docs_u8.empty() && !locked_src_u8.empty() && !locked_dst_u8.empty() &&
            !view_dst_u8.empty() && !valid_new_u8.empty());

    ui::AppCoordinator coord(make_sandboxed_services(appdata));

    const ui::OpenFileOutcome src_open = coord.open_file_from_wide_path(locked_src_w);
    const ui::OpenFileOutcome dst_open = coord.open_file_from_wide_path(locked_dst_w);
    const ui::OpenFileOutcome view_open = coord.open_file_from_wide_path(view_dst_w);
    REQUIRE(src_open.status == ui::OpenFileStatus::Ok);
    REQUIRE(dst_open.status == ui::OpenFileStatus::Ok);
    REQUIRE(view_open.status == ui::OpenFileStatus::Ok);

    const core::NoteId locked_src_id = src_open.note_id;
    const core::NoteId locked_dst_id = dst_open.note_id;
    const core::NoteId view_dst_id = view_open.note_id;

    REQUIRE(coord.set_note_lock_mode(locked_src_id, core::NoteLockMode::ReadOnly));
    REQUIRE(coord.set_note_lock_mode(locked_dst_id, core::NoteLockMode::ReadOnly));
    REQUIRE(coord.set_note_lock_mode(view_dst_id, core::NoteLockMode::ViewOnly));

    const core::NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != core::kInvalidNoteId);
    REQUIRE(coord.edit_note_body(temp_id, "# Temp Body\r\n") > 0u);

    const std::string expected_ro_err = "Destination note is locked to Read-Only";

    // Act & Assert — Row 1: exact self-overwrite on ReadOnly source
    {
        const ui::SaveAsOutcome res = coord.save_note_as(locked_src_id, locked_src_u8);
        CHECK(!res.ok);
        CHECK_EQ(res.error, expected_ro_err);
    }

    // Act & Assert — Row 2: uppercase + forward-slash self-overwrite on ReadOnly source
    {
        const std::string self_variant = to_upper_slash_variant(locked_src_u8);
        const ui::SaveAsOutcome res = coord.save_note_as(locked_src_id, self_variant);
        CHECK(!res.ok);
        CHECK_EQ(res.error, expected_ro_err);
    }

    // Act & Assert — Row 3: dot-dot + uppercase + forward-slash peer overwrite on ReadOnly target
    {
        const std::string dotdot_variant =
            to_upper_slash_variant(docs_u8) + "/SUB/../LOCKED_DST.MD";
        const ui::SaveAsOutcome res = coord.save_note_as(temp_id, dotdot_variant);
        CHECK(!res.ok);
        CHECK_EQ(res.error, expected_ro_err);
        const auto dst_bytes = platform::read_file_bytes(locked_dst_w);
        REQUIRE(dst_bytes.has_value());
        CHECK_EQ(*dst_bytes, std::string("# Locked Dst\r\n"));
    }

    // Act & Assert — Row 4: missing ReadOnly peer must not be recreated on disk
    {
        REQUIRE(::DeleteFileW(locked_dst_w.c_str()) != FALSE);
        CHECK(coord.store().set_sync_flags(locked_dst_id, core::SyncFlags{false, true, false}));
        const ui::SaveAsOutcome res = coord.save_note_as(temp_id, locked_dst_u8);
        CHECK(!res.ok);
        CHECK_EQ(res.error, expected_ro_err);
        CHECK_EQ(::GetFileAttributesW(locked_dst_w.c_str()), INVALID_FILE_ATTRIBUTES);
    }

    // Act & Assert — Row 5: invalid NoteId, blank target, and invalid UTF-8 target cause no writes
    {
        const ui::SaveAsOutcome bad_id = coord.save_note_as(core::kInvalidNoteId, valid_new_u8);
        const ui::SaveAsOutcome blank_path = coord.save_note_as(locked_src_id, "");
        const ui::SaveAsOutcome bad_utf8 = coord.save_note_as(locked_src_id, "C:\\bad\xFF.md");
        CHECK(!bad_id.ok);
        CHECK(!blank_path.ok);
        CHECK(!bad_utf8.ok);
        CHECK_EQ(::GetFileAttributesW(valid_new_w.c_str()), INVALID_FILE_ATTRIBUTES);
    }

    // Act & Assert — Row 6 (contrast): ViewOnly peer allows overwrite and is evicted
    {
        const ui::SaveAsOutcome res = coord.save_note_as(temp_id, view_dst_u8);
        CHECK(res.ok);
        CHECK_EQ(res.commit.surviving_id, temp_id);
        CHECK_EQ(res.commit.evicted_id, view_dst_id);
        CHECK(coord.store().find(view_dst_id) == nullptr);
        const auto view_bytes = platform::read_file_bytes(view_dst_w);
        REQUIRE(view_bytes.has_value());
        CHECK_EQ(*view_bytes, std::string("# Temp Body\r\n"));
    }

    // Verify ReadOnly source file was never modified throughout
    const auto src_bytes = platform::read_file_bytes(locked_src_w);
    REQUIRE(src_bytes.has_value());
    CHECK_EQ(*src_bytes, std::string("# Locked Src\r\n"));
}

TEST(Ux3_Boundaries, HydrationAndMutators_SanitizeCorruptEnumsAliasesAndSuppressNoOpWrites) {
    // Arrange
    tp::ScopedTempDir temp(L"Ux3_Hydrate");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring existing_a_w = docs + L"\\existing_a.md";
    const std::wstring existing_b_w = docs + L"\\existing_b.md";
    const std::wstring missing_w = docs + L"\\missing.md";
    REQUIRE(tp::write_file_bytes(existing_a_w, "A\r\n"));
    REQUIRE(tp::write_file_bytes(existing_b_w, "B\r\n"));

    const std::string existing_a_u8 = to_utf8_or_empty(existing_a_w);
    const std::string existing_b_u8 = to_utf8_or_empty(existing_b_w);
    const std::string missing_u8 = to_utf8_or_empty(missing_w);
    REQUIRE(!existing_a_u8.empty() && !existing_b_u8.empty() && !missing_u8.empty());

    std::size_t manifest_writes = 0;
    core::SessionIO base_io = platform::make_session_io(appdata);
    core::SessionIO counting_io{};
    counting_io.read_bytes = base_io.read_bytes;
    counting_io.remove = base_io.remove;
    counting_io.write_atomic = [base_io, &manifest_writes](std::string_view rel_path,
                                                           std::string_view bytes) -> bool {
        if (rel_path == core::kSessionManifestRelPath) {
            ++manifest_writes;
        }
        return base_io.write_atomic(rel_path, bytes);
    };

    ui::AppCoordinator coord(make_sandboxed_services(std::move(counting_io)));

    // Part 1 — Corrupt SessionSnapshot hydration
    core::SessionSnapshot snap{};
    snap.next_note_id = 10;
    snap.active_note_id = 3;

    core::NoteRecord temp1{};
    temp1.id = 1;
    temp1.kind = core::NoteKind::Temporary;
    temp1.title = "T1";
    temp1.body = "t";
    temp1.display_alias = "TempLeak";
    temp1.lock_mode = static_cast<core::NoteLockMode>(99);
    snap.temp_notes.push_back(std::move(temp1));

    snap.opened_notes.push_back(
        core::OpenedNoteEntry{2, missing_u8, "Offline Spec", core::NoteLockMode::ReadOnly});
    snap.opened_notes.push_back(core::OpenedNoteEntry{
        3, std::string("\xEF\xBB\xBF") + existing_a_u8, "\xEF\xBB\xBF  Trim\xC3\xA9  ",
        core::NoteLockMode::ViewOnly});
    snap.opened_notes.push_back(core::OpenedNoteEntry{
        4, to_upper_slash_variant(existing_a_u8), "DuplicateWinsNot",
        core::NoteLockMode::ReadOnly});
    snap.opened_notes.push_back(core::OpenedNoteEntry{
        5, existing_b_u8, "bad\x01" "ctrl", static_cast<core::NoteLockMode>(255)});
    snap.opened_notes.push_back(
        core::OpenedNoteEntry{1, existing_b_u8, "IdCollision", core::NoteLockMode::ReadOnly});

    std::vector<std::string> warnings;
    coord.hydrate_session_notes(snap, &warnings, false);

    CHECK(!warnings.empty());

    const core::NoteRecord* r1 = coord.store().find(1);
    REQUIRE(r1 != nullptr);
    CHECK_EQ(r1->kind, core::NoteKind::Temporary);
    CHECK_EQ(r1->lock_mode, core::NoteLockMode::Unlocked);
    CHECK(r1->display_alias.empty());

    const core::NoteRecord* r2 = coord.store().find(2);
    REQUIRE(r2 != nullptr);
    CHECK(r2->sync.missing);
    CHECK_EQ(r2->display_alias, std::string("Offline Spec"));
    CHECK_EQ(r2->lock_mode, core::NoteLockMode::ReadOnly);

    const core::NoteRecord* r3 = coord.store().find(3);
    REQUIRE(r3 != nullptr);
    CHECK_EQ(r3->display_alias, std::string("Trim\xC3\xA9"));
    CHECK_EQ(r3->lock_mode, core::NoteLockMode::ViewOnly);

    CHECK(coord.store().find(4) == nullptr);

    const core::NoteRecord* r5 = coord.store().find(5);
    REQUIRE(r5 != nullptr);
    CHECK(r5->display_alias.empty());
    CHECK_EQ(r5->lock_mode, core::NoteLockMode::Unlocked);

    const core::SessionSaveResult save_res = coord.save_session_manifest();
    CHECK(save_res.ok);

    // Part 2 — Mutator rejection & no-op zero-write table
    manifest_writes = 0;

    CHECK(!coord.set_note_lock_mode(core::kInvalidNoteId, core::NoteLockMode::ReadOnly));
    CHECK(!coord.set_note_lock_mode(999, core::NoteLockMode::ViewOnly));
    CHECK(!coord.set_note_lock_mode(1, static_cast<core::NoteLockMode>(3)));
    CHECK(!coord.set_note_lock_mode(1, static_cast<core::NoteLockMode>(255)));
    CHECK_EQ(manifest_writes, std::size_t{0});

    CHECK(coord.set_note_lock_mode(3, core::NoteLockMode::ViewOnly));
    CHECK_EQ(manifest_writes, std::size_t{0});

    const std::string_view rejected_aliases[] = {
        "bad\xFF",
        std::string_view("a\0b", 3),
        "a\nb",
        "a\rb",
        "a\tb",
        "\x7F",
    };
    CHECK(!coord.set_note_display_alias(1, "TempAlias"));
    CHECK(!coord.set_note_display_alias(core::kInvalidNoteId, "ValidAlias"));
    for (std::string_view bad_alias : rejected_aliases) {
        CHECK(!coord.set_note_display_alias(3, bad_alias));
    }
    CHECK_EQ(manifest_writes, std::size_t{0});
    r3 = coord.store().find(3);
    REQUIRE(r3 != nullptr);
    CHECK_EQ(r3->display_alias, std::string("Trim\xC3\xA9"));

    CHECK(coord.set_note_display_alias(3, "\xEF\xBB\xBF  Trim\xC3\xA9  "));
    CHECK(coord.set_note_display_alias(5, "   \xC2\xA0\xE3\x80\x80  "));
    CHECK_EQ(manifest_writes, std::size_t{0});
}

TEST(Ux3_Boundaries,
     MainWindowLockAndDisplayNameActions_DirtyFailureBranchesAndAdversarialStrings) {
    // Arrange
    tp::ScopedTempDir temp(L"Ux3_MwActions");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    const std::wstring sub = temp.create_subdir(L"docs\\sub");
    REQUIRE(!appdata.empty() && !docs.empty() && !sub.empty());

    const std::wstring file_w = sub + L"\\a.md";
    REQUIRE(tp::write_file_bytes(file_w, "- [ ] item\r\n"));

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    REQUIRE(coord.init_graphics());

    const core::NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != core::kInvalidNoteId);
    const ui::OpenFileOutcome open_res = coord.open_file_from_wide_path(file_w);
    REQUIRE(open_res.status == ui::OpenFileStatus::Ok);
    const core::NoteId a_id = open_res.note_id;

    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));
    mw.select_note(a_id);

    int prompt_calls = 0;
    int prompt_result = IDCANCEL;
    ui::MainWindowDialogHooks hooks{};
    hooks.prompt_save_discard_cancel = [&prompt_calls, &prompt_result](HWND, std::wstring_view,
                                                                       std::wstring_view) -> int {
        ++prompt_calls;
        return prompt_result;
    };
    mw.set_dialog_hooks(hooks);

    // Group 1 — action_set_note_lock_mode clean, invalid-enum, and dirty failure branches
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ViewOnly));
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ReadOnly));
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::Unlocked));
    CHECK_EQ(prompt_calls, 0);

    // Open inline alias edit (prompt_rename intentionally unset), then test invalid lock enums.
    mw.action_set_display_name(a_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    CHECK(!mw.action_set_note_lock_mode(a_id, static_cast<core::NoteLockMode>(3)));
    CHECK(!mw.action_set_note_lock_mode(a_id, static_cast<core::NoteLockMode>(255)));
    CHECK_EQ(prompt_calls, 0);
    CHECK(mw.rename_edit_hwnd() != nullptr);
    ::SendMessageW(mw.rename_edit_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(mw.rename_edit_hwnd() == nullptr);

    // Dirty note edge branches
    REQUIRE(coord.edit_note_body(a_id, "Dirty\r\n") > 0u);
    REQUIRE(coord.store().find(a_id) != nullptr);
    REQUIRE(coord.store().find(a_id)->sync.dirty);

    prompt_calls = 0;
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::Unlocked));
    CHECK_EQ(prompt_calls, 0);

    const int unexpected_codes[] = {0, -1, IDABORT};
    for (int code : unexpected_codes) {
        prompt_calls = 0;
        prompt_result = code;
        CHECK(!mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ViewOnly));
        CHECK_EQ(prompt_calls, 1);
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK(rec->sync.dirty);
        CHECK_EQ(rec->lock_mode, core::NoteLockMode::Unlocked);
    }

    // IDNO discard when disk file contains invalid UTF-8
    REQUIRE(tp::write_file_bytes(file_w, std::string_view("bad\xFF", 4)));
    prompt_calls = 0;
    prompt_result = IDNO;
    CHECK(!mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ReadOnly));
    CHECK_EQ(prompt_calls, 1);
    {
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK(rec->sync.dirty);
        CHECK_EQ(rec->lock_mode, core::NoteLockMode::Unlocked);
    }

    // Restore valid UTF-8, reload cleanly, lock to ViewOnly, then force Dirty while ViewOnly
    // by placing a directory at the exact target file path so write_file_atomic fails.
    REQUIRE(tp::write_file_bytes(file_w, "- [ ] item\r\n"));
    REQUIRE(coord.reload_note_from_disk(a_id));
    prompt_calls = 0;
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ViewOnly));
    CHECK_EQ(prompt_calls, 0);

    REQUIRE(::DeleteFileW(file_w.c_str()) != FALSE);
    REQUIRE(::CreateDirectoryW(file_w.c_str(), nullptr) != FALSE);
    {
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        const std::size_t bracket_pos = rec->body.find('[');
        REQUIRE(bracket_pos != std::string::npos);
        const core::CheckboxToggleResult tog =
            coord.toggle_checkbox(a_id, rec->content_revision, bracket_pos + 1u);
        CHECK(tog.patched);
        CHECK_EQ(tog.action, core::CheckboxWriteAction::WriteOpenedNoteToDisk);

        rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK(rec->sync.dirty);
        CHECK_EQ(rec->lock_mode, core::NoteLockMode::ViewOnly);
    }

    prompt_calls = 0;
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ViewOnly));
    CHECK_EQ(prompt_calls, 0);

    prompt_calls = 0;
    prompt_result = IDCANCEL;
    CHECK(!mw.action_set_note_lock_mode(a_id, core::NoteLockMode::ReadOnly));
    CHECK_EQ(prompt_calls, 1);
    {
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK(rec->sync.dirty);
        CHECK_EQ(rec->lock_mode, core::NoteLockMode::ViewOnly);
    }

    prompt_calls = 0;
    CHECK(mw.action_set_note_lock_mode(a_id, core::NoteLockMode::Unlocked));
    CHECK_EQ(prompt_calls, 0);

    CHECK(::RemoveDirectoryW(file_w.c_str()) != FALSE);
    CHECK(tp::write_file_bytes(file_w, "- [ ] item\r\n"));

    // Group 2 — action_set_display_name adversarial strings & Temporary Note rejection
    REQUIRE(coord.set_note_display_alias(a_id, "Safe Alias"));

    int rename_calls = 0;
    std::optional<std::wstring> next_rename = std::nullopt;
    hooks.prompt_rename = [&rename_calls, &next_rename](HWND, std::wstring_view) {
        ++rename_calls;
        return next_rename;
    };
    mw.set_dialog_hooks(hooks);

    rename_calls = 0;
    next_rename = L"ShouldNotRun";
    mw.action_set_display_name(temp_id);
    CHECK_EQ(rename_calls, 0);
    CHECK(mw.rename_edit_hwnd() == nullptr);

    const std::optional<std::wstring> rejected_inputs[] = {
        std::wstring(L"a\0b", 3),
        std::wstring(L"line1\r\nline2"),
        std::wstring(L"tab\there"),
        std::wstring(L"\x0001" L"ctrl"),
        std::wstring(L"\x007F" L"del"),
        std::wstring(1, static_cast<wchar_t>(0xD800)),
        std::nullopt,
    };
    for (const auto& candidate : rejected_inputs) {
        next_rename = candidate;
        mw.action_set_display_name(a_id);
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->display_alias, std::string("Safe Alias"));
    }

    // Valid adversarial payload with markup, format tokens, and surrogate-pair emoji (U+1F4CC)
    next_rename = std::wstring(L"<script>{{x}}</script> & 100% %n \xD83D\xDCCC");
    mw.action_set_display_name(a_id);
    {
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->display_alias,
                 std::string("<script>{{x}}</script> & 100% %n \xF0\x9F\x93\x8C"));
    }
    OffscreenDib dib{};
    REQUIRE(dib.create(640, 480));
    mw.paint_to_dc(dib.dc());

    // Unicode whitespace blank clears alias
    next_rename = std::wstring(L"   \u00A0\u3000  ");
    mw.action_set_display_name(a_id);
    {
        const core::NoteRecord* rec = coord.store().find(a_id);
        REQUIRE(rec != nullptr);
        CHECK(rec->display_alias.empty());
    }
}

TEST(Ux3_Boundaries,
     MainWindowActionSetDisplayName_CollapsedLeftPanelDoesNotSpawnOverTitleBar) {
    // Arrange
    tp::ScopedTempDir temp(L"Ux3_CollapsedRename");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\open.md";
    REQUIRE(tp::write_file_bytes(file_w, "# Open\r\n"));

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    REQUIRE(coord.init_graphics());
    const ui::OpenFileOutcome open_res = coord.open_file_from_wide_path(file_w);
    REQUIRE(open_res.status == ui::OpenFileStatus::Ok);
    const core::NoteId open_id = open_res.note_id;

    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));
    mw.set_dialog_hooks(ui::MainWindowDialogHooks{});
    mw.select_note(open_id);

    mw.set_left_panel_collapsed(true);
    REQUIRE(mw.is_left_panel_collapsed());

    // Act
    mw.action_set_display_name(open_id);

    // Assert — honest contract: collapsed Left Panel must not spawn an EDIT box over the title bar
    HWND edit = mw.rename_edit_hwnd();
    if (edit != nullptr) {
        CHECK(!mw.is_left_panel_collapsed());
        RECT edit_rc{};
        CHECK(::GetWindowRect(edit, &edit_rc) != FALSE);
        ::MapWindowPoints(HWND_DESKTOP, mw.hwnd(), reinterpret_cast<LPPOINT>(&edit_rc), 2);
        const RECT& list_rc = mw.left_list_rect_px();
        const bool inside_list =
            !is_empty_rect(list_rc) &&
            edit_rc.left >= list_rc.left && edit_rc.top >= list_rc.top &&
            edit_rc.right <= list_rc.right && edit_rc.bottom <= list_rc.bottom;
        CHECK(inside_list);
    }
}

TEST(Ux3_Boundaries,
     NotePaneViewLockedGeometry_BlankWhitespaceInvalidIdNarrowWidthsTooltipsAndMinPaint) {
    // Arrange
    tp::ScopedTempDir temp(L"Ux3_PaneGeom");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::string blank_ws_bytes = "\xEF\xBB\xBF   \t\r\n\xC2\xA0\xE3\x80\x80";
    const std::wstring blank_u_w = docs + L"\\blank_u.md";
    const std::wstring blank_v_w = docs + L"\\blank_v.md";
    const std::wstring blank_r_w = docs + L"\\blank_r.md";
    const std::wstring long_w = docs + L"\\long_note.md";

    REQUIRE(tp::write_file_bytes(blank_u_w, blank_ws_bytes));
    REQUIRE(tp::write_file_bytes(blank_v_w, blank_ws_bytes));
    REQUIRE(tp::write_file_bytes(blank_r_w, blank_ws_bytes));
    REQUIRE(tp::write_file_bytes(long_w, "# Heading One\r\n\r\nBody text line.\r\n"));

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    REQUIRE(coord.init_graphics());

    const ui::OpenFileOutcome u_open = coord.open_file_from_wide_path(blank_u_w);
    const ui::OpenFileOutcome v_open = coord.open_file_from_wide_path(blank_v_w);
    const ui::OpenFileOutcome r_open = coord.open_file_from_wide_path(blank_r_w);
    const ui::OpenFileOutcome l_open = coord.open_file_from_wide_path(long_w);
    REQUIRE(u_open.status == ui::OpenFileStatus::Ok);
    REQUIRE(v_open.status == ui::OpenFileStatus::Ok);
    REQUIRE(r_open.status == ui::OpenFileStatus::Ok);
    REQUIRE(l_open.status == ui::OpenFileStatus::Ok);

    const core::NoteId blank_u_id = u_open.note_id;
    const core::NoteId blank_v_id = v_open.note_id;
    const core::NoteId blank_r_id = r_open.note_id;
    const core::NoteId long_id = l_open.note_id;

    REQUIRE(coord.set_note_lock_mode(blank_v_id, core::NoteLockMode::ViewOnly));
    REQUIRE(coord.set_note_lock_mode(blank_r_id, core::NoteLockMode::ReadOnly));

    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));

    auto layout_pane = [&](const core::RectDip& middle, float dpi_scale) {
        HDWP hdwp = mw.note_pane().update_layout(coord.store(), middle, core::RectDip{}, false,
                                                  dpi_scale, nullptr);
        mw.note_pane().commit_deferred_layout(hdwp);
    };

    // Part 1 — Blank-but-nonzero-byte whitespace body & kInvalidNoteId reset
    mw.note_pane().bind_note(coord.store(), blank_u_id);
    CHECK(mw.note_pane().is_edit_mode());

    mw.note_pane().bind_note(coord.store(), blank_v_id);
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK((::GetWindowLongPtrW(mw.note_pane().editor_host().hwnd(), GWL_STYLE) & WS_VISIBLE) ==
          LONG_PTR{0});

    mw.note_pane().bind_note(coord.store(), blank_r_id);
    layout_pane(core::RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 1.0f);
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK((::GetWindowLongPtrW(mw.note_pane().editor_host().hwnd(), GWL_STYLE) & WS_VISIBLE) ==
          LONG_PTR{0});
    CHECK(!is_empty_rect(mw.note_pane().lock_badge_rect_px()));

    mw.note_pane().bind_note(coord.store(), core::kInvalidNoteId);
    layout_pane(core::RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 1.0f);
    CHECK_EQ(mw.note_pane().note_id(), core::kInvalidNoteId);
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK(is_empty_rect(mw.note_pane().mode_button_rect_px()));
    CHECK(is_empty_rect(mw.note_pane().lock_badge_rect_px()));

    // Part 2 — Ultra-narrow & invalid-DPI update_layout matrix on long aliased ReadOnly Dirty Missing
    REQUIRE(coord.set_note_display_alias(long_id, "Very Long Display Name <script> & 100% %s %n"));
    REQUIRE(coord.set_note_lock_mode(long_id, core::NoteLockMode::ReadOnly));
    REQUIRE(coord.store().set_sync_flags(long_id, core::SyncFlags{true, true, false}));
    mw.note_pane().bind_note(coord.store(), long_id);

    const core::RectDip rects[] = {
        core::RectDip{0.0f, 0.0f, 24.0f, 28.0f},
        core::RectDip{0.0f, 0.0f, 48.0f, 28.0f},
        core::RectDip{0.0f, 0.0f, 300.0f, 220.0f},
    };
    const float dpis[] = {
        1.0f,
        1.5f,
        std::numeric_limits<float>::quiet_NaN(),
        -1.0f,
    };
    for (const core::RectDip& rc : rects) {
        for (float dpi : dpis) {
            layout_pane(rc, dpi);
            CHECK(is_empty_rect(mw.note_pane().mode_button_rect_px()));
            const RECT& lock_rc = mw.note_pane().lock_badge_rect_px();
            const bool valid_lock =
                is_empty_rect(lock_rc) || (lock_rc.left < lock_rc.right && lock_rc.top < lock_rc.bottom);
            CHECK(valid_lock);
            CHECK(!rects_overlap(lock_rc, mw.note_pane().left_panel_button_rect_px()));
            CHECK(!rects_overlap(lock_rc, mw.note_pane().chapters_button_rect_px()));
        }
    }

    // Part 3 — hit_test_tooltip boundary hits
    REQUIRE(coord.set_note_lock_mode(long_id, core::NoteLockMode::ViewOnly));
    layout_pane(core::RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 1.0f);
    CHECK(!mw.note_pane().hit_test_tooltip(coord.store(), 0, 0).has_value());
    CHECK(!mw.note_pane().hit_test_tooltip(coord.store(), 100, 120).has_value());

    {
        const RECT& lock_v = mw.note_pane().lock_badge_rect_px();
        REQUIRE(!is_empty_rect(lock_v));
        const int cy = (lock_v.top + lock_v.bottom) / 2;
        const auto hit_v =
            mw.note_pane().hit_test_tooltip(coord.store(), (lock_v.left + lock_v.right) / 2, cy);
        REQUIRE(hit_v.has_value());
        CHECK_EQ(hit_v->zone_id, 104);

        const auto hit_title = mw.note_pane().hit_test_tooltip(coord.store(), lock_v.right + 16, cy);
        REQUIRE(hit_title.has_value());
        CHECK_EQ(hit_title->zone_id, 103);
        CHECK(hit_title->text == long_w);
    }

    REQUIRE(coord.set_note_lock_mode(long_id, core::NoteLockMode::ReadOnly));
    layout_pane(core::RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 1.0f);
    {
        const RECT& lock_r = mw.note_pane().lock_badge_rect_px();
        REQUIRE(!is_empty_rect(lock_r));
        const auto hit_r = mw.note_pane().hit_test_tooltip(
            coord.store(), (lock_r.left + lock_r.right) / 2, (lock_r.top + lock_r.bottom) / 2);
        REQUIRE(hit_r.has_value());
        CHECK_EQ(hit_r->zone_id, 105);
    }

    // Part 4 — Exact minimum-size offscreen DIB paint_to_dc smoke
    mw.select_note(long_id);
    CHECK(::SetWindowPos(mw.hwnd(), nullptr, 0, 0, 480, 320,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

    ui::PopOutWindow* pop = coord.open_or_focus_popout(long_id, nullptr, false);
    REQUIRE(pop != nullptr);
    CHECK(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 300, 220,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

    OffscreenDib mw_dib{};
    REQUIRE(mw_dib.create(480, 320));
    mw.paint_to_dc(mw_dib.dc());

    OffscreenDib pop_dib{};
    REQUIRE(pop_dib.create(300, 220));
    pop->paint_to_dc(pop_dib.dc());

    const core::NoteRecord* final_rec = coord.store().find(long_id);
    REQUIRE(final_rec != nullptr);
    CHECK_EQ(final_rec->lock_mode, core::NoteLockMode::ReadOnly);
    CHECK(final_rec->sync.dirty);
    CHECK(final_rec->sync.missing);

    coord.close_all_popouts();
}

TEST(Ux3_Boundaries,
     NotePaneViewUpdateLayout_ZeroHeightHeaderClampsLockBadgeInsideHeader) {
    // Arrange
    tp::ScopedTempDir temp(L"Ux3_ZeroHdr");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring md_w = docs + L"\\ro.md";
    REQUIRE(tp::write_file_bytes(md_w, "# RO\r\n"));

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    REQUIRE(coord.init_graphics());
    const ui::OpenFileOutcome open_res = coord.open_file_from_wide_path(md_w);
    REQUIRE(open_res.status == ui::OpenFileStatus::Ok);
    const core::NoteId ro_id = open_res.note_id;
    REQUIRE(coord.set_note_lock_mode(ro_id, core::NoteLockMode::ReadOnly));

    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));
    mw.note_pane().bind_note(coord.store(), ro_id);

    // Act
    HDWP hdwp = mw.note_pane().update_layout(
        coord.store(), core::RectDip{0.0f, 0.0f, 200.0f, 0.0f}, core::RectDip{}, false, 1.0f,
        nullptr);
    mw.note_pane().commit_deferred_layout(hdwp);

    // Assert — honest contract: zero-height header must yield an empty or clamped lock badge rect
    const RECT& lock_rc = mw.note_pane().lock_badge_rect_px();
    const bool valid_zero_header_badge =
        is_empty_rect(lock_rc) || (lock_rc.top >= 0 && lock_rc.bottom <= lock_rc.top);
    CHECK(valid_zero_header_badge);
}
