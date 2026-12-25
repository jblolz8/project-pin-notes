# Pin Notes — Roadmap

> **Related:** [Product Spec](PRODUCT_SPEC.md) · [Architecture Overview](architecture/overview.md) · [Glossary](GLOSSARY.md) · [ADRs](adr/) · [Pending Decisions](PENDING_DECISIONS.md)

Staged vertical milestones for building Pin Notes. **`[Foundry Core]`** items target bounded headless slices in `src/core/` (and pure UI/OS state models) via `Foundry (deep)` TDD (`Red → Green → Harden → Verify`); Win32 OS/rendering integration uses **`[OS/UI Verification]`** smoke checks + playtests and **`[Human Gate]`** checkpoints.

---

## Stage 0 — Specification, Repo & Governance Lock
- [x] `[Human Gate]` Lock `README.md`, `LICENSE` (`AGPL-3.0`), `.gitignore` (ignoring `.temp-fonts/`), `docs/PRODUCT_SPEC.md`, `docs/GLOSSARY.md`, `docs/architecture/overview.md`, and ADRs `0001`–`0004`
- [x] `[Human Gate]` Initial commit & push to `https://github.com/jblolz8/project-pin-notes`

## Stage 1 — Headless Core Engine (`src/core/`, Zero Win32 Dependencies)
- [x] `[Human Gate]` **Stage 1.0 Bootstrap & Pre-Code Plan:** Run **Plan Council** on `src/core/` interfaces, then scaffold `.\build.ps1`, vendor `md4c`, and verify a `<2s` passing native C++20 unit test build
- [x] `[Foundry Core]` **Slice 1.1 — `NoteStore`:** Shared document model (**Temporary Notes** defaulting to `Untitled N.md`, **Opened Notes** with path deduplication, Clean/Dirty/Missing states, delete/close cascade events, multi-window observer bus)
- [x] `[Foundry Core]` **Slice 1.2 — `SessionPersistence`:** Atomic UTF-8 `.md` temp-note files + zero-dependency UTF-8 key-value/INI session manifest (round-trip & corruption tests per [ADR-0004](adr/0004-zero-dep-persistence-and-line-endings.md))
- [x] `[Foundry Core]` **Slice 1.3 — `MarkdownParser`:** `md4c` wrapper for the v1 `.md` subset (skipping parsing for `.txt`), **Chapters Panel** heading extraction (`#`–`######`), and exact byte-offset task-checkbox (`- [ ]` / `- [x]`) toggling preserving `CRLF`/`LF`
- [x] `[Foundry Core]` **Slice 1.4 — `SearchEngine`:** Fast multi-token case-insensitive AND keyword search across **Temporary Notes** and **Opened Notes** (title matches ranked above body-only matches)
- [x] `[Foundry Core]` **Slice 1.5 — `FileSyncPolicy`:** Pure state machine for Clean auto-reload, Dirty external-conflict preservation, **Missing Note** handling, and self-write suppression

