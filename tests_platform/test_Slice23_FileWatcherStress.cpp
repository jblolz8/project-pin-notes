#include "TestFramework.hpp"

#include "core/FileSyncPolicy.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/FileWatcher.hpp"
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
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using namespace pin_notes::core;
using namespace pin_notes::platform;

std::uint64_t next_test_nonce() noexcept {
    static std::atomic<std::uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

std::wstring unique_window_class(std::wstring_view tag) {
    return L"PinNotes_S23_Stress_" + std::wstring(tag) + L"_" +
           std::to_wstring(::GetCurrentProcessId()) + L"_" +
           std::to_wstring(next_test_nonce());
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

struct MessageRecorder {
    UINT target_msg = 0;
    int count = 0;
};

LRESULT CALLBACK slice23_stress_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        if (cs != nullptr) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                                reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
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
        wc.lpfnWndProc = &slice23_stress_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = class_name_.c_str();
        if (::RegisterClassExW(&wc) != 0) {
            class_registered_ = true;
        } else if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }

        // Strictly hidden: never pass WS_VISIBLE or call ShowWindow.
        hwnd_ = ::CreateWindowExW(0, class_name_.c_str(), L"PinNotesSlice23StressHidden",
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

private:
    std::wstring class_name_;
    bool class_registered_ = false;
    HWND hwnd_ = nullptr;
};

void pump_all_queued_messages() {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != FALSE) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
}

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

void pump_for_duration_ms(DWORD duration_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(duration_ms);
    while (true) {
        pump_all_queued_messages();
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const auto remaining_ms = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remaining_ms == 0) {
            break;
        }
        ::MsgWaitForMultipleObjects(0, nullptr, FALSE, remaining_ms, QS_ALLINPUT);
    }
    pump_all_queued_messages();
}

