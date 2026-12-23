#include "TestFramework.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/SingleInstance.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace pin_notes::core;
using namespace pin_notes::platform;

std::uint64_t next_test_nonce() noexcept {
    static std::atomic<std::uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

void delete_tree_recursive(const std::wstring& dir) noexcept {
    if (dir.empty()) {
        return;
    }
    const std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE find = ::FindFirstFileW(pattern.c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring_view name(fd.cFileName);
            if (name == L"." || name == L"..") {
                continue;
            }
            const std::wstring child = dir + L"\\" + std::wstring(name);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                delete_tree_recursive(child);
            } else {
                ::SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                ::DeleteFileW(child.c_str());
            }
        } while (::FindNextFileW(find, &fd) != FALSE);
        ::FindClose(find);
    }
    ::RemoveDirectoryW(dir.c_str());
}

class ScopedTempDir {
public:
    explicit ScopedTempDir(std::wstring_view tag) {
        wchar_t temp_buf[MAX_PATH + 1]{};
        const DWORD len = ::GetTempPathW(MAX_PATH, temp_buf);
        if (len == 0 || len > MAX_PATH) {
            return;
        }
        std::wstring base(temp_buf, len);
        while (!base.empty() && base.back() == L'\\') {
            base.pop_back();
        }
        path_ = base + L"\\PinNotes_S23_" + std::wstring(tag) + L"_" +
                std::to_wstring(::GetCurrentProcessId()) + L"_" +
                std::to_wstring(next_test_nonce());
        if (::CreateDirectoryW(path_.c_str(), nullptr) == FALSE) {
            path_.clear();
        }
    }

    ~ScopedTempDir() noexcept {
        delete_tree_recursive(path_);
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    const std::wstring& path() const noexcept {
        return path_;
    }

private:
    std::wstring path_;
};

class ScopedTempRegKey {
public:
    explicit ScopedTempRegKey(std::wstring_view tag) {
        subkey_ = L"Software\\PinNotes_Test_" + std::wstring(tag) + L"_" +
                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                  std::to_wstring(next_test_nonce());
    }

    ~ScopedTempRegKey() noexcept {
        if (!subkey_.empty()) {
            ::RegDeleteTreeW(HKEY_CURRENT_USER, subkey_.c_str());
        }
    }

    ScopedTempRegKey(const ScopedTempRegKey&) = delete;
    ScopedTempRegKey& operator=(const ScopedTempRegKey&) = delete;

    const std::wstring& subkey() const noexcept {
        return subkey_;
    }

private:
    std::wstring subkey_;
};

std::size_t count_files_in_dir(const std::wstring& dir) {
    std::size_t count = 0;
    WIN32_FIND_DATAW fd{};
    HANDLE find = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        const std::wstring_view name(fd.cFileName);
        if (name != L"." && name != L"..") {
            ++count;
        }
    } while (::FindNextFileW(find, &fd) != FALSE);
    ::FindClose(find);
    return count;
}

std::optional<std::wstring> read_reg_sz_exact(const std::wstring& subkey,
                                              const wchar_t* value_name) {
    UniqueRegKey key{};
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_QUERY_VALUE, key.put()) !=
        ERROR_SUCCESS) {
        return std::nullopt;
    }

    DWORD type = 0;
    DWORD byte_len = 0;
    if (::RegQueryValueExW(key.get(), value_name, nullptr, &type, nullptr, &byte_len) !=
            ERROR_SUCCESS ||
        type != REG_SZ || byte_len < sizeof(wchar_t) || (byte_len % sizeof(wchar_t)) != 0) {
        return std::nullopt;
    }

    std::wstring buf(byte_len / sizeof(wchar_t), L'\0');
    DWORD actual_bytes = byte_len;
    if (::RegQueryValueExW(key.get(), value_name, nullptr, &type,
                           reinterpret_cast<LPBYTE>(buf.data()), &actual_bytes) != ERROR_SUCCESS ||
        type != REG_SZ || actual_bytes < sizeof(wchar_t) ||
        (actual_bytes % sizeof(wchar_t)) != 0) {
        return std::nullopt;
    }

    buf.resize(actual_bytes / sizeof(wchar_t));
    if (buf.back() == L'\0') {
        buf.pop_back();
    }
    return buf;
}

}  // namespace

