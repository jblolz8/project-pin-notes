#include "TestFramework.hpp"

#include "core/FileSyncPolicy.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/SingleInstance.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/TrayController.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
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

struct MessageRecorder {
    UINT target_msg = 0;
    int count = 0;
};

LRESULT CALLBACK slice23_hidden_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    } else {
        auto* rec = reinterpret_cast<MessageRecorder*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (rec != nullptr && rec->target_msg != 0 && msg == rec->target_msg) {
            ++rec->count;
            return 0;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

class ScopedHiddenMessageWindow {
public:
    ScopedHiddenMessageWindow(std::wstring class_name, MessageRecorder* recorder = nullptr)
        : class_name_(std::move(class_name)) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &slice23_hidden_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = class_name_.c_str();
        if (::RegisterClassExW(&wc) != 0) {
            class_registered_ = true;
        } else if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }

        // Strictly hidden: never pass WS_VISIBLE or call ShowWindow.
        hwnd_ = ::CreateWindowExW(0, class_name_.c_str(), L"PinNotesSlice23Hidden",
                                  WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                                  ::GetModuleHandleW(nullptr), recorder);
    }

    ~ScopedHiddenMessageWindow() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        if (class_registered_) {
            ::UnregisterClassW(class_name_.c_str(), ::GetModuleHandleW(nullptr));
        }
    }

    ScopedHiddenMessageWindow(const ScopedHiddenMessageWindow&) = delete;
    ScopedHiddenMessageWindow& operator=(const ScopedHiddenMessageWindow&) = delete;

    HWND hwnd() const noexcept {
        return hwnd_;
    }

    const std::wstring& class_name() const noexcept {
        return class_name_;
    }

private:
    std::wstring class_name_;
    bool class_registered_ = false;
    HWND hwnd_ = nullptr;
};

bool pump_until_message_count(const MessageRecorder& rec, int expected_min, DWORD timeout_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (rec.count < expected_min) {
        MSG msg{};
        while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != FALSE) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            if (rec.count >= expected_min) {
                return true;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const auto remaining_ms = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        const DWORD wait_slice = std::min<DWORD>(remaining_ms, 50);
        ::MsgWaitForMultipleObjects(0, nullptr, FALSE, wait_slice, QS_ALLINPUT);
    }
    return rec.count >= expected_min;
}

bool contains_key(const std::vector<std::string>& keys, std::string_view expected) {
    return std::find(keys.begin(), keys.end(), expected) != keys.end();
}

