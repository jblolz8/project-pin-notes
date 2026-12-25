#pragma once

#include "core/SessionPersistence.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::platform {

// Resolves %APPDATA%\PinNotes via SHGetKnownFolderPath(FOLDERID_RoamingAppData).
std::optional<std::wstring> resolve_appdata_root();

// Builds a sandboxed core::SessionIO rooted at appdata_root.
// Rejects empty paths, absolute/UNC/drive paths, and any '..' traversal segment.
// Automatically creates missing subdirectories on write and performs crash-safe atomic renames.
core::SessionIO make_session_io(std::wstring appdata_root);

enum class FileReadStatus {
    Ok,
    NotFound,
    TransientError,
    FatalError,
    InvalidPath,
};

struct FileReadResult {
    FileReadStatus status = FileReadStatus::FatalError;
    std::string bytes;
};

// Reads exact raw bytes of an absolute file path with Win32 failure classification.
FileReadResult read_file_bytes_detailed(std::wstring_view abs_path);

// Reads exact raw bytes of an absolute file path (preserving UTF-8 BOM and CRLF/LF verbatim).
// Returns std::nullopt if the file is absent or cannot be read.
std::optional<std::string> read_file_bytes(std::wstring_view abs_path);

// Crash-safe atomic write to abs_path: writes a unique temp file in the same directory,
// calls FlushFileBuffers, closes the handle, and replaces abs_path via MoveFileExW.
// Cleans up the temp file on any failure.
bool write_file_atomic(std::wstring_view abs_path, std::string_view bytes);

// Extracts the parent directory of an absolute Windows file path, preserving root slashes
// (including C:\, \\?\C:\, \\server\share\, and \\?\UNC\server\share\).
// Returns std::nullopt on empty, NUL-containing, relative, or trailing-separator paths.
std::optional<std::wstring> parent_directory_wide(std::wstring_view abs_path);

// Resolves the canonical final filesystem path via GetFinalPathNameByHandleW,
// strips \\?\UNC\ -> \\ and \\?\<drive>: -> <drive>: case-preservingly for display,
// and converts to UTF-8.
std::optional<std::string> resolve_final_path_utf8(std::wstring_view abs_path);

}  // namespace pin_notes::platform