bool write_bytes_direct(const std::wstring& path, std::string_view bytes) {
    UniqueHandle file(::CreateFileW(path.c_str(), GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        return false;
    }

    std::size_t offset = 0;
    constexpr std::size_t kMaxChunk = 16u * 1024u * 1024u;
    while (offset < bytes.size()) {
        const DWORD chunk_len =
            static_cast<DWORD>(std::min(bytes.size() - offset, kMaxChunk));
        DWORD written = 0;
        if (::WriteFile(file.get(), bytes.data() + offset, chunk_len, &written, nullptr) == FALSE ||
            written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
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

std::wstring to_upper_ascii_wide(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c >= L'a' && c <= L'z') {
            out.push_back(static_cast<wchar_t>(c - L'a' + L'A'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::wstring replace_backslashes_with_slashes(std::wstring_view s) {
    std::wstring out(s);
    for (wchar_t& c : out) {
        if (c == L'\\') {
            c = L'/';
        }
    }
    return out;
}

std::optional<std::string> canonical_key_for_wide(std::wstring_view path) {
    const auto utf8 = wide_to_utf8(path);
    if (!utf8.has_value()) {
        return std::nullopt;
    }
    return canonicalize_windows_path_key_utf8(*utf8);
}

std::wstring two_digit_suffix(std::size_t idx) {
    std::wstring out(2, L'0');
    out[0] = static_cast<wchar_t>(L'0' + static_cast<wchar_t>((idx / 10u) % 10u));
    out[1] = static_cast<wchar_t>(L'0' + static_cast<wchar_t>(idx % 10u));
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
// 1. Coalescing, Dynamic Removal, Path Normalization, and Retargeting
// ============================================================================

TEST(Slice23_FileWatcher, CoalescingDynamicRemovalPathNormAndStopStartRetarget) {
    // Arrange
    ScopedTempDir tmp(L"FWCoalesce");
    REQUIRE(!tmp.path().empty());

    const std::wstring drop_path = tmp.path() + L"\\Drop.md";
    const std::wstring keep_path = tmp.path() + L"\\Keep.md";
    const std::wstring noise_path = tmp.path() + L"\\Noise.tmp";
    REQUIRE(write_bytes_direct(drop_path, "drop_init"));
    REQUIRE(write_bytes_direct(keep_path, "keep_init"));
    REQUIRE(write_bytes_direct(noise_path, "noise_init"));

    const auto canonical_drop = canonical_key_for_wide(drop_path);
    const auto canonical_keep = canonical_key_for_wide(keep_path);
    const auto canonical_noise = canonical_key_for_wide(noise_path);
    REQUIRE(canonical_drop.has_value());
    REQUIRE(canonical_keep.has_value());
    REQUIRE(canonical_noise.has_value());

    const std::wstring lower_fwd_dir =
        to_lower_ascii_wide(replace_backslashes_with_slashes(tmp.path()));
    const auto upper_fwd_keep_utf8 =
        wide_to_utf8(to_upper_ascii_wide(replace_backslashes_with_slashes(keep_path)));
    REQUIRE(upper_fwd_keep_utf8.has_value());

    const WatchedFileEntry entry_drop{"", lower_fwd_dir + L"/drop.md"};
    const WatchedFileEntry entry_keep{*upper_fwd_keep_utf8,
                                      L"\\\\?\\" + tmp.path() + L"\\Keep.md"};

    constexpr UINT kMsg1 = WM_APP + 301;
    constexpr UINT kMsg2 = WM_APP + 302;
    MessageRecorder rec1{kMsg1, 0};
    MessageRecorder rec2{kMsg2, 0};
    ScopedHiddenMessageWindow win1(unique_window_class(L"Coalesce1"), &rec1);
    ScopedHiddenMessageWindow win2(unique_window_class(L"Coalesce2"), &rec2);
    REQUIRE(win1.hwnd() != nullptr);
    REQUIRE(win2.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win1.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win2.hwnd()) == FALSE);

    FileWatcher watcher{};
    watcher.set_watched_files({entry_drop, entry_keep});
    REQUIRE(watcher.start(win1.hwnd(), kMsg1));
    CHECK(watcher.is_running());

    // Act & Assert — Phase A: coalescing + path normalization + noise filtering.
    {
        REQUIRE(write_bytes_direct(noise_path, "noise_a1"));
        REQUIRE(write_bytes_direct(drop_path, "drop_a1"));
        REQUIRE(pump_until_message_count(rec1, 1, 1500));

        // Do not drain yet: follow-up mutations must coalesce into the single in-flight message.
        REQUIRE(write_bytes_direct(drop_path, "drop_a2"));
        REQUIRE(write_bytes_direct(keep_path, "keep_a1"));
        REQUIRE(write_bytes_direct(noise_path, "noise_a2"));
        pump_for_duration_ms(40);
        CHECK_EQ(rec1.count, 1);

        const std::vector<std::string> dirty_a = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty_a, *canonical_drop));
        CHECK(!contains_key(dirty_a, *canonical_noise));

        if (contains_key(dirty_a, *canonical_keep)) {
            CHECK(watcher.drain_dirty_keys().empty());
        } else {
            // If Keep.md hadn't landed within the 40ms coalesce window, trigger once more cleanly.
            REQUIRE(write_bytes_direct(keep_path, "keep_a2"));
            REQUIRE(pump_until_message_count(rec1, 2, 1500));
            pump_all_queued_messages();
            CHECK_EQ(rec1.count, 2);
            const std::vector<std::string> dirty_keep = watcher.drain_dirty_keys();
            CHECK(contains_key(dirty_keep, *canonical_keep));
            CHECK(!contains_key(dirty_keep, *canonical_noise));
            CHECK(watcher.drain_dirty_keys().empty());
        }
    }

    // Act & Assert — Phase B: dynamic removal of Drop.md + re-arm on Keep.md only.
    {
        watcher.set_watched_files({entry_keep});
        pump_all_queued_messages();
        (void)watcher.drain_dirty_keys();
        const int before_b = rec1.count;

        REQUIRE(write_bytes_direct(drop_path, "drop_removed"));
        REQUIRE(write_bytes_direct(noise_path, "noise_b1"));
        REQUIRE(write_bytes_direct(keep_path, "keep_b1"));
        REQUIRE(pump_until_message_count(rec1, before_b + 1, 1500));

        const std::vector<std::string> dirty_b = watcher.drain_dirty_keys();
        CHECK_EQ(dirty_b.size(), std::size_t{1});
        if (dirty_b.size() == std::size_t{1}) {
            CHECK_EQ(dirty_b[0], *canonical_keep);
        }
    }

    // Act & Assert — Phase C: stop() -> start(win2, msg2) retarget preserving desired_files_.
    {
        watcher.stop();
        CHECK(!watcher.is_running());
        pump_all_queued_messages();
        const int win1_after_stop = rec1.count;

        REQUIRE(watcher.start(win2.hwnd(), kMsg2));
        CHECK(watcher.is_running());
        REQUIRE(write_bytes_direct(keep_path, "keep_c1"));
        REQUIRE(pump_until_message_count(rec2, 1, 1500));
        pump_all_queued_messages();

        CHECK_EQ(rec2.count, 1);
        CHECK_EQ(rec1.count, win1_after_stop);
        const std::vector<std::string> dirty_c = watcher.drain_dirty_keys();
        CHECK_EQ(dirty_c.size(), std::size_t{1});
        if (dirty_c.size() == std::size_t{1}) {
            CHECK_EQ(dirty_c[0], *canonical_keep);
        }
    }

    watcher.stop();
    CHECK(!watcher.is_running());
}

// ============================================================================
// 2. Start Guards & File Probe Boundary Conditions
// ============================================================================

TEST(Slice23_FileWatcher,
     ProbeBoundaries_StartGuardsLockNonEvictionZeroByteBomFlipAndDirCollision) {
    // 1. Start guards: nullptr and destroyed HWND.
    {
        FileWatcher w{};
        CHECK(!w.start(nullptr));
        CHECK(!w.is_running());

        HWND dead_hwnd = nullptr;
        {
            ScopedHiddenMessageWindow temp_win(unique_window_class(L"DeadHwnd"));
            REQUIRE(temp_win.hwnd() != nullptr);
            CHECK(::IsWindowVisible(temp_win.hwnd()) == FALSE);
            dead_hwnd = temp_win.hwnd();
        }
        CHECK(!w.start(dead_hwnd));
        CHECK(!w.is_running());
    }

    SelfWriteTracker tracker{};

    // 2. Empty and embedded-NUL abs_path are safely ignored with flags preserved.
    {
        const SyncFlags dirty_flags{true, false, false};
        const SyncDecision expected_ignore{SyncAction::Ignore, dirty_flags};

        const FileProbeResult r_empty =
            probe_file_and_evaluate("c:\\a.md", L"", dirty_flags, tracker, 100);
        CHECK(r_empty.decision == expected_ignore);
        CHECK(!r_empty.raw_bytes.has_value());

        const std::wstring_view embedded_nul_path(L"C:\\a\0b.md", 9);
        const FileProbeResult r_nul =
            probe_file_and_evaluate("c:\\a.md", embedded_nul_path, dirty_flags, tracker, 100);
        CHECK(r_nul.decision == expected_ignore);
        CHECK(!r_nul.raw_bytes.has_value());
    }

    ScopedTempDir tmp(L"ProbeBounds");
    REQUIRE(!tmp.path().empty());

    // 3. 0-byte file on disk: AutoReload when unsuppressed, Ignore when self-write matches.
    {
        const std::wstring zero_path = tmp.path() + L"\\empty.md";
        const auto zero_key = canonical_key_for_wide(zero_path);
        REQUIRE(zero_key.has_value());
        REQUIRE(write_file_atomic(zero_path, ""));

        const FileProbeResult p_clean = probe_file_and_evaluate(
            *zero_key, zero_path, SyncFlags{false, false, false}, tracker, 900);
        CHECK(p_clean.decision ==
              (SyncDecision{SyncAction::AutoReload, SyncFlags{false, false, false}}));
        REQUIRE(p_clean.raw_bytes.has_value());
        CHECK_EQ(*p_clean.raw_bytes, std::string{});

        tracker.record_self_write(*zero_key, fnv1a_64(""), 1000);
        const FileProbeResult p_suppressed = probe_file_and_evaluate(
            *zero_key, zero_path, SyncFlags{false, false, false}, tracker, 1010);
        CHECK(p_suppressed.decision ==
              (SyncDecision{SyncAction::Ignore, SyncFlags{false, false, false}}));
        REQUIRE(p_suppressed.raw_bytes.has_value());
        CHECK_EQ(*p_suppressed.raw_bytes, std::string{});

        tracker.clear(*zero_key);
        CHECK(tracker.empty());
    }

    const std::wstring note_path = tmp.path() + L"\\note.md";
    const auto note_key = canonical_key_for_wide(note_path);
    REQUIRE(note_key.has_value());
    const std::string bom_bytes = join_utf8_bom("Hello\r\n", true);
    REQUIRE(write_file_atomic(note_path, bom_bytes));
    tracker.record_self_write(*note_key, fnv1a_64(bom_bytes), 2000);

    // 4. Exclusive sharing lock preserves flags and does not evict the self-write token.
    {
        UniqueHandle lock(::CreateFileW(note_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        REQUIRE(static_cast<bool>(lock));

        const SyncFlags locked_flags{true, false, true};
        const FileProbeResult p_locked =
            probe_file_and_evaluate(*note_key, note_path, locked_flags, tracker, 2050);
        CHECK(p_locked.decision == (SyncDecision{SyncAction::Ignore, locked_flags}));
        CHECK(!p_locked.raw_bytes.has_value());
        CHECK_EQ(tracker.size(), std::size_t{1});
        CHECK(tracker.should_suppress(*note_key, fnv1a_64(bom_bytes), 2050));

        lock.reset();
    }

    // 5. Post-unlock suppression, Dirty+Missing conflict, and BOM-flip eviction.
    {
        const FileProbeResult p_suppressed = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{false, false, false}, tracker, 2100);
        CHECK_EQ(p_suppressed.decision.action, SyncAction::Ignore);
        CHECK(p_suppressed.decision.next_flags == (SyncFlags{false, false, false}));
        REQUIRE(p_suppressed.raw_bytes.has_value());
        CHECK_EQ(*p_suppressed.raw_bytes, bom_bytes);
        CHECK_EQ(tracker.size(), std::size_t{1});

        const FileProbeResult p_conflict = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{true, true, false}, tracker, 2120);
        CHECK(p_conflict.decision ==
              (SyncDecision{SyncAction::ClearMissingAndSetConflict,
                            SyncFlags{true, false, true}}));
        REQUIRE(p_conflict.raw_bytes.has_value());
        CHECK_EQ(*p_conflict.raw_bytes, bom_bytes);

        const std::string bom_free_bytes = "Hello\r\n";
        REQUIRE(write_file_atomic(note_path, bom_free_bytes));
        const FileProbeResult p_bom_flip = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{false, false, false}, tracker, 2150);
        CHECK(p_bom_flip.decision ==
              (SyncDecision{SyncAction::AutoReload, SyncFlags{false, false, false}}));
        REQUIRE(p_bom_flip.raw_bytes.has_value());
        CHECK_EQ(*p_bom_flip.raw_bytes, bom_free_bytes);
        CHECK(tracker.empty());
    }

    // 6. Directory-at-path collision marks Missing, clears self-write token, and stays idempotent.
    {
        tracker.record_self_write(*note_key, fnv1a_64("Hello\r\n"), 2200);
        REQUIRE(::DeleteFileW(note_path.c_str()) != FALSE);
        REQUIRE(::CreateDirectoryW(note_path.c_str(), nullptr) != FALSE);

        const FileProbeResult p_dir = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{true, false, false}, tracker, 2250);
        CHECK(p_dir.decision ==
              (SyncDecision{SyncAction::MarkMissing, SyncFlags{true, true, false}}));
        CHECK(!p_dir.raw_bytes.has_value());
        CHECK(tracker.empty());

        const FileProbeResult p_dir_again = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{true, true, false}, tracker, 2260);
        CHECK(p_dir_again.decision ==
              (SyncDecision{SyncAction::Ignore, SyncFlags{true, true, false}}));
        CHECK(!p_dir_again.raw_bytes.has_value());
    }
}

// ============================================================================
// 3. Directory Cap Boundary (61..63) and Alias Deduplication
// ============================================================================

TEST(Slice23_FileWatcher, DirectoryCapBoundary61To63AndAliasDedup_StaysAliveWithoutWaitFailed) {
    // Arrange
    ScopedTempDir tmp(L"DirCap");
    REQUIRE(!tmp.path().empty());

    constexpr std::size_t kTotalDirs = 63;
    std::vector<std::wstring> dirs;
    dirs.reserve(kTotalDirs);
    for (std::size_t i = 0; i < kTotalDirs; ++i) {
        std::wstring dir = tmp.path() + L"\\d_" + two_digit_suffix(i);
        REQUIRE(::CreateDirectoryW(dir.c_str(), nullptr) != FALSE);
        dirs.push_back(std::move(dir));
    }

    auto make_entry = [&](std::size_t dir_idx, std::wstring_view filename) {
        return WatchedFileEntry{"", dirs[dir_idx] + L"\\" + std::wstring(filename)};
    };

    const auto key_60 = canonical_key_for_wide(dirs[60] + L"\\note.md");
    const auto key_61 = canonical_key_for_wide(dirs[61] + L"\\note.md");
    const std::wstring alias_path =
        to_upper_ascii_wide(replace_backslashes_with_slashes(tmp.path())) + L"/D_00/alias.md";
    const std::wstring second_path = dirs[0] + L"\\second.md";
    const auto key_alias = canonical_key_for_wide(alias_path);
    const auto key_second = canonical_key_for_wide(second_path);
    REQUIRE(key_60.has_value());
    REQUIRE(key_61.has_value());
    REQUIRE(key_alias.has_value());
    REQUIRE(key_second.has_value());

    constexpr UINT kNotifyMsg = WM_APP + 303;
    MessageRecorder rec{kNotifyMsg, 0};
    ScopedHiddenMessageWindow win(unique_window_class(L"DirCap"), &rec);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    FileWatcher watcher{};
    REQUIRE(watcher.start(win.hwnd(), kNotifyMsg));

    // Step 1: 61 dirs (d_00..d_60).
    {
        std::vector<WatchedFileEntry> entries;
        entries.reserve(61);
        for (std::size_t i = 0; i < 61; ++i) {
            entries.push_back(make_entry(i, L"note.md"));
        }
        watcher.set_watched_files(std::move(entries));
        CHECK(watcher.is_running());

        const int before = rec.count;
        REQUIRE(write_bytes_direct(dirs[60] + L"\\note.md", "step1"));
        REQUIRE(pump_until_message_count(rec, before + 1, 1500));
        const std::vector<std::string> dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, *key_60));
    }

    // Step 2: 62 unique dirs from 64 entries via uppercase forward-slash alias dedup on d_00.
    {
        std::vector<WatchedFileEntry> entries;
        entries.reserve(64);
        for (std::size_t i = 0; i < 62; ++i) {
            entries.push_back(make_entry(i, L"note.md"));
        }
        entries.push_back(WatchedFileEntry{"", alias_path});
        entries.push_back(WatchedFileEntry{"", second_path});

        watcher.set_watched_files(std::move(entries));
        CHECK(watcher.is_running());
        pump_all_queued_messages();
        (void)watcher.drain_dirty_keys();

        REQUIRE(write_bytes_direct(dirs[61] + L"\\note.md", "step2_61"));
        REQUIRE(write_bytes_direct(dirs[0] + L"\\alias.md", "step2_alias"));
        REQUIRE(write_bytes_direct(second_path, "step2_second"));

        std::unordered_set<std::string> observed;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (observed.size() < 3) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                break;
            }
            const auto remaining_ms = static_cast<DWORD>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            const int before = rec.count;
            if (!pump_until_message_count(rec, before + 1, remaining_ms)) {
                break;
            }
            pump_all_queued_messages();
            for (const std::string& k : watcher.drain_dirty_keys()) {
                if (k == *key_61 || k == *key_alias || k == *key_second) {
                    observed.insert(k);
                }
            }
        }
        CHECK(observed.contains(*key_61));
        CHECK(observed.contains(*key_alias));
        CHECK(observed.contains(*key_second));
    }

    // Step 3: 63 distinct dirs (exceeds kMaxWatchedDirs = 62) must stay alive without WAIT_FAILED.
    {
        std::vector<WatchedFileEntry> entries;
        entries.reserve(kTotalDirs);
        for (std::size_t i = 0; i < kTotalDirs; ++i) {
            entries.push_back(make_entry(i, L"note.md"));
        }
        watcher.set_watched_files(std::move(entries));
        CHECK(watcher.is_running());
        pump_all_queued_messages();
        (void)watcher.drain_dirty_keys();

        const int before = rec.count;
        REQUIRE(write_bytes_direct(dirs[61] + L"\\note.md", "step3_61"));
        REQUIRE(pump_until_message_count(rec, before + 1, 1500));
        const std::vector<std::string> dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, *key_61));
    }

    watcher.stop();
    CHECK(!watcher.is_running());
}

