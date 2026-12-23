# Pending Decisions (Human-Agency Parking Lot)

**Next ID:** DEC-007

Open creative, visual, UX, and product-direction decisions reserved for human direction. Autonomous workflows (**Foundry**, Councils) must **never** guess or hardcode assumptions in these areas until resolved here.

---

- **`DEC-005` `[DIRECTION]` — `save_session` Upfront Validation Scope for Non-Structural Snapshot Issues (`SessionPersistence`)**
  - **Area / Seam:** `src/core/SessionPersistence.cpp` (`save_session`)
  - **What's Ready:** `save_session` currently validates `SessionIO::write_atomic`, `format_version == 1`, valid non-zero unique `NoteId`s, `NoteKind::Temporary` in `temp_notes`, and valid UTF-8 strings; `load_session` cleanly repairs/deduplicates any non-structural anomalies on read.
  - **Human Action Needed:** Decide whether `save_session` should reject blank/canonically duplicate opened paths, orphaned/duplicate popouts, `next_note_id == 0`, or non-positive bounds upfront, or keep the current Slice 1.2 structural/UTF-8 validation contract and rely on `load_session` recovery.

- **`DEC-006` `[DIRECTION]` — Return Type of `save_temp_note` and `delete_temp_note_file` (`SessionPersistence`)**
  - **Area / Seam:** `src/core/SessionPersistence.hpp` (`save_temp_note`, `delete_temp_note_file`)
  - **What's Ready:** Both helpers currently return `bool` and pass all SessionPersistence unit tests under the Slice 1.2 contract.
  - **Human Action Needed:** Confirm whether to keep `bool` return types per Slice 1.2 contract or change them to a rich diagnostic result struct.
