#include "platform/FileWatcher.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>

namespace pin_notes::platform {

namespace {

constexpr DWORD kWatchNotifyFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE |
                                     FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_CREATION;
constexpr std::size_t kWatchBufferBytes = 16384;

bool has_embedded_nul(std::wstring_view text) noexcept {
    return text.find(L'\0') != std::wstring_view::npos;
}

bool is_ascii_alpha(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

void ascii_tolower_wide_into(std::wstring_view src, std::wstring& dst) {
    dst.resize(src.size());
    for (std::size_t i = 0; i < src.size(); ++i) {
        const wchar_t c = src[i];
        dst[i] = (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    }
}

std::wstring ascii_tolower_wide(std::wstring_view src) {
    std::wstring out;
    ascii_tolower_wide_into(src, out);
    return out;
}

bool is_not_found_error(DWORD err) noexcept {
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}

bool is_transient_sharing_error(DWORD err) noexcept {
    return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION ||
           err == ERROR_ACCESS_DENIED;
}

struct SplitPath {
    std::wstring parent_dir;
    std::wstring filename;
};

std::optional<SplitPath> split_parent_and_filename(std::wstring_view abs_path) {
    if (abs_path.empty() || has_embedded_nul(abs_path)) {
        return std::nullopt;
    }
    std::wstring norm(abs_path);
    for (wchar_t& c : norm) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    while (!norm.empty() && norm.back() == L'\\') {
        norm.pop_back();
    }
    const std::size_t sep = norm.find_last_of(L'\\');
    if (sep == std::wstring::npos || sep + 1 >= norm.size()) {
        return std::nullopt;
    }

    std::wstring parent;
    if (sep == 6 && norm.compare(0, 4, L"\\\\?\\") == 0 && is_ascii_alpha(norm[4]) &&
        norm[5] == L':') {
        parent = norm.substr(0, 7);  // Keep extended-length drive root "\\?\C:\"
    } else if (sep == 2 && is_ascii_alpha(norm[0]) && norm[1] == L':') {
        parent = norm.substr(0, 3);  // Keep drive root "C:\"
    } else if (sep == 0) {
        parent = L"\\";
    } else {
        parent = norm.substr(0, sep);
    }
    return SplitPath{std::move(parent), norm.substr(sep + 1)};
}

struct DirWatch {
    std::string dir_key;
    std::wstring dir_path;
    UniqueHandle dir_handle{};
    UniqueHandle io_event{};
    OVERLAPPED overlapped{};
    bool io_pending = false;
    alignas(DWORD) std::array<std::byte, kWatchBufferBytes> buffer{};
    // Maps ASCII-lowercased wide filename -> tracked canonical full-path key.
    std::unordered_map<std::wstring, std::string> tracked_by_filename;

    bool arm_read() noexcept {
        if (!dir_handle || !io_event) {
            return false;
        }
        ::ResetEvent(io_event.get());
        std::memset(&overlapped, 0, sizeof(overlapped));
        overlapped.hEvent = io_event.get();

        const BOOL ok = ::ReadDirectoryChangesW(
            dir_handle.get(), buffer.data(), static_cast<DWORD>(buffer.size()), FALSE,
            kWatchNotifyFilter, nullptr, &overlapped, nullptr);
        if (ok == FALSE) {
            io_pending = false;
            return false;
        }
        io_pending = true;
        return true;
    }

    void cancel_and_drain() noexcept {
        if (io_pending && dir_handle) {
            ::CancelIoEx(dir_handle.get(), &overlapped);
            DWORD transferred = 0;
            ::GetOverlappedResult(dir_handle.get(), &overlapped, &transferred, TRUE);
            io_pending = false;
        }
    }

    ~DirWatch() noexcept {
        cancel_and_drain();
    }
};

struct DesiredDirSpec {
    std::string dir_key;
    std::wstring dir_path;
    std::unordered_map<std::wstring, std::string> tracked_by_filename;
};

void collect_all_dir_keys(const DirWatch& dir, std::vector<std::string>& out) {
    for (const auto& [_, canonical_key] : dir.tracked_by_filename) {
        out.push_back(canonical_key);
    }
}

void parse_notify_buffer(const DirWatch& dir,
                         DWORD bytes_transferred,
                         std::wstring& scratch_name,
                         std::vector<std::string>& out) {
    if (bytes_transferred == 0) {
        collect_all_dir_keys(dir, out);
        return;
    }

    std::size_t offset = 0;
    while (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= bytes_transferred) {
        const auto* info =
            reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(dir.buffer.data() + offset);
        const std::size_t name_bytes = info->FileNameLength;
        const std::size_t header_end = offset + offsetof(FILE_NOTIFY_INFORMATION, FileName);
        if (name_bytes > bytes_transferred - header_end) {
            break;
        }

        const std::wstring_view rel_wide(info->FileName, name_bytes / sizeof(wchar_t));
        ascii_tolower_wide_into(rel_wide, scratch_name);
        const auto it = dir.tracked_by_filename.find(scratch_name);
        if (it != dir.tracked_by_filename.end()) {
            out.push_back(it->second);
        }

        if (info->NextEntryOffset == 0) {
            break;
        }
        if (info->NextEntryOffset > bytes_transferred - offset) {
            break;
        }
        offset += info->NextEntryOffset;
    }
}

struct DesiredDirTable {
    std::vector<DesiredDirSpec> specs;
    std::unordered_map<std::string, std::size_t> index_by_key;
};

DesiredDirTable build_desired_dir_specs(const std::vector<WatchedFileEntry>& entries) {
    DesiredDirTable table{};

    for (const auto& entry : entries) {
        const auto split = split_parent_and_filename(entry.abs_path);
        if (!split.has_value()) {
            continue;
        }
        const auto parent_utf8 = wide_to_utf8(split->parent_dir);
        if (!parent_utf8.has_value()) {
            continue;
        }

        const std::string dir_key = core::canonicalize_windows_path_key_utf8(*parent_utf8);
        const std::wstring fname_key = ascii_tolower_wide(split->filename);

        std::string canonical_file_key;
        if (!entry.canonical_key.empty()) {
            canonical_file_key = core::canonicalize_windows_path_key_utf8(entry.canonical_key);
        } else {
            const auto full_utf8 = wide_to_utf8(entry.abs_path);
            if (!full_utf8.has_value()) {
                continue;
            }
            canonical_file_key = core::canonicalize_windows_path_key_utf8(*full_utf8);
        }

        if (dir_key.empty() || fname_key.empty() || canonical_file_key.empty()) {
            continue;
        }

        auto it = table.index_by_key.find(dir_key);
        if (it == table.index_by_key.end()) {
            DesiredDirSpec spec{};
            spec.dir_key = dir_key;
            spec.dir_path = split->parent_dir;
            spec.tracked_by_filename.emplace(fname_key, std::move(canonical_file_key));
            table.index_by_key.emplace(dir_key, table.specs.size());
            table.specs.push_back(std::move(spec));
        } else {
            table.specs[it->second].tracked_by_filename.insert_or_assign(
                fname_key, std::move(canonical_file_key));
        }
    }

    return table;
}

FileWatcherStatus reconcile_dir_watches(std::vector<std::unique_ptr<DirWatch>>& active_watches,
                                        const std::vector<WatchedFileEntry>& entries) {
    DesiredDirTable desired = build_desired_dir_specs(entries);

    std::vector<bool> consumed(desired.specs.size(), false);
    std::vector<std::unique_ptr<DirWatch>> kept;
    kept.reserve(std::min(desired.specs.size(), kMaxWatchedDirs));

    // Keep unchanged directory watches armed in place, updating only their tracked filenames.
    for (auto& existing : active_watches) {
        const auto it = desired.index_by_key.find(existing->dir_key);
        if (it != desired.index_by_key.end() && kept.size() < kMaxWatchedDirs) {
            existing->tracked_by_filename =
                std::move(desired.specs[it->second].tracked_by_filename);
            consumed[it->second] = true;
            kept.push_back(std::move(existing));
        }
        // Unmatched watches are destroyed when active_watches is replaced, canceling I/O cleanly.
    }

    active_watches = std::move(kept);

    FileWatcherStatus status{};

    // Open and arm only newly added directories (respecting kMaxWatchedDirs).
    for (std::size_t i = 0; i < desired.specs.size(); ++i) {
        if (consumed[i]) {
            continue;
        }
        if (active_watches.size() >= kMaxWatchedDirs) {
            ++status.skipped_over_cap_dirs;
            continue;
        }
        auto dw = std::make_unique<DirWatch>();
        dw->dir_key = std::move(desired.specs[i].dir_key);
        dw->dir_path = std::move(desired.specs[i].dir_path);
        dw->tracked_by_filename = std::move(desired.specs[i].tracked_by_filename);
        dw->dir_handle.reset(::CreateFileW(
            dw->dir_path.c_str(), FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
        if (!dw->dir_handle) {
            ++status.failed_dirs;
            continue;
        }
        dw->io_event.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!dw->io_event) {
            ++status.failed_dirs;
            continue;
        }
        if (!dw->arm_read()) {
            ++status.failed_dirs;
            continue;
        }
        active_watches.push_back(std::move(dw));
    }

    status.active_dirs = active_watches.size();
    return status;
}

}  // namespace

FileProbeResult probe_file_and_evaluate(std::string_view canonical_key,
                                        std::wstring_view abs_path,
                                        core::SyncFlags current_flags,
                                        core::SelfWriteTracker& tracker,
                                        std::uint64_t now_ms) {
    if (abs_path.empty() || has_embedded_nul(abs_path)) {
        return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                               std::nullopt, FileProbeStatus::InvalidPath};
    }

    const std::wstring path(abs_path);
    constexpr std::array<DWORD, 2> kRetryDelaysMs = {5, 10};

    for (std::size_t attempt = 0; attempt <= kRetryDelaysMs.size(); ++attempt) {
        const DWORD attrs = ::GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            const DWORD err = ::GetLastError();
            if (is_not_found_error(err)) {
                const core::SyncDecision decision = core::evaluate_watcher_event(
                    tracker, canonical_key, current_flags, core::ExternalFileEvent::Deleted,
                    std::nullopt, now_ms);
                return FileProbeResult{decision, std::nullopt, FileProbeStatus::NotFound};
            }
            if (is_transient_sharing_error(err)) {
                if (attempt < kRetryDelaysMs.size()) {
                    ::Sleep(kRetryDelaysMs[attempt]);
                    continue;
                }
                return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                                       std::nullopt, FileProbeStatus::RetryLater};
            }
            return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                                   std::nullopt, FileProbeStatus::Failed};
        }

        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            const core::SyncDecision decision = core::evaluate_watcher_event(
                tracker, canonical_key, current_flags, core::ExternalFileEvent::Deleted,
                std::nullopt, now_ms);
            return FileProbeResult{decision, std::nullopt, FileProbeStatus::NotFound};
        }