// ============================================================================
// 4. Multi-File Mutation Burst (64 Tracked + 32 Noise)
// ============================================================================

TEST(Slice23_FileWatcher, MultiFileMutationBurst64Tracked32Noise_CoalescesAndDropsNoise) {
    // Arrange
    ScopedTempDir tmp(L"Burst64");
    REQUIRE(!tmp.path().empty());

    constexpr std::size_t kTrackedCount = 64;
    constexpr std::size_t kNoiseCount = 32;

    std::vector<std::wstring> tracked_paths;
    std::vector<std::string> tracked_keys;
    std::vector<WatchedFileEntry> tracked_entries;
    std::unordered_set<std::string> expected_tracked;
    tracked_paths.reserve(kTrackedCount);
    tracked_keys.reserve(kTrackedCount);
    tracked_entries.reserve(kTrackedCount);

    for (std::size_t i = 0; i < kTrackedCount; ++i) {
        std::wstring path = tmp.path() + L"\\t_" + two_digit_suffix(i) + L".md";
        REQUIRE(write_bytes_direct(path, "init_tracked"));
        const auto key = canonical_key_for_wide(path);
        REQUIRE(key.has_value());
        tracked_entries.push_back(WatchedFileEntry{*key, path});
        expected_tracked.insert(*key);
        tracked_keys.push_back(*key);
        tracked_paths.push_back(std::move(path));
    }

    std::vector<std::wstring> noise_paths;
    std::unordered_set<std::string> noise_keys;
    noise_paths.reserve(kNoiseCount);
    for (std::size_t i = 0; i < kNoiseCount; ++i) {
        std::wstring path = tmp.path() + L"\\n_" + two_digit_suffix(i) + L".md";
        REQUIRE(write_bytes_direct(path, "init_noise"));
        const auto key = canonical_key_for_wide(path);
        REQUIRE(key.has_value());
        noise_keys.insert(*key);
        noise_paths.push_back(std::move(path));
    }

    constexpr UINT kNotifyMsg = WM_APP + 304;
    MessageRecorder rec{kNotifyMsg, 0};
    ScopedHiddenMessageWindow win(unique_window_class(L"Burst64"), &rec);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    FileWatcher watcher{};
    watcher.set_watched_files(tracked_entries);
    REQUIRE(watcher.start(win.hwnd(), kNotifyMsg));

    // Act — deterministic interleaved burst of 64 tracked + 32 noise writes.
    for (std::size_t i = 0; i < kTrackedCount; ++i) {
        REQUIRE(write_bytes_direct(tracked_paths[i], "payload_burst_01"));
        if (i % 2 == 0) {
            REQUIRE(write_bytes_direct(noise_paths[i / 2], "noise_burst_0001"));
        }
    }

    // Assert — strictly 1 PostMessageW per armed-to-drained cycle, zero dupes, zero noise.
    std::unordered_set<std::string> seen;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    while (seen.size() < kTrackedCount) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const auto remaining_ms = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        const int before = rec.count;
        REQUIRE(pump_until_message_count(rec, before + 1, remaining_ms));
        pump_all_queued_messages();
        CHECK_EQ(rec.count - before, 1);

        const std::vector<std::string> batch = watcher.drain_dirty_keys();
        CHECK(!batch.empty());
        std::unordered_set<std::string> batch_seen;
        batch_seen.reserve(batch.size());
        for (const std::string& k : batch) {
            CHECK(batch_seen.insert(k).second);
            CHECK(!noise_keys.contains(k));
            CHECK(expected_tracked.contains(k));
            seen.insert(k);
        }
    }
    CHECK_EQ(seen.size(), kTrackedCount);

    // Post-drain re-arm verification.
    {
        const int before_rearm = rec.count;
        REQUIRE(write_bytes_direct(tracked_paths[0], "payload_rearm_02"));
        REQUIRE(pump_until_message_count(rec, before_rearm + 1, 1500));
        pump_all_queued_messages();
        CHECK_EQ(rec.count - before_rearm, 1);

        const std::vector<std::string> rearm_batch = watcher.drain_dirty_keys();
        CHECK(contains_key(rearm_batch, tracked_keys[0]));
        CHECK(watcher.drain_dirty_keys().empty());
    }

    watcher.stop();
    CHECK(!watcher.is_running());
}

