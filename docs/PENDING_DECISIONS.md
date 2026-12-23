# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-015

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-011` `[FEEL/UX]` — Stage 2 Live Shell Manual Playtest (`Win+D`, Tray, Single-Instance, Startup, Aero Snap & DPI)**
  - **Area / Seam:** `src/main.cpp`, `src/platform/WindowLayerManager.cpp`, `src/platform/TrayController.cpp`, `src/ui/BorderlessChrome.cpp`
  - **What's Ready:** `build/PinNotes.exe` compiles and links cleanly with embedded `PerMonitorV2` manifest, Win98 100%-opaque beveled chrome, `WindowLayerManager`, `BorderlessChrome`, `SingleInstance`, `TrayController`, `StartupRegistry`, `AppPaths`, `FileWatcher`, and `TaskbarCreated` recovery (191/191 core tests + 61/61 platform tests passing).
  - **Human Action Needed:** Run `build\PinNotes.exe` and playtest: (1) Normal / Top / Desktop switching via title-bar buttons and `Ctrl+Shift+L` (restored, maximized, minimized), (2) `Win+D` survival in `Desktop-Pinned` mode and taskbar/`Alt+Tab` hide & restore, (3) Close (`X`) → System Tray, single/double-click tray restore, Tray `Open` / `Run on Startup` / `Quit`, (4) relaunching `PinNotes.exe` wakes Tray-Resident state without demoting a visible `Desktop-Pinned` Main Window, (5) Aero Snap, multi-monitor negative-coord drag, DPI scaling, and Explorer restart (`TaskbarCreated`), and (6) confirm whether the 2px resize-grip overlap on outer top/right edges of title-bar buttons at 100% DPI feels acceptable or should be inset in Stage 3.

- **`DEC-012` `[ASSET]` — Custom Application & System Tray Icon (`.ico`)**
  - **Area / Seam:** `src/app.rc`, `src/main.cpp`, `src/platform/TrayController.hpp` (expected asset e.g. `assets/icons/pin_notes.ico`)
  - **What's Ready:** `TrayController::init` clones any supplied `HICON` safely into `UniqueHIcon` and falls back cleanly to system `IDI_APPLICATION` when `nullptr`.
  - **Human Action Needed:** Provide or approve a multi-size Windows `.ico` asset (`16/24/32/48px`) to replace the default `IDI_APPLICATION` icon in `src/app.rc` for the window and System Tray.

- **`DEC-013` `[FEEL/UX]` — `FileWatcher` >62-Directory Cap & Offline Network Share User Feedback**
  - **Area / Seam:** `src/platform/FileWatcher.cpp`, Stage 3 `MainWindow` UI
  - **What's Ready:** `FileWatcher` cleanly enforces `kMaxWatchedDirs = MAXIMUM_WAIT_OBJECTS - 2` (62), deduplicates parent directories, evicts inaccessible watches without spinning, and resumes on `set_watched_files`.
  - **Human Action Needed:** Decide in Stage 3 whether hitting the 62-directory watch cap or an offline/disconnected share should show a non-blocking warning banner or fail silently.

- **`DEC-014` `[FEEL/UX]` — Policy-Blocked `Run on Startup` Registry Write Feedback**
  - **Area / Seam:** `src/main.cpp`, `src/platform/StartupRegistry.cpp`, Stage 3 Tray/Settings UI
  - **What's Ready:** `set_run_on_startup` returns `bool` cleanly on registry failure and the tray checkmark always reflects live `HKCU` query state.
  - **Human Action Needed:** Decide in Stage 3 whether a policy-blocked `HKCU\...\Run` write when toggling Run on Startup should show a user prompt/toast or silently leave the checkmark unchecked.