        FileReadResult read_res = read_file_bytes_detailed(path);
        if (read_res.status == FileReadStatus::Ok) {
            const std::uint64_t hash = core::fnv1a_64(read_res.bytes);
            const core::SyncDecision decision = core::evaluate_watcher_event(
                tracker, canonical_key, current_flags, core::ExternalFileEvent::Modified, hash,
                now_ms);
            return FileProbeResult{decision, std::move(read_res.bytes), FileProbeStatus::Ok};
        }
        if (read_res.status == FileReadStatus::NotFound) {
            // File disappeared between GetFileAttributesW and CreateFileW (e.g., non-atomic replace):
            // retry briefly before declaring Deleted so we avoid false MarkMissing flashes.
            if (attempt < kRetryDelaysMs.size()) {
                ::Sleep(kRetryDelaysMs[attempt]);
                continue;
            }
            const core::SyncDecision decision = core::evaluate_watcher_event(
                tracker, canonical_key, current_flags, core::ExternalFileEvent::Deleted,
                std::nullopt, now_ms);
            return FileProbeResult{decision, std::nullopt, FileProbeStatus::NotFound};
        }
        if (read_res.status == FileReadStatus::TransientError) {
            if (attempt < kRetryDelaysMs.size()) {
                ::Sleep(kRetryDelaysMs[attempt]);
                continue;
            }
            return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                                   std::nullopt, FileProbeStatus::RetryLater};
        }
        if (read_res.status == FileReadStatus::InvalidPath) {
            return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                                   std::nullopt, FileProbeStatus::InvalidPath};
        }
        return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                               std::nullopt, FileProbeStatus::Failed};
    }

    return FileProbeResult{core::SyncDecision{core::SyncAction::Ignore, current_flags},
                           std::nullopt, FileProbeStatus::RetryLater};
}

