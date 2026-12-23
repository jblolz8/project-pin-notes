#include "TestFramework.hpp"
#include "core/TextUtils.hpp"

#include <string>

using namespace pin_notes::core;

TEST(TextUtils, Utf8ValidationAcceptsValidSequences) {
    CHECK(is_valid_utf8(""));
    CHECK(is_valid_utf8("Hello, Pin Notes!\r\n"));
    CHECK(is_valid_utf8("Caf\xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x93\x8C"));  // Café ✓ 📌
    CHECK(is_valid_utf8("\xF4\x8F\xBF\xBF"));                           // U+10FFFF max valid
}

TEST(TextUtils, Utf8ValidationRejectsInvalidSequences) {
    CHECK(!is_valid_utf8("\x80"));                  // Stray continuation
    CHECK(!is_valid_utf8("\xC0\xAF"));              // Overlong '/'
    CHECK(!is_valid_utf8("\xC1\xBF"));              // Overlong 2-byte
    CHECK(!is_valid_utf8("\xE0\x80\xAF"));          // Overlong 3-byte
    CHECK(!is_valid_utf8("\xED\xA0\x80"));          // UTF-16 high surrogate U+D800
    CHECK(!is_valid_utf8("\xED\xBF\xBF"));          // UTF-16 low surrogate U+DFFF
    CHECK(!is_valid_utf8("\xF0\x80\x80\xAF"));      // Overlong 4-byte
    CHECK(!is_valid_utf8("\xF4\x90\x80\x80"));      // Beyond U+10FFFF
    CHECK(!is_valid_utf8("\xE2\x9C"));              // Truncated 3-byte
    CHECK(!is_valid_utf8("abc\xFF"));               // Invalid byte 0xFF
}

TEST(TextUtils, Utf8BomSplitAndJoinRoundTrip) {
    const std::string with_bom = "\xEF\xBB\xBF# Title\r\n";
    const auto split = split_utf8_bom(with_bom);
    CHECK(split.has_bom);
    CHECK_EQ(split.body, std::string_view("# Title\r\n"));
    CHECK_EQ(join_utf8_bom(split.body, split.has_bom), with_bom);

    const std::string without_bom = "# Title\n";
    const auto split2 = split_utf8_bom(without_bom);
    CHECK(!split2.has_bom);
    CHECK_EQ(split2.body, std::string_view("# Title\n"));
    CHECK_EQ(join_utf8_bom(split2.body, split2.has_bom), without_bom);
}

TEST(TextUtils, LineEndingDetectionAndCrRoundTrip) {
    CHECK_EQ(detect_line_ending(""), LineEnding::Crlf);
    CHECK_EQ(detect_line_ending("single line"), LineEnding::Crlf);
    CHECK_EQ(detect_line_ending("a\r\nb\r\n"), LineEnding::Crlf);
    CHECK_EQ(detect_line_ending("a\nb\n"), LineEnding::Lf);
    CHECK_EQ(detect_line_ending("a\r\nb\nc"), LineEnding::Mixed);
    CHECK_EQ(detect_line_ending("a\rb"), LineEnding::Mixed);

    CHECK_EQ(normalize_to_cr("a\r\nb\nc"), std::string("a\rb\rc"));
    CHECK_EQ(restore_from_cr("a\rb\rc", LineEnding::Crlf), std::string("a\r\nb\r\nc"));
    CHECK_EQ(restore_from_cr("a\rb\rc", LineEnding::Lf), std::string("a\nb\nc"));
    CHECK_EQ(restore_from_cr("a\rb\rc", LineEnding::Mixed), std::string("a\r\nb\r\nc"));
}

TEST(TextUtils, BlankDetection) {
    CHECK(is_blank_utf8(""));
    CHECK(is_blank_utf8("   \t\r\n  "));
    CHECK(is_blank_utf8("\xC2\xA0\xE3\x80\x80"));
    CHECK(!is_blank_utf8("  x  "));
}