## Stage 2 — Borderless Desktop Shell, Layering & Tray (Win32)
- [x] `[Human Gate]` **Pre-Stage 2 Plan:** Run **Plan Council** on Win32 message loop, threading (`ReadDirectoryChangesW` → UI thread), and headless `WindowLayerController` / `LayoutModel` seams
- [x] `[Foundry Core]` Pure headless `WindowLayerController` state transitions (`WindowLayerOps` callbacks) & `LayoutModel` (borderless chrome hit-testing, 3-panel/2-panel geometry, `.md`-only **Chapters Panel** collapse bounds)
- [x] `[OS/UI Verification]` **Win+D & Desktop-Pinned Spike:** Verify **Desktop-Pinned** window ownership, taskbar/`Alt+Tab` hiding, and `Win+D` survival (see [overview.md §3.2](architecture/overview.md#32-desktop-pinned-layering-wind-survival)) on target Windows 10/11 build
- [x] `[OS/UI Verification]` Single-instance guard (`PinNotes.exe` relaunch pushes existing **Main Window** forward), borderless window chrome (`WM_NCCALCSIZE`, `WM_NCHITTEST`, Aero Snap, per-monitor DPI awareness), and per-window **Layer Mode** switching
- [x] `[OS/UI Verification]` System Tray icon (`Shell_NotifyIconW`), **Tray-Resident State** lifecycle, Tray context menu (`Open`, `Run on Startup`, `Quit` with Dirty Opened Note Save/Discard/Cancel prompt), and **Run on Startup** registry toggle (see [PRODUCT_SPEC.md §3.3](PRODUCT_SPEC.md#33-run-on-startup--last-session-restore))
- [x] `[OS/UI Verification]` Win32 `ReadDirectoryChangesW` file watcher bridged into `core::FileSyncPolicy`

## Stage 3 — 3-Panel Main Window, Win98 Theme, Markdown View/Edit & Pop-Out Note Windows
- [x] `[OS/UI Verification]` Data-driven **Windows 98 Theme** (100% opaque 3D bevels) & private runtime font loader (`assets/fonts/` with selected `IBMPlexSans-Medium.ttf` `12px+` default with `View > Font Size` presets, `IBM Plex Sans` weights, `IBM Plex Mono`, and `OFL.txt`)
- [x] `[OS/UI Verification]` **Main Window** 3-panel layout (Left Panel `File` + `View` header triggers + search + Temporary/Opened lists, Middle Panel title/toggle/content, `.md`-only collapsible **Chapters Panel**)
- [x] `[OS/UI Verification]` **View Mode** Direct2D + DirectWrite renderer (v1 Markdown subset for `.md`, plain text for `.txt`, clickable task checkboxes with automatic write-back on **Temporary Notes** and **Clean Notes**, heading scroll targets) + offscreen Direct2D smoke test
- [x] `[OS/UI Verification]` **Edit Mode** `RICHEDIT50W` host with View/Edit toggle (`Ctrl+E`), empty-note auto-Edit default, explicit save (`Ctrl+S` / `Ctrl+Shift+S` preserving `CRLF`/`LF`), confirmation prompts on Temp Note delete / `Save As...`, and Dirty/External-Change conflict banner
- [x] `[OS/UI Verification]` **Chapters Panel** rendering (`.md` only), collapse toggle (`Ctrl+\`), and click-to-jump scrolling
- [x] `[OS/UI Verification]` **Pop-Out Note Window** (`Right Click > Open as Window`, max one per note, auto-close on note delete/close): Middle Panel + collapsible `.md` **Chapters Panel** synced live with `NoteStore`, keeping the note listed in the **Main Window**, with independent **Layer Mode**
- [x] `[OS/UI Verification]` `File > Open` (`Ctrl+O`) native dialog (`.md`, `.txt`), Main-Window drag-and-drop (ignored by **Pop-Out Note Windows**), and standard keyboard shortcuts ([PRODUCT_SPEC.md §5.3](PRODUCT_SPEC.md#53-standard-keyboard-shortcuts))

## Pre-Stage 4 — Daily-Driver UX & Markdown Polish
- [x] `[OS/UI Verification]` Uniform `16×14px` pixel-grid Classic icons & Win98 InfoTip hover tooltips across title bar, Left Panel, and Note Pane controls
- [x] `[OS/UI Verification]` Subclassed Search Bar shortcuts (`Ctrl+A`, `Ctrl+Backspace`/`Ctrl+Delete`, `Up`/`Down`, `Enter`, `Esc`, inline clear button) & `Ctrl+B` collapsible Left Panel
- [x] `[OS/UI Verification]` 3-state per-note **Lock Modes** (**Unlocked** / **Lock to View Mode** / **Lock to Read-Only**) with padlock badges & live **Main Window** ↔ **Pop-Out** sync, plus non-destructive **Opened Note Display Names**
- [x] `[OS/UI Verification]` System Tray **`Window Mode`** & silent **`View > Font Size`** radio submenus, plus draggable Left & Chapters splitters with double-click reset and `session.ini` persistence
- [x] `[OS/UI Verification]` `12px` default proportional Viewer typography (`12px`–`20px` presets + `Ctrl+=`/`Ctrl+-`/`Ctrl+0` zoom shortcuts), compact headings, breathable inline code pills, checked-task dimming/strikethrough cascade, fenced code `"Copy"`/`"Copied!"` button, and soft-wrapped indented **Chapters Panel** rows
- [x] `[OS/UI Verification]` Click-and-drag note reordering within **Temporary Notes** and **Opened Notes** (disabled while Search Bar filter is active, persisted in `session.ini`, zero-churn for View/Edit panes & Pop-Out windows)

## Stage 4 — Daily-Driver Polish, Pruning, Hardening & Packaging
- [x] `[OS/UI Verification]` Exact last-session restore on startup/launch (**Main Window** open vs. **Tray-Resident State**, **Pop-Out Note Windows**, positions, sizes, **Layer Modes**, collapsed Left & **Chapters Panel** states, custom splitter widths, viewer font size, drag-reordered note lists, Lock Modes, Display Names, and one-shot `session.ini.bak` backup)
- [x] `[Human Gate]` **Crucible Council** bloat/abstraction pruning pass (including `DEC-015` hyperlink boundary relocation into `src/core/TextUtils` & `src/platform/ShellLaunch`, `SessionPersistence` table collapse, and shared `ClassicWindowSurface` extraction fixing Pop-Out DPI font preservation) + Release-build RAM/startup/large-doc profiling ([measured baseline](architecture/overview.md#5-toolchain-verification--release-baseline))
- [x] `[Foundry Core]` Subsystem hardening pass via Foundry (`strengthen` / `deep`) across persistence, parser/CRLF edge cases, layout/splitter hit-testing, and multi-window sync
- [x] `[OS/UI Verification]` Release build & portable packaging script (`.\build.ps1 -BuildApp -Release` / `.\build.ps1 -Package` → `build\release\PinNotes-v1.0-win-x64.zip` with `PinNotes.exe`, bundled `assets/fonts/`, `OFL.txt`, `LICENSE`, `README.md`) + `ADR-0005` + final Docs Council audit
- [ ] `[Human Gate]` Final v1.0 live playtest of `PinNotes-v1.0-win-x64.zip`, git push & GitHub Release tag publish
