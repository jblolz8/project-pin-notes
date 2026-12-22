# Strict Headless Core (`src/core/`) with Single Shared `NoteStore`

**Status:** accepted

All note storage, session persistence, Markdown parsing/heading extraction, keyword search, and external file-sync state transitions live in a platform-neutral `src/core/` layer with **zero `<windows.h>` or UI dependencies**, centered on a single in-memory `NoteStore` observed by both the **Main Window** and any **Pop-Out Note Windows**. Because the same note can be viewed or edited simultaneously in the **Main Window** and a **Pop-Out Note Window**, centralizing state eliminates split-brain buffers and enables sub-2-second headless unit tests for Foundry TDD loops.

## Consequences

- `MainWindow` and `PopOutWindow` own only window-local presentation state (`LayerMode`, geometry, scroll position, View/Edit toggle, **Chapters Panel** collapse state) and reference notes strictly by `NoteId`.
- Platform I/O (`ReadDirectoryChangesW`, atomic file renames, `%APPDATA%` path discovery) lives in `src/platform/` and interacts with `src/core/` through narrow, testable boundaries.
