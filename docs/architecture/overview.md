# Pin Notes — Architecture Overview

> **Related:** [Product Spec](../PRODUCT_SPEC.md) · [Glossary](../GLOSSARY.md) · [Roadmap](../ROADMAP.md) · [ADRs](../adr/) · [Pending Decisions](../PENDING_DECISIONS.md)

## 1. Guiding Principle: Strict Headless Core vs. Thin Win32 Shell

Pin Notes separates all application logic into a **platform-neutral C++20 headless core (`src/core/`)** with **zero Win32, Direct2D, or UI headers**, while keeping Windows-specific shell and rendering code in thin layers (`src/platform/`, `src/ui/`). Pure UI/OS state math (`WindowLayerController`, `LayoutModel`) also lives as headless C++ in `src/core/` so UI/OS logic stays maximally unit-testable.

This enforces two guarantees:
1. **Single source of truth across windows:** Both the **Main Window** and every **Pop-Out Note Window** observe the same in-memory `NoteStore`, preventing duplicate or conflicting text buffers (see [ADR-0002](../adr/0002-headless-core-shared-notestore.md)).
2. **Sub-2-second headless TDD:** Every persistence, parsing, search, checkbox-toggling, file-sync, layer-transition, and layout hit-test rule can be exhaustively unit-tested by Foundry without launching GUI windows.

---

## 2. Directory Layout

