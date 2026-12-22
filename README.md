# Pin Notes (`project-pin-notes`)

An ultra-lightweight, native Windows Markdown viewer, crash-proof **Temporary Notes** manager, and desktop-layered sticky notes utility written in **C++20 + Win32 + Direct2D**.

Inspired by **Notepad++** (instant **Temporary Notes** that survive closing the app) and **Obsidian** (clean Markdown viewing with a live **Chapters Panel**)—styled with a crisp **Windows 98** 100%-opaque theme and **IBM Plex** typography (16px minimum base), without React, Electron, WebView2, or browser-engine bloat.

> **Project Status:** Specification & Architecture Phase (Stage 0). No application source code has shipped yet; see [docs/ROADMAP.md](docs/ROADMAP.md) for the staged implementation plan.

## Planned Core Features

- **Ultra-Lightweight Native Footprint:** Built with C++20, Win32, Direct2D/DirectWrite, [`md4c`](https://github.com/mity/md4c), and Windows' built-in `RICHEDIT50W`—targeting **~5–15 MB RAM**, instant startup, and a single-instance portable `PinNotes.exe` binary.
- **Borderless 3-Panel Main Window:**
  - **Left Panel:** Top-left `File` menu/trigger (`File > Open`, new Temporary Note), instant multi-token AND keyword search bar, **Temporary Notes** list, and **Opened Notes** list.
  - **Middle Panel:** Active file title with extension (e.g., `todo.md`, `notes.txt`), **View Mode / Edit Mode** toggle, and note viewer/editor.
  - **Right Panel (Chapters Panel):** Collapsible heading list generated from `.md` note headers (omitted on plain `.txt` files).
- **Pop-Out Note Windows:** Right-click any note → **Open as Window** to detach at most one independent **Pop-Out Note Window** per note (Middle Panel + collapsible **Chapters Panel** for `.md`) while keeping the note listed in the **Main Window** and sharing live state.
- **Per-Window Layer Modes:** Independently set the **Main Window** or any **Pop-Out Note Window** to:
  - **Desktop-Pinned:** Sits behind all normal windows, stays behind when clicked, hides from the taskbar and `Alt+Tab`, and **remains visible when pressing `Win+D`** (Show Desktop).
  - **Normal:** Standard Windows window layering.
  - **Always on Top:** Stays above standard application windows as a reminder.
- **Tray-Resident & Run on Startup:** Closing the **Main Window** hides it into **Tray-Resident State** in the Windows System Tray (leaving all open **Pop-Out Note Windows** running independently), with an optional Run-on-Startup setting, always restoring the last session state on launch.
- **Crash-Proof Temporary Notes & Live-Reloading Opened Notes:**
  - **Temporary Notes** persist automatically across restarts without save prompts.
  - **Opened Notes** (individual `.md` / `.txt` files via `File > Open` or drag-and-drop onto the **Main Window**) always load their latest on-disk state on launch, auto-reload external changes when Clean, and protect unsaved local edits when Dirty ([spec details](docs/PRODUCT_SPEC.md#4-note-persistence-external-file-sync--checkboxes)).
  - Clicking Markdown task checkboxes (`- [ ]` / `- [x]`) in **View Mode** is the sole View Mode mutation and writes back automatically on **Temporary Notes** and **Clean Notes**.

## Planned Toolchain

- **OS:** Windows 10 / Windows 11 (x64) → target executable `PinNotes.exe`
- **Compiler:** MSYS2 UCRT64 `g++ 15.2` (C++20) via `.\build.ps1` (primary local build/test path), with an optional `CMakeLists.txt` for MSVC contributors (untested locally)
- **Dependencies:** Win32 SDK, Direct2D, DirectWrite, `Msftedit.dll` (`RICHEDIT50W`), vendored `md4c` (MIT), selectively bundled `IBM Plex Sans` & `IBM Plex Mono` static `.ttf` fonts (SIL OFL 1.1)

## Documentation

- [Product Specification](docs/PRODUCT_SPEC.md) — Core behavior, UI layout, window layering, shortcuts, edge cases, and file-sync rules
- [Roadmap](docs/ROADMAP.md) — Staged vertical milestones
- [Glossary](docs/GLOSSARY.md) — Canonical project terminology
- [Architecture Overview](docs/architecture/overview.md) — Headless core vs. native Win32 shell boundaries and C++20 safety invariants
- [Architecture Decision Records](docs/adr/) — Key irreversible technical decisions
- [Pending Decisions](docs/PENDING_DECISIONS.md) — Human-Agency Parking Lot for any future open UX/direction forks

## Maintenance & Community

This project is built by a solo developer as a practical software engineering and AI-assisted development learning project. Once feature-complete, it may not be actively maintained long-term—community issues, code reviews, and forks are warmly welcome under the `AGPL-3.0` license.

## License

Licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)** — see [LICENSE](LICENSE). Bundled `IBM Plex` fonts are licensed under the **SIL Open Font License 1.1 (`OFL.txt`)**.