std::wstring to_lower_ascii_wide(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c >= L'A' && c <= L'Z') {
            out.push_back(static_cast<wchar_t>(c - L'A' + L'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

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

}  // namespace

// ============================================================================
// 1. AppPaths & SessionIO
// ============================================================================

TEST(Slice23_AppPaths, ResolveAppDataRoot_ReturnsPinNotesRoamingPath) {
    const auto root = resolve_appdata_root();
    REQUIRE(root.has_value());
    CHECK(!root->empty());
    const std::wstring lower = to_lower_ascii_wide(*root);
    const std::wstring suffix = L"\\pinnotes";
    REQUIRE(lower.size() > suffix.size());
    CHECK(lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0);
}

TEST(Slice23_AppPaths, SessionIo_AtomicRoundTripPreservesBomAndLineEndings) {
    ScopedTempDir tmp(L"SessionRT");
    REQUIRE(!tmp.path().empty());

    const SessionIO io = make_session_io(tmp.path());
    REQUIRE(static_cast<bool>(io.read_bytes));
    REQUIRE(static_cast<bool>(io.write_atomic));
    REQUIRE(static_cast<bool>(io.remove));

    SessionSnapshot snap{};
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 4;
    snap.active_note_id = 1;

    NoteRecord n1{};
    n1.id = 1;
    n1.kind = NoteKind::Temporary;
    n1.title = "Untitled 1.md";
    n1.has_utf8_bom = true;
    n1.line_ending = LineEnding::Crlf;
    n1.body = "# Heading\r\n- [ ] Task \xE4\xB8\xAD\r\n";

    NoteRecord n2{};
    n2.id = 2;
    n2.kind = NoteKind::Temporary;
    n2.title = "Notes LF.md";
    n2.has_utf8_bom = false;
    n2.line_ending = LineEnding::Lf;
    n2.body = "line one\nline two\n";

    snap.temp_notes = {n1, n2};
    snap.opened_notes = {OpenedNoteEntry{3, "C:\\Docs\\Todo.md"}};
    snap.main_window.visible = false;
    snap.main_window.layer = LayerMode::DesktopPinned;
    snap.main_window.bounds = WindowBounds{40, 50, 800, 500};
    snap.main_window.chapters_collapsed = true;
    snap.popouts = {PopOutWindowState{1, LayerMode::AlwaysOnTop, WindowBounds{200, 150, 480, 360}, false}};

    const SessionSaveResult saved = save_session(io, snap);
    REQUIRE(saved.ok);

    // Raw file bytes on disk preserve BOM and CRLF/LF verbatim.
    const auto raw_n1 = io.read_bytes("temp/1.md");
    REQUIRE(raw_n1.has_value());
    CHECK_EQ(*raw_n1, join_utf8_bom(n1.body, true));

    const auto raw_n2 = io.read_bytes("temp/2.md");
    REQUIRE(raw_n2.has_value());
    CHECK_EQ(*raw_n2, n2.body);

    const SessionLoadResult loaded = load_session(io);
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK_EQ(loaded.snapshot.active_note_id, NoteId{1});
    REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{2});
    CHECK_EQ(loaded.snapshot.temp_notes[0].has_utf8_bom, true);
    CHECK_EQ(loaded.snapshot.temp_notes[0].line_ending, LineEnding::Crlf);
    CHECK_EQ(loaded.snapshot.temp_notes[0].body, n1.body);
    CHECK_EQ(loaded.snapshot.temp_notes[1].has_utf8_bom, false);
    CHECK_EQ(loaded.snapshot.temp_notes[1].line_ending, LineEnding::Lf);
    CHECK_EQ(loaded.snapshot.temp_notes[1].body, n2.body);
    CHECK_EQ(loaded.snapshot.main_window.visible, false);
    CHECK_EQ(loaded.snapshot.main_window.layer, LayerMode::DesktopPinned);
    REQUIRE(loaded.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(loaded.snapshot.popouts[0].note_id, NoteId{1});

    // remove deletes existing file once and returns false when absent.
    CHECK(io.remove("temp/2.md"));
    CHECK(!io.remove("temp/2.md"));
    CHECK(!io.read_bytes("temp/2.md").has_value());
}

TEST(Slice23_AppPaths, SessionIo_RejectsPathTraversalAndAbsolutePaths) {
    ScopedTempDir tmp(L"Sandbox");
    REQUIRE(!tmp.path().empty());

    const SessionIO io = make_session_io(tmp.path());
    const std::array<std::string_view, 12> kBadPaths = {{
        "",
        "..",
        "../escape.md",
        "..\\escape.md",
        "temp/../../escape.md",
        "temp\\sub\\..\\..\\escape.md",
        "/abs.md",
        "\\abs.md",
        "C:\\abs.md",
        "C:rel.md",
        "\\\\server\\share\\file.md",
        "note.md:stream",
    }};

    for (const std::string_view bad : kBadPaths) {
        CHECK(!io.write_atomic(bad, "evil"));
        CHECK(!io.read_bytes(bad).has_value());
        CHECK(!io.remove(bad));
    }
    CHECK_EQ(count_files_in_dir(tmp.path()), std::size_t{0});
}

TEST(Slice23_AppPaths, ReadWriteAtomicAndResolveFinalPath_PreservesBytesAndStripsExtendedPrefix) {
    ScopedTempDir tmp(L"AtomicFinal");
    REQUIRE(!tmp.path().empty());

    const std::wstring mixed_dir = tmp.path() + L"\\MixedCaseFolder";
    REQUIRE(::CreateDirectoryW(mixed_dir.c_str(), nullptr) != FALSE);
    const std::wstring file_path = mixed_dir + L"\\MyNote_Test.md";

    const std::string payload1 = join_utf8_bom("First\r\nLine\n", true);
    REQUIRE(write_file_atomic(file_path, payload1));

    const auto read1 = read_file_bytes(file_path);
    REQUIRE(read1.has_value());
    CHECK_EQ(*read1, payload1);

    const std::string payload2 = "Replaced\nWithout BOM";
    REQUIRE(write_file_atomic(file_path, payload2));
    const auto read2 = read_file_bytes(file_path);
    REQUIRE(read2.has_value());
    CHECK_EQ(*read2, payload2);

    // Zero stray temp files left in directory after atomic writes.
    CHECK_EQ(count_files_in_dir(mixed_dir), std::size_t{1});

    // resolve_final_path_utf8 strips \\?\ prefix while preserving directory/file case (DEC-009).
    const auto final_utf8 = resolve_final_path_utf8(file_path);
    REQUIRE(final_utf8.has_value());
    CHECK(final_utf8->rfind("\\\\?\\", 0) != 0);
    CHECK(final_utf8->find("MixedCaseFolder\\MyNote_Test.md") != std::string::npos);

    // Missing file returns std::nullopt.
    CHECK(!read_file_bytes(mixed_dir + L"\\does_not_exist.md").has_value());
    CHECK(!resolve_final_path_utf8(mixed_dir + L"\\does_not_exist.md").has_value());
}

// ============================================================================
// 2. SingleInstance
// ============================================================================

TEST(Slice23_SingleInstance, MutexAcquire_PrimarySucceedsAndSecondaryReturnsFalse) {
    const std::wstring suffix =
        std::to_wstring(::GetCurrentProcessId()) + L"_" + std::to_wstring(next_test_nonce());
    const std::wstring mutex_name = L"Local\\PinNotes_Test_Mutex_" + suffix;
    const std::wstring msg_name = L"PinNotes_Test_Wakeup_" + suffix;

    {
        SingleInstance primary(mutex_name, msg_name);
        CHECK(!primary.is_primary());
        CHECK(primary.wakeup_msg() != 0);

        REQUIRE(primary.acquire());
        CHECK(primary.is_primary());
        // Idempotent re-acquire on same primary instance.
        CHECK(primary.acquire());

        SingleInstance secondary(mutex_name, msg_name);
        CHECK(!secondary.acquire());
        CHECK(!secondary.is_primary());
        CHECK_EQ(secondary.wakeup_msg(), primary.wakeup_msg());
    }

    // After primary releases mutex on destruction, a new instance can acquire primary ownership.
    SingleInstance replacement(mutex_name, msg_name);
    CHECK(replacement.acquire());
    CHECK(replacement.is_primary());
}

TEST(Slice23_SingleInstance, NotifyExistingInstance_DeliversWakeupMessageToHiddenWindow) {
    const std::wstring suffix =
        std::to_wstring(::GetCurrentProcessId()) + L"_" + std::to_wstring(next_test_nonce());
    const std::wstring mutex_name = L"Local\\PinNotes_Test_Notify_" + suffix;
    const std::wstring msg_name = L"PinNotes_Test_NotifyMsg_" + suffix;
    const std::wstring cls_name = L"PinNotes_Test_SingleInstClass_" + suffix;

    SingleInstance primary(mutex_name, msg_name);
    REQUIRE(primary.acquire());
    REQUIRE(primary.wakeup_msg() != 0);

    MessageRecorder rec{primary.wakeup_msg(), 0};
    ScopedHiddenMessageWindow win(cls_name, &rec);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    SingleInstance secondary(mutex_name, msg_name);
    CHECK(!secondary.acquire());
    CHECK(secondary.notify_existing_instance(cls_name));
    CHECK(pump_until_message_count(rec, 1, 1000));
    CHECK_EQ(rec.count, 1);

    // Nonexistent window class returns false cleanly.
    CHECK(!secondary.notify_existing_instance(cls_name + L"_Missing"));
}

// ============================================================================
// 3. StartupRegistry (Strictly Isolated Temp HKCU Subkey!)
// ============================================================================

TEST(Slice23_StartupRegistry, EnableQueryDisableAndIdempotentDisable_IsolatedTempKey) {
    ScopedTempRegKey temp_key(L"Startup");
    const std::wstring& subkey = temp_key.subkey();
    const std::wstring_view value_name = L"PinNotesTestEntry";

    CHECK(!is_run_on_startup_enabled(subkey, value_name));
    // Rejects empty exe_path when enabling.
    CHECK(!set_run_on_startup(true, L"", subkey, value_name));
    CHECK(!is_run_on_startup_enabled(subkey, value_name));

    const std::wstring exe_path = L"C:\\Program Files\\Pin Notes\\PinNotes.exe";
    REQUIRE(set_run_on_startup(true, exe_path, subkey, value_name));
    CHECK(is_run_on_startup_enabled(subkey, value_name));

    // Verify exact quoted REG_SZ stored in isolated temp key.
    UniqueRegKey reg{};
    REQUIRE(::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_QUERY_VALUE, reg.put()) ==
            ERROR_SUCCESS);
    DWORD type = 0;
    wchar_t buf[512]{};
    DWORD bytes = sizeof(buf);
    REQUIRE(::RegQueryValueExW(reg.get(), L"PinNotesTestEntry", nullptr, &type,
                               reinterpret_cast<LPBYTE>(buf), &bytes) == ERROR_SUCCESS);
    CHECK_EQ(type, static_cast<DWORD>(REG_SZ));
    CHECK(std::wstring(buf) == (L"\"" + exe_path + L"\""));

    // Disable removes value; second disable is idempotent success.
    CHECK(set_run_on_startup(false, L"", subkey, value_name));
    CHECK(!is_run_on_startup_enabled(subkey, value_name));
    CHECK(set_run_on_startup(false, L"", subkey, value_name));

    // Disabling against a completely absent subkey also succeeds cleanly.
    CHECK(set_run_on_startup(false, L"", subkey + L"\\NonExistentSub", value_name));
}

TEST(Slice23_StartupRegistry, GetCurrentExePath_ReturnsExistingExecutable) {
    const std::wstring exe = get_current_exe_path();
    REQUIRE(!exe.empty());
    CHECK(::GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES);
}

// ============================================================================
// 4. TrayController
// ============================================================================

TEST(Slice23_TrayController, NullHwndGuardsMenuStructureAndCallbackClassification) {
    TrayController tray{};
    CHECK(!tray.is_active());
    CHECK(!tray.init(nullptr));
    CHECK(!tray.is_active());
    CHECK(!tray.on_taskbar_created());
    CHECK_EQ(tray.show_context_menu(nullptr, false), TrayMenuAction::None);

    CHECK_EQ(TrayController::classify_tray_callback(WM_LBUTTONDBLCLK),
             TrayCallbackResult::OpenRequested);
    CHECK_EQ(TrayController::classify_tray_callback(WM_LBUTTONUP),
             TrayCallbackResult::OpenRequested);
    CHECK_EQ(TrayController::classify_tray_callback(WM_RBUTTONUP),
             TrayCallbackResult::ContextMenuRequested);
    CHECK_EQ(TrayController::classify_tray_callback(WM_CONTEXTMENU),
             TrayCallbackResult::ContextMenuRequested);
    CHECK_EQ(TrayController::classify_tray_callback(WM_MOUSEMOVE),
             TrayCallbackResult::Ignored);

    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdOpen),
             TrayMenuAction::Open);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdToggleRunOnStartup),
             TrayMenuAction::ToggleRunOnStartup);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdQuit),
             TrayMenuAction::Quit);
    CHECK_EQ(TrayController::action_from_command_id(0), TrayMenuAction::None);
    CHECK_EQ(TrayController::action_from_command_id(99999), TrayMenuAction::None);

    // Verify unchecked and checked Run on Startup menu state via Win32 menu inspection
    // (Open, Window Mode submenu, View submenu, Run on Startup, separator, Quit => 6 top-level items).
    {
        UniqueHMenu m_unchecked = TrayController::build_context_menu(false);
        REQUIRE(static_cast<bool>(m_unchecked));
        CHECK_EQ(::GetMenuItemCount(m_unchecked.get()), 6);
        const UINT state =
            ::GetMenuState(m_unchecked.get(), TrayController::kMenuCmdToggleRunOnStartup, MF_BYCOMMAND);
        CHECK(state != static_cast<UINT>(-1));
        CHECK((state & MF_CHECKED) == 0);
    }
    {
        UniqueHMenu m_checked = TrayController::build_context_menu(true);
        REQUIRE(static_cast<bool>(m_checked));
        CHECK_EQ(::GetMenuItemCount(m_checked.get()), 6);
        const UINT state =
            ::GetMenuState(m_checked.get(), TrayController::kMenuCmdToggleRunOnStartup, MF_BYCOMMAND);
        CHECK(state != static_cast<UINT>(-1));
        CHECK((state & MF_CHECKED) != 0);
    }
}

