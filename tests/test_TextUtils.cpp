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

TEST(TextUtils, IsSafeHyperlinkUrlAllowlistAndSecurityBoundaries) {
    // Allowed schemes (case-insensitive) and shortest valid payloads.
    CHECK(is_safe_hyperlink_url("http://a"));
    CHECK(is_safe_hyperlink_url("https://a"));
    CHECK(is_safe_hyperlink_url("mailto:a"));
    CHECK(is_safe_hyperlink_url("http://example.com"));
    CHECK(is_safe_hyperlink_url("https://example.com/path?x=1&y=2#top"));
    CHECK(is_safe_hyperlink_url("HTTP://EXAMPLE.COM"));
    CHECK(is_safe_hyperlink_url("HtTpS://sub.domain.org:8443/a"));
    CHECK(is_safe_hyperlink_url("mailto:hello@example.com"));
    CHECK(is_safe_hyperlink_url("MAILTO:user+tag@example.org?subject=Hi There"));

    // Rejected: empty, blanks, incomplete schemes, dangerous schemes, UNC/local paths.
    CHECK(!is_safe_hyperlink_url(""));
    CHECK(!is_safe_hyperlink_url("   "));
    CHECK(!is_safe_hyperlink_url("http://"));
    CHECK(!is_safe_hyperlink_url("https://"));
    CHECK(!is_safe_hyperlink_url("https://   "));
    CHECK(!is_safe_hyperlink_url("mailto:"));
    CHECK(!is_safe_hyperlink_url("mailto:   "));
    CHECK(!is_safe_hyperlink_url("http:/example.com"));
    CHECK(!is_safe_hyperlink_url("https:/example.com"));
    CHECK(!is_safe_hyperlink_url("mailt:a@b.com"));
    CHECK(!is_safe_hyperlink_url("http:///path"));
    CHECK(!is_safe_hyperlink_url("https://\\server\\share"));
    CHECK(!is_safe_hyperlink_url("file:///C:/Windows/win.ini"));
    CHECK(!is_safe_hyperlink_url("FILE://server/share"));
    CHECK(!is_safe_hyperlink_url("javascript:alert(1)"));
    CHECK(!is_safe_hyperlink_url("JavaScript:void(0)"));
    CHECK(!is_safe_hyperlink_url("cmd:/c calc.exe"));
    CHECK(!is_safe_hyperlink_url("ms-msdt:/id"));
    CHECK(!is_safe_hyperlink_url("\\\\server\\share\\file.exe"));
    CHECK(!is_safe_hyperlink_url("C:\\Windows\\System32\\calc.exe"));

    // Space rules: no outer spaces; http/https reject any spaces; mailto allows interior spaces.
    CHECK(!is_safe_hyperlink_url(" https://example.com"));
    CHECK(!is_safe_hyperlink_url("https://example.com "));
    CHECK(!is_safe_hyperlink_url("https://example.com/a b"));
    CHECK(!is_safe_hyperlink_url("mailto: a@b.com"));
    CHECK(!is_safe_hyperlink_url("mailto:a@b.com "));

    // Control characters (< 0x20, 0x7F) and invalid UTF-8 rejected everywhere.
    CHECK(!is_safe_hyperlink_url("https://example.com\n"));
    CHECK(!is_safe_hyperlink_url("https://example.com\r\n"));
    CHECK(!is_safe_hyperlink_url("https://example.com\tfoo"));
    CHECK(!is_safe_hyperlink_url("https://example.com/\x01"));
    CHECK(!is_safe_hyperlink_url("https://example.com/\x1F"));
    CHECK(!is_safe_hyperlink_url("mailto:a@b.com\x1F"));
    CHECK(!is_safe_hyperlink_url("mailto:a@b.com\x7F"));
    CHECK(!is_safe_hyperlink_url(std::string_view("http://\0a", 9u)));
    CHECK(!is_safe_hyperlink_url(std::string_view("https://example.com\0evil", 24u)));
    CHECK(!is_safe_hyperlink_url(std::string_view("mailto:a@b.com\0bad", 18u)));
    CHECK(!is_safe_hyperlink_url(std::string_view("https://example.com\x7F", 20u)));
    CHECK(!is_safe_hyperlink_url("https://example.com/\xFF"));
    CHECK(!is_safe_hyperlink_url("https://example.com/\xC0\xAF"));
    CHECK(!is_safe_hyperlink_url("https://example.com/\xED\xA0\x80"));

    // Exact 32767-byte length ceiling (ASCII and multi-byte UTF-8).
    auto make_padded = [](std::string_view prefix, char pad, std::size_t total_len) {
        std::string s(prefix);
        if (total_len > s.size()) {
            s.append(total_len - s.size(), pad);
        }
        return s;
    };
    for (const char* prefix : {"http://a/", "https://example.com/", "mailto:a@b.co?s="}) {
        CHECK(is_safe_hyperlink_url(make_padded(prefix, 'a', 32766u)));
        CHECK(is_safe_hyperlink_url(make_padded(prefix, 'a', 32767u)));
        CHECK(!is_safe_hyperlink_url(make_padded(prefix, 'a', 32768u)));
    }

    std::string utf8_32767("https://example.com/");
    for (std::size_t i = 0u; i < 16373u; ++i) {
        utf8_32767.append("\xC3\xA9", 2u);
    }
    utf8_32767.push_back('a');
    CHECK_EQ(utf8_32767.size(), std::size_t{32767});
    CHECK(is_safe_hyperlink_url(utf8_32767));

    std::string utf8_32768("https://example.com/");
    for (std::size_t i = 0u; i < 16374u; ++i) {
        utf8_32768.append("\xC3\xA9", 2u);
    }
    CHECK_EQ(utf8_32768.size(), std::size_t{32768});
    CHECK(!is_safe_hyperlink_url(utf8_32768));

    utf8_32767.back() = '\xC3';  // Truncated multi-byte sequence at the exact boundary
    CHECK(!is_safe_hyperlink_url(utf8_32767));

    // Control bytes placed at the final index 32766 of a 32767-byte URL.
    constexpr char kFinalControls[] = {'\0', '\x01', '\x1F', '\x7F'};
    for (char ctrl : kFinalControls) {
        std::string with_ctrl = make_padded("https://example.com/", 'a', 32767u);
        CHECK_EQ(with_ctrl.size(), std::size_t{32767});
        with_ctrl[32766u] = ctrl;
        CHECK(!is_safe_hyperlink_url(with_ctrl));
    }
}
