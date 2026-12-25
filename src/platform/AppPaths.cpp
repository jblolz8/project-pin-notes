#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace pin_notes::platform {

namespace {

bool has_embedded_nul(std::wstring_view text) noexcept {
    return text.find(L'\0') != std::wstring_view::npos;
}

bool has_embedded_nul(std::string_view text) noexcept {
    return text.find('\0') != std::string_view::npos;
}

bool is_ascii_alpha(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

wchar_t ascii_tolower(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

std::wstring normalize_separators(std::wstring_view path) {
    std::wstring out(path);
    for (wchar_t& c : out) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    return out;
}

// Strict sandboxed relative path join under root:
// rejects empty, embedded NUL, leading '/' or '\', ':' (drive/ADS), empty segments, '.', and '..'.
std::optional<std::wstring> resolve_sandboxed_path(const std::wstring& root,
                                                   std::string_view rel_path) {
    if (root.empty() || has_embedded_nul(root) || rel_path.empty() || has_embedded_nul(rel_path)) {
        return std::nullopt;
    }
    if (rel_path.front() == '/' || rel_path.front() == '\\') {
        return std::nullopt;
    }
    if (rel_path.find(':') != std::string_view::npos) {
        return std::nullopt;
    }

    const std::optional<std::wstring> rel_wide = utf8_to_wide(rel_path);
    if (!rel_wide.has_value() || rel_wide->empty()) {
        return std::nullopt;
    }

    std::wstring sanitized_rel;
    sanitized_rel.reserve(rel_wide->size());

    std::size_t pos = 0;
    const std::wstring_view rv(*rel_wide);
    while (pos <= rv.size()) {
        const std::size_t sep = rv.find_first_of(L"\\/", pos);
        const std::size_t end = (sep == std::wstring_view::npos) ? rv.size() : sep;
        const std::wstring_view seg = rv.substr(pos, end - pos);
        if (seg.empty() || seg == L"." || seg == L"..") {
            return std::nullopt;
        }
        if (!sanitized_rel.empty()) {
            sanitized_rel.push_back(L'\\');
        }
        sanitized_rel.append(seg);
        if (sep == std::wstring_view::npos) {
            break;
        }
        pos = sep + 1;
    }

    std::wstring full = normalize_separators(root);
    while (full.size() > 3 && full.back() == L'\\') {
        full.pop_back();
    }
    if (!full.empty() && full.back() != L'\\') {
        full.push_back(L'\\');
    }
    full.append(sanitized_rel);
    return full;
}

std::size_t find_root_prefix_end(const std::wstring& path) noexcept {
    if (path.size() >= 8 && path.compare(0, 4, L"\\\\?\\") == 0 &&
        ascii_tolower(path[4]) == L'u' && ascii_tolower(path[5]) == L'n' &&
        ascii_tolower(path[6]) == L'c' && path[7] == L'\\') {
        const std::size_t srv_end = path.find(L'\\', 8);
        if (srv_end == std::wstring::npos) {
            return path.size();
        }
        const std::size_t share_end = path.find(L'\\', srv_end + 1);
        return (share_end == std::wstring::npos) ? path.size() : (share_end + 1);
    }
    if (path.size() >= 6 && path.compare(0, 4, L"\\\\?\\") == 0 &&
        is_ascii_alpha(path[4]) && path[5] == L':') {
        return (path.size() >= 7 && path[6] == L'\\') ? 7 : 6;
    }
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
        const std::size_t srv_end = path.find(L'\\', 2);
        if (srv_end == std::wstring::npos) {
            return path.size();
        }
        const std::size_t share_end = path.find(L'\\', srv_end + 1);
        return (share_end == std::wstring::npos) ? path.size() : (share_end + 1);
    }
    if (path.size() >= 2 && is_ascii_alpha(path[0]) && path[1] == L':') {
        return (path.size() >= 3 && path[2] == L'\\') ? 3 : 2;
    }
    return (!path.empty() && path[0] == L'\\') ? 1 : 0;
}

bool ensure_directory_exists(const std::wstring& dir_path) {
    if (dir_path.empty()) {
        return false;
    }
    const DWORD existing = ::GetFileAttributesW(dir_path.c_str());
    if (existing != INVALID_FILE_ATTRIBUTES) {
        return (existing & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    const std::size_t root_end = find_root_prefix_end(dir_path);
    std::size_t pos = root_end;
    while (pos < dir_path.size()) {
        const std::size_t sep = dir_path.find(L'\\', pos);
        const std::size_t end = (sep == std::wstring::npos) ? dir_path.size() : sep;
        if (end > root_end) {
            const std::wstring prefix = dir_path.substr(0, end);
            if (::CreateDirectoryW(prefix.c_str(), nullptr) == FALSE) {
                const DWORD err = ::GetLastError();
                if (err == ERROR_ALREADY_EXISTS) {
                    const DWORD attrs = ::GetFileAttributesW(prefix.c_str());
                    if (attrs == INVALID_FILE_ATTRIBUTES ||
                        (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        return false;
                    }
                } else {
                    return false;
                }
            }
        }
        if (sep == std::wstring::npos) {
            break;
        }
        pos = sep + 1;
    }
    return true;
}

bool ensure_parent_directories(const std::wstring& file_path) {
    const std::size_t sep = file_path.find_last_of(L'\\');
    if (sep == std::wstring::npos || sep == 0) {
        return true;
    }
    return ensure_directory_exists(file_path.substr(0, sep));
}

class ScopedTempFileCleanup {
public:
    explicit ScopedTempFileCleanup(std::wstring path) noexcept : path_(std::move(path)) {}

    ~ScopedTempFileCleanup() noexcept {
        if (!committed_ && !path_.empty()) {
            ::DeleteFileW(path_.c_str());
        }
    }

    ScopedTempFileCleanup(const ScopedTempFileCleanup&) = delete;
    ScopedTempFileCleanup& operator=(const ScopedTempFileCleanup&) = delete;

    void commit() noexcept {
        committed_ = true;
    }

private:
    std::wstring path_;
    bool committed_ = false;
};

}  // namespace

std::optional<std::wstring> parent_directory_wide(std::wstring_view abs_path) {
    if (abs_path.empty() || has_embedded_nul(abs_path)) {
        return std::nullopt;
    }
    std::wstring norm = normalize_separators(abs_path);
    if (norm.back() == L'\\') {
        return std::nullopt;
    }

    // Strictly require an absolute Windows file path with a complete root ending in '\'
    // and at least one filename character after the root:
    //   - <drive>:\<rest>
    //   - \\?\<drive>:\<rest>
    //   - \\<server>\<share>\<rest>
    //   - \\?\UNC\<server>\<share>\<rest>
    std::size_t root_end = 0;
    if (norm.size() >= 8 && norm.compare(0, 4, L"\\\\?\\") == 0 &&
        ascii_tolower(norm[4]) == L'u' && ascii_tolower(norm[5]) == L'n' &&
        ascii_tolower(norm[6]) == L'c' && norm[7] == L'\\') {
        const std::size_t srv_end = norm.find(L'\\', 8);
        if (srv_end == std::wstring::npos || srv_end == 8) {
            return std::nullopt;
        }
        const std::size_t share_end = norm.find(L'\\', srv_end + 1);
        if (share_end == std::wstring::npos || share_end == srv_end + 1) {
            return std::nullopt;
        }
        root_end = share_end + 1;
    } else if (norm.size() >= 7 && norm.compare(0, 4, L"\\\\?\\") == 0 &&
               is_ascii_alpha(norm[4]) && norm[5] == L':' && norm[6] == L'\\') {
        root_end = 7;
    } else if (norm.size() >= 2 && norm[0] == L'\\' && norm[1] == L'\\') {
        if (norm.size() >= 4 && norm[2] == L'?' && norm[3] == L'\\') {
            return std::nullopt;
        }
        const std::size_t srv_end = norm.find(L'\\', 2);
        if (srv_end == std::wstring::npos || srv_end == 2) {
            return std::nullopt;
        }
        const std::size_t share_end = norm.find(L'\\', srv_end + 1);
        if (share_end == std::wstring::npos || share_end == srv_end + 1) {
            return std::nullopt;
        }
        root_end = share_end + 1;
    } else if (norm.size() >= 3 && is_ascii_alpha(norm[0]) && norm[1] == L':' &&
               norm[2] == L'\\') {
        root_end = 3;
    } else {
        return std::nullopt;
    }

    if (root_end >= norm.size()) {
        return std::nullopt;
    }

    const std::size_t sep = norm.find_last_of(L'\\');
    if (sep == std::wstring::npos || sep + 1 >= norm.size()) {
        return std::nullopt;
    }
    if (sep < root_end) {
        return norm.substr(0, root_end);
    }
    return norm.substr(0, sep);
}

std::optional<std::wstring> resolve_appdata_root() {
    UniqueCoTaskMem<wchar_t> roaming{};
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, roaming.put());
    if (FAILED(hr) || !roaming || roaming.get()[0] == L'\0') {
        return std::nullopt;
    }

    std::wstring root(roaming.get());
    while (root.size() > 3 && (root.back() == L'\\' || root.back() == L'/')) {
        root.pop_back();
    }
    if (!root.empty() && root.back() != L'\\') {
        root.push_back(L'\\');
    }
    root.append(L"PinNotes");
    return root;
}

core::SessionIO make_session_io(std::wstring appdata_root) {
    core::SessionIO io{};
    io.read_bytes = [appdata_root](std::string_view rel_path) -> std::optional<std::string> {
        const auto full = resolve_sandboxed_path(appdata_root, rel_path);
        if (!full.has_value()) {
            return std::nullopt;
        }
        return read_file_bytes(*full);
    };

    io.write_atomic = [appdata_root](std::string_view rel_path, std::string_view bytes) -> bool {
        const auto full = resolve_sandboxed_path(appdata_root, rel_path);
        if (!full.has_value()) {
            return false;
        }
        if (!ensure_parent_directories(*full)) {
            return false;
        }
        return write_file_atomic(*full, bytes);
    };

    io.remove = [appdata_root](std::string_view rel_path) -> bool {
        const auto full = resolve_sandboxed_path(appdata_root, rel_path);
        if (!full.has_value()) {
            return false;
        }
        return ::DeleteFileW(full->c_str()) != FALSE;
    };

    return io;
}

FileReadResult read_file_bytes_detailed(std::wstring_view abs_path) {
    FileReadResult result{};
    if (abs_path.empty() || has_embedded_nul(abs_path)) {
        result.status = FileReadStatus::InvalidPath;
        return result;
    }

    auto classify_err = [](DWORD err) noexcept -> FileReadStatus {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return FileReadStatus::NotFound;
        }
        if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION ||
            err == ERROR_ACCESS_DENIED) {
            return FileReadStatus::TransientError;
        }
        return FileReadStatus::FatalError;
    };

    const std::wstring path(abs_path);
    UniqueHandle file(::CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        result.status = classify_err(::GetLastError());
        return result;
    }

    LARGE_INTEGER file_size{};
    if (::GetFileSizeEx(file.get(), &file_size) == FALSE || file_size.QuadPart < 0) {
        result.status = FileReadStatus::FatalError;
        return result;
    }

    if (static_cast<std::uint64_t>(file_size.QuadPart) <=
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        result.bytes.reserve(static_cast<std::size_t>(file_size.QuadPart));
    }

    constexpr DWORD kChunkSize = 65536;
    char chunk[kChunkSize];
    while (true) {
        DWORD read_bytes_count = 0;
        if (::ReadFile(file.get(), chunk, kChunkSize, &read_bytes_count, nullptr) == FALSE) {
            result.bytes.clear();
            result.status = classify_err(::GetLastError());
            return result;
        }
        if (read_bytes_count == 0) {
            break;
        }
        result.bytes.append(chunk, read_bytes_count);
    }

    result.status = FileReadStatus::Ok;
    return result;
}

std::optional<std::string> read_file_bytes(std::wstring_view abs_path) {
    FileReadResult res = read_file_bytes_detailed(abs_path);
    if (res.status != FileReadStatus::Ok) {
        return std::nullopt;
    }
    return std::move(res.bytes);
}

bool write_file_atomic(std::wstring_view abs_path, std::string_view bytes) {
    if (abs_path.empty() || has_embedded_nul(abs_path)) {
        return false;
    }

    const std::wstring target = normalize_separators(abs_path);
    if (target.empty() || target.back() == L'\\') {
        return false;
    }

    static std::atomic<std::uint64_t> temp_counter{1};
    const DWORD pid = ::GetCurrentProcessId();

    std::wstring tmp_path;
    UniqueHandle file{};
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::uint64_t seq = temp_counter.fetch_add(1, std::memory_order_relaxed);
        tmp_path = target + L".pnp" + std::to_wstring(pid) + L"_" + std::to_wstring(seq) + L".tmp";
        file.reset(::CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file) {
            break;
        }
        if (::GetLastError() != ERROR_FILE_EXISTS) {
            return false;
        }
    }
    if (!file) {
        return false;
    }