TEST(Slice23_TrayController, HiddenHwndLifecycle_InitTaskbarCreatedAndRaiiShutdown) {
    const std::wstring cls_name = L"PinNotes_Test_TrayClass_" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(next_test_nonce());
    ScopedHiddenMessageWindow win(cls_name);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    const UINT unique_icon_id = 4200 + static_cast<UINT>(next_test_nonce() & 0xFFu);
    const UINT custom_cb_msg = WM_APP + 250;

    {
        TrayController tray{};
        const bool added =
            tray.init(win.hwnd(), custom_cb_msg, nullptr, L"Pin Notes Test", unique_icon_id);
        CHECK_EQ(tray.callback_message(), custom_cb_msg);
        CHECK(added);
        if (added) {
            CHECK(tray.is_active());
            CHECK(tray.on_taskbar_created());
            CHECK(tray.is_active());
        }
        tray.shutdown();
        CHECK(!tray.is_active());
    }

    // RAII destructor cleanup on scope exit.
    {
        TrayController tray{};
        (void)tray.init(win.hwnd(), kDefaultTrayCallbackMessage, nullptr, L"Pin Notes RAII", unique_icon_id + 1);
    }
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

// ============================================================================
// 5. FileWatcher
// ============================================================================

TEST(Slice23_FileWatcher, CreateModifyAtomicSaveDeleteReappearAndSelfWriteSuppression) {
    ScopedTempDir tmp(L"Watcher");
    REQUIRE(!tmp.path().empty());

    const std::wstring note_path = tmp.path() + L"\\WatchedNote.md";
    const auto note_path_utf8 = wide_to_utf8(note_path);
    REQUIRE(note_path_utf8.has_value());
    const std::string canonical_key = canonicalize_windows_path_key_utf8(*note_path_utf8);

    const std::string initial_bytes = join_utf8_bom("Initial\r\n", true);
    REQUIRE(write_file_atomic(note_path, initial_bytes));

    const UINT notify_msg = WM_APP + 210;
    MessageRecorder rec{notify_msg, 0};
    const std::wstring cls_name = L"PinNotes_Test_WatcherClass_" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(next_test_nonce());
    ScopedHiddenMessageWindow win(cls_name, &rec);
    REQUIRE(win.hwnd() != nullptr);

    FileWatcher watcher{};
    watcher.set_watched_files({WatchedFileEntry{canonical_key, note_path}});
    REQUIRE(watcher.start(win.hwnd(), notify_msg));
    CHECK(watcher.is_running());

    SelfWriteTracker tracker{};
    std::uint64_t now_ms = 1000;

    // 1. Direct external modify on Clean note -> AutoReload.
    {
        const int before = rec.count;
        const std::string updated = join_utf8_bom("DirectEdit\r\n", true);
        UniqueHandle f(::CreateFileW(note_path.c_str(), GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        REQUIRE(static_cast<bool>(f));
        DWORD written = 0;
        REQUIRE(::WriteFile(f.get(), updated.data(), static_cast<DWORD>(updated.size()),
                            &written, nullptr) != FALSE);
        f.reset();

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, canonical_key));
        CHECK(watcher.drain_dirty_keys().empty());

        const FileProbeResult probe =
            probe_file_and_evaluate(canonical_key, note_path, SyncFlags{false, false, false}, tracker, now_ms);
        CHECK_EQ(probe.decision.action, SyncAction::AutoReload);
        CHECK(probe.decision.next_flags == (SyncFlags{false, false, false}));
        REQUIRE(probe.raw_bytes.has_value());
        CHECK_EQ(*probe.raw_bytes, updated);
    }

    // 2. Atomic MoveFileExW save (VS Code / Notepad++ pattern): NO false Missing flash!
    {
        now_ms += 100;
        const int before = rec.count;
        const std::string atomic_bytes = "AtomicSave\nLine2\n";
        REQUIRE(write_file_atomic(note_path, atomic_bytes));

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, canonical_key));

        // Clean -> AutoReload
        const FileProbeResult probe_clean =
            probe_file_and_evaluate(canonical_key, note_path, SyncFlags{false, false, false}, tracker, now_ms);
        CHECK_EQ(probe_clean.decision.action, SyncAction::AutoReload);
        CHECK(!probe_clean.decision.next_flags.missing);
        REQUIRE(probe_clean.raw_bytes.has_value());
        CHECK_EQ(*probe_clean.raw_bytes, atomic_bytes);

        // Dirty -> SetExternalChangePending (still NO false Missing!)
        const FileProbeResult probe_dirty =
            probe_file_and_evaluate(canonical_key, note_path, SyncFlags{true, false, false}, tracker, now_ms);
        CHECK_EQ(probe_dirty.decision.action, SyncAction::SetExternalChangePending);
        CHECK(probe_dirty.decision.next_flags == (SyncFlags{true, false, true}));
    }

    // 3. BOM-inclusive self-write suppression -> Ignore.
    {
        now_ms += 100;
        const int before = rec.count;
        const std::string self_bytes = join_utf8_bom("- [x] Done\r\n", true);
        tracker.record_self_write(canonical_key, fnv1a_64(self_bytes), now_ms);
        REQUIRE(write_file_atomic(note_path, self_bytes));

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, canonical_key));

        const FileProbeResult probe =
            probe_file_and_evaluate(canonical_key, note_path, SyncFlags{false, false, false}, tracker, now_ms + 50);
        CHECK_EQ(probe.decision.action, SyncAction::Ignore);
    }

    // 4. Delete -> MarkMissing.
    {
        now_ms += 200;
        const int before = rec.count;
        REQUIRE(::DeleteFileW(note_path.c_str()) != FALSE);

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, canonical_key));

        const FileProbeResult probe =
            probe_file_and_evaluate(canonical_key, note_path, SyncFlags{false, false, false}, tracker, now_ms);
        CHECK_EQ(probe.decision.action, SyncAction::MarkMissing);
        CHECK(probe.decision.next_flags == (SyncFlags{false, true, false}));
        CHECK(!probe.raw_bytes.has_value());
    }

    // 5. Reappearance -> ClearMissingAndAutoReload.
    {
        now_ms += 200;
        const int before = rec.count;
        const std::string back_bytes = "BackOnDisk\r\n";
        REQUIRE(write_file_atomic(note_path, back_bytes));

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, canonical_key));

        const FileProbeResult probe =
            probe_file_and_evaluate(canonical_key, note_path, SyncFlags{false, true, false}, tracker, now_ms);
        CHECK_EQ(probe.decision.action, SyncAction::ClearMissingAndAutoReload);
        CHECK(probe.decision.next_flags == (SyncFlags{false, false, false}));
        REQUIRE(probe.raw_bytes.has_value());
        CHECK_EQ(*probe.raw_bytes, back_bytes);
    }

    watcher.stop();
    CHECK(!watcher.is_running());
}

