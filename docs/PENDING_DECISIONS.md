# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-009

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-007` `[DIRECTION]` — Vendored `md4c` v0.5.2 Quirk: Sibling Task Checkbox After Tight List Item Ending in Nested Blockquote (`third_party/md4c`)**
  - **Area / Seam:** `third_party/md4c/md4c.c:L6196-L6197` (`core::MarkdownParser` task lists)
  - **What's Ready:** `core::MarkdownParser` parses all Slice 1.3 Markdown constructs and passes 29/29 scoped tests (95/95 full suite). For the specific input `- [ ] Buy groceries\n  > check pantry\n- [ ] Walk dog`, upstream `md4c` v0.5.2 checks the inner blockquote container before `md_leave_child_containers` runs and delivers `is_task == 0` for `Walk dog`.
  - **Human Action Needed:** Decide whether to (A) authorize a 1-line surgical patch to `third_party/md4c/md4c.c:6197` (documented with a `PATCHED` comment) + add a regression test, or (B) keep `third_party/md4c/` strictly unmodified and document this `md4c` v0.5.2 quirk in `docs/BUGS.md`.

- **`DEC-008` `[DIRECTION]` — HTML Entity Decoding in Markdown View Mode Text and Link Hrefs (`MarkdownParser` / Stage 3 `MarkdownRenderer`)**
  - **Area / Seam:** `src/core/MarkdownParser.cpp` / Stage 3 `MarkdownRenderer`
  - **What's Ready:** `MarkdownParser` currently propagates `md4c`'s verbatim `MD_TEXT_ENTITY` tokens in inline spans, headings, and link hrefs (e.g., `https://q.test/?a=1&amp;b=2`). `md4c` leaves HTML entity decoding to the host application.
  - **Human Action Needed:** Decide whether v1 **View Mode** and clickable link launches should decode common HTML entities (`&amp;`, `&lt;`, `&gt;`, `&quot;`, `&apos;`, `&nbsp;`, numeric/hex `&#...;`/`&#x...;`) into UTF-8 or keep `md4c`'s verbatim entity strings.
