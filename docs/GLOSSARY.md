# Pin Notes Glossary

Canonical domain terms for **Pin Notes (`project-pin-notes`)**, covering note types, window forms, layering modes, and edit/sync states.

## Notes & Persistence

**Temporary Note**:
An application-managed `.md` note created inside Pin Notes without a user-chosen file path (defaulting to `Untitled N.md`), automatically saved across restarts without save prompts.
_Avoid_: Scratchpad, Unsaved Tab, Draft

**Opened Note**:
An existing user-managed `.md` or `.txt` file opened into Pin Notes from disk, retaining its file path across sessions and always loading its latest on-disk state when opened.
_Avoid_: External File, Linked Note, Workspace File

**Clean Note**:
An Opened Note whose in-memory text matches the last known on-disk content, allowing silent auto-reload on external changes and immediate checkbox write-back.
_Avoid_: Synced Note, Unmodified Tab

**Dirty Note**:
An Opened Note with unsaved local edits that diverge from disk, blocking automatic external overwrites until the user explicitly reloads or saves.
_Avoid_: Modified File, Conflicted Tab

**Missing Note**:
An Opened Note whose backing file has been deleted or moved on disk while tracked in Pin Notes, keeping its last-loaded in-memory buffer readable and flagged as missing.
_Avoid_: Broken File, Orphaned Tab

**Display Name**:
An optional user-defined label attached to an Opened Note inside Pin Notes (`Display Name (filename.ext)` in note lists, headers, and window captions) that is searchable and persisted in the session manifest without ever renaming or modifying the underlying file on disk.
_Avoid_: Alias Filename, Virtual Rename, Custom Path

## Windows & Layout

**Main Window**:
The primary borderless 3-panel Pin Notes window containing the Left Panel (search and note lists), Middle Panel (header and note content), and collapsible Chapters Panel (shown for `.md` notes only).
_Avoid_: Host Window, Library Window, Parent Window

**Pop-Out Note Window**:
An independent borderless window opened via `Right Click > Open as Window` for a single note (at most one per note), showing only the Middle Panel and a collapsible Chapters Panel (for `.md` notes) while keeping the note listed in the Main Window and sharing live state.
_Avoid_: Sticky Note Window, Floating Note, Detached Tab

**Chapters Panel**:
The collapsible right-hand panel listing clickable Markdown headings (`#` through `######`) extracted from an active `.md` note (omitted for plain `.txt` notes).
_Avoid_: Outline, TOC Sidebar, Right Sidebar

## Layering & Modes

**Layer Mode**:
The per-window Z-order policy independently assigned to the Main Window or any Pop-Out Note Window: **Desktop-Pinned**, **Normal**, or **Always on Top**.
_Avoid_: Pin State, Window Mode

**Desktop-Pinned**:
The Layer Mode that keeps a window at the bottom-most Z-order behind normal application windows even when clicked, hides it from the taskbar and `Alt+Tab`, and keeps it visible when the user presses `Win+D` (Show Desktop).
_Avoid_: Wallpaper Mode, Background Mode, Bottom Mode

**Normal**:
The standard Windows Z-order Layer Mode where the window rises when focused, appears normally on the taskbar and `Alt+Tab`, and minimizes normally on `Win+D`.

**Always on Top**:
The Layer Mode that keeps a window floating above standard application windows as an always-visible reminder.
_Avoid_: Topmost Mode, Pinned Top

**View Mode**:
The rendered reading mode in the Middle Panel displaying formatted Markdown (including interactive task checkboxes `- [ ]` / `- [x]`) for `.md` notes or plain text for `.txt` notes.
_Avoid_: Preview Mode, Read Mode

**Edit Mode**:
The plain-text editing mode in the Middle Panel where the user directly edits the raw Markdown or `.txt` source.
_Avoid_: Source Mode, Write Mode

**Lock to View Mode**:
A per-note protection state (`NoteLockMode::ViewOnly`) that forces the note into View Mode, hides the Edit toggle, and blocks `Ctrl+E` across all windows while keeping Markdown task checkboxes (`- [ ]` / `- [x]`) interactive per ADR-0003.
_Avoid_: Soft Lock, Preview Lock

**Lock to Read-Only**:
A per-note protection state (`NoteLockMode::ReadOnly`) that forces the note into View Mode, disables both editing and task checkbox toggling (guaranteeing zero disk writes while keeping hyperlinks clickable), and refuses `Save As...` overwrites targeting that locked Opened Note.
_Avoid_: Hard Lock, Immutable File, Frozen Note

**Tray-Resident State**:
The background running state entered when the Main Window is closed to the Windows System Tray, keeping the process alive (and all open Pop-Out Note Windows running independently) until explicitly exited from the tray menu.
_Avoid_: Minimized State, Hidden Mode
