# Pin Notes — Product Specification

> **Related:** [Glossary](GLOSSARY.md) · [Architecture Overview](architecture/overview.md) · [Roadmap](ROADMAP.md) · [ADRs](adr/) · [Pending Decisions](PENDING_DECISIONS.md)

## 1. Vision & Core Goals

**Pin Notes (`project-pin-notes`)** is an ultra-lightweight native Windows utility combining:
1. **Notepad++-style Temporary Notes** that persist automatically even if the application closes.
2. **Obsidian-style Markdown Viewing** with a clickable **Chapters Panel** generated from document headings.
3. **Desktop-Layered Pop-Out Note Windows** that can sit permanently in the background on the desktop (surviving `Win+D`), stay **Always on Top** as a reminder, or let the **Main Window** hide into **Tray-Resident State** in the Windows System Tray.

### Hard Performance & Scope Guardrails
- **Memory & Speed Budget:** Native Windows C++20 executable (`PinNotes.exe`) targeting **~5–15 MB RAM** and instant startup—no React, no Electron, no Chromium/WebView2, no Python runtime, and no managed desktop runtime.
- **No Vaults / Folder Workspaces in v1:** **Opened Notes** are strictly individual `.md` and `.txt` files opened via `File > Open` or drag-and-drop onto the **Main Window**. Folder workspaces and Obsidian-style vaults are explicitly out of scope for v1.

---

## 2. Window Architecture, Visual Theme & Layout

All Pin Notes windows use a custom **borderless window** frame supporting caption drag, edge resizing, and standard Windows snap behavior.

### 2.1 Visual Theme, Opacity & Typography
- **Windows 98 / Classic Theme (v1 Default — `eXperience11`):**
  - Classic 1px/2px 3D beveled borders (`4px` outer inset: `2px` raised outer window frame `#D4D0C8`/`#FFFFFF`/`#808080`/`#404040` + `2px` `#D4D0C8` gutter when restored, collapsing to `0` when maximized; compact `18px` title strip + `1px` `#D4D0C8` gap; `#0A246A` → `#A6CAF0` active and `#808080` → `#C0C0C0` inactive title gradients).
  - Uniform `16×14px` pixel-drawn Classic icons for Layer Modes and caption glyphs; authentic `EDGE_SUNKEN` client wells; draggable `3px` etched Classic splitters for resizing the Left Panel and Chapters Panel with double-click reset to default width and persisted panel widths.
  - Shared `16×12` DIP View/Edit margins & compact `16px` vertical rhythm; embedded Concept D `assets/icons/pin_notes.ico` in title bar, taskbar, and System Tray; implemented via a data-driven `Theme` token struct so future presets remain clean.
- **100% Solid Opacity:** All windows render at 100% opacity in v1 (no window transparency or opacity slider).
- **Typography (`12px` Default Base + Selectable Viewer Presets) & Markdown Viewer Polish:**
  - Default base body font size is **`12px`** (selectable presets **`12px (Default)`**, **`13px`**, **`14px`**, **`16px`**, **`18px`**, **`20px`** via **`View > Font Size`** in the Left Panel header, System Tray **`View > Font Size`**, or `Ctrl+=` / `Ctrl+-` / `Ctrl+0`, applying live across **Main Window** View/Edit and all open **Pop-Out Note Windows** while window chrome stays at `12px`).
  - Uses **`IBMPlexSans-Medium.ttf`** (500 weight) as the regular body font, paired with **`IBMPlexSans-MediumItalic.ttf`**, **`IBMPlexSans-Bold.ttf`**, **`IBMPlexSans-BoldItalic.ttf`** for Markdown emphasis and proportionally scaled headings (`18/16/14/13/12/12` DIP at `12px` default with bold muted `#606060` H6).
  - Uses **`IBMPlexMono-Medium.ttf`** for padded inline backtick code pills (`11px` at `12px` body, `14px` at `16px` body; `#EFECE4` fill, `#CFCBC0` border, symmetric no-break space (`U+00A0`) horizontal breathing room; proportionally scaled inside headings), fenced code blocks (`12px` at default, scaling with the viewer font size; compact `#E4E0D8` top header bar showing optional language label and a Win98 3D `"Copy"` button with transient `"Copied!"` feedback that works in all lock modes), and plain `.txt` notes (`12px` at default, scaling with viewer font size).
  - Checked Markdown task items (`- [x]`) dim and apply strikethrough across themselves and all nested list items (`#7A7A7A` muted ink, `#6E7FA8` dimmed hyperlinks), while nested non-list blocks (paragraphs, blockquotes, headings, fenced code blocks) render dimmed-only without strikethrough, stopping at the next sibling and restoring full contrast immediately when unchecked.
  - Selected static `.ttf` files and `OFL.txt` (SIL Open Font License 1.1) are bundled privately in `assets/fonts/` and loaded at runtime without system font installation.

