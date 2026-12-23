#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NoteEditorHost.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace test_platform = pin_notes::test_platform;
namespace ui = pin_notes::ui;

class ScopedFindHandle {
public:
    explicit ScopedFindHandle(HANDLE handle) noexcept
        : handle_(platform::is_valid_handle(handle) ? handle : INVALID_HANDLE_VALUE) {}

    ~ScopedFindHandle() noexcept {
        if (handle_ != INVALID_HANDLE_VALUE) {
            ::FindClose(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

    ScopedFindHandle(const ScopedFindHandle&) = delete;
    ScopedFindHandle& operator=(const ScopedFindHandle&) = delete;

    bool valid() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const noexcept { return handle_; }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

class ScopedSelectObject {
public:
    ScopedSelectObject(HDC dc, HGDIOBJ obj) noexcept : dc_(dc) {
        if (dc_ != nullptr && obj != nullptr) {
            prev_ = ::SelectObject(dc_, obj);
        }
    }

    ~ScopedSelectObject() noexcept {
        if (dc_ != nullptr && prev_ != nullptr && prev_ != HGDI_ERROR) {
            ::SelectObject(dc_, prev_);
        }
    }

    ScopedSelectObject(const ScopedSelectObject&) = delete;
    ScopedSelectObject& operator=(const ScopedSelectObject&) = delete;

    bool valid() const noexcept { return prev_ != nullptr && prev_ != HGDI_ERROR; }

private:
    HDC dc_ = nullptr;
    HGDIOBJ prev_ = nullptr;
};

ui::CoordinatorServices make_sandboxed_services(const std::wstring& appdata_dir,
                                                std::uint64_t* clock_ms = nullptr) {
    ui::CoordinatorServices services{};
    services.session_io = platform::make_session_io(appdata_dir);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring{}; };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    if (clock_ms != nullptr) {
        services.now_ms = [clock_ms]() { return *clock_ms; };
    } else {
        services.now_ms = []() { return std::uint64_t{1000}; };
    }
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

bool has_any_tmp_files(const std::wstring& dir) noexcept {
    if (dir.empty()) {
        return false;
    }
    const std::wstring pattern = dir + L"\\*.tmp";
    WIN32_FIND_DATAW fd{};
    ScopedFindHandle find(::FindFirstFileW(pattern.c_str(), &fd));
    if (!find.valid()) {
        return false;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return true;
        }
    } while (::FindNextFileW(find.get(), &fd) != FALSE);
    return false;
}

}  // namespace

TEST(Slice34_Boundaries, HydrateSession_IdExtremesAndDirectoryPath_HandledSafely) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"S34_IdExtremes");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring valid_w = docs + L"\\valid.md";
    REQUIRE(test_platform::write_file_bytes(valid_w, "Valid"));

    const auto docs_u8 = platform::wide_to_utf8(docs);
    const auto valid_u8 = platform::wide_to_utf8(valid_w);
    REQUIRE(docs_u8.has_value() && valid_u8.has_value());

    core::NoteRecord zero_temp{};
    zero_temp.id = core::kInvalidNoteId;
    zero_temp.kind = core::NoteKind::Temporary;
    zero_temp.title = "Zero.md";
    zero_temp.body = "x";

    core::SessionSnapshot snap{};
    snap.next_note_id = 0;
    snap.active_note_id = 10;
    snap.temp_notes.push_back(std::move(zero_temp));
    snap.opened_notes.push_back(core::OpenedNoteEntry{0, *valid_u8});
    snap.opened_notes.push_back(
        core::OpenedNoteEntry{std::numeric_limits<core::NoteId>::max(), *docs_u8});
    snap.opened_notes.push_back(core::OpenedNoteEntry{10, *valid_u8});

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    std::vector<std::string> warnings;

    // Act
    coord.hydrate_session_notes(snap, &warnings);

    // Assert
    CHECK(warnings.size() >= std::size_t{2});
    CHECK(coord.store().find(0) == nullptr);
    const core::NoteRecord* valid_rec = coord.store().find(10);
    REQUIRE(valid_rec != nullptr);
    CHECK_EQ(valid_rec->kind, core::NoteKind::Opened);
    CHECK_EQ(valid_rec->body, std::string("Valid"));
    CHECK_EQ(coord.active_note_id(), core::NoteId{10});
    CHECK_EQ(coord.store().next_note_id(), std::numeric_limits<core::NoteId>::max());
}

