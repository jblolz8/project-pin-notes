# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-027

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-011` `[FEEL/UX]` — Final Post-Polish Live Shell Manual Playtest (`Win+D`, Stardock Fences `RC-1b`, Resize Feel, Tray & DPI)**
  - **Area / Seam:** `src/main.cpp`, `src/platform/WindowLayerManager.cpp`, `src/platform/TrayController.cpp`, `src/ui/BorderlessChrome.cpp`
  - **What's Ready:** Stage 2 + Stage 3 Polish A/B chrome, layering (`SWP_NOZORDER` preservation + raise veto + live `ITaskbarList::DeleteTab`/`AddTab` without `SW_HIDE`), `eXperience11` Classic frame/gutter/gradients/pixel-drawn caption glyphs, debounced temp auto-save (`400ms`), one-shot corrupt/future manifest backup (`session.ini.bak`), inline rename scroll commit, and save error details are implemented and verified by automated core + platform suites.
  - **Human Action Needed:** Run `build\PinNotes.exe` for final post-polish sign-off: (1) smooth zero-stutter Desktop-Pinned drag & Stardock Fences coexistence (`RC-1b`), (2) `Win+D` survival and live taskbar/`Alt+Tab` hide & restore without startup flash, (3) Top/Left corner resize steadiness & DPI scaling, (4) Close-to-Tray, Single-Instance wake, Startup toggle, and Explorer restart (`TaskbarCreated`).

- **`DEC-015` `[DIRECTION]` — Hyperlink URL Validator & `ShellExecuteW` Launcher Layer Placement**
  - **Area / Seam:** `src/ui/MarkdownRenderer.hpp`, `src/core/`, `src/platform/`
  - **What's Ready:** `is_safe_hyperlink_url` and `open_hyperlink` are implemented and tested in `src/ui/MarkdownRenderer.cpp` while keeping `src/core/` untouched during Stage 3.
  - **Human Action Needed:** Decide in Stage 4 Crucible pass whether to move pure `is_safe_hyperlink_url` into `src/core/` and `open_hyperlink` into `src/platform/`.

- **`DEC-025` `[FEEL/UX]` — Final Post-Polish Multi-Window Pop-Out & Narrow Chrome Live Playtest**
  - **Area / Seam:** `src/ui/PopOutWindow.cpp`, `src/ui/AppCoordinator.cpp`, `src/ui/MainWindow.cpp`, `src/ui/Theme.hpp`
  - **What's Ready:** Full `PopOutWindow` + Stage 3 Polish A/B (`16×14px` pixel-drawn caption glyphs, compact `N`/`T`/`D` layer buttons `< 420 DIP`, shared `16×12` DIP View/Edit margins, compact `16px` Markdown rhythm, debounced temp auto-save with deactivation/switch/quit flushes, inline rename scroll commit, and diagnostic save error details) are implemented and verified headlessly.
  - **Human Action Needed:** During final post-polish live playtest of `build\PinNotes.exe`, sign off on title-bar caption legibility with compact `N`/`T`/`D` buttons near 300 DIP minimum width, multi-window `Win+D` / Close-to-Tray coexistence, View↔Edit margin alignment, and Pop-Out shortcut feel.

- **`DEC-026` `[ASSET]` — Replace Compact `N`/`T`/`D` Layer Mode Buttons With Custom Icons**
  - **Area / Seam:** `src/ui/Theme.hpp` (`kCompactLayerButtonsThresholdDip`, `use_compact_layer_buttons`), `src/ui/MainWindow.cpp`, `src/ui/PopOutWindow.cpp`
  - **What's Ready:** Narrow windows (`< 420 DIP`) currently render compact `N` / `T` / `D` text labels (`Normal` / `Top` / `Desktop`) via `compute_win98_caption_buttons()` with a clean rendering seam in `paint_title_bar()`.
  - **Human Action Needed:** Author or select pixel-crisp Classic 16×14 (or 12×12) icon artwork/glyph specs for Normal, Always on Top, and Desktop-Pinned states (e.g., `assets/icons/` or custom vector glyph paths) to replace the temporary `N`/`T`/`D` letters.