TEST(TextUtils, DetectNoteFormat) {
    CHECK_EQ(detect_note_format(NoteKind::Temporary, "anything.txt"), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Temporary, ".txt"), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "todo.md"), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "notes.txt"), NoteFormat::PlainText);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "C:\\Docs\\NOTES.TXT"), NoteFormat::PlainText);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "README"), NoteFormat::Markdown);
    // Adversarial suffix boundaries
    CHECK_EQ(detect_note_format(NoteKind::Opened, ""), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "txt"), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, ".txt"), NoteFormat::PlainText);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "a.TxT"), NoteFormat::PlainText);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "notes.md.txt"), NoteFormat::PlainText);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "notes.txt.md"), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "notes.txt "), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "notes.txt/"), NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, std::string_view("a.txt\0", 6)),
             NoteFormat::Markdown);
    CHECK_EQ(detect_note_format(NoteKind::Opened, "caf\xC3\xA9.TXT"), NoteFormat::PlainText);
    // U+2024 one dot leader (non-ASCII lookalike for '.')
    CHECK_EQ(detect_note_format(NoteKind::Opened, "note\xE2\x80\xA4" "txt"), NoteFormat::Markdown);
}

TEST(TextUtils, CanonicalWindowsPathAndFilename) {
    CHECK_EQ(canonicalize_windows_path_key_utf8("C:/Users/Test/../Notes/./Todo.MD"),
             std::string("c:\\users\\notes\\todo.md"));
    CHECK_EQ(canonicalize_windows_path_key_utf8("\\\\Server\\Share\\sub\\..\\file.txt"),
             std::string("\\\\server\\share\\file.txt"));
    CHECK_EQ(canonicalize_windows_path_key_utf8("C:\\"), std::string("c:\\"));
    CHECK_EQ(canonicalize_windows_path_key_utf8("C:/A/B/"), std::string("c:\\a\\b"));
    CHECK_EQ(extract_filename_utf8("C:\\Docs\\todo.md"), std::string("todo.md"));
    CHECK_EQ(extract_filename_utf8("C:/Docs/notes.txt/"), std::string("notes.txt"));
    CHECK_EQ(extract_filename_utf8("plain.md"), std::string("plain.md"));
}

TEST(TextUtils, CanonicalWindowsPathExtendedLengthPrefixes) {
    CHECK_EQ(canonicalize_windows_path_key_utf8("\\\\?\\C:\\Users\\Test\\..\\Notes\\Todo.MD"),
             canonicalize_windows_path_key_utf8("C:\\Users\\Notes\\todo.md"));
    CHECK_EQ(canonicalize_windows_path_key_utf8("//?/C:/Notes/./Todo.md"),
             std::string("c:\\notes\\todo.md"));
    CHECK_EQ(canonicalize_windows_path_key_utf8("\\\\?\\UNC\\Server\\Share\\sub\\..\\file.txt"),
             canonicalize_windows_path_key_utf8("\\\\Server\\Share\\file.txt"));
    CHECK_EQ(canonicalize_windows_path_key_utf8("\\\\?\\unc\\Server\\Share\\a.md"),
             std::string("\\\\server\\share\\a.md"));
}

TEST(TextUtils, PatchTaskCheckboxBoundsAndFlipping) {
    std::string doc = "- [ ] buy milk\r\n- [X] done\n";
    CHECK(patch_task_checkbox(doc, 3));
    CHECK_EQ(doc, std::string("- [x] buy milk\r\n- [X] done\n"));
    CHECK(patch_task_checkbox(doc, 3));
    CHECK_EQ(doc, std::string("- [ ] buy milk\r\n- [X] done\n"));
    CHECK(patch_task_checkbox(doc, 19));
    CHECK_EQ(doc, std::string("- [ ] buy milk\r\n- [ ] done\n"));

    // Out-of-bounds or non-checkbox offsets rejected cleanly without mutation
    const std::string before = doc;
    CHECK(!patch_task_checkbox(doc, 0));
    CHECK(!patch_task_checkbox(doc, doc.size()));
    CHECK(!patch_task_checkbox(doc, doc.size() - 1));
    CHECK(!patch_task_checkbox(doc, 2));
    CHECK_EQ(doc, before);
}

TEST(TextUtils, Fnv1aDeterministic) {
    CHECK_EQ(fnv1a_64("abc"), fnv1a_64("abc"));
    CHECK(fnv1a_64("abc") != fnv1a_64("abd"));
}
