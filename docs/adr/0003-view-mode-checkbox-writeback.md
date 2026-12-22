# View Mode Checkbox Write-Back as Sole View Mode Mutation

**Status:** accepted

Pin Notes is primarily a Markdown viewer, so **View Mode** remains strictly read-only except for one deliberate mutation: clicking a Markdown task checkbox (`- [ ]` ↔ `- [x]`) toggles the marker in place and writes back automatically on **Temporary Notes** and **Clean Notes**, while patching only the in-memory buffer on **Dirty Notes** and **Missing Notes** (so unrelated unsaved edits are never silently flushed and deleted files are never silently recreated on disk).

## Considered Options

- **Strictly Read-Only View Mode:** Forces switching to **Edit Mode** just to check off a daily to-do item, hurting the core sticky-note/to-do workflow.
- **Unconditional Disk Write on Dirty Opened Notes:** Risks silently persisting half-finished **Edit Mode** edits when the user only clicked a checkbox.

## Consequences

- No other inline editing features (e.g., WYSIWYG text editing) may be added to **View Mode** without a deliberate product change; full edits stay in **Edit Mode**.
- `MarkdownParser` must track exact byte offsets for every rendered task checkbox to guarantee surgical, non-destructive patching.
