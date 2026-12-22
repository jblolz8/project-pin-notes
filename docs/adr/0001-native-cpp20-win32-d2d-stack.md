# Native C++20 + Win32 + Direct2D + `md4c` + `RICHEDIT50W` Stack

**Status:** accepted

We will build Pin Notes (`PinNotes.exe`) as a native Windows **C++20** application using **Win32** for window management, **Direct2D/DirectWrite + `md4c`** for Markdown **View Mode**, and Windows' built-in **`RICHEDIT50W` (`Msftedit.dll`)** for **Edit Mode**, compiled locally with MSYS2 UCRT64 `g++ 15.2` via `.\build.ps1` (with an optional `CMakeLists.txt` for MSVC contributors). This meets our hard **~5–15 MB RAM** and instant-startup budget while giving direct, wrapper-free control over borderless chrome, System Tray integration, and `Win+D`-surviving **Desktop-Pinned** Z-order layering.

## Considered Options

- **React / Electron / Python / WebView2:** Rejected immediately due to browser-engine/runtime memory overhead (150–600 MB RAM) and sluggish startup for a lightweight always-running desktop utility.
- **C# (.NET 8/10) + WPF + Win32 P/Invoke:** Faster UI iteration, but ~40–70 MB baseline RAM exceeds our lightweight memory budget for a background tray/desktop tool.
- **Custom Direct2D Text Editor for Edit Mode:** Rejected for v1 because implementing IME, caret/selection, clipboard, undo/redo, and word wrap from scratch delays shipping core features with no meaningful memory win over built-in `RICHEDIT50W`.

## Consequences

- **View Mode** Markdown rendering, layout, scrolling, and checkbox hit-testing must be authored cleanly in Direct2D/DirectWrite (kept lean and readable).
- Windows 10/11 `SHELLDLL_DefView` (`Progman`/`WorkerW`) **Desktop-Pinned** behavior must be verified directly in an early Stage 2 spike on the target OS build.