TEST(Slice23_FileWatcher, RapidStartReconfigureStopCycles_CleanInstantShutdown) {
    ScopedTempDir dir1(L"Cycle1");
    ScopedTempDir dir2(L"Cycle2");
    REQUIRE(!dir1.path().empty());
    REQUIRE(!dir2.path().empty());

    const std::wstring f1 = dir1.path() + L"\\a.md";
    const std::wstring f2 = dir1.path() + L"\\b.md";
    const std::wstring f3 = dir2.path() + L"\\c.md";

    const UINT notify_msg = WM_APP + 211;
    MessageRecorder rec{notify_msg, 0};
    const std::wstring cls_name = L"PinNotes_Test_CycleClass_" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(next_test_nonce());
    ScopedHiddenMessageWindow win(cls_name, &rec);
    REQUIRE(win.hwnd() != nullptr);

    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
        FileWatcher watcher{};
        REQUIRE(watcher.start(win.hwnd(), notify_msg));
        watcher.set_watched_files({WatchedFileEntry{"", f1}, WatchedFileEntry{"", f2}});
        watcher.set_watched_files({WatchedFileEntry{"", f1}, WatchedFileEntry{"", f3}});
        watcher.set_watched_files({});
        watcher.set_watched_files({WatchedFileEntry{"", f3}});
        if (i % 2 == 0) {
            watcher.stop();
            CHECK(!watcher.is_running());
        }
        // Odd iterations verify RAII ~FileWatcher() shutdown without explicit stop().
    }
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
    CHECK(elapsed_ms < 2000);
}
