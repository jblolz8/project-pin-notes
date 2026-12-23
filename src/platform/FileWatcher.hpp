#pragma once

#include "core/FileSyncPolicy.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace pin_notes::platform {

inline constexpr UINT kDefaultFileWatcherNotifyMessage = WM_APP + 102;
inline constexpr UINT kDefaultFileWatcherDebounceMs = 100;
inline constexpr std::size_t kMaxWatchedDirs = MAXIMUM_WAIT_OBJECTS - 2;

struct WatchedFileEntry {
    // Canonical UTF-8 key matching NoteStore / SelfWriteTracker.
    // If empty, derived via core::canonicalize_windows_path_key_utf8(abs_path).
    std::string canonical_key;
    // Full Windows absolute path to the tracked file.
    std::wstring abs_path;
};

enum class FileProbeStatus {
    Ok,
    NotFound,
    RetryLater,
    Failed,
    InvalidPath,
};

struct FileProbeResult {
    core::SyncDecision decision{};
    std::optional<std::string> raw_bytes;
    FileProbeStatus status = FileProbeStatus::Ok;
};

// Snapshot of the watcher's last directory reconciliation plus any live worker evictions.
// Previously active watches retain kMaxWatchedDirs cap priority across reconfigurations;
// stop() and worker exit reset all counters back to zero.
struct FileWatcherStatus {
    std::size_t active_dirs = 0;
    std::size_t skipped_over_cap_dirs = 0;
    std::size_t failed_dirs = 0;

    constexpr bool operator==(const FileWatcherStatus&) const noexcept = default;
};

// UI-thread debounce helper: probes abs_path on disk after a watcher notification,
// handling transient sharing violations and atomic MoveFileExW replacements without
// false Deleted/Missing flashes, and delegates to core::evaluate_watcher_event.
FileProbeResult probe_file_and_evaluate(std::string_view canonical_key,
                                        std::wstring_view abs_path,
                                        core::SyncFlags current_flags,
                                        core::SelfWriteTracker& tracker,
                                        std::uint64_t now_ms);

// Background overlapped ReadDirectoryChangesW watcher for tracked Opened Notes.
// Deduplicates parent directories and coalesces events into a dirty-key set with at most
// one parameterless PostMessageW in flight (zero raw new/delete across threads).
class FileWatcher {
public:
    FileWatcher() = default;
    ~FileWatcher() noexcept;

    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;
    FileWatcher(FileWatcher&&) = delete;
    FileWatcher& operator=(FileWatcher&&) = delete;

    // Starts the background watcher thread targeting notify_hwnd with notify_msg.
    // Blocks briefly until initial directory watches are armed.
    bool start(HWND notify_hwnd, UINT notify_msg = kDefaultFileWatcherNotifyMessage);

    // Signals stop event, cancels overlapped I/O, and joins worker thread cleanly.
    void stop() noexcept;

    // Updates the set of watched files dynamically. Safe before start(), while running, or after stop().
    void set_watched_files(std::vector<WatchedFileEntry> entries);

    // Drains all coalesced dirty canonical keys and re-arms PostMessageW notification.
    std::vector<std::string> drain_dirty_keys();

    bool is_running() const noexcept;
    UINT notify_message() const noexcept;
    FileWatcherStatus status() const noexcept;

private:
    void worker_main();
    void mark_dirty_and_notify(const std::vector<std::string>& keys);

    mutable std::mutex config_mutex_;
    std::condition_variable config_cv_;
    std::vector<WatchedFileEntry> desired_files_;
    std::uint64_t config_generation_ = 0;
    std::uint64_t applied_generation_ = 0;
    bool worker_running_ = false;
    HWND notify_hwnd_ = nullptr;
    UINT notify_msg_ = 0;
    FileWatcherStatus status_{};

    UniqueHandle stop_event_{};
    UniqueHandle reconfig_event_{};
    std::thread worker_{};

    std::mutex dirty_mutex_;
    std::unordered_set<std::string> dirty_keys_;
    bool notify_posted_ = false;
};

}  // namespace pin_notes::platform