// ============================================================================
// 1. AppPaths & SessionIO
// ============================================================================

TEST(Slice23_AppPaths, SessionIo_ReSaveCanonicalParityAndReadOnlyRollback) {
    // Arrange
    ScopedTempDir tmp(L"ReSaveRoll");
    REQUIRE(!tmp.path().empty());

    const SessionIO io = make_session_io(tmp.path());
    REQUIRE(static_cast<bool>(io.read_bytes));
    REQUIRE(static_cast<bool>(io.write_atomic));
    REQUIRE(static_cast<bool>(io.remove));

    SessionSnapshot snap1{};
    snap1.format_version = kSessionFormatVersion;
    snap1.next_note_id = 10;
    snap1.active_note_id = 2;

    NoteRecord n1{};
    n1.id = 1;
    n1.kind = NoteKind::Temporary;
    n1.title = "Key=Val \\\\ Escaped.md";
    n1.has_utf8_bom = true;
    n1.line_ending = LineEnding::Crlf;
    n1.body = "# H1\r\nLine2\r\n";

    NoteRecord n2{};
    n2.id = 2;
    n2.kind = NoteKind::Temporary;
    n2.title = "Plain LF.md";
    n2.has_utf8_bom = false;
    n2.line_ending = LineEnding::Lf;
    n2.body = "alpha\nbeta\n";

    snap1.temp_notes = {n1, n2};
    snap1.opened_notes = {OpenedNoteEntry{3, "C:\\Docs\\MixedCase\\Todo.md"}};
    snap1.main_window =
        MainWindowState{false, LayerMode::DesktopPinned, WindowBounds{-1280, -40, 960, 640}, true};
    snap1.popouts = {
        PopOutWindowState{1, LayerMode::AlwaysOnTop, WindowBounds{200, 150, 480, 360}, true}};

    const std::wstring temp_dir = tmp.path() + L"\\temp";

    // Act: Initial save
    const SessionSaveResult saved1 = save_session(io, snap1);
    REQUIRE(saved1.ok);

    // Assert: Exact layout and capture baseline bytes
    CHECK_EQ(count_files_in_dir(tmp.path()), std::size_t{2});
    CHECK_EQ(count_files_in_dir(temp_dir), std::size_t{2});

    const auto base_ini = io.read_bytes("session.ini");
    const auto base_n1 = io.read_bytes("temp/1.md");
    const auto base_n2 = io.read_bytes("temp/2.md");
    REQUIRE(base_ini.has_value());
    REQUIRE(base_n1.has_value());
    REQUIRE(base_n2.has_value());

    // Act & Assert: Full reload equality
    const SessionLoadResult loaded = load_session(io);
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    CHECK_EQ(loaded.snapshot.next_note_id, NoteId{10});
    CHECK_EQ(loaded.snapshot.active_note_id, NoteId{2});
    REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{2});

    CHECK_EQ(loaded.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(loaded.snapshot.temp_notes[0].title, n1.title);
    CHECK_EQ(loaded.snapshot.temp_notes[0].body, n1.body);
    CHECK_EQ(loaded.snapshot.temp_notes[0].has_utf8_bom, true);
    CHECK_EQ(loaded.snapshot.temp_notes[0].line_ending, LineEnding::Crlf);

    CHECK_EQ(loaded.snapshot.temp_notes[1].id, NoteId{2});
    CHECK_EQ(loaded.snapshot.temp_notes[1].title, n2.title);
    CHECK_EQ(loaded.snapshot.temp_notes[1].body, n2.body);
    CHECK_EQ(loaded.snapshot.temp_notes[1].has_utf8_bom, false);
    CHECK_EQ(loaded.snapshot.temp_notes[1].line_ending, LineEnding::Lf);

    REQUIRE(loaded.snapshot.opened_notes.size() == std::size_t{1});
    CHECK_EQ(loaded.snapshot.opened_notes[0].id, NoteId{3});
    CHECK_EQ(loaded.snapshot.opened_notes[0].display_path,
             std::string("C:\\Docs\\MixedCase\\Todo.md"));
    CHECK(loaded.snapshot.main_window == snap1.main_window);
    CHECK(loaded.snapshot.popouts == snap1.popouts);

    // Act & Assert: Canonical re-save produces byte-identical files
    const SessionSaveResult resaved = save_session(io, loaded.snapshot);
    REQUIRE(resaved.ok);
    const auto resave_ini = io.read_bytes("session.ini");
    const auto resave_n1 = io.read_bytes("temp/1.md");
    const auto resave_n2 = io.read_bytes("temp/2.md");
    REQUIRE(resave_ini.has_value());
    REQUIRE(resave_n1.has_value());
    REQUIRE(resave_n2.has_value());
    CHECK_EQ(*resave_ini, *base_ini);
    CHECK_EQ(*resave_n1, *base_n1);
    CHECK_EQ(*resave_n2, *base_n2);

    // Act: Mid-save failure rollback when temp/1.md is read-only
    const std::wstring note1_path = temp_dir + L"\\1.md";
    REQUIRE(::SetFileAttributesW(note1_path.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE);

    SessionSnapshot snap_fail = snap1;
    snap_fail.temp_notes[0].body = "# H1 Mutated\r\nMust not commit\r\n";
    NoteRecord n4{};
    n4.id = 4;
    n4.kind = NoteKind::Temporary;
    n4.title = "Note 4.md";
    n4.has_utf8_bom = false;
    n4.line_ending = LineEnding::Lf;
    n4.body = "should not exist\n";
    snap_fail.temp_notes.push_back(n4);
    snap_fail.active_note_id = 4;

    const SessionSaveResult fail_res = save_session(io, snap_fail);

    // Assert: Failure leaves zero orphan temps and preserves baseline session byte-for-byte
    CHECK(!fail_res.ok);
    CHECK_EQ(fail_res.code, SessionSaveError::IoFailed);
    CHECK_EQ(count_files_in_dir(tmp.path()), std::size_t{2});
    CHECK_EQ(count_files_in_dir(temp_dir), std::size_t{2});

    const auto after_fail_ini = io.read_bytes("session.ini");
    const auto after_fail_n1 = io.read_bytes("temp/1.md");
    const auto after_fail_n2 = io.read_bytes("temp/2.md");
    REQUIRE(after_fail_ini.has_value());
    REQUIRE(after_fail_n1.has_value());
    REQUIRE(after_fail_n2.has_value());
    CHECK_EQ(*after_fail_ini, *base_ini);
    CHECK_EQ(*after_fail_n1, *base_n1);
    CHECK_EQ(*after_fail_n2, *base_n2);

    const SessionLoadResult reloaded_after_fail = load_session(io);
    REQUIRE(reloaded_after_fail.status == SessionLoadStatus::Ok);
    CHECK_EQ(reloaded_after_fail.snapshot.active_note_id, NoteId{2});
    CHECK_EQ(reloaded_after_fail.snapshot.temp_notes.size(), std::size_t{2});

    // Act & Assert: Recovery after clearing read-only attribute
    REQUIRE(::SetFileAttributesW(note1_path.c_str(), FILE_ATTRIBUTE_NORMAL) != FALSE);
    const SessionSaveResult del_res = delete_temp_note_file(io, 2);
    CHECK(del_res.ok);

    SessionSnapshot snap_retry = snap1;
    snap_retry.temp_notes = {snap_fail.temp_notes[0]};
    snap_retry.active_note_id = 1;
    snap_retry.popouts = snap1.popouts;

    const SessionSaveResult retry_res = save_session(io, snap_retry);
    REQUIRE(retry_res.ok);

    const SessionLoadResult reloaded_after_retry = load_session(io);
    REQUIRE(reloaded_after_retry.status == SessionLoadStatus::Ok);
    REQUIRE(reloaded_after_retry.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(reloaded_after_retry.snapshot.temp_notes[0].body, snap_fail.temp_notes[0].body);
    CHECK_EQ(reloaded_after_retry.snapshot.active_note_id, NoteId{1});
    CHECK(!io.read_bytes("temp/2.md").has_value());
    CHECK_EQ(count_files_in_dir(temp_dir), std::size_t{1});
}

TEST(Slice23_AppPaths, SandboxBoundariesAtomicFailureRollbackAndFinalPathParity) {
    // Arrange
    ScopedTempDir tmp(L"Bounds");
    REQUIRE(!tmp.path().empty());

    const SessionIO io = make_session_io(tmp.path());

    // Act & Assert: Adversarial sandbox relative paths
    const std::array<std::string_view, 10> kBadRelPaths = {{
        ".",
        "./note.md",
        "temp/./1.md",
        "temp//1.md",
        "temp/",
        "temp\\",
        std::string_view("temp/1.md\0.txt", 14),
        "\xFF\xFE.md",
        "\xED\xA0\x80.md",
        "\xE2\x82",
    }};

    for (const std::string_view bad : kBadRelPaths) {
        CHECK(!io.write_atomic(bad, "evil"));
        CHECK(!io.read_bytes(bad).has_value());
        CHECK(!io.remove(bad));
    }
    CHECK_EQ(count_files_in_dir(tmp.path()), std::size_t{0});

    // Act & Assert: Invalid roots rejected cleanly
    const SessionIO empty_root_io = make_session_io(L"");
    CHECK(!empty_root_io.write_atomic("temp/1.md", "x"));
    CHECK(!empty_root_io.read_bytes("temp/1.md").has_value());
    CHECK(!empty_root_io.remove("temp/1.md"));

    const SessionIO nul_root_io = make_session_io(std::wstring(L"C:\\a\0b", 6));
    CHECK(!nul_root_io.write_atomic("temp/1.md", "x"));
    CHECK(!nul_root_io.read_bytes("temp/1.md").has_value());
    CHECK(!nul_root_io.remove("temp/1.md"));

    // Act & Assert: Parent-is-file collision leaves zero orphan temp files
    const std::wstring blocker_root = tmp.path() + L"\\BlockerRoot";
    REQUIRE(::CreateDirectoryW(blocker_root.c_str(), nullptr) != FALSE);
    REQUIRE(write_file_atomic(blocker_root + L"\\temp", "blocker"));
    const SessionIO blocker_io = make_session_io(blocker_root);
    CHECK(!blocker_io.write_atomic("temp/1.md", "x"));
    CHECK_EQ(count_files_in_dir(blocker_root), std::size_t{1});

    // Act & Assert: Atomic write failure rollback & directory/invalid path guards
    const std::wstring mixed_dir = tmp.path() + L"\\MixedCaseDir";
    REQUIRE(::CreateDirectoryW(mixed_dir.c_str(), nullptr) != FALSE);
    const std::wstring note_file = mixed_dir + L"\\Note_AbC.md";
    const std::string original = join_utf8_bom("Keep\r\nMe\r\n", true);
    REQUIRE(write_file_atomic(note_file, original));

    UniqueHandle blocker(::CreateFileW(note_file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr));
    REQUIRE(static_cast<bool>(blocker));

    CHECK(!write_file_atomic(note_file, "CORRUPTED"));
    CHECK(!write_file_atomic(mixed_dir, "CORRUPTED"));
    CHECK(!write_file_atomic(mixed_dir + L"\\", "CORRUPTED"));
    CHECK(!write_file_atomic(L"", "x"));
    CHECK(!write_file_atomic(std::wstring_view(L"C:\\a\0b.md", 9), "x"));
    CHECK_EQ(count_files_in_dir(mixed_dir), std::size_t{1});

    blocker.reset();
    const auto intact = read_file_bytes(note_file);
    REQUIRE(intact.has_value());
    CHECK_EQ(*intact, original);

    CHECK(!read_file_bytes(mixed_dir).has_value());
    CHECK(!read_file_bytes(L"").has_value());
    CHECK(!read_file_bytes(std::wstring_view(L"C:\\a\0b.md", 9)).has_value());

    // Act & Assert: Edge byte payloads (0-byte and embedded-NUL + BOM)
    REQUIRE(write_file_atomic(note_file, ""));
    const auto empty_read = read_file_bytes(note_file);
    REQUIRE(empty_read.has_value());
    CHECK_EQ(*empty_read, std::string(""));
    CHECK_EQ(empty_read->size(), std::size_t{0});

    const std::string_view nul_bom_payload("\xEF\xBB\xBF" "A\0B\r\nC\n", 10);
    REQUIRE(write_file_atomic(note_file, nul_bom_payload));
    const auto nul_read = read_file_bytes(note_file);
    REQUIRE(nul_read.has_value());
    CHECK_EQ(nul_read->size(), std::size_t{10});
    CHECK(*nul_read == nul_bom_payload);

    // Act & Assert: Unicode mixed-case resolve_final_path_utf8 parity
    const std::wstring uni_dir = tmp.path() + L"\\Caf\u00E9\u65E5\u672C\u8A9E";
    REQUIRE(::CreateDirectoryW(uni_dir.c_str(), nullptr) != FALSE);
    const std::wstring uni_file = uni_dir + L"\\MyNote.md";
    REQUIRE(write_file_atomic(uni_file, "unicode"));

    std::wstring mangled;
    mangled.reserve(tmp.path().size() + 64);
    for (const wchar_t c : tmp.path()) {
        if (c == L'\\') {
            mangled.push_back(L'/');
        } else if (c >= L'A' && c <= L'Z') {
            mangled.push_back(static_cast<wchar_t>(c - L'A' + L'a'));
        } else {
            mangled.push_back(c);
        }
    }
    mangled.append(L"/caf\u00E9\u65E5\u672C\u8A9E/../caf\u00E9\u65E5\u672C\u8A9E/mynote.md");

    const auto final_direct = resolve_final_path_utf8(uni_file);
    const auto final_mangled = resolve_final_path_utf8(mangled);
    REQUIRE(final_direct.has_value());
    REQUIRE(final_mangled.has_value());
    CHECK_EQ(*final_mangled, *final_direct);
    CHECK(final_mangled->rfind("\\\\?\\", 0) != 0);
    CHECK(final_mangled->find('/') == std::string::npos);
    CHECK(final_mangled->find("Caf\xC3\xA9\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\\MyNote.md") !=
          std::string::npos);
    CHECK_EQ(canonicalize_windows_path_key_utf8(*final_mangled),
             canonicalize_windows_path_key_utf8(*final_direct));
}

// ============================================================================
// 2. StartupRegistry (Strictly Isolated Temp HKCU Subkey)
// ============================================================================

TEST(Slice23_StartupRegistry, SiblingPreservationAdversarialInputsAndValueTypes_IsolatedTempKey) {
    // Arrange
    ScopedTempRegKey temp_key(L"StartAdv");
    const std::wstring& subkey = temp_key.subkey();

    const std::wstring other_exe = L"C:\\Other\\App.exe";
    const std::wstring quoted_pin_exe = L"\"C:\\Program Files\\Pin Notes\\PinNotes.exe\"";

    // Act & Assert: Sibling preservation and quote idempotency
    REQUIRE(set_run_on_startup(true, other_exe, subkey, L"OtherApp"));
    REQUIRE(set_run_on_startup(true, quoted_pin_exe, subkey, L"PinNotesTest"));

    const auto raw_pin = read_reg_sz_exact(subkey, L"PinNotesTest");
    REQUIRE(raw_pin.has_value());
    CHECK(*raw_pin == quoted_pin_exe);

    // Act & Assert: Adversarial exe_path, subkey, and value_name rejected without clobbering
    const std::array<std::wstring_view, 5> kBadExePaths = {{
        L"\"\"",
        L"\"",
        L"C:\\bad\"path.exe",
        L"\"C:\\a.exe\" --flag",
        std::wstring_view(L"C:\\a\0b.exe", 10),
    }};
    for (const std::wstring_view bad_exe : kBadExePaths) {
        CHECK(!set_run_on_startup(true, bad_exe, subkey, L"PinNotesTest"));
    }

    CHECK(!set_run_on_startup(true, L"C:\\a.exe", L"", L"Val"));
    CHECK(!set_run_on_startup(true, L"C:\\a.exe", subkey, L""));
    CHECK(!set_run_on_startup(true, L"C:\\a.exe", std::wstring_view(L"Software\\a\0b", 12),
                              L"Val"));
    CHECK(!set_run_on_startup(true, L"C:\\a.exe", subkey, std::wstring_view(L"V\0al", 4)));

    CHECK(is_run_on_startup_enabled(subkey, L"PinNotesTest"));
    const auto raw_pin_after_reject = read_reg_sz_exact(subkey, L"PinNotesTest");
    REQUIRE(raw_pin_after_reject.has_value());
    CHECK(*raw_pin_after_reject == quoted_pin_exe);

    // Act & Assert: Disable deletes only target value, leaving sibling untouched
    CHECK(set_run_on_startup(false, L"", subkey, L"PinNotesTest"));
    CHECK(!is_run_on_startup_enabled(subkey, L"PinNotesTest"));
    CHECK(is_run_on_startup_enabled(subkey, L"OtherApp"));
    const auto raw_other = read_reg_sz_exact(subkey, L"OtherApp");
    REQUIRE(raw_other.has_value());
    CHECK(*raw_other == L"\"C:\\Other\\App.exe\"");

    // Act & Assert: Corrupt and boundary registry value types
    UniqueRegKey reg{};
    REQUIRE(::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_SET_VALUE, reg.put()) ==
            ERROR_SUCCESS);

    const DWORD dword_val = 1;
    REQUIRE(::RegSetValueExW(reg.get(), L"DwordEntry", 0, REG_DWORD,
                             reinterpret_cast<const BYTE*>(&dword_val),
                             static_cast<DWORD>(sizeof(dword_val))) == ERROR_SUCCESS);

    const std::array<BYTE, 2> bin_val = {{0x01, 0x02}};
    REQUIRE(::RegSetValueExW(reg.get(), L"BinaryEntry", 0, REG_BINARY, bin_val.data(),
                             static_cast<DWORD>(bin_val.size())) == ERROR_SUCCESS);

    const wchar_t empty_sz[] = L"";
    REQUIRE(::RegSetValueExW(reg.get(), L"EmptySzEntry", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(empty_sz),
                             static_cast<DWORD>(sizeof(wchar_t))) == ERROR_SUCCESS);

    REQUIRE(::RegSetValueExW(reg.get(), L"ZeroByteSzEntry", 0, REG_SZ, nullptr, 0) ==
            ERROR_SUCCESS);

    const BYTE odd_byte = 0x41;
    REQUIRE(::RegSetValueExW(reg.get(), L"OddByteSzEntry", 0, REG_SZ, &odd_byte, 1) ==
            ERROR_SUCCESS);

    const wchar_t expand_sz[] = L"%SystemRoot%\\notepad.exe";
    REQUIRE(::RegSetValueExW(reg.get(), L"ExpandSzEntry", 0, REG_EXPAND_SZ,
                             reinterpret_cast<const BYTE*>(expand_sz),
                             static_cast<DWORD>(sizeof(expand_sz))) == ERROR_SUCCESS);

    reg.reset();

    CHECK(!is_run_on_startup_enabled(subkey, L"DwordEntry"));
    CHECK(!is_run_on_startup_enabled(subkey, L"BinaryEntry"));
    CHECK(!is_run_on_startup_enabled(subkey, L"EmptySzEntry"));
    CHECK(!is_run_on_startup_enabled(subkey, L"ZeroByteSzEntry"));
    CHECK(!is_run_on_startup_enabled(subkey, L"OddByteSzEntry"));
    CHECK(is_run_on_startup_enabled(subkey, L"ExpandSzEntry"));

    CHECK(set_run_on_startup(false, L"", subkey, L"DwordEntry"));
}

TEST(Slice23_StartupRegistry, LeadingNulRegSz_ReturnsFalse_IsolatedTempKey) {
    ScopedTempRegKey temp_key(L"StartLeadingNul");
    const std::wstring& subkey = temp_key.subkey();

    UniqueRegKey reg{};
    REQUIRE(::RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_SET_VALUE,
                              nullptr, reg.put(), nullptr) == ERROR_SUCCESS);

    const wchar_t leading_nul[5] = {L'\0', L'a', L'b', L'c', L'\0'};
    REQUIRE(::RegSetValueExW(reg.get(), L"LeadingNulSzEntry", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(leading_nul),
                             static_cast<DWORD>(sizeof(leading_nul))) == ERROR_SUCCESS);
    reg.reset();

    CHECK(!is_run_on_startup_enabled(subkey, L"LeadingNulSzEntry"));
}