// ============================================================================
// 5. 64 KiB Read Chunk Boundary Integrity & Seam Mutation Detection
// ============================================================================

TEST(Slice23_AppPathsAndWatcher, ReadChunkBoundary65536_PreservesBytesAndDetectsSeamMutation) {
    // Arrange
    ScopedTempDir tmp(L"Chunk64K");
    REQUIRE(!tmp.path().empty());

    const std::wstring file_path = tmp.path() + L"\\chunk_test.md";
    const auto canonical_key = canonical_key_for_wide(file_path);
    REQUIRE(canonical_key.has_value());

    std::mt19937 rng{0x5A1E23u};
    constexpr std::array<std::size_t, 4> kSizes = {{65535u, 65536u, 65537u, 196625u}};

    // Act & Assert
    for (const std::size_t size : kSizes) {
        std::string payload(size, '\0');
        for (std::size_t i = 0; i < size; ++i) {
            payload[i] = (i >= 3 && i < 259)
                             ? static_cast<char>(i - 3)
                             : static_cast<char>(rng() & 0xFFu);
        }
        payload[0] = static_cast<char>(0xEF);
        payload[1] = static_cast<char>(0xBB);
        payload[2] = static_cast<char>(0xBF);
        if (size >= 65537u) {
            payload[65535] = '\r';
            payload[65536] = '\n';
        }

        REQUIRE(write_file_atomic(file_path, payload));
        const auto read_back = read_file_bytes(file_path);
        REQUIRE(read_back.has_value());
        CHECK_EQ(read_back->size(), size);
        CHECK(*read_back == payload);

        SelfWriteTracker tracker{};
        tracker.record_self_write(*canonical_key, fnv1a_64(payload), 1000);
        const FileProbeResult probe1 = probe_file_and_evaluate(
            *canonical_key, file_path, SyncFlags{false, false, false}, tracker, 1010);
        CHECK_EQ(probe1.decision.action, SyncAction::Ignore);
        CHECK(probe1.decision.next_flags == (SyncFlags{false, false, false}));
        REQUIRE(probe1.raw_bytes.has_value());
        CHECK(*probe1.raw_bytes == payload);

        if (size >= 65537u) {
            std::string mutated = payload;
            mutated[65536] =
                static_cast<char>(static_cast<unsigned char>(mutated[65536]) ^ 0x01u);
            REQUIRE(write_file_atomic(file_path, mutated));

            const FileProbeResult probe2 = probe_file_and_evaluate(
                *canonical_key, file_path, SyncFlags{false, false, false}, tracker, 1020);
            CHECK_EQ(probe2.decision.action, SyncAction::AutoReload);
            CHECK(probe2.decision.next_flags == (SyncFlags{false, false, false}));
            REQUIRE(probe2.raw_bytes.has_value());
            CHECK(*probe2.raw_bytes == mutated);
            CHECK(tracker.empty());
        }
    }

    // Zero stray .pnp*.tmp files left behind.
    CHECK_EQ(count_files_in_dir(tmp.path()), std::size_t{1});
}

