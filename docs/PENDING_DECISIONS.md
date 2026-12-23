# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-015

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-011` `[FEEL/UX]` — Stage 2 Live Shell Manual Playtest (`Win+D`, Stardock Fences `RC-1b`, Resize Feel, Tray & DPI)**
  - **Area / Seam:** `src/main.cpp`, `src/platform/WindowLayerManager.cpp`, `src/platform/TrayController.cpp`, `src/ui/BorderlessChrome.cpp`
  - **What's Ready:** `RC-1a` (`SWP_NOZORDER` preservation + raise veto + `SWP_NOOWNERZORDER`), `RC-2` (`WVR_REDRAW` + synchronous `WM_SIZE` paint + `WM_DPICHANGED` ordering), `RC-3` (authentic Win98 `#D4D0C8` frame/gutter/gradients + Concept D `pin_notes.ico`), and all Stage 2 platform services are verified (`191/191` core + `72/72` platform tests).
  - **Human Action Needed:** Run `build\PinNotes.exe` and confirm: (1) smooth zero-stutter Desktop-Pinned drag & Stardock Fences coexistence (`RC-1b`), (2) `Win+D` survival and taskbar/`Alt+Tab` hide & restore, (3) Top/Left corner resize steadiness, (4) Close-to-Tray, Single-Instance wake, Startup toggle, and Explorer restart (`TaskbarCreated`).

- **`DEC-013` `[FEEL/UX]` — `FileWatcher` >62-Directory Cap & Offline Network Share User Feedback**
  - **Area / Seam:** `src/platform/FileWatcher.cpp`, Stage 3 `MainWindow` UI
  - **What's Ready:** `FileWatcher` enforces `kMaxWatchedDirs = 62`, deduplicates parent directories, evicts inaccessible watches without spinning, and resumes on `set_watched_files`.
  - **Human Action Needed:** Confirm Stage 3 non-blocking warning indicator/banner wording/placement (recommended over silent failure).

- **`DEC-014` `[FEEL/UX]` — Policy-Blocked `Run on Startup` Registry Write Feedback**
  - **Area / Seam:** `src/main.cpp`, `src/platform/StartupRegistry.cpp`, Stage 3 Tray/Settings UI
  - **What's Ready:** `set_run_on_startup` returns `bool` cleanly on registry failure and the tray checkmark reflects live `HKCU` query state.
  - **Human Action Needed:** Confirm native `MessageBoxW` alert wording when `HKCU\...\Run` write is policy-blocked (user agreed to show prompt).