### 2.2 Main Window (3-Panel Layout)
1. **Left Panel (Navigation & Search — Collapsible via `Ctrl+B` or Header Toggle):**
   - **Header (`File` & `View` Menu Triggers):** Compact top-left `File` menu button (`New Temporary Note`, `Open...`, `Save`, `Save As...`, `Run on Startup`, `Quit`) alongside a compact `View` menu button (providing `View > Font Size` presets) integrated into the borderless Left Panel header so no bulky classic Win32 menu bar is required. The entire Left Panel can be collapsed or restored via `Ctrl+B` or the Middle Panel header toggle button.
   - **Keyword Search Bar:** Filters and searches across both **Temporary Notes** and **Opened Notes** using **multi-token case-insensitive AND** matching (every whitespace-separated token must match in the note's title, **Display Name**, or body; title/**Display Name** matches rank above body-only matches; an empty query shows all notes). Supports `Ctrl+A` (select all), `Ctrl+Backspace` / `Ctrl+Delete` (word delete), `Esc` (clear query or return focus to active note), `Up`/`Down` (step filtered notes), `Enter` (focus active note), and an inline clear (`×`) button.
   - **Temporary Notes List:** Lists all application-managed `.md` **Temporary Notes** (default titles `Untitled 1.md`, `Untitled 2.md`, ... using the lowest unused index; renameable anytime) with controls to create, rename, delete (always with confirmation prompt; auto-closes any bound **Pop-Out Note Window**), promote via `Save As...` (always with confirmation prompt, converting the entry into an **Opened Note**), set per-note lock modes (**Lock to View Mode** / **Lock to Read-Only**), or open as a **Pop-Out Note Window**. Notes can be reordered within the **Temporary Notes** section via click-and-drag (disabled while a Search Bar filter is active; persisted in `session.ini`).
   - **Opened Notes List:** Lists currently tracked `.md` and `.txt` files opened via `File > Open` or drag-and-drop (showing optional **Display Name** as `Display Name (filename.ext)` with muted parenthesized filename, plus a padlock icon badge on locked rows), with controls to set/clear **Display Name** (never touching the file on disk), set per-note lock modes, close from the list (after Dirty prompt if applicable; auto-closes any bound **Pop-Out Note Window**), or open as a **Pop-Out Note Window**. Notes can be reordered within the **Opened Notes** section via click-and-drag (disabled while a Search Bar filter is active; persisted in `session.ini`).
   - **Context Menu (`Right Click`):** Includes **Open as Window** to launch (or focus the existing) **Pop-Out Note Window**, **Set Display Name...** (on **Opened Notes**), and mutually exclusive checkable **Lock to View Mode** and **Lock to Read-Only** toggles (toggling an already-checked lock item returns the note to Unlocked; locking a **Dirty Note** prompts **Save / Discard / Cancel** first).
2. **Middle Panel (Active Note View / Editor):**
   - **Title Bar / Header:** Displays the Left Panel toggle (Main Window), the active note's **Display Name** (`Display Name (filename.ext)`) or **File Title with Extension** (e.g., `todo.md`, `notes.txt`, `Untitled 1.md`), a Dirty indicator when applicable, a padlock badge with hover tooltip when locked (**Lock to View Mode** open blue padlock `#0A246A`; **Lock to Read-Only** closed dark-red padlock `#800000`), the **View Mode / Edit Mode** icon button (hidden while locked), per-window **Layer Mode** icon controls, and a non-blocking external-change banner when a **Dirty Note** changes on disk.
   - **Default Mode, Lock Modes & `.txt` vs. `.md` Behavior:**
     - Unlocked `.md` and `.txt` notes default to **View Mode** when non-empty and default to **Edit Mode** when **empty** (0 bytes or whitespace-only, so a new blank **Temporary Note** opens ready to type).
     - Locked notes (**Lock to View Mode** or **Lock to Read-Only**) always open in **View Mode**, snap out of **Edit Mode** live across both the **Main Window** and any open **Pop-Out Note Window**, and reject `Ctrl+E`: **Lock to View Mode** keeps Markdown task checkboxes clickable per [ADR-0003](adr/0003-view-mode-checkbox-writeback.md), while **Lock to Read-Only** disables both editing and checkbox toggling (zero disk writes; hyperlinks remain clickable, and `Save As...` refuses overwriting a **Lock to Read-Only** **Opened Note** while still allowing export to a new file).
     - `.md` notes (including all **Temporary Notes**) render formatted Markdown via Direct2D/DirectWrite + `md4c` in **View Mode**; `.txt` notes skip Markdown parsing completely and render as plain text in **View Mode**. **Edit Mode** uses `RICHEDIT50W`.
3. **Right Panel (Chapters Panel — `.md` Notes Only):**
   - Shown **only for `.md` notes** (including **Temporary Notes**); completely omitted on `.txt` notes (no right-panel presence).
   - Auto-generated hierarchical heading list extracted from Markdown headings (`#`–`######`) in the active `.md` note, rendered as indented, soft-wrapped rows so long headings remain legible at narrow panel widths.
   - Clicking a chapter jumps/scrolls the Middle Panel directly to that heading.
   - **Collapsible** so the user can reclaim horizontal space.

### 2.3 Pop-Out Note Window (`Right Click > Open as Window`)
- Displays **only** the **Middle Panel** and—for `.md` notes—a collapsible **Chapters Panel** (no Left Panel; `.txt` Pop-Out Note Windows show only the Middle Panel).
- When the **Chapters Panel** is collapsed (or omitted for `.txt`), the **Pop-Out Note Window** displays only the note title/controls and main content, acting as a focused desktop sticky note.
- **Remains Listed & Live Shared State:** Popping out a note **keeps that note listed in the Main Window's Left Panel**. Both the **Pop-Out Note Window** and the **Main Window** reference the same underlying note in memory—edits, **View Mode** checkbox toggles, and external disk reloads reflect immediately in both windows.
- **Single Pop-Out Per Note & Independent Lifecycle:** At most **one Pop-Out Note Window** may exist for a given note at a time; invoking **Open as Window** on a note that is already popped out focuses its existing **Pop-Out Note Window** instead of opening a duplicate. Each **Pop-Out Note Window** has its own independent **Layer Mode** and window lifecycle. Closing a **Pop-Out Note Window** closes only that window view (it never deletes the note or closes the **Main Window**); deleting the underlying **Temporary Note** or closing the **Opened Note** from the **Main Window** automatically closes its bound **Pop-Out Note Window**. **Pop-Out Note Windows** ignore file drag-and-drop so they stay focused on their bound note.

---

## 3. Window Layering, System Tray & Startup

### 3.1 Per-Window Layer Modes
The **Main Window** and every **Pop-Out Note Window** each maintain their own independent **Layer Mode**:

| Layer Mode | Z-Order & Taskbar Behavior | `Win+D` (Show Desktop) Behavior | Click / Focus Behavior |
| :--- | :--- | :--- | :--- |
| **Desktop-Pinned** | Stays at the furthest-back Z-order behind all normal application windows; **hidden from the Windows taskbar and `Alt+Tab`** | **Remains visible on the desktop** (behaves like a desktop sticky widget) | Interactive (scrolling, checkbox toggling, editing work) without popping above normal windows |
| **Normal** | Standard Windows window layering; visible on taskbar and `Alt+Tab` | Minimizes normally with other apps | Rises to foreground when focused |
| **Always on Top** | Stays above standard application windows; visible on taskbar and `Alt+Tab` | Minimizes normally unless OS restores topmost behavior | Floats over active work as a reminder |

### 3.2 System Tray & Process Lifecycle
- **Single-Instance Application:** Only one `PinNotes.exe` process runs per user session. Launching `PinNotes.exe` while already running restores the **Main Window** if hidden in **Tray-Resident State** and brings it forward if **Normal** or **Always on Top**, without demoting a visible **Desktop-Pinned** **Main Window** out of **Desktop-Pinned** mode.
- **Close to Tray:** Clicking Close on the **Main Window** hides it into **Tray-Resident State** in the Windows System Tray rather than terminating the process. All open **Pop-Out Note Windows** (regardless of whether their **Layer Mode** is **Desktop-Pinned**, **Normal**, or **Always on Top**) remain open independently.
- **Tray Menu Actions:** Reopen/focus **Main Window**, **Window Mode** radio submenu (**Normal** / **Always on Top** / **Desktop-Pinned**, restoring from **Tray-Resident State** or minimized state and persisting `session.ini`), **`View > Font Size`** radio submenu (`12px (Default)`–`20px`, applying live and silently to open windows without pulling a hidden Tray-Resident **Main Window** out of the tray), toggle **Run on Startup**, and **Quit**.
- **Quit Safety Rule:** On **Quit**, if one or more **Opened Notes** are **Dirty Notes**, Pin Notes prompts **Save / Discard / Cancel** before terminating so unsaved file edits are never silently lost. **Temporary Notes** flush automatically and never trigger a save prompt.

### 3.3 Run on Startup & Last-Session Restore
- Optional **Run on Startup** setting (default Off; registered per-user via `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`). If Windows Group Policy or registry permissions block updating the Startup registry value, Pin Notes displays an explicit **policy-blocked Startup warning modal** instead of failing silently.
- On launch (both manual launch and Windows startup), Pin Notes **restores its exact last session state**:
  - All saved **Temporary Notes** and their contents.
  - The list of **Opened Notes**, freshly reading each file's **latest state from disk**.
  - Whether the **Main Window** was open or in **Tray-Resident State**, plus prior window geometry, all open **Pop-Out Note Windows**, **Left Panel** & **Chapters Panel** collapsed states, custom panel splitter widths, viewer font size (`12px`–`20px`), custom drag-reordered note orders, **Lock Modes**, **Opened Note Display Names**, active note selection, and per-window **Layer Modes**.

---

## 4. Note Persistence, External File Sync & Checkboxes

### 4.1 Temporary Notes
- Persisted automatically as raw UTF-8 `.md` files alongside a zero-dependency UTF-8 session manifest (`session.ini`) under `%APPDATA%\PinNotes\` using crash-safe atomic writes (write temporary file → flush → rename; see [ADR-0004](adr/0004-zero-dep-persistence-and-line-endings.md)).
- **400ms Debounced Auto-Save:** Typing in a **Temporary Note** schedules a `400ms` debounced atomic write (`temp/<id>.md`), flushed immediately on window deactivation, close-to-tray, quit, or `WM_ENDSESSION` (with `2000ms` automatic retry on transient I/O errors).
- **One-Shot Corrupt Manifest Backup (`session.ini.bak`):** If `session.ini` is corrupt or has an unsupported `format_version` on startup, Pin Notes starts cleanly without clobbering pre-existing `session.ini` or `temp/*.md` files and preserves the original corrupt manifest once into `session.ini.bak` before committing the first subsequent session save.
- Never prompts *"Save changes?"* when closing a window or quitting the application.
- Deleting a **Temporary Note** or promoting it via `Save As...` always asks for explicit user confirmation. On confirmed `Save As...`, the note converts in place into an **Opened Note** bound to the saved path (updating `.md` ↔ `.txt` parsing and **Chapters Panel** visibility if saved as `.txt`) and its temporary file is cleaned up after atomic commit.

### 4.2 Opened Notes (`.md` / `.txt`) & External Modification Policy
- Opened via `File > Open` (in the Left Panel header menu) or drag-and-drop onto the **Main Window**.
- Opening a file path that is already tracked in **Opened Notes** (using case-insensitive canonical Windows path comparison) deduplicates and focuses the existing entry rather than creating a duplicate.
- **`Save As...` (`Ctrl+Shift+S`) on Opened Notes:** Prompts for confirmation, writes the new file, and rebinds the active `NoteId` in place (preserving any open **Pop-Out Note Window** and updating `.md` ↔ `.txt` parsing and **Chapters Panel** visibility). Saving onto an already-tracked path overwrites only after confirmation and merges/deduplicates onto that path rather than creating duplicate entries.
- Preserves each file's original **UTF-8 encoding (including any leading UTF-8 BOM) and line endings (`CRLF` vs. `LF`)** on every write-back (**Edit Mode** save or **View Mode** checkbox write-back; see [ADR-0004](adr/0004-zero-dep-persistence-and-line-endings.md)).
- Watched continuously on disk while tracked in the **Opened Notes** list (up to Windows' `WaitForMultipleObjects` cap of **62 unique parent directories**; if more than 62 directories are open simultaneously—or if directory watching goes offline—a non-blocking watcher warning banner informs the user in the **Main Window** and any **Pop-Out Note Windows**):
  - **Clean Note (`!dirty`):** If modified externally (e.g., by VS Code or Notepad++), Pin Notes automatically reloads the latest file contents from disk without prompting.
  - **Dirty Note (`dirty`):** If modified externally while the user has unsaved local edits in Pin Notes, local edits are preserved untouched and a non-blocking banner offers **Reload from Disk** (discarding unsaved local edits) or **Keep Local Edits** (until the user explicitly saves or resets).
  - **Missing Note:** If an **Opened Note** is deleted or moved externally, Pin Notes keeps the last-loaded buffer readable and flags the note as missing on disk rather than crashing or wiping the text. Pressing `Ctrl+S` recreates/saves at the original path (or prompts `Save As...` if the parent directory no longer exists). If the file reappears on disk externally, the Missing flag clears—auto-reloading if Clean or raising the external-change conflict banner if Dirty.

### 4.3 View Mode Task Checkboxes (`- [ ]` / `- [x]`)
- **View Mode Mutation Invariant:** Pin Notes is primarily a viewer; clicking a Markdown task checkbox (`- [ ]` ↔ `- [x]`) is the **sole approved mutation in View Mode** (all other content edits require switching to **Edit Mode**; see [ADR-0003](adr/0003-view-mode-checkbox-writeback.md)).
- Clicking a task checkbox in **View Mode** patches its source marker directly:
  - **Temporary Note:** Updates in memory and schedules/commits automatic persistence.
  - **Clean Note (Opened Note):** Updates in memory and **writes directly back to disk automatically** (preserving original line endings and suppressing self-triggered file-watcher reload loops).
  - **Dirty Note (Opened Note):** Updates only the in-memory dirty buffer so unrelated unsaved edits are never silently flushed to disk.
  - **Missing Note (Opened Note):** Updates only the in-memory buffer (transitioning to `Dirty + Missing`) without silently recreating a deleted file on disk.

---

## 5. Behavioral Contracts, Markdown Subset & Keyboard Shortcuts

### 5.1 Core Edge-Case Contracts
Canonical behavioral invariants enforced by automated tests across the spec:
- **Single-Instance Focus** (restoring from **Tray-Resident State** without demoting **Desktop-Pinned**; [§3.2](#32-system-tray--process-lifecycle)), **Duplicate File Open Deduplication** ([§4.2](#42-opened-notes-md--txt--external-modification-policy)), **Single Pop-Out Per Note & Delete/Close Cascading** ([§2.2](#22-main-window-3-panel-layout), [§2.3](#23-pop-out-note-window-right-click--open-as-window)), and **Empty-Note Auto-Edit Default** ([§2.2](#22-main-window-3-panel-layout)).

### 5.2 v1 Markdown Subset (`.md` Notes Only)
Supported in **View Mode** via `md4c` (CommonMark + GFM strikethrough & task-list extensions) + Direct2D/DirectWrite:
- Headings (`#`–`######`, feeding the **Chapters Panel**)
- Bold, italic, and strikethrough inline spans
- Inline code spans and fenced code blocks (rendered in `IBM Plex Mono`)
- Unordered and ordered lists (including nested lists)
- Interactive GFM task checkboxes (`- [ ]` / `- [x]`)
- Blockquotes, horizontal rules, and clickable hyperlinks (strictly allowlisted to ASCII case-insensitive `http://`, `https://`, and `mailto:` URLs `<= 32767` bytes with valid UTF-8, no outer spaces or ASCII control characters, and rejecting `http(s)://` paths with leading `/`, `\`, or spaces to block `file://`, UNC, and protocol-relative launches)
- *Explicitly deferred post-v1:* Markdown tables and embedded images.

### 5.3 Standard Keyboard Shortcuts
| Shortcut | Action | Scope |
| :--- | :--- | :--- |
| `Ctrl+N` | New **Temporary Note** | Main Window |
| `Ctrl+O` | Open File (`File > Open`) | Main Window |
| `Ctrl+S` | Save active **Opened Note** (or trigger `Save As...` for **Temporary Note**) | Active Window |
| `Ctrl+Shift+S` | `Save As...` (with confirmation prompt) | Active Window |
| `Ctrl+W` | Close active **Opened Note** from list / Close **Pop-Out Note Window** | Active Window |
| `Ctrl+E` | Toggle **View Mode** / **Edit Mode** (blocked on locked notes) | Active Window |
| `Ctrl+B` | Toggle **Left Panel** collapse | Main Window |
| `Ctrl+F` | Focus Keyword Search Bar (auto-expands collapsed Left Panel) | Main Window |
| `Ctrl+A` / `Ctrl+Backspace` / `Ctrl+Delete` | Select all / delete word left or right inside Search Bar | Search Bar |
| `Up` / `Down` / `Enter` / `Esc` | Step filtered notes / focus active note / clear search or return to active note | Search Bar |
| `Esc` | Cancel active splitter resize or note-reorder drag | Active Window |
| `Ctrl+\` | Toggle **Chapters Panel** collapse (`.md` notes only) | Active Window |
| `Ctrl+=` (`Ctrl+Shift+=`, Numpad `+`) / `Ctrl+-` (Numpad `-`) / `Ctrl+0` (Numpad `0`) | Increase / decrease / reset Viewer Font Size (`12px` default) | Active Window |
| `Ctrl+Shift+L` | Cycle per-window **Layer Mode** (`Normal` → `Always on Top` → `Desktop-Pinned`) | Active Window |
