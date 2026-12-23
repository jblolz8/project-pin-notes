# Pin Notes — Known Bugs & Upstream Limitations

**Next ID:** BUG-002

## Open

- **`BUG-001` `[UPSTREAM / KNOWN LIMITATION]` — Sibling Task Checkbox Immediately After Tight List Item Ending in Nested Blockquote (`third_party/md4c`)**
  - **Area:** `third_party/md4c/md4c.c:L6196-L6197` (`core::MarkdownParser` task lists)
  - **Symptom:** For the exact input pattern `- [ ] Buy groceries\n  > check pantry\n- [ ] Walk dog`, upstream `md4c` v0.5.2 inspects the inner blockquote container before `md_leave_child_containers` runs and reports `is_task == 0` for `Walk dog`.
  - **Status:** Intentionally left unpatched in vendored `third_party/md4c/` (MIT v0.5.2) to preserve clean upstream upgrades (`DEC-007`). Adding a blank line before the sibling item avoids the quirk.

## Resolved

_(None yet.)_
