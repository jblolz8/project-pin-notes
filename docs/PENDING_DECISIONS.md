# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-012

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-011` `[FEEL/UX]` — Stage 2 Live Shell Manual Playtest (`Win+D`, Aero Snap, DPI & Caption-Button Edge Overlap)**
  - **Area / Seam:** `src/main.cpp`, `src/platform/WindowLayerManager.cpp`, `src/ui/BorderlessChrome.cpp`
  - **What's Ready:** `build/PinNotes.exe` compiles and links cleanly with embedded `PerMonitorV2` manifest, Win98 100%-opaque beveled chrome, `WindowLayerManager`, `BorderlessChrome`, `TaskbarCreated` recovery, and `Ctrl+Shift+L` cycling.
  - **Human Action Needed:** Run `build\PinNotes.exe` and playtest: (1) Normal / Top / Desktop switching via title-bar buttons and `Ctrl+Shift+L` (restored, maximized, minimized), (2) `Win+D` survival in `Desktop-Pinned` mode and taskbar/`Alt+Tab` hide & restore, (3) Aero Snap, multi-monitor negative-coord drag, and DPI scaling, and (4) confirm whether the 2px resize-grip overlap on the outer top/right edges of title-bar buttons at 100% DPI feels acceptable or should be inset in Stage 3 `MainWindow`/`PopOutWindow`.