// ============================================================================
// 6. Scott Review Hardening Regressions (Slice 2.3)
// ============================================================================

TEST(Slice23_FileWatcher, ZeroNotifyMessageRejectedAndCustomNotifyMessageExposed) {
    const UINT custom_msg = WM_APP + 412;
    MessageRecorder rec{custom_msg, 0};
    const std::wstring cls_name = L"PinNotes_Test_FwZeroMsg_" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(next_test_nonce());
    ScopedHiddenMessageWindow win(cls_name, &rec);
    REQUIRE(win.hwnd() != nullptr);

    FileWatcher watcher{};
    CHECK_EQ(watcher.notify_message(), UINT{0});
    CHECK(!watcher.start(win.hwnd(), 0));
    CHECK(!watcher.is_running());
    CHECK_EQ(watcher.notify_message(), UINT{0});

    REQUIRE(watcher.start(win.hwnd(), custom_msg));
    CHECK(watcher.is_running());
    CHECK_EQ(watcher.notify_message(), custom_msg);

    watcher.stop();
    CHECK(!watcher.is_running());
    CHECK_EQ(watcher.notify_message(), UINT{0});
}

TEST(Slice23_FileWatcher, FileProbeStatusDiscrimination_OkNotFoundRetryLaterInvalidPath) {
    SelfWriteTracker tracker{};

    // 1. InvalidPath (empty and embedded NUL).
    {
        const SyncFlags flags{true, false, false};
        const FileProbeResult r_empty =
            probe_file_and_evaluate("c:\\x.md", L"", flags, tracker, 100);
        CHECK_EQ(r_empty.status, FileProbeStatus::InvalidPath);
        CHECK(r_empty.decision == (SyncDecision{SyncAction::Ignore, flags}));
        CHECK(!r_empty.raw_bytes.has_value());

        const std::wstring_view bad_nul(L"C:\\a\0b.md", 9);
        const FileProbeResult r_nul =
            probe_file_and_evaluate("c:\\x.md", bad_nul, flags, tracker, 100);
        CHECK_EQ(r_nul.status, FileProbeStatus::InvalidPath);
        CHECK(r_nul.decision == (SyncDecision{SyncAction::Ignore, flags}));
    }

    ScopedTempDir tmp(L"ProbeStatus");
    REQUIRE(!tmp.path().empty());

    const std::wstring note_path = tmp.path() + L"\\status_note.md";
    const auto note_key = canonical_key_for_wide(note_path);
    REQUIRE(note_key.has_value());

    // 2. NotFound on absent file.
    {
        const FileProbeResult r_missing = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{false, false, false}, tracker, 200);
        CHECK_EQ(r_missing.status, FileProbeStatus::NotFound);
        CHECK_EQ(r_missing.decision.action, SyncAction::MarkMissing);
        CHECK(!r_missing.raw_bytes.has_value());
    }

    // 3. Ok on readable file.
    const std::string body = "ProbeStatusBody\r\n";
    REQUIRE(write_file_atomic(note_path, body));
    {
        const FileProbeResult r_ok = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{false, true, false}, tracker, 300);
        CHECK_EQ(r_ok.status, FileProbeStatus::Ok);
        CHECK_EQ(r_ok.decision.action, SyncAction::ClearMissingAndAutoReload);
        REQUIRE(r_ok.raw_bytes.has_value());
        CHECK_EQ(*r_ok.raw_bytes, body);
    }

    // 4. RetryLater on exclusively locked file (preserves tracker token and flags).
    {
        tracker.record_self_write(*note_key, fnv1a_64(body), 400);
        UniqueHandle lock(::CreateFileW(note_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        REQUIRE(static_cast<bool>(lock));

        const SyncFlags flags{true, false, false};
        const FileProbeResult r_locked =
            probe_file_and_evaluate(*note_key, note_path, flags, tracker, 410);
        CHECK_EQ(r_locked.status, FileProbeStatus::RetryLater);
        CHECK(r_locked.decision == (SyncDecision{SyncAction::Ignore, flags}));
        CHECK(!r_locked.raw_bytes.has_value());
        CHECK(tracker.should_suppress(*note_key, fnv1a_64(body), 410));
    }
}

TEST(Slice23_FileWatcher, ExtendedRootWatchRenameAwayAndBack_TracksMissingAndReload) {
    ScopedTempDir tmp(L"ExtRename");
    REQUIRE(!tmp.path().empty());

    const std::wstring tracked_path = tmp.path() + L"\\Tracked.md";
    const std::wstring moved_path = tmp.path() + L"\\MovedAside.md";
    const std::wstring ext_tracked_path = L"\\\\?\\" + tracked_path;
    const auto tracked_key = canonical_key_for_wide(tracked_path);
    REQUIRE(tracked_key.has_value());

    // Build an extended-length drive root probe path matching the temp directory's drive (never written).
    REQUIRE(tmp.path().size() >= 3);
    const std::wstring ext_drive_root_probe =
        std::wstring(L"\\\\?\\") + tmp.path().substr(0, 2) + L"\\pinnotes_nonexistent_root.md";
    const std::wstring std_drive_root_probe =
        tmp.path().substr(0, 2) + L"\\pinnotes_nonexistent_root_2.md";

    const std::string payload = join_utf8_bom("RenameRoundTrip\r\n", true);
    REQUIRE(write_file_atomic(tracked_path, payload));

    const UINT notify_msg = WM_APP + 413;
    MessageRecorder rec{notify_msg, 0};
    const std::wstring cls_name = L"PinNotes_Test_ExtRename_" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(next_test_nonce());
    ScopedHiddenMessageWindow win(cls_name, &rec);
    REQUIRE(win.hwnd() != nullptr);

    FileWatcher watcher{};
    watcher.set_watched_files({
        WatchedFileEntry{"", ext_drive_root_probe},
        WatchedFileEntry{"", std_drive_root_probe},
        WatchedFileEntry{*tracked_key, ext_tracked_path},
    });
    REQUIRE(watcher.start(win.hwnd(), notify_msg));
    CHECK(watcher.is_running());

    SelfWriteTracker tracker{};

    // Rename away -> MarkMissing (FileProbeStatus::NotFound).
    {
        const int before = rec.count;
        REQUIRE(::MoveFileW(tracked_path.c_str(), moved_path.c_str()) != FALSE);
        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, *tracked_key));

        const FileProbeResult probe = probe_file_and_evaluate(
            *tracked_key, tracked_path, SyncFlags{false, false, false}, tracker, 1000);
        CHECK_EQ(probe.status, FileProbeStatus::NotFound);
        CHECK_EQ(probe.decision.action, SyncAction::MarkMissing);
        CHECK(probe.decision.next_flags == (SyncFlags{false, true, false}));
    }

    // Rename back -> ClearMissingAndAutoReload (FileProbeStatus::Ok + exact bytes).
    {
        const int before = rec.count;
        REQUIRE(::MoveFileW(moved_path.c_str(), tracked_path.c_str()) != FALSE);
        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, *tracked_key));

        const FileProbeResult probe = probe_file_and_evaluate(
            *tracked_key, tracked_path, SyncFlags{false, true, false}, tracker, 1100);
        CHECK_EQ(probe.status, FileProbeStatus::Ok);
        CHECK_EQ(probe.decision.action, SyncAction::ClearMissingAndAutoReload);
        CHECK(probe.decision.next_flags == (SyncFlags{false, false, false}));
        REQUIRE(probe.raw_bytes.has_value());
        CHECK_EQ(*probe.raw_bytes, payload);
    }

    watcher.stop();
}

