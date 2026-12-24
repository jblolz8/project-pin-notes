# Pin Notes — Known Bugs & Upstream Limitations

**Next ID:** BUG-003

## Open

- **`BUG-001` `[UPSTREAM / KNOWN LIMITATION]` — Sibling Task Checkbox Immediately After Tight List Item Ending in Nested Blockquote (`third_party/md4c`)**
  - **Area:** `third_party/md4c/md4c.c:L6196-L6197` (`core::MarkdownParser` task lists)
  - **Symptom:** For the exact input pattern `- [ ] Buy groceries\n  > check pantry\n- [ ] Walk dog`, upstream `md4c` v0.5.2 inspects the inner blockquote container before `md_leave_child_containers` runs and reports `is_task == 0` for `Walk dog`.
  - **Status:** Intentionally left unpatched in vendored `third_party/md4c/` (MIT v0.5.2) to preserve clean upstream upgrades (`DEC-007`). Adding a blank line before the sibling item avoids the quirk.

- **`BUG-002` `[UPSTREAM / KNOWN LIMITATION]` — `RICHEDIT50W` Canonicalizes Unicode Line/Paragraph Separators (`U+2028`/`U+2029`) on User-Edited Notes**
  - **Area:** `src/ui/NoteEditorHost.cpp` (`Msftedit.dll` / `RICHEDIT50W` Edit Mode)
  - **Symptom:** Windows `RICHEDIT50W` internally translates Unicode Line Separator (`U+2028`) to vertical tab (`\v`) and Paragraph Separator (`U+2029`) to carriage return (`\r`). Untouched notes never false-dirty (`loaded_cr_text_` syncs to RichEdit's canonicalized buffer on load), so only notes subsequently edited by the user emit `\v` and the target line ending (`CRLF`/`LF`) in place of `U+2028`/`U+2029`.
  - **Status:** Accepted upstream Windows `RICHEDIT50W` limitation for v1 (resolved `DEC-017`).

## Resolved

_(None yet.)_
