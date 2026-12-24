# Pin Notes — Architecture Overview

> **Related:** [Product Spec](../PRODUCT_SPEC.md) · [Glossary](../GLOSSARY.md) · [Roadmap](../ROADMAP.md) · [ADRs](../adr/) · [Pending Decisions](../PENDING_DECISIONS.md)

## 1. Guiding Principle: Strict Headless Core vs. Thin Win32 Shell

Pin Notes separates all application logic into a **platform-neutral C++20 headless core (`src/core/`)** with **zero Win32, Direct2D, or UI headers**, while keeping Windows-specific shell and rendering code in thin layers (`src/platform/`, `src/ui/`). Pure UI/OS state math (`WindowLayerController`, `LayoutModel`) also lives as headless C++ in `src/core/` so Stages 2–3 stay maximally unit-testable.

This enforces two guarantees:
1. **Single source of truth across windows:** Both the **Main Window** and every **Pop-Out Note Window** observe the same in-memory `NoteStore`, preventing duplicate or conflicting text buffers (see [ADR-0002](../adr/0002-headless-core-shared-notestore.md)).
2. **Sub-2-second headless TDD:** Every persistence, parsing, search, checkbox-toggling, file-sync, layer-transition, and layout hit-test rule can be exhaustively unit-tested by Foundry without launching GUI windows.

---

## 2. Planned Directory Layout

```text
project-pin-notes/
├── build.ps1                      # Primary MSYS2 UCRT64 g++ build & test entry point
├── CMakeLists.txt                 # Optional portable build definition (MSVC / MinGW; untested locally)
├── assets/
│   └── fonts/                     # Stage 3+: selected static IBM Plex Sans & Mono .ttf files + OFL.txt
├── third_party/
│   └── md4c/                      # Sole vendored C library: CommonMark + GFM parser (MIT)
├── src/
│   ├── core/                      # Platform-neutral C++20 (ZERO <windows.h>, 100% UTF-8)
│   │   ├── NoteStore.*            # Single source of truth for Temporary & Opened Notes + observers
│   │   ├── SessionPersistence.*   # Atomic UTF-8 .md temp notes + zero-dep UTF-8 INI session manifest
│   │   ├── MarkdownParser.*       # md4c wrapper -> render blocks, Chapters list, checkbox byte offsets
│   │   ├── SearchEngine.*         # Multi-token case-insensitive AND search + title/body ranking
│   │   ├── FileSyncPolicy.*       # Clean/Dirty/Missing external change & checkbox auto-write policy
│   │   ├── WindowLayerController.* # Pure Layer Mode transition logic over flat WindowLayerOps callbacks
│   │   └── LayoutModel.*          # Pure borderless chrome hit-testing (px) & 3-panel/2-panel geometry (DIPs)
│   ├── platform/                  # Thin Win32 OS integration (UTF-8 <-> UTF-16 boundary)
│   │   ├── SingleInstance.*       # Named mutex + IPC wakeup pushing existing Main Window forward
│   │   ├── WindowLayerManager.*   # Desktop-Pinned (SHELLDLL_DefView owner + HWND_BOTTOM), Normal, Always on Top
│   │   ├── TrayController.*       # Shell_NotifyIconW + Tray-Resident State context menu
│   │   ├── StartupRegistry.*      # HKCU\...\Run registration
│   │   ├── FileWatcher.*          # ReadDirectoryChangesW -> core::FileSyncPolicy
│   │   └── AppPaths.*             # %APPDATA%\PinNotes\ resolution & atomic file rename helpers
│   └── ui/                        # Borderless Win98 windows + Direct2D/DirectWrite + RICHEDIT50W
│       ├── Theme.*                # Data-driven Theme color tokens & Win98 bevel metrics (100% opaque)
│       ├── FontLoader.*           # Private runtime font loader for bundled IBM Plex static .ttf files
│       ├── BorderlessChrome.*     # WM_NCCALCSIZE, WM_NCHITTEST drag/resize, DPI scaling
│       ├── MarkdownRenderer.*     # Direct2D/DirectWrite View Mode renderer (.md & plain .txt) + checkbox/chapter hit-boxes
│       ├── NoteEditorHost.*       # RICHEDIT50W child control for Edit Mode (\r <-> CRLF/LF per ADR-0004)
│       ├── MainWindow.*           # 3-panel window (Left + Middle + .md-only collapsible Chapters Panel)
│       └── PopOutWindow.*         # Standalone note window (Middle + .md-only collapsible Chapters Panel)
└── tests/                         # Fast headless C++20 unit tests targeting src/core/
```

---

## 3. Key Data Flows

### 3.1 Multi-Window Note Synchronization
- `MainWindow` and each `PopOutWindow` (at most one per `NoteId`) hold only a `NoteId` plus **window-local UI state** (`LayerMode`, bounds, `ViewMode`/`EditMode`, scroll offset, `chapters_collapsed`).
- Any mutation (typing in **Edit Mode**, toggling a checkbox in **View Mode**, reloading from disk, renaming, promoting via `Save As...`, or deleting/closing) flows through `core::NoteStore`, which notifies all subscribed windows to re-render, update their editor buffer, or auto-close an orphaned **Pop-Out Note Window**.