FileWatcher::~FileWatcher() noexcept {
    stop();
}

bool FileWatcher::start(HWND notify_hwnd, UINT notify_msg) {
    if (notify_hwnd == nullptr || ::IsWindow(notify_hwnd) == FALSE || notify_msg == 0) {
        return false;
    }

    stop();

    stop_event_.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    reconfig_event_.reset(::CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!stop_event_ || !reconfig_event_) {
        stop_event_.reset();
        reconfig_event_.reset();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(dirty_mutex_);
        dirty_keys_.clear();
        notify_posted_ = false;
    }

    std::uint64_t target_gen = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        notify_hwnd_ = notify_hwnd;
        notify_msg_ = notify_msg;
        worker_running_ = true;
        target_gen = ++config_generation_;
    }

    worker_ = std::thread(&FileWatcher::worker_main, this);

    std::unique_lock<std::mutex> lock(config_mutex_);
    config_cv_.wait(lock, [&]() {
        return !worker_running_ || applied_generation_ >= target_gen;
    });
    return worker_running_;
}

void FileWatcher::stop() noexcept {
    if (stop_event_) {
        ::SetEvent(stop_event_.get());
    }
    if (worker_.joinable()) {
        worker_.join();
    }

    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        worker_running_ = false;
        notify_hwnd_ = nullptr;
        notify_msg_ = 0;
        status_ = FileWatcherStatus{};
    }
    config_cv_.notify_all();

    stop_event_.reset();
    reconfig_event_.reset();

    {
        std::lock_guard<std::mutex> lock(dirty_mutex_);
        dirty_keys_.clear();
        notify_posted_ = false;
    }
}