[[maybe_unused]] static void repro_BUG006_HydrateSession_BomPrefixedDuplicatePath_DoesNotShadowReadableFile(
    pin_notes::test::TestContext& _ctx) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"S34_BomDupPath");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring valid_w = docs + L"\\valid.md";
    REQUIRE(test_platform::write_file_bytes(valid_w, "Real disk body"));

    const auto valid_u8 = platform::wide_to_utf8(valid_w);
    REQUIRE(valid_u8.has_value());

    core::SessionSnapshot snap{};
    snap.next_note_id = 20;
    snap.active_note_id = 11;
    snap.opened_notes.push_back(
        core::OpenedNoteEntry{10, std::string("\xEF\xBB\xBF", 3) + *valid_u8});
    snap.opened_notes.push_back(core::OpenedNoteEntry{11, *valid_u8});

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    std::vector<std::string> warnings;

    // Act
    coord.hydrate_session_notes(snap, &warnings);

    // Assert
    CHECK(!warnings.empty());
    CHECK_EQ(coord.store().notes().size(), std::size_t{1});

    const core::NoteRecord* opened = nullptr;
    for (const core::NoteRecord& rec : coord.store().notes()) {
        if (rec.kind == core::NoteKind::Opened) {
            opened = &rec;
            break;
        }
    }
    REQUIRE(opened != nullptr);
    CHECK_EQ(opened->body, std::string("Real disk body"));
    CHECK(!opened->sync.missing);
    CHECK(opened->sync.is_clean());
}

TEST(Slice34_Boundaries, HydrateSession_BomPrefixedDuplicatePath_DoesNotShadowReadableFile) {
    repro_BUG006_HydrateSession_BomPrefixedDuplicatePath_DoesNotShadowReadableFile(_ctx);
}

[[maybe_unused]] static void repro_BUG007_HydrateSession_InvalidUtf8TempNote_DoesNotShadowValidOpenedNoteId(
    pin_notes::test::TestContext& _ctx) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"S34_CorruptTempId");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring valid_w = docs + L"\\valid.md";
    REQUIRE(test_platform::write_file_bytes(valid_w, "Readable opened note"));

    const auto valid_u8 = platform::wide_to_utf8(valid_w);
    REQUIRE(valid_u8.has_value());

    core::NoteRecord corrupt_temp{};
    corrupt_temp.id = 5;
    corrupt_temp.kind = core::NoteKind::Temporary;
    corrupt_temp.title = "Corrupt.md";
    corrupt_temp.body = std::string("\xFF\xFE", 2);

    core::SessionSnapshot snap{};
    snap.next_note_id = 20;
    snap.active_note_id = 5;
    snap.temp_notes.push_back(std::move(corrupt_temp));
    snap.opened_notes.push_back(core::OpenedNoteEntry{5, *valid_u8});

    ui::AppCoordinator coord(make_sandboxed_services(appdata));
    std::vector<std::string> warnings;

    // Act
    coord.hydrate_session_notes(snap, &warnings);

    // Assert
    CHECK(!warnings.empty());
    const core::NoteRecord* rec = coord.store().find(5);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->kind, core::NoteKind::Opened);
    CHECK_EQ(rec->body, std::string("Readable opened note"));
}

TEST(Slice34_Boundaries, HydrateSession_InvalidUtf8TempNote_DoesNotShadowValidOpenedNoteId) {
    repro_BUG007_HydrateSession_InvalidUtf8TempNote_DoesNotShadowValidOpenedNoteId(_ctx);
}

