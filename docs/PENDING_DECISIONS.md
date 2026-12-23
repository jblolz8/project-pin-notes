# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-020

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-011` `[FEEL/UX]` — Stage 2 Live Shell Manual Playtest (`Win+D`, Stardock Fences `RC-1b`, Resize Feel, Tray & DPI)**
  - **Area / Seam:** `src/main.cpp`, `src/platform/WindowLayerManager.cpp`, `src/platform/TrayController.cpp`, `src/ui/BorderlessChrome.cpp`
  - **What's Ready:** `RC-1a` (`SWP_NOZORDER` preservation + raise veto + `SWP_NOOWNERZORDER`), `RC-2` (`WVR_REDRAW` + synchronous `WM_SIZE` paint + `WM_DPICHANGED` ordering), `RC-3` (authentic Win98 `#D4D0C8` frame/gutter/gradients + Concept D `pin_notes.ico`), and all Stage 2 platform services are verified (`191/191` core + `72/72` platform tests).
  - **Human Action Needed:** Run `build\PinNotes.exe` and confirm: (1) smooth zero-stutter Desktop-Pinned drag & Stardock Fences coexistence (`RC-1b`), (2) `Win+D` survival and taskbar/`Alt+Tab` hide & restore, (3) Top/Left corner resize steadiness, (4) Close-to-Tray, Single-Instance wake, Startup toggle, and Explorer restart (`TaskbarCreated`).

- **`DEC-013` `[FEEL/UX]` — `FileWatcher` >62-Directory Cap & Offline Network Share User Feedback**
  - **Area / Seam:** `src/platform/FileWatcher.cpp`, `src/ui/Theme.hpp`, Stage 3 `MainWindow` UI
  - **What's Ready:** `FileWatcher` enforces `kMaxWatchedDirs = 62`, exposes `FileWatcherStatus`, deduplicates parent directories, evicts inaccessible watches without spinning, and default tunable copy constants are centralized in `src/ui/Theme.hpp`.
  - **Human Action Needed:** Confirm Stage 3 non-blocking warning indicator/banner wording/placement (recommended over silent failure).

- **`DEC-014` `[FEEL/UX]` — Policy-Blocked `Run on Startup` Registry Write Feedback**
  - **Area / Seam:** `src/main.cpp`, `src/platform/StartupRegistry.cpp`, `src/ui/Theme.hpp`, Stage 3 Tray/Settings UI
  - **What's Ready:** `set_run_on_startup` returns `bool` cleanly on registry failure, tray checkmark reflects live `HKCU` query state, and default tunable `MessageBoxW` copy constants are centralized in `src/ui/Theme.hpp`.
  - **Human Action Needed:** Confirm native `MessageBoxW` alert wording when `HKCU\...\Run` write is policy-blocked (user agreed to show prompt).

- **`DEC-015` `[DIRECTION]` — Hyperlink URL Validator & `ShellExecuteW` Launcher Layer Placement**
  - **Area / Seam:** `src/ui/MarkdownRenderer.hpp`, `src/core/`, `src/platform/`
  - **What's Ready:** `is_safe_hyperlink_url` and `open_hyperlink` are implemented and tested in `src/ui/MarkdownRenderer.cpp` while keeping `src/core/` untouched during Stage 3.
  - **Human Action Needed:** Decide post-Stage-3 (e.g., Stage 4 Crucible pass) whether to move pure `is_safe_hyperlink_url` into `src/core/` and `open_hyperlink` into `src/platform/`.

- **`DEC-016` `[FEEL/UX]` — Malformed Non-UTF-8 `.txt` Display Fallback Policy**
  - **Area / Seam:** `src/ui/MarkdownRenderer.cpp` (PlainText invalid-UTF-8 fallback)
  - **What's Ready:** `PlainText` renders a visible `U+FFFD` placeholder on malformed UTF-8 (consistent with `CodeBlock`/inline spans) instead of silently blanking.
  - **Human Action Needed:** Confirm whether malformed non-UTF-8 `.txt` files should keep the single `U+FFFD` placeholder, perform lossy per-byte `U+FFFD` decoding, or show an encoding warning banner.

- **`DEC-017` `[DIRECTION]` — `RICHEDIT50W` `U+2028`/`U+2029` Canonicalization on Edited Notes**
  - **Area / Seam:** `src/ui/NoteEditorHost.cpp`, `docs/BUGS.md`
  - **What's Ready:** Untouched notes containing `U+2028`/`U+2029` never false-dirty on spurious `EN_CHANGE` (`loaded_cr_text_` syncs to RichEdit's canonicalized buffer); only subsequent user edits emit RichEdit's translated `\v` and `\r` (restored to target EOL).
  - **Human Action Needed:** Confirm whether documenting `U+2028`/`U+2029` canonicalization on user edit as an accepted upstream `RICHEDIT50W` limitation (like `BUG-001` for `md4c`) is acceptable for v1.

- **`DEC-018` `[FEEL/UX]` — Lone UTF-16 Surrogates in `RICHEDIT50W` at Save Time**
  - **Area / Seam:** `src/ui/NoteEditorHost.hpp`, `src/ui/NoteEditorHost.cpp`, Stage 3.4 `MainWindow`/`PopOutWindow`
  - **What's Ready:** `try_read_cr_text_utf8()` returns `std::nullopt` on lone UTF-16 surrogates without crashing or emitting corrupt UTF-8, and automatically resumes valid emission once the pair completes.
  - **Human Action Needed:** Confirm Stage 3.4 UX if a lone UTF-16 surrogate remains at save time (non-modal warning, block save, or lossy `U+FFFD` substitution).

- **`DEC-019` `[FEEL/UX]` — Edit Mode Internal Text Margins & View↔Edit Visual Alignment**
  - **Area / Seam:** `src/ui/NoteEditorHost.cpp`, Stage 3.4 `MainWindow`/`PopOutWindow`
  - **What's Ready:** Plain-text `RICHEDIT50W` applies `Theme::palette.surface`, `text_primary`, word wrap, and `>= 16px` `IBM Plex` font matching `MarkdownRenderer`.
  - **Human Action Needed:** Visually inspect internal padding (`EM_SETRECT`), scrollbar feel, and View↔Edit line-height alignment during live desktop playtest.