```text
project-pin-notes/
├── build.ps1                       # Primary MSYS2 UCRT64 g++ build, test, Release & packaging entry point
├── assets/
│   ├── fonts/                      # Bundled static IBM Plex Sans & Mono .ttf files + OFL.txt
│   └── icons/pin_notes.ico         # Embedded Concept D app icon (title bar, taskbar, System Tray)
├── third_party/
│   └── md4c/                       # Sole vendored C library: CommonMark + GFM parser (MIT)
├── src/
│   ├── main.cpp                    # wWinMain entry point (STA COM, SingleInstance, AppCoordinator::run)
│   ├── app.rc / resource.h / pin_notes.manifest  # Embedded icon & Per-Monitor V2 DPI manifest
│   ├── core/                       # Platform-neutral C++20 (ZERO <windows.h>, 100% UTF-8)
│   │   ├── NoteTypes.hpp           # Canonical note, lock mode, window state & session value types
│   │   ├── NoteStore.*             # Single source of truth for Temporary & Opened Notes + observers
│   │   ├── SessionPersistence.*    # Atomic UTF-8 .md temp notes + zero-dep UTF-8 INI session manifest
│   │   ├── MarkdownParser.*        # md4c wrapper -> render blocks, Chapters list, checkbox byte offsets
│   │   ├── SearchEngine.*          # Multi-token case-insensitive AND search + title/Display Name/body ranking
│   │   ├── FileSyncPolicy.*        # Clean/Dirty/Missing external change & checkbox auto-write policy
│   │   ├── TextUtils.*             # UTF-8 validation, BOM/CRLF helpers, path canonicalization, safe URL allowlist
│   │   ├── WindowLayerController.* # Pure Layer Mode transition logic over flat WindowLayerOps callbacks
│   │   └── LayoutModel.*           # Pure borderless chrome hit-testing (px) & 3-panel/2-panel geometry (DIPs)
│   ├── platform/                   # Thin Win32 OS integration (UTF-8 <-> UTF-16 boundary)
│   │   ├── Win32Handles.hpp        # Strict RAII handle & COM smart wrappers (zero raw owning new/delete)
│   │   ├── Utf8Win32.*             # Strict UTF-8 <-> UTF-16 Win32 conversion helpers
│   │   ├── AppPaths.*              # %APPDATA%\PinNotes\ resolution & atomic file rename helpers
│   │   ├── Clipboard.*             # RAII Win32 CF_UNICODETEXT clipboard helper (injectable ClipboardOps)
│   │   ├── ShellLaunch.*           # Safe hyperlink launch (core::is_safe_hyperlink_url -> ShellExecuteW)
│   │   ├── SingleInstance.*        # Named mutex + IPC wakeup pushing existing Main Window forward
│   │   ├── WindowLayerManager.*    # Desktop-Pinned (SHELLDLL_DefView owner + HWND_BOTTOM), Normal, Always on Top
│   │   ├── TrayController.*        # Shell_NotifyIconW + Tray-Resident State context menu & radio submenus
│   │   ├── StartupRegistry.*       # HKCU\...\Run registration
│   │   └── FileWatcher.*           # ReadDirectoryChangesW (62-dir cap) -> core::FileSyncPolicy
│   └── ui/                         # Borderless Win98 windows + Direct2D/DirectWrite + RICHEDIT50W
│       ├── Theme.*                 # Data-driven Theme/ThemePalette tokens & Win98 chrome/splitter helpers
│       ├── FontLoader.*            # Private runtime font loader & live viewer font-size owner (ADR-0005)
│       ├── BorderlessChrome.*      # WM_NCCALCSIZE, WM_NCHITTEST drag/resize, DPI & normal-bounds capture
│       ├── ClassicWindowSurface.*  # Shared flat non-virtual GDI/DIB/D2D/titlebar/watcher-banner value member
│       ├── ClassicInfoTip.*        # Win98 InfoTip hover tooltip window
│       ├── SearchBar.*             # Subclassed keyword Search Bar with shortcuts & inline clear button
│       ├── NoteListDrag.hpp        # Pure uniform-grid click-and-drag note reorder math
│       ├── MarkdownRenderer.*      # Direct2D/DirectWrite View Mode renderer (.md & .txt) + hit-testing
│       ├── NoteEditorHost.*        # RICHEDIT50W child control for Edit Mode (\r <-> CRLF/LF per ADR-0004)
│       ├── NotePaneView.*          # Shared Middle Panel + .md-only Chapters Panel controller
│       ├── NoteDialogActions.*     # Native Win32 file/confirmation/rename dialog helpers
│       ├── AppCoordinator.*        # Session lifecycle, file sync, debounced temp saves & Pop-Out ownership
│       ├── MainWindow.*            # 3-panel window (Left + Middle + .md-only collapsible Chapters Panel)
│       └── PopOutWindow.*          # Standalone note window (Middle + .md-only collapsible Chapters Panel)
├── tests/                          # Fast (<2s) headless C++20 unit tests targeting src/core/
└── tests_platform/                 # Hidden-HWND Win32, Direct2D, DirectWrite & RichEdit integration tests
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
  4. **Explorer Restart (`TaskbarCreated`) Recovery:** When `explorer.exe` restarts, `MainWindow` and every `PopOutWindow` invoke `layer_manager_.on_explorer_restarted()` to re-attach Desktop-Pinned ownership, and `MainWindow` invokes `tray_controller().on_taskbar_created()` to restore the System Tray icon.

### 3.3 External File Sync, Persistence, Defensive Safety & Checkbox Write-Back
- **Persistence & Bounds Boundary (see [ADR-0004](../adr/0004-zero-dep-persistence-and-line-endings.md)):** `core::SessionPersistence` stores each **Temporary Note** as an atomic UTF-8 `.md` file and serializes session state into `session.ini` under `%APPDATA%\PinNotes\`. Pure UI/layout changes call `AppCoordinator::save_manifest_only()`, which delegates to full `save_session_manifest()` whenever `pending_manifest_backup_ || full_temp_flush_needed_` is true and flushes `pending_temp_saves_` first. `BorderlessChrome::capture_normal_window_bounds` converts `GetWindowPlacement`'s workspace coordinates (`rcNormalPosition`) back to screen coordinates by adding `mi.rcWork - mi.rcMonitor` for non-`WS_EX_TOOLWINDOW` windows so top/left taskbars never drift across relaunches.
- **Defensive Safety Symbol Map** (full behavioral contracts in [PRODUCT_SPEC.md §3.3, §4.1–4.2](../PRODUCT_SPEC.md#33-run-on-startup--last-session-restore)):
  1. `kSessionManifestBackupRelPath` (`session.ini.bak`) + `pending_manifest_backup_` in `AppCoordinator`: preserves corrupt/unsupported manifests and pre-existing `temp/*.md` until the first subsequent save.
  2. `pending_temp_saves_` + `kTempAutoSaveTimerId` (`400ms`, `2000ms` `kTempAutoSaveRetryMs` retry) in `MainWindow` / `AppCoordinator`: flushes on deactivate, close-to-tray, quit, and `WM_ENDSESSION`.
  3. `kMaxWatchedDirs` (`62`) in `platform::FileWatcher` + `format_watcher_warning` in `ClassicWindowSurface`: surfaces over-cap and watcher-offline banners across `MainWindow` and `PopOutWindow`.
  4. `StartupRegistry` + `AppCoordinator` policy-blocked Startup modal: reports `HKCU\...\Run` write failures explicitly.
- **File Watching & Sync:** `platform::FileWatcher` monitors parent directories of tracked **Opened Notes** and routes change/delete notifications onto the UI thread into `core::FileSyncPolicy`, which updates `NoteStore` (setting `external_change_pending = true` on **Dirty Notes**) according to [PRODUCT_SPEC.md §4.2–4.3](../PRODUCT_SPEC.md#42-opened-notes-md--txt--external-modification-policy).
- **Checkbox & Save Write-Back:** `MarkdownParser` tracks exact UTF-8 byte offsets of `[ ]` / `[x]` markers for surgical patching without rewriting surrounding bytes. All writes back to **Opened Notes** preserve original UTF-8 and `CRLF`/`LF` line endings and emit a short self-write suppression token into `FileSyncPolicy` so `FileWatcher` ignores Pin Notes' own writes.
- **Theme Presets & Live Viewer Font-Size Ownership (see [ADR-0005](../adr/0005-theme-presets-and-viewer-font-precedence.md)):** `ui::Theme` / `ui::ThemePalette` remain immutable preset token structs for post-v1.0 Custom Themes, while `ui::FontLoader::base_body_font_dip_` owns live viewer zoom (`12px`–`20px`) across View Mode and Edit Mode.

---

## 4. C++20 & Win32 Safety Invariants (Enforced in Code Review & Foundry)

- **Zero Owning Raw `new` / `delete`:** Use value types, `std::unique_ptr`, and dedicated RAII wrappers for all Win32 handles (`HANDLE`, `HICON`, `HFONT`, `HMENU`) and Direct2D/DirectWrite COM interfaces (`Release()` on destruction).
- **Strict Encoding Boundary:** `src/core/` operates exclusively on UTF-8 (`std::string` / `std::string_view`). All UTF-8 ↔ UTF-16 (`WideCharToMultiByte` / `MultiByteToWideChar`) conversions occur strictly at the `src/platform/` and `src/ui/` boundary.
- **Zero Win32 Leakage into Core:** `build.ps1` enforces header hygiene banning `windows`, `d2d1`, `dwrite`, `d3d11`, `filesystem`, `richedit`, `commctrl`, `shellapi`, and `shlobj` includes anywhere under `src/core/` or `tests/`.
- **Strict Hyperlink Launch Boundary:** `core::is_safe_hyperlink_url` (in `src/core/TextUtils.*`) validates all clicked links against the `http://`/`https://`/`mailto:` allowlist (`<= 32767` bytes, valid UTF-8, no outer spaces or ASCII control chars, no leading `/` or `\` or spaces on `http(s)://`) before `platform::open_hyperlink` (`src/platform/ShellLaunch.*`) ever invokes `ShellExecuteW`.
- **GDI Surface & Font Guards:** `ClassicWindowSurface` preserves live GDI handles when allocations fail, returns `[[nodiscard]] GdiFontUpdate` (must be bound to a named local across `WM_SETFONT` so `retired_font_ui` outlives the handoff), and caps DIB back-buffers at `kMaxBackBufferDimPx = 16384` px. `FontLoader::create_gdi_font` targets OpenType **Name ID 1** Win32 family names (`"IBM Plex Mono Medium"`, `"IBM Plex Sans Medium"`, `"IBM Plex Sans"`) and caps height at `kMaxGdiFontPx = 1024` px against `msftedit.dll` overflow.
- **Bounds-Checked Byte Patching:** Checkbox offsets and text slicing must validate `[offset, offset + len)` against the active UTF-8 buffer size before patching.
- **Thread-Safe Watcher Dispatch:** `platform::FileWatcher` runs its blocking directory watch off the UI thread and marshals immutable file-event messages onto the main Win32 message loop (`PostMessageW`) so `NoteStore` is mutated strictly on a single thread.

---

## 5. Toolchain, Verification & Release Baseline

- **Verified Local Toolchain:** MSYS2 UCRT64 `g++ 15.2` (C++20) + `windres` targeting `PinNotes.exe` on Windows x64 via `.\build.ps1` (sole supported build, test, and packaging entry point).
- **Compiler Warning & Release Policy:** `-Wall -Wextra -Wpedantic` globally across all targets, plus `-Werror -Wshadow` and automated header-hygiene checks enforced on `src/core/` and `tests/`. C++ exceptions remain enabled (`MarkdownParser.cpp`, `Clipboard.cpp`, and `ShellLaunch.cpp` rely on `try/catch`). Release builds (`.\build.ps1 -BuildApp -Release`) compile into isolated `build/obj_release/` with `-O2 -DNDEBUG -ffunction-sections -fdata-sections -fno-rtti`, link with `-s -Wl,--gc-sections`, and track a `build/.pin_notes_flavor` marker so switching Default ↔ `-Release` always forces relinking.
- **Verification Gates:**
  - `.\build.ps1 -Test` — headless C++20 core suite (`src/core/`, `<2s`).
  - `.\build.ps1 -TestPlatform` — hidden-HWND Win32, Direct2D, DirectWrite, RichEdit, and exact last-session restore suite.
  - `.\build.ps1 -BuildApp` / `-BuildApp -Release` / `-Package` — default debug-friendly binary, stripped Release binary, and portable `build\release\PinNotes-v1.0-win-x64.zip`.
- **Measured v1.0 Release Footprint & Performance Baseline (Windows x64, bundled IBM Plex fonts loaded, isolated sandbox):**
  - Binary size: `1,684.4 KB` (unstripped) → **`695.5 KB`** (stripped Release, `-58.7%`); complete portable ZIP **`851.9 KB`**.
  - Startup (warm median): `init_graphics` `~97 ms`, window-ready `~521 ms`, first paint `~542 ms`.
  - Steady-state Private Working Set RAM: **`~15.3 MB`** (View Mode and View + `RICHEDIT50W`).
  - Large document (`51.3 KB` Markdown, 575 blocks, 83 headings, 164 checkboxes): parse **`~0.85 ms`**, full DirectWrite layout **`~55.7 ms`**, Direct2D viewport render **`~7.8 ms`**, 50-note multi-token search **`~0.03 ms`**.