TEST(Slice23_FileWatcher, ParentDirectoryDeletedAndRecreated_EvictsDeadWatchAndResumes) {
    ScopedTempDir tmp(L"ParentDel");
    REQUIRE(!tmp.path().empty());

    const std::wstring sub_dir = tmp.path() + L"\\WatchedSub";
    REQUIRE(::CreateDirectoryW(sub_dir.c_str(), nullptr) != FALSE);
    const std::wstring note_path = sub_dir + L"\\note.md";
    const auto note_key = canonical_key_for_wide(note_path);
    REQUIRE(note_key.has_value());
    REQUIRE(write_file_atomic(note_path, "BeforeDelete\r\n"));

    const UINT notify_msg = WM_APP + 414;
    MessageRecorder rec{notify_msg, 0};
    const std::wstring cls_name = L"PinNotes_Test_ParentDel_" +
                                  std::to_wstring(::GetCurrentProcessId()) + L"_" +
                                  std::to_wstring(next_test_nonce());
    ScopedHiddenMessageWindow win(cls_name, &rec);
    REQUIRE(win.hwnd() != nullptr);

    FileWatcher watcher{};
    watcher.set_watched_files({WatchedFileEntry{*note_key, note_path}});
    REQUIRE(watcher.start(win.hwnd(), notify_msg));

    SelfWriteTracker tracker{};

    // Delete file and its watched parent directory.
    {
        const int before = rec.count;
        REQUIRE(::DeleteFileW(note_path.c_str()) != FALSE);
        REQUIRE(::RemoveDirectoryW(sub_dir.c_str()) != FALSE);

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, *note_key));
        CHECK(watcher.is_running());

        const FileProbeResult probe = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{false, false, false}, tracker, 2000);
        CHECK_EQ(probe.status, FileProbeStatus::NotFound);
        CHECK_EQ(probe.decision.action, SyncAction::MarkMissing);
    }

    // Wait briefly until worker releases the deleted directory handle, then recreate directory and re-arm.
    bool recreated = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < deadline) {
        if (::CreateDirectoryW(sub_dir.c_str(), nullptr) != FALSE) {
            recreated = true;
            break;
        }
        const DWORD err = ::GetLastError();
        if (err == ERROR_ALREADY_EXISTS) {
            recreated = true;
            break;
        }
        ::Sleep(10);
    }
    REQUIRE(recreated);

    // Drain any residual notification from directory teardown before re-arming.
    (void)watcher.drain_dirty_keys();
    watcher.set_watched_files({WatchedFileEntry{*note_key, note_path}});
    CHECK(watcher.is_running());

    // Live notifications resume cleanly on the recreated directory!
    {
        const int before = rec.count;
        const std::string resumed = "ResumedAfterRecreate\n";
        REQUIRE(write_file_atomic(note_path, resumed));

        REQUIRE(pump_until_message_count(rec, before + 1, 2000));
        const auto dirty = watcher.drain_dirty_keys();
        CHECK(contains_key(dirty, *note_key));

        const FileProbeResult probe = probe_file_and_evaluate(
            *note_key, note_path, SyncFlags{false, true, false}, tracker, 2100);
        CHECK_EQ(probe.status, FileProbeStatus::Ok);
        CHECK_EQ(probe.decision.action, SyncAction::ClearMissingAndAutoReload);
        REQUIRE(probe.raw_bytes.has_value());
        CHECK_EQ(*probe.raw_bytes, resumed);
    }

    watcher.stop();
}