[[maybe_unused]] static void repro_BUG005_ReloadNoteFromDisk_DeletedConflictedFile_ClearsConflictBanner(
    pin_notes::test::TestContext& _ctx) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"S34_ReloadDeleted");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring conflict_w = docs + L"\\conflict_del.md";
    REQUIRE(test_platform::write_file_bytes(conflict_w, "v1"));

    const auto conflict_u8 = platform::wide_to_utf8(conflict_w);
    REQUIRE(conflict_u8.has_value());

    std::uint64_t clock_ms = 3000;
    ui::AppCoordinator coord(make_sandboxed_services(appdata, &clock_ms));
    REQUIRE(coord.init_graphics());

    const ui::OpenFileOutcome open_res = coord.open_file_from_path(*conflict_u8);
    REQUIRE(open_res.status == ui::OpenFileStatus::Ok);
    const core::NoteId note_id = open_res.note_id;

    const core::NoteRecord* initial_rec = coord.store().find(note_id);
    REQUIRE(initial_rec != nullptr);
    const std::string canonical_key = initial_rec->canonical_key;

    CHECK(coord.edit_note_body(note_id, "local unsaved") > std::uint64_t{0});
    REQUIRE(test_platform::write_file_bytes(conflict_w, "v2"));
    clock_ms += 500;

    const std::array<std::string, 1> dirty_keys{{canonical_key}};
    (void)coord.process_dirty_keys(dirty_keys, clock_ms);

    const core::NoteRecord* conflicted_rec = coord.store().find(note_id);
    REQUIRE(conflicted_rec != nullptr);
    REQUIRE(conflicted_rec->sync.dirty);
    REQUIRE(conflicted_rec->sync.external_change_pending);

    ui::MainWindow win(coord);
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false, SW_SHOW));
    win.select_note(note_id);

    constexpr int kSurfaceWidth = 960;
    constexpr int kSurfaceHeight = 640;
    platform::UniqueMemoryDc mem_dc(::CreateCompatibleDC(nullptr));
    REQUIRE(mem_dc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kSurfaceWidth;
    bmi.bmiHeader.biHeight = -kSurfaceHeight;  // Top-down 32bpp BGRA DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    platform::UniqueGdiObject<HBITMAP> dib(
        ::CreateDIBSection(mem_dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    REQUIRE(dib);
    ScopedSelectObject select_dib(mem_dc.get(), dib.get());
    REQUIRE(select_dib.valid());

    win.paint_to_dc(mem_dc.get());
    const RECT reload_rc = win.note_pane().reload_button_rect_px();
    REQUIRE(reload_rc.right > reload_rc.left && reload_rc.bottom > reload_rc.top);

    // Act
    REQUIRE(::DeleteFileW(conflict_w.c_str()) != FALSE);
    const int rx = static_cast<int>((reload_rc.left + reload_rc.right) / 2);
    const int ry = static_cast<int>((reload_rc.top + reload_rc.bottom) / 2);
    CHECK(win.note_pane().handle_lbutton_down(coord.store(), rx, ry));
    CHECK(win.note_pane().handle_lbutton_up(coord.store(), rx, ry));
    win.paint_to_dc(mem_dc.get());

    // Assert
    const core::NoteRecord* after_rec = coord.store().find(note_id);
    REQUIRE(after_rec != nullptr);
    CHECK_EQ(after_rec->body, std::string("local unsaved"));
    CHECK(after_rec->sync.dirty);
    CHECK(after_rec->sync.missing);
    CHECK(!after_rec->sync.external_change_pending);

    const RECT reload_after = win.note_pane().reload_button_rect_px();
    const RECT keep_after = win.note_pane().keep_button_rect_px();
    CHECK(reload_after.right <= reload_after.left);
    CHECK(keep_after.right <= keep_after.left);

    win.destroy();
}

TEST(Slice34_Boundaries, ReloadNoteFromDisk_DeletedConflictedFile_ClearsConflictBanner) {
    repro_BUG005_ReloadNoteFromDisk_DeletedConflictedFile_ClearsConflictBanner(_ctx);
}

TEST(Slice34_Boundaries, OpenAndSaveAs_MalformedPathsCorruptUtf8EmptyAndBomOnlyFiles) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"S34_OpenSaveBoundaries");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const auto docs_u8 = platform::wide_to_utf8(docs);
    REQUIRE(docs_u8.has_value());

    ui::AppCoordinator coord(make_sandboxed_services(appdata));

    // 1. Malformed open_file_from_path rows
    struct OpenFailureRow {
        std::string_view label;
        std::string path;
        ui::OpenFileStatus expected;
    };
    const std::array<OpenFailureRow, 7> open_failure_rows{{
        {"empty", "", ui::OpenFileStatus::InvalidPath},
        {"spaces", "   ", ui::OpenFileStatus::InvalidPath},
        {"nbsp_only", std::string("\xC2\xA0", 2), ui::OpenFileStatus::InvalidPath},
        {"invalid_utf8_path", std::string("\xFF\xFE", 2), ui::OpenFileStatus::InvalidPath},
        {"embedded_nul", std::string("C:\\x\\a\0" "b.md", 11), ui::OpenFileStatus::InvalidPath},
        {"existing_directory", *docs_u8, ui::OpenFileStatus::ReadError},
        {"missing_file", *docs_u8 + "\\does_not_exist.md", ui::OpenFileStatus::NotFound},
    }};
    for (const OpenFailureRow& row : open_failure_rows) {
        const ui::OpenFileOutcome outcome = coord.open_file_from_path(row.path);
        CHECK_EQ(outcome.status, row.expected);
        CHECK_EQ(coord.store().notes().size(), std::size_t{0});
    }

    // 2. Corrupt UTF-8 file payload rows
    struct CorruptUtf8Row {
        std::wstring_view filename;
        std::string_view bytes;
    };
    const std::array<CorruptUtf8Row, 4> corrupt_payload_rows{{
        {L"bad_utf16le.md", std::string_view("\xFF\xFE" "a" "\x00", 4)},
        {L"bad_continuation.md", std::string_view("\x80", 1)},
        {L"bad_overlong.md", std::string_view("\xC0\xAF", 2)},
        {L"bad_surrogate.md", std::string_view("\xED\xA0\x80", 3)},
    }};
    for (const CorruptUtf8Row& row : corrupt_payload_rows) {
        const std::wstring path_w = docs + L"\\" + std::wstring(row.filename);
        REQUIRE(test_platform::write_file_bytes(path_w, row.bytes));
        const auto path_u8 = platform::wide_to_utf8(path_w);
        REQUIRE(path_u8.has_value());

        const ui::OpenFileOutcome outcome = coord.open_file_from_path(*path_u8);
        CHECK_EQ(outcome.status, ui::OpenFileStatus::InvalidUtf8);
        CHECK_EQ(coord.store().notes().size(), std::size_t{0});
    }

    // 3. Empty and BOM-only valid files
    struct ValidEmptyRow {
        std::wstring_view filename;
        std::string_view initial_bytes;
        bool expected_bom;
        std::string_view expected_after_edit;
    };
    const std::array<ValidEmptyRow, 2> valid_empty_rows{{
        {L"empty.md", std::string_view(""), false, std::string_view("hi")},
        {L"bom_only.md", std::string_view("\xEF\xBB\xBF", 3), true,
         std::string_view("\xEF\xBB\xBF" "hi", 5)},
    }};
    for (const ValidEmptyRow& row : valid_empty_rows) {
        const std::wstring path_w = docs + L"\\" + std::wstring(row.filename);
        REQUIRE(test_platform::write_file_bytes(path_w, row.initial_bytes));
        const auto path_u8 = platform::wide_to_utf8(path_w);
        REQUIRE(path_u8.has_value());

        const ui::OpenFileOutcome outcome = coord.open_file_from_path(*path_u8);
        REQUIRE(outcome.status == ui::OpenFileStatus::Ok);

        const core::NoteRecord* rec = coord.store().find(outcome.note_id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->body, std::string(""));
        CHECK_EQ(rec->has_utf8_bom, row.expected_bom);
        CHECK(ui::should_default_to_edit_mode(rec->body));

        CHECK(coord.edit_note_body(outcome.note_id, "hi") > std::uint64_t{0});
        const ui::SaveNoteOutcome save_res = coord.save_note(outcome.note_id);
        CHECK_EQ(save_res.status, ui::SaveNoteStatus::Saved);

        const auto disk_bytes = platform::read_file_bytes(path_w);
        REQUIRE(disk_bytes.has_value());
        CHECK_EQ(*disk_bytes, std::string(row.expected_after_edit));
    }

    // 4. Malformed save_note_as rows on a Temporary Note
    const core::NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != core::kInvalidNoteId);
    CHECK(coord.edit_note_body(temp_id, "Keep me") > std::uint64_t{0});

    struct MalformedSaveAsRow {
        std::string_view label;
        std::string path;
    };
    const std::array<MalformedSaveAsRow, 7> malformed_save_as_rows{{
        {"empty", ""},
        {"spaces", "   "},
        {"invalid_utf8", std::string("\xFF\xFE", 2)},
        {"embedded_nul_in_docs", *docs_u8 + std::string("\\a\0" "b.md", 7)},
        {"trailing_backslash", *docs_u8 + "\\out.md\\"},
        {"existing_directory", *docs_u8},
        {"missing_parent_dir", *docs_u8 + "\\no_such_subdir\\out.md"},
    }};
    for (const MalformedSaveAsRow& row : malformed_save_as_rows) {
        const ui::SaveAsOutcome save_as_res = coord.save_note_as(temp_id, row.path);
        CHECK(!save_as_res.ok);

        const core::NoteRecord* temp_rec = coord.store().find(temp_id);
        REQUIRE(temp_rec != nullptr);
        CHECK_EQ(temp_rec->kind, core::NoteKind::Temporary);
        CHECK_EQ(temp_rec->body, std::string("Keep me"));
        CHECK(temp_rec->display_path.empty());
        CHECK(!has_any_tmp_files(docs));
        CHECK(!has_any_tmp_files(tmp.path()));
    }
}