### 3.2 Desktop-Pinned Layering (`Win+D` Survival)
- To stay behind normal windows, hide from the taskbar/`Alt+Tab`, **and** survive `Win+D` while remaining clickable and editable:
  1. `WindowLayerManager` locates the Windows desktop shell window owning `SHELLDLL_DefView` (`Progman` on Windows 11 24H2+, or the sibling `WorkerW` on earlier builds).
  2. In **Desktop-Pinned** mode, the window sets that desktop window as its **owner** (`GWLP_HWNDPARENT`—*not* `SetParent`, which breaks focus/DPI), applies `WS_EX_TOOLWINDOW`, and preserves `SWP_NOZORDER` moves while vetoing raise attempts via `SWP_NOZORDER | SWP_NOOWNERZORDER` inside `WM_WINDOWPOSCHANGING` (using live `ITaskbarList::DeleteTab`/`AddTab` + `WS_EX_TOOLWINDOW` without `SW_HIDE`).
  3. Switching from **Desktop-Pinned** to **Normal** or **Always on Top** clears the desktop owner, **clears `WS_EX_TOOLWINDOW`** (restoring normal taskbar and `Alt+Tab` presence), and applies `HWND_NOTOPMOST` or `HWND_TOPMOST` respectively.

### 3.3 External File Sync, Persistence & Checkbox Write-Back Mechanics
- **Persistence Boundary (see [ADR-0004](../adr/0004-zero-dep-persistence-and-line-endings.md)):** `core::SessionPersistence` stores each **Temporary Note** as an atomic UTF-8 `.md` file and serializes session state (Opened Note paths, Main Window open/tray state, Pop-Out Note Windows, bounds, Layer Modes, and collapsed states) into a zero-dependency UTF-8 key-value/INI manifest under `%APPDATA%\PinNotes\`.
- **File Watching & Sync:** `platform::FileWatcher` monitors parent directories of tracked **Opened Notes** and routes change/delete notifications onto the UI thread into `core::FileSyncPolicy`, which updates `NoteStore` (setting `external_change_pending = true` on **Dirty Notes**) according to the behavioral contract in [PRODUCT_SPEC.md §4.2–4.3](../PRODUCT_SPEC.md#42-opened-notes-md--txt--external-modification-policy).
- **Checkbox & Save Write-Back:** `MarkdownParser` tracks exact UTF-8 byte offsets of `[ ]` / `[x]` markers for surgical patching without rewriting surrounding bytes. All writes back to **Opened Notes** preserve original UTF-8 and `CRLF`/`LF` line endings and emit a short self-write suppression token into `FileSyncPolicy` so `FileWatcher` ignores Pin Notes' own writes.

---

## 4. C++20 & Win32 Safety Invariants (Enforced in Code Review & Foundry)

- **Zero Owning Raw `new` / `delete`:** Use value types, `std::unique_ptr`, and dedicated RAII wrappers for all Win32 handles (`HANDLE`, `HICON`, `HFONT`, `HMENU`) and Direct2D/DirectWrite COM interfaces (`Release()` on destruction).
- **Strict Encoding Boundary:** `src/core/` operates exclusively on UTF-8 (`std::string` / `std::string_view`). All UTF-8 ↔ UTF-16 (`WideCharToMultiByte` / `MultiByteToWideChar`) conversions occur strictly at the `src/platform/` and `src/ui/` boundary.
- **Zero Win32 Leakage into Core:** No file under `src/core/` or `tests/` may `#include <windows.h>`, Direct2D, or DirectWrite headers.
- **Bounds-Checked Byte Patching:** Checkbox offsets and text slicing must validate `[offset, offset + len)` against the active UTF-8 buffer size before patching.
- **Thread-Safe Watcher Dispatch:** `platform::FileWatcher` runs its blocking directory watch off the UI thread and marshals immutable file-event messages onto the main Win32 message loop (`PostMessageW`) so `NoteStore` is mutated strictly on a single thread.

---

## 5. Toolchain & Verification Strategy

- **Verified Local Baseline:** MSYS2 UCRT64 `g++ 15.2` (C++20) targeting `PinNotes.exe` on Windows x64 (`cmake` and MSVC `cl` are not installed locally; `.\build.ps1` is the sole locally runnable build/test entry point, while `CMakeLists.txt` is provided for external contributors and untested locally).
- **Compiler Warning Policy:** `-Wall -Wextra -Wpedantic` globally across all targets, plus `-Werror -Wshadow` enforced on `src/core/` and `tests/` (with AddressSanitizer/UBSan enabled for tests if supported by the local UCRT64 toolchain).
- **Scoped Test Command (Planned for Stage 1+):** `.\build.ps1 -Test` (compiles and runs the headless `tests/` binary in `<2s` for Foundry loops).
- **OS/Visual & Footprint Smoke Checks (Stages 2–4):** Automated offscreen Direct2D render verification plus Release-build Private Working Set RAM and cold-start timing measurement against the ~5–15 MB target.