void FileWatcher::set_watched_files(std::vector<WatchedFileEntry> entries) {
    std::unique_lock<std::mutex> lock(config_mutex_);
    desired_files_ = std::move(entries);
    const std::uint64_t target_gen = ++config_generation_;
    const bool running = worker_running_;
    if (running && reconfig_event_) {
        ::SetEvent(reconfig_event_.get());
        config_cv_.wait(lock, [&]() {
            return !worker_running_ || applied_generation_ >= target_gen;
        });
    }
}

std::vector<std::string> FileWatcher::drain_dirty_keys() {
    std::vector<std::string> keys;
    std::lock_guard<std::mutex> lock(dirty_mutex_);
    keys.reserve(dirty_keys_.size());
    for (const auto& k : dirty_keys_) {
        keys.push_back(k);
    }
    dirty_keys_.clear();
    notify_posted_ = false;
    return keys;
}

bool FileWatcher::is_running() const noexcept {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return worker_running_;
}

UINT FileWatcher::notify_message() const noexcept {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return notify_msg_;
}

FileWatcherStatus FileWatcher::status() const noexcept {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return status_;
}

void FileWatcher::mark_dirty_and_notify(const std::vector<std::string>& keys) {
    if (keys.empty()) {
        return;
    }

    bool should_post = false;
    {
        std::lock_guard<std::mutex> lock(dirty_mutex_);
        for (const auto& key : keys) {
            if (!key.empty()) {
                dirty_keys_.insert(key);
            }
        }
        if (!notify_posted_ && !dirty_keys_.empty()) {
            notify_posted_ = true;
            should_post = true;
        }
    }

    if (should_post) {
        HWND hwnd = nullptr;
        UINT msg = 0;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            hwnd = notify_hwnd_;
            msg = notify_msg_;
        }
        if (hwnd == nullptr || msg == 0 || ::PostMessageW(hwnd, msg, 0, 0) == FALSE) {
            std::lock_guard<std::mutex> lock(dirty_mutex_);
            notify_posted_ = false;
        }
    }
}

