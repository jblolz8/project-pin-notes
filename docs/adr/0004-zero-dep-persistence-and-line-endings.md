# Zero-Dependency Session Persistence & Original Line-Ending Preservation

**Status:** accepted

`core::SessionPersistence` will store each **Temporary Note** as a raw UTF-8 `.md` file alongside a zero-dependency UTF-8 key-value/INI session manifest under `%APPDATA%\PinNotes\`—keeping `md4c` as the project's sole vendored third-party library—and all write-backs to **Opened Notes** (`Edit Mode` saves and **View Mode** checkbox patches) must preserve each file's original UTF-8 encoding and line endings (`CRLF` vs. `LF`).

## Considered Options

- **Vendored JSON Library (`yyjson` / `nlohmann/json`):** Adds extra build/compile overhead or third-party maintenance for a small, flat session manifest.
- **Normalizing Line Endings to `\n` or `\r\n`:** Causes noisy `git diff` churn in external user `.md`/`.txt` files edited alongside VS Code or Notepad++.

## Consequences

- The session manifest format must stay simple, versioned (`format_version=1`), and strictly escaped for Windows file paths and titles, with round-trip corruption tests in Stage 1.
- `NoteEditorHost` (`RICHEDIT50W`, which internally uses `\r` line breaks) must translate back to the note's original `CRLF`/`LF` style before marking dirty comparisons or saving to disk.
- New, 0-byte, and single-line files default to Windows `CRLF` when newlines are introduced; existing mixed line endings remain untouched on surgical checkbox patches; any leading UTF-8 BOM is preserved verbatim on write-back; invalid non-UTF-8 files are rejected cleanly on open with a clear error rather than silently corrupting user bytes.
