# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-028

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-011` `[FEEL/UX]` — Final Post-Polish Live Shell Manual Playtest (`Win+D`, Stardock Fences `RC-1b`, Resize Feel, Tray & DPI)**
  - **Area / Seam:** `src/main.cpp`, `src/platform/WindowLayerManager.cpp`, `src/platform/TrayController.cpp`, `src/ui/BorderlessChrome.cpp`
  - **What's Ready:** Stage 2 + Stage 3 Polish A/B + Pre-Stage 4 UX-1/UX-2/UX-3 + MD-1/MD-2 chrome, layering (`SWP_NOZORDER` preservation + raise veto + live `ITaskbarList::DeleteTab`/`AddTab` without `SW_HIDE`), System Tray `Window Mode` submenu with `MFT_RADIOCHECK` & Tray-Resident restore, draggable Left/Chapters splitters with double-click reset & `session.ini` persistence, `eXperience11` Classic frame/gutter/gradients/pixel-drawn `16×14` Classic icons, Search Bar navigation/shortcuts, `Ctrl+B` Left Panel collapse, 3-state Lock Modes, Opened Note Display Names, debounced temp auto-save (`400ms`), one-shot corrupt/future manifest backup (`session.ini.bak`), inline rename scroll commit, and save error details are implemented and verified by automated core + platform suites.
  - **Human Action Needed:** Run `build\PinNotes.exe` for final post-polish sign-off: (1) smooth zero-stutter Desktop-Pinned drag & Stardock Fences coexistence (`RC-1b`), (2) `Win+D` survival and live taskbar/`Alt+Tab` hide & restore without startup flash, (3) Top/Left corner resize steadiness & DPI scaling, (4) Close-to-Tray, Tray `Window Mode` submenu, Single-Instance wake, Startup toggle, and Explorer restart (`TaskbarCreated`).

- **`DEC-015` `[DIRECTION]` — Hyperlink URL Validator & `ShellExecuteW` Launcher Layer Placement**
  - **Area / Seam:** `src/ui/MarkdownRenderer.hpp`, `src/core/`, `src/platform/`
  - **What's Ready:** `is_safe_hyperlink_url` and `open_hyperlink` are implemented and tested in `src/ui/MarkdownRenderer.cpp` while keeping `src/core/` untouched during Stage 3.
  - **Human Action Needed:** Decide in Stage 4 Crucible pass whether to move pure `is_safe_hyperlink_url` into `src/core/` and `open_hyperlink` into `src/platform/`.

- **`DEC-025` `[FEEL/UX]` — Final Post-Polish Multi-Window Pop-Out, Splitters & Markdown Viewer Live Playtest**
  - **Area / Seam:** `src/ui/PopOutWindow.cpp`, `src/ui/AppCoordinator.cpp`, `src/ui/MainWindow.cpp`, `src/ui/MarkdownRenderer.cpp`, `src/ui/Theme.hpp`
  - **What's Ready:** Full `PopOutWindow` + Stage 3 Polish A/B + Pre-Stage 4 UX-1/UX-2/UX-3 + MD-1/MD-2 (uniform `16×14px` pixel-drawn Classic Layer Mode & caption icons, classic Win98 InfoTip hover tooltips, collapsible & draggable Left/Chapters splitters, 3-state Lock Modes with padlock badges & live MainWindow↔PopOut sync, Opened Note Display Names, shared `16×12` DIP View/Edit margins, compact `24/20/18/17/16/16` heading scale with bold muted H6, `14px` padded inline code pills, checked checklist dimming+strikethrough cascade, fenced code header + `"Copy"`/`"Copied!"` button, debounced temp auto-save, inline rename scroll commit, and diagnostic save error details) are implemented and verified headlessly.
  - **Human Action Needed:** During final post-polish live playtest of `build\PinNotes.exe`, sign off on title-bar caption legibility with `16×14` pixel-drawn Layer Mode icons near 300 DIP minimum width, Lock Mode & Display Name visual polish, draggable splitter feel, Markdown Viewer typography/inline code pills/code Copy button, multi-window `Win+D` / Close-to-Tray coexistence, View↔Edit margin alignment, and Pop-Out shortcut feel.

- **`DEC-027` `[FEEL/UX]` — Checked-Task Strikethrough Scope on Non-`ListItem` Descendants**
  - **Area / Seam:** `docs/PRODUCT_SPEC.md` §2.1, `src/ui/MarkdownRenderer.cpp`
  - **What's Ready:** Currently checked Markdown task items (`- [x]`) dim AND apply strikethrough to themselves and all nested `ListItem` descendants, while nested non-`ListItem` blocks (paragraphs, blockquotes, headings, fenced code blocks) inherit dimmed `#7A7A7A` / `#6E7FA8` styling without strikethrough (keeping nested code blocks readable). `docs/PRODUCT_SPEC.md` §2.1 currently reads *"dim and apply strikethrough across themselves and all nested list/block descendants"*.
  - **Human Action Needed:** During live playtest, decide whether to keep dim-only on nested non-`ListItem` blocks (updating `docs/PRODUCT_SPEC.md` §2.1 wording) or also strike through nested paragraphs/blockquotes/headings.
