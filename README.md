# Pin Notes (`project-pin-notes`)

An ultra-lightweight, native Windows Markdown viewer, crash-proof **Temporary Notes** manager, and desktop-layered sticky notes utility written in **C++20 + Win32 + Direct2D**.

Inspired by **Notepad++** (instant **Temporary Notes** that survive closing the app) and **Obsidian** (clean Markdown viewing with a live **Chapters Panel**)—styled with a crisp **Windows 98** 100%-opaque Classic theme (`eXperience11`) and bundled **IBM Plex** typography (`12px` default base with live `12px`–`20px` presets), without React, Electron, WebView2, or browser-engine bloat.

> **Project Status:** v1.0 Feature-Complete & Release-Packaged (`PinNotes-v1.0-win-x64.zip`). See [docs/ROADMAP.md](docs/ROADMAP.md) for milestone history.

## Core Features

- **Ultra-Lightweight Native Footprint:** Native C++20, Win32, Direct2D/DirectWrite, [`md4c`](https://github.com/mity/md4c), and Windows' built-in `RICHEDIT50W`—stripped Release `PinNotes.exe` is **~696 KB** (**~852 KB** full portable ZIP including bundled IBM Plex fonts) with **~15 MB** measured Private Working Set RAM and instant startup ([full Release baseline](docs/architecture/overview.md#5-toolchain-verification--release-baseline)).
- **Borderless 3-Panel Main Window:**
  - **Left Panel (Collapsible via `Ctrl+B`):** Top-left `File` and `View` menu triggers, instant multi-token AND keyword search bar (with `Ctrl+F`, `Up`/`Down`, `Enter`, `Esc`, and inline clear), **Temporary Notes** list, and **Opened Notes** list with click-and-drag reordering within each section, per-note **Lock Modes** (**Lock to View Mode** / **Lock to Read-Only**), and non-destructive **Opened Note Display Names**.
  - **Middle Panel:** Active file title (or **Display Name**), lock/dirty indicators, **View Mode / Edit Mode** toggle (`Ctrl+E`), live viewer font-size zoom (`12px`–`20px` via `View > Font Size` or `Ctrl+=`/`Ctrl+-`/`Ctrl+0`), fenced code `"Copy"` buttons, and non-blocking external-change/watcher banners.
  - **Right Panel (Chapters Panel — `.md` Only):** Collapsible soft-wrapped heading list generated from Markdown headers (`#`–`######`), completely omitted on plain `.txt` notes, with draggable etched Classic splitters for both panels.
- **Pop-Out Note Windows:** Right-click any note → **Open as Window** to detach at most one independent **Pop-Out Note Window** per note (Middle Panel + collapsible **Chapters Panel** for `.md`) while keeping the note listed in the **Main Window** and sharing live state.
- **Per-Window Layer Modes:** Independently set the **Main Window** or any **Pop-Out Note Window** to:
  - **Desktop-Pinned:** Sits behind all normal windows, stays behind when clicked, hides from the taskbar and `Alt+Tab`, and **remains visible when pressing `Win+D`** (Show Desktop).
  - **Normal:** Standard Windows window layering.
  - **Always on Top:** Stays above standard application windows as a reminder.
- **Tray-Resident, Run on Startup & Exact Last-Session Restore:** Closing the **Main Window** hides it into **Tray-Resident State** in the Windows System Tray (leaving all open **Pop-Out Note Windows** running independently), with Tray **`Window Mode`** & silent **`View > Font Size`** submenus, optional **Run on Startup** (`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`), and exact last-session restore on launch.
- **Crash-Proof Temporary Notes & Live-Reloading Opened Notes:**
  - **Temporary Notes** persist automatically with a 400ms debounced atomic write under `%APPDATA%\PinNotes\` (never prompting on close/quit).
  - **Opened Notes** (individual `.md` / `.txt` files via `File > Open` or drag-and-drop onto the **Main Window**) load their latest on-disk state on launch, preserve UTF-8 BOM and `CRLF`/`LF` line endings, auto-reload external changes when Clean, and protect unsaved local edits when Dirty ([spec details](docs/PRODUCT_SPEC.md#4-note-persistence-external-file-sync--checkboxes)).
  - Clicking Markdown task checkboxes (`- [ ]` / `- [x]`) in **View Mode** is the sole View Mode mutation and writes back automatically on **Temporary Notes** and **Clean Notes**.

## Portable Usage (Windows 10 / 11 x64)

1. Extract `PinNotes-v1.0-win-x64.zip` to any folder (keeping `PinNotes.exe` alongside `assets\fonts\`).
2. Run `PinNotes.exe` directly—no installer or system font installation is required. Bundled `IBM Plex Sans` and `IBM Plex Mono` fonts load privately at runtime from `assets\fonts\`.
3. Session metadata (`session.ini`) and **Temporary Notes** (`temp\*.md`) are stored under `%APPDATA%\PinNotes\`.

## Build, Test & Package from Source

- **OS:** Windows 10 / Windows 11 (x64) → target executable `build\PinNotes.exe`
- **Compiler:** MSYS2 UCRT64 `g++ 15.2` (C++20) + `windres` via `.\build.ps1`
- **Dependencies:** Win32 SDK, Direct2D, DirectWrite, `Msftedit.dll` (`RICHEDIT50W`), vendored `md4c` (MIT), bundled `IBM Plex Sans` & `IBM Plex Mono` static `.ttf` fonts (SIL OFL 1.1)

```powershell
# Run fast (<2s) headless C++20 core unit tests (zero Win32 dependencies)
.\build.ps1 -Test

# Run Win32 / Direct2D / DirectWrite / RichEdit platform integration tests
.\build.ps1 -TestPlatform

# Build default unstripped PinNotes.exe (for local debugging)
.\build.ps1 -BuildApp

# Build stripped, GC-sectioned Release PinNotes.exe (compiled into build\obj_release\)
.\build.ps1 -BuildApp -Release

# Build Release PinNotes.exe and produce portable build\release\PinNotes-v1.0-win-x64.zip
.\build.ps1 -Package
```

## Documentation

- [Product Specification](docs/PRODUCT_SPEC.md) — Core behavior, UI layout, window layering, shortcuts, defensive safety behaviors, edge cases, and file-sync rules
- [Roadmap](docs/ROADMAP.md) — Staged vertical milestones
- [Glossary](docs/GLOSSARY.md) — Canonical project terminology
- [Architecture Overview](docs/architecture/overview.md) — Headless core vs. native Win32 shell boundaries, C++20 safety invariants, and Release footprint baseline
- [Architecture Decision Records](docs/adr/) — Key irreversible technical decisions (`0001`–`0005`)
- [Known Bugs & Upstream Limitations](docs/BUGS.md) — Tracked upstream limitations
- [Pending Decisions](docs/PENDING_DECISIONS.md) — Human-Agency Parking Lot for future UX/direction forks

## Maintenance & Community

This project is built by a solo developer as a practical software engineering and AI-assisted development learning project. Once feature-complete, it may not be actively maintained long-term—community issues, code reviews, and forks are warmly welcome under the `AGPL-3.0` license.

## License

Licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)** — see [LICENSE](LICENSE). Bundled `IBM Plex` fonts are licensed under the **SIL Open Font License 1.1 (`OFL.txt`)**.