    ScopedTempFileCleanup cleanup(tmp_path);

    std::size_t offset = 0;
    constexpr std::size_t kMaxWriteChunk = 16u * 1024u * 1024u;
    while (offset < bytes.size()) {
        const DWORD chunk_len =
            static_cast<DWORD>(std::min(bytes.size() - offset, kMaxWriteChunk));
        DWORD written = 0;
        if (::WriteFile(file.get(), bytes.data() + offset, chunk_len, &written, nullptr) == FALSE ||
            written == 0) {
            file.reset();
            return false;
        }
        offset += written;
    }

    if (::FlushFileBuffers(file.get()) == FALSE) {
        file.reset();
        return false;
    }

    file.reset();

    if (::MoveFileExW(tmp_path.c_str(), target.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        return false;
    }

    cleanup.commit();
    return true;
}

std::optional<std::string> resolve_final_path_utf8(std::wstring_view abs_path) {
    if (abs_path.empty() || has_embedded_nul(abs_path)) {
        return std::nullopt;
    }

    const std::wstring path(abs_path);
    UniqueHandle handle(::CreateFileW(
        path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle) {
        return std::nullopt;
    }

    DWORD required = ::GetFinalPathNameByHandleW(
        handle.get(), nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (required == 0) {
        return std::nullopt;
    }

    std::wstring buf(required, L'\0');
    DWORD written = ::GetFinalPathNameByHandleW(
        handle.get(), buf.data(), required, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (written == 0) {
        return std::nullopt;
    }
    if (written >= buf.size()) {
        buf.resize(written + 1, L'\0');
        written = ::GetFinalPathNameByHandleW(
            handle.get(), buf.data(), static_cast<DWORD>(buf.size()),
            FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (written == 0 || written >= buf.size()) {
            return std::nullopt;
        }
    }
    buf.resize(written);

    // Strip Win32 extended-length prefix case-preservingly for user-facing display paths:
    // "\\?\UNC\Server\Share\..." -> "\\Server\Share\..."
    // "\\?\C:\Dir\Note.md"       -> "C:\Dir\Note.md"
    if (buf.size() >= 8 && buf.compare(0, 4, L"\\\\?\\") == 0 &&
        ascii_tolower(buf[4]) == L'u' && ascii_tolower(buf[5]) == L'n' &&
        ascii_tolower(buf[6]) == L'c' && buf[7] == L'\\') {
        buf.erase(2, 6);
    } else if (buf.size() >= 6 && buf.compare(0, 4, L"\\\\?\\") == 0 &&
               is_ascii_alpha(buf[4]) && buf[5] == L':') {
        buf.erase(0, 4);
    }

    return wide_to_utf8(buf);
}

}  // namespace pin_notes::platform