void FileWatcher::worker_main() {
    std::vector<std::unique_ptr<DirWatch>> active_watches;

    auto apply_pending_config = [&]() -> bool {
        while (true) {
            std::vector<WatchedFileEntry> snapshot;
            std::uint64_t gen = 0;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                snapshot = desired_files_;
                gen = config_generation_;
            }

            if (::WaitForSingleObject(stop_event_.get(), 0) == WAIT_OBJECT_0) {
                return false;
            }
            const FileWatcherStatus reconciled_status =
                reconcile_dir_watches(active_watches, snapshot);

            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                status_ = reconciled_status;
                applied_generation_ = gen;
                const bool up_to_date = (config_generation_ == gen);
                config_cv_.notify_all();
                if (up_to_date) {
                    return true;
                }
            }
        }
    };

    if (apply_pending_config()) {
        std::vector<HANDLE> wait_handles;
        std::vector<std::string> batch_dirty;
        std::wstring scratch_name;

        while (true) {
            wait_handles.clear();
            wait_handles.reserve(2 + active_watches.size());
            wait_handles.push_back(stop_event_.get());
            wait_handles.push_back(reconfig_event_.get());
            for (const auto& dw : active_watches) {
                wait_handles.push_back(dw->io_event.get());
            }

            const DWORD wait_res = ::WaitForMultipleObjects(
                static_cast<DWORD>(wait_handles.size()), wait_handles.data(), FALSE, INFINITE);

            if (wait_res == WAIT_OBJECT_0) {
                // Stop requested.
                break;
            }
            if (wait_res == WAIT_OBJECT_0 + 1) {
                // Watch list reconfigured.
                if (!apply_pending_config()) {
                    break;
                }
                continue;
            }
            if (wait_res >= WAIT_OBJECT_0 + 2 &&
                wait_res < WAIT_OBJECT_0 + wait_handles.size()) {
                const std::size_t idx = static_cast<std::size_t>(wait_res - (WAIT_OBJECT_0 + 2));
                auto& dw = active_watches[idx];

                DWORD bytes_transferred = 0;
                const BOOL ok = ::GetOverlappedResult(
                    dw->dir_handle.get(), &dw->overlapped, &bytes_transferred, FALSE);
                dw->io_pending = false;

                batch_dirty.clear();
                bool remove_watch = false;

                if (ok != FALSE) {
                    parse_notify_buffer(*dw, bytes_transferred, scratch_name, batch_dirty);
                    if (!dw->arm_read()) {
                        remove_watch = true;
                    }
                } else {
                    const DWORD err = ::GetLastError();
                    if (err == ERROR_OPERATION_ABORTED) {
                        remove_watch = true;
                    } else if (err == ERROR_NOTIFY_ENUM_DIR) {
                        collect_all_dir_keys(*dw, batch_dirty);
                        if (!dw->arm_read()) {
                            remove_watch = true;
                        }
                    } else {
                        // Directory became inaccessible or deleted; mark tracked keys dirty so UI probes.
                        collect_all_dir_keys(*dw, batch_dirty);
                        remove_watch = true;
                    }
                }

                if (remove_watch) {
                    active_watches.erase(active_watches.begin() +
                                         static_cast<std::ptrdiff_t>(idx));
                    std::lock_guard<std::mutex> lock(config_mutex_);
                    status_.active_dirs = active_watches.size();
                    ++status_.failed_dirs;
                }
                if (!batch_dirty.empty()) {
                    mark_dirty_and_notify(batch_dirty);
                }
                continue;
            }

            // Unexpected wait failure: exit cleanly rather than busy-spinning.
            break;
        }
    }

    active_watches.clear();
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        worker_running_ = false;
        status_ = FileWatcherStatus{};
    }
    config_cv_.notify_all();
}

}  // namespace pin_notes::platform