// ============================================================================
// 3. SingleInstance
// ============================================================================

TEST(Slice23_SingleInstance, InvalidNamesKernelCollisionAndExplicitRelease_HandledDeterministically) {
    // Arrange
    const std::wstring suffix =
        std::to_wstring(::GetCurrentProcessId()) + L"_" + std::to_wstring(next_test_nonce());

    // Act & Assert: Invalid mutex names
    const std::wstring nested_mutex = L"Local\\PinNotes_Test_Bad\\Name_" + suffix;
    const std::array<std::wstring_view, 3> kBadMutexNames = {{
        L"",
        std::wstring_view(L"Local\\PN\0X", 10),
        nested_mutex,
    }};
    const std::wstring bad_mutex_msg = L"PinNotes_Test_BadMutexMsg_" + suffix;
    for (const std::wstring_view bad_mutex : kBadMutexNames) {
        SingleInstance inst(bad_mutex, bad_mutex_msg);
        CHECK(!inst.acquire());
        CHECK(!inst.is_primary());
    }

    // Act & Assert: Invalid wakeup_msg_name values
    const std::wstring bad_msg_mutex = L"Local\\PinNotes_Test_BadMsgMutex_" + suffix;
    const std::array<std::wstring_view, 2> kBadWakeupMsgs = {{
        L"",
        std::wstring_view(L"PN\0Msg", 6),
    }};
    for (const std::wstring_view bad_msg : kBadWakeupMsgs) {
        SingleInstance inst(bad_msg_mutex, bad_msg);
        CHECK_EQ(inst.wakeup_msg(), UINT{0});
        CHECK(!inst.notify_existing_instance(L"ValidClass"));
    }

    // Act & Assert: Invalid window_class_name values on valid instance
    SingleInstance valid(L"Local\\PinNotes_Test_ValidCls_" + suffix,
                         L"PinNotes_Test_ValidClsMsg_" + suffix);
    CHECK(valid.wakeup_msg() != 0);
    CHECK(!valid.notify_existing_instance(L""));
    CHECK(!valid.notify_existing_instance(std::wstring_view(L"Cls\0X", 5)));

    // Act & Assert: Kernel object type collision with named event
    const std::wstring collide_name = L"Local\\PinNotes_Test_Collide_" + suffix;
    const std::wstring collide_msg = L"PinNotes_Test_CollideMsg_" + suffix;
    UniqueHandle ev(::CreateEventW(nullptr, TRUE, FALSE, collide_name.c_str()));
    REQUIRE(static_cast<bool>(ev));

    SingleInstance collided(collide_name, collide_msg);
    CHECK(!collided.acquire());
    CHECK(!collided.is_primary());
    CHECK(::WaitForSingleObject(ev.get(), 0) == WAIT_TIMEOUT);

    // Act & Assert: Explicit double release() transfers ownership cleanly
    const std::wstring handoff_mutex = L"Local\\PinNotes_Test_Handoff_" + suffix;
    const std::wstring handoff_msg = L"PinNotes_Test_HandoffMsg_" + suffix;
    SingleInstance primary(handoff_mutex, handoff_msg);
    SingleInstance secondary(handoff_mutex, handoff_msg);

    REQUIRE(primary.acquire());
    CHECK(primary.is_primary());
    CHECK(!secondary.acquire());
    CHECK(!secondary.is_primary());

    primary.release();
    primary.release();
    CHECK(!primary.is_primary());

    CHECK(secondary.acquire());
    CHECK(secondary.is_primary());
}
