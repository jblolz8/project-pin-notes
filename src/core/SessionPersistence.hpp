#pragma once

#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::core {

inline constexpr std::uint32_t kSessionFormatVersion = 1;
inline constexpr std::string_view kSessionManifestRelPath = "session.ini";

// 3-callback value struct for platform-neutral persistence under %APPDATA%\PinNotes\.
struct SessionIO {
    std::function<std::optional<std::string>(std::string_view rel_path)> read_bytes;
    std::function<bool(std::string_view rel_path, std::string_view bytes)> write_atomic;
    std::function<bool(std::string_view rel_path)> remove;
};

enum class ManifestStatus {
    Ok,
    InvalidUtf8,
    InvalidManifest,
    UnsupportedVersion,
};

struct ManifestParseResult {
    ManifestStatus status = ManifestStatus::InvalidManifest;
    SessionSnapshot snapshot{};
    std::vector<std::string> warnings;
};

enum class SessionLoadStatus {
    Ok,
    NotFound,
    UnsupportedVersion,
    Corrupt,
    IoError,
};

struct SessionLoadResult {
    SessionLoadStatus status = SessionLoadStatus::IoError;
    SessionSnapshot snapshot{};
    std::vector<std::string> warnings;
};

enum class SessionSaveError {
    None,
    MissingCallback,
    InvalidArgument,
    InvalidUtf8,
    UnsupportedVersion,
    IoFailed,
};

struct SessionSaveResult {
    bool ok = false;
    SessionSaveError code = SessionSaveError::None;
    std::string error;
};

// Returns "temp/<id>.md" for valid non-zero IDs, or "" for kInvalidNoteId.
std::string temp_note_rel_path(NoteId id);

// Serializes SessionSnapshot into the flat UTF-8 format_version=1 key=value manifest.
std::string serialize_manifest(const SessionSnapshot& snapshot);

// Parses a UTF-8 session manifest (CRLF/LF, optional UTF-8 BOM) with partial-line corruption resilience.
// Populates metadata-only temp_notes entries (body stays empty until hydrated from temp/<id>.md by load_session).
ManifestParseResult parse_manifest(std::string_view raw_utf8_bytes);

// Atomically writes a single Temporary Note to "temp/<id>.md", preserving BOM and line endings verbatim.
SessionSaveResult save_temp_note(const SessionIO& io, const NoteRecord& note);

// Removes "temp/<id>.md" for a valid non-zero NoteId.
SessionSaveResult delete_temp_note_file(const SessionIO& io, NoteId id);

// Crash-safe full save: validates upfront, writes all "temp/<id>.md" before writing "session.ini".
// Never writes "session.ini" if any temp note write fails.
SessionSaveResult save_session(const SessionIO& io, const SessionSnapshot& snapshot);

// Resilient session load: reads "session.ini" and each "temp/<id>.md".
// Missing or invalid-UTF-8 temp note files are skipped with diagnostic warnings without aborting
// recovery of remaining valid notes; bound pop-outs and active_note_id are pruned accordingly.
SessionLoadResult load_session(const SessionIO& io);

}  // namespace pin_notes::core
