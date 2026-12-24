#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/Theme.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

TEST(Slice32_Boundaries, HitTestRect_ExactHalfOpenEdgesFloatOverflowAndMultiLineCheckbox) {
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    constexpr std::string_view kMd =
        "- [ ] alpha bravo charlie delta echo foxtrot golf hotel "
        "[Visit](https://example.org/edge)";
    const pin_notes::core::ParsedDocument md_doc =
        pin_notes::core::parse_markdown(kMd, pin_notes::core::NoteFormat::Markdown);
    REQUIRE(md_doc.ok);

    const pin_notes::ui::ViewLayout layout =
        renderer.build_layout(md_doc, pin_notes::core::NoteFormat::Markdown, kMd, 180.0f);
    REQUIRE(layout.checkbox_targets.size() == 1u);
    REQUIRE(!layout.link_targets.empty());
    REQUIRE(!layout.blocks.empty());

    const pin_notes::core::ParsedDocument plain_doc =
        pin_notes::core::parse_markdown(kMd, pin_notes::core::NoteFormat::PlainText);
    REQUIRE(plain_doc.ok);
    const pin_notes::ui::ViewLayout plain_layout =
        renderer.build_layout(plain_doc, pin_notes::core::NoteFormat::PlainText, kMd, 180.0f);
    REQUIRE(!plain_layout.blocks.empty());

    const float flt_max = std::numeric_limits<float>::max();
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    // Checkbox half-open rect edge, -0.0f, and finite-sum overflow probes.
    const pin_notes::ui::CheckboxHitTarget& cb = layout.checkbox_targets[0];
    const pin_notes::core::RectDip& cb_r = cb.rect;
    CHECK(!cb_r.empty());

    const float cb_in_x = std::nextafter(cb_r.x + cb_r.width, cb_r.x);
    const float cb_in_y = std::nextafter(cb_r.y + cb_r.height, cb_r.y);
    const float cb_out_left = std::nextafter(cb_r.x, -1.0f);
    const float cb_out_top = std::nextafter(cb_r.y, -1.0f);
    const float cb_right = cb_r.x + cb_r.width;
    const float cb_bottom = cb_r.y + cb_r.height;

    const auto cb_tl_pos = pin_notes::ui::hit_test_checkbox(layout, cb_r.x, cb_r.y, 0.0f);
    const auto cb_tl_neg = pin_notes::ui::hit_test_checkbox(layout, cb_r.x, cb_r.y, -0.0f);
    CHECK(cb_tl_pos.has_value());
    if (cb_tl_pos.has_value()) {
        CHECK_EQ(*cb_tl_pos, cb.mark_offset);
    }
    CHECK(cb_tl_neg.has_value());
    if (cb_tl_neg.has_value()) {
        CHECK_EQ(*cb_tl_neg, cb.mark_offset);
    }

    const auto cb_br_pos = pin_notes::ui::hit_test_checkbox(layout, cb_in_x, cb_in_y, 0.0f);
    const auto cb_br_neg = pin_notes::ui::hit_test_checkbox(layout, cb_in_x, cb_in_y, -0.0f);
    CHECK(cb_br_pos.has_value());
    if (cb_br_pos.has_value()) {
        CHECK_EQ(*cb_br_pos, cb.mark_offset);
    }
    CHECK(cb_br_neg.has_value());
    if (cb_br_neg.has_value()) {
        CHECK_EQ(*cb_br_neg, cb.mark_offset);
    }

    CHECK(!pin_notes::ui::hit_test_checkbox(layout, cb_out_left, cb_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(layout, cb_r.x, cb_out_top, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(layout, cb_right, cb_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(layout, cb_r.x, cb_bottom, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(layout, cb_r.x + 1.0f, flt_max, flt_max).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(layout, cb_r.x + 1.0f, -flt_max, -flt_max).has_value());

    // Wrapped task item line-2 gutter probe must miss.
    const pin_notes::ui::LaidOutBlock& task_block = layout.blocks[0];
    CHECK(task_block.is_task);
    CHECK(task_block.bounds.height > cb_r.height * 2.0f);
    const float gutter_x = cb_r.x + cb_r.width * 0.5f;
    const float line2_y = cb_r.y + cb_r.height + 6.0f;
    CHECK(!pin_notes::ui::hit_test_checkbox(layout, gutter_x, line2_y, 0.0f).has_value());

    // Link half-open rect edge, -0.0f, finite-sum overflow, and non-finite input probes.
    const pin_notes::ui::LinkHitTarget& lk = layout.link_targets[0];
    const pin_notes::core::RectDip& lk_r = lk.rect;
    CHECK(!lk_r.empty());
    CHECK_EQ(lk.href, std::string("https://example.org/edge"));

    const float lk_in_x = std::nextafter(lk_r.x + lk_r.width, lk_r.x);
    const float lk_in_y = std::nextafter(lk_r.y + lk_r.height, lk_r.y);
    const float lk_out_left = std::nextafter(lk_r.x, -1.0f);
    const float lk_out_top = std::nextafter(lk_r.y, -1.0f);
    const float lk_right = lk_r.x + lk_r.width;
    const float lk_bottom = lk_r.y + lk_r.height;

    const auto lk_tl_pos = pin_notes::ui::hit_test_link(layout, lk_r.x, lk_r.y, 0.0f);
    const auto lk_tl_neg = pin_notes::ui::hit_test_link(layout, lk_r.x, lk_r.y, -0.0f);
    CHECK(lk_tl_pos.has_value());
    if (lk_tl_pos.has_value()) {
        CHECK_EQ(*lk_tl_pos, std::string_view(lk.href));
    }
    CHECK(lk_tl_neg.has_value());
    if (lk_tl_neg.has_value()) {
        CHECK_EQ(*lk_tl_neg, std::string_view(lk.href));
    }

    const auto lk_br_pos = pin_notes::ui::hit_test_link(layout, lk_in_x, lk_in_y, 0.0f);
    const auto lk_br_neg = pin_notes::ui::hit_test_link(layout, lk_in_x, lk_in_y, -0.0f);
    CHECK(lk_br_pos.has_value());
    if (lk_br_pos.has_value()) {
        CHECK_EQ(*lk_br_pos, std::string_view(lk.href));
    }
    CHECK(lk_br_neg.has_value());
    if (lk_br_neg.has_value()) {
        CHECK_EQ(*lk_br_neg, std::string_view(lk.href));
    }

    CHECK(!pin_notes::ui::hit_test_link(layout, lk_out_left, lk_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(layout, lk_r.x, lk_out_top, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(layout, lk_right, lk_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(layout, lk_r.x, lk_bottom, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(layout, lk_r.x + 1.0f, flt_max, flt_max).has_value());
    CHECK(!pin_notes::ui::hit_test_link(layout, lk_r.x + 1.0f, -flt_max, -flt_max).has_value());

    const float non_finite_values[] = {qnan, pinf, ninf};
    for (float bad : non_finite_values) {
        CHECK(!pin_notes::ui::hit_test_link(layout, bad, lk_r.y, 0.0f).has_value());
        CHECK(!pin_notes::ui::hit_test_link(layout, lk_r.x, bad, 0.0f).has_value());
        CHECK(!pin_notes::ui::hit_test_link(layout, lk_r.x, lk_r.y, bad).has_value());
    }

    // PlainText layout must never yield checkbox or link hits at the same coordinates.
    CHECK(!pin_notes::ui::hit_test_checkbox(plain_layout, cb_r.x, cb_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(plain_layout, cb_in_x, cb_in_y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(plain_layout, gutter_x, line2_y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_checkbox(plain_layout, lk_r.x, lk_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(plain_layout, cb_r.x, cb_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(plain_layout, lk_r.x, lk_r.y, 0.0f).has_value());
    CHECK(!pin_notes::ui::hit_test_link(plain_layout, lk_in_x, lk_in_y, 0.0f).has_value());
}

TEST(Slice32_Boundaries, BuildLayout_NarrowViewportClampsAndQuoteDepthCap) {
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    constexpr std::string_view kMd =
        "```\n"
        "0123456789ABCDEFGH\n"
        "```\n"
        "\n"
        ">> ```\n"
        ">> 0123456789ABCDEFGH\n"
        ">> ```\n"
        "\n"
        ">>>>>>>>>> deep quote text\n"
        "\n"
        "- [x] task item\n"
        "\n"
        "999999999. ordered item\n";

    const pin_notes::core::ParsedDocument doc =
        pin_notes::core::parse_markdown(kMd, pin_notes::core::NoteFormat::Markdown);
    REQUIRE(doc.ok);

    bool saw_quoted_code = false;
    bool saw_depth10_quote = false;
    bool saw_max_ordered = false;
    for (const pin_notes::core::RenderBlock& src : doc.blocks) {
        if (src.kind == pin_notes::core::BlockKind::CodeBlock && src.quote_depth == 2u) {
            saw_quoted_code = true;
        }
        if (src.quote_depth == 10u) {
            saw_depth10_quote = true;
        }
        if (src.kind == pin_notes::core::BlockKind::ListItem && src.list_ordered &&
            src.list_number == 999999999u) {
            saw_max_ordered = true;
        }
    }
    CHECK(saw_quoted_code);
    CHECK(saw_depth10_quote);
    CHECK(saw_max_ordered);

    // Negative zero and subnormal viewport widths clamp cleanly to 64.0f.
    const pin_notes::ui::ViewLayout neg_zero_layout =
        renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, kMd, -0.0f);
    CHECK_EQ(neg_zero_layout.viewport_width_dip, 64.0f);
    CHECK(std::isfinite(neg_zero_layout.content_height_dip) &&
          neg_zero_layout.content_height_dip > 0.0f);

    const pin_notes::ui::ViewLayout denorm_layout = renderer.build_layout(
        doc, pin_notes::core::NoteFormat::Markdown, kMd, std::numeric_limits<float>::denorm_min());
    CHECK_EQ(denorm_layout.viewport_width_dip, 64.0f);
    CHECK(std::isfinite(denorm_layout.content_height_dip) &&
          denorm_layout.content_height_dip > 0.0f);

    constexpr float kViewportWidths[] = {64.0f, 96.0f};
    for (float vp_width : kViewportWidths) {
        const pin_notes::ui::ViewLayout layout =
            renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, kMd, vp_width);
        CHECK_EQ(layout.viewport_width_dip, vp_width);
        CHECK(std::isfinite(layout.content_height_dip) && layout.content_height_dip > 0.0f);

        std::size_t code_block_count = 0u;
        std::size_t task_item_count = 0u;
        for (const pin_notes::ui::LaidOutBlock& block : layout.blocks) {
            CHECK(block.quote_depth <= 8u);
            if (block.kind == pin_notes::core::BlockKind::CodeBlock && block.text_layout) {
                ++code_block_count;
            }
            if (block.kind == pin_notes::core::BlockKind::ListItem && block.is_task) {
                ++task_item_count;
            }
        }
        CHECK_EQ(code_block_count, std::size_t{2});
        CHECK_EQ(task_item_count, std::size_t{1});
    }
}

TEST(Slice32_Boundaries, BuildLayout_NarrowViewportCodeWellContainment) {
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    constexpr std::string_view kMd =
        "```\n"
        "0123456789ABCDEFGH\n"
        "```\n"
        "\n"
        ">> ```\n"
        ">> 0123456789ABCDEFGH\n"
        ">> ```\n";

    const pin_notes::core::ParsedDocument doc =
        pin_notes::core::parse_markdown(kMd, pin_notes::core::NoteFormat::Markdown);
    REQUIRE(doc.ok);

    constexpr float kViewportWidths[] = {64.0f, 96.0f};
    for (float vp_width : kViewportWidths) {
        const pin_notes::ui::ViewLayout layout =
            renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, kMd, vp_width);
        std::size_t code_block_count = 0u;
        for (const pin_notes::ui::LaidOutBlock& block : layout.blocks) {
            if (block.kind == pin_notes::core::BlockKind::CodeBlock && block.text_layout) {
                ++code_block_count;
                CHECK(block.text_origin_x + block.text_layout->GetMaxWidth() <=
                      block.well_rect.x + block.well_rect.width);
            }
        }
        CHECK_EQ(code_block_count, std::size_t{2});
    }
}

TEST(Slice32_Boundaries, BuildLayout_NarrowViewportTaskCheckboxNonOverlap) {
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    constexpr std::string_view kMd = "- [x] task item\n";
    const pin_notes::core::ParsedDocument doc =
        pin_notes::core::parse_markdown(kMd, pin_notes::core::NoteFormat::Markdown);
    REQUIRE(doc.ok);

    constexpr float kViewportWidths[] = {64.0f, 96.0f};
    for (float vp_width : kViewportWidths) {
        const pin_notes::ui::ViewLayout layout =
            renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, kMd, vp_width);
        std::size_t task_item_count = 0u;
        for (const pin_notes::ui::LaidOutBlock& block : layout.blocks) {
            if (block.kind == pin_notes::core::BlockKind::ListItem && block.is_task) {
                ++task_item_count;
                CHECK(block.checkbox_rect.x + block.checkbox_rect.width <= block.text_origin_x);
            }
        }
        CHECK_EQ(task_item_count, std::size_t{1});
    }
}

TEST(Slice32_Boundaries, BuildLayout_EmbeddedNulInvalidUtf8AndFourFlagComboOffsets) {
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    // Case A: Embedded NUL + 4-byte emoji + 3-byte CJK + 2-byte Latin + strike + 4-flag combo.
    static constexpr char kMdNul[] =
        "a\0b \xF0\x9F\x98\x80\xE4\xB8\xAD\xC3\xA9 ~~s~~ "
        "**_[`combo`](https://example.org/combo)_**";
    const std::string md_nul(kMdNul, sizeof(kMdNul) - 1u);

    const pin_notes::core::ParsedDocument doc =
        pin_notes::core::parse_markdown(md_nul, pin_notes::core::NoteFormat::Markdown);
    REQUIRE(doc.ok);

    const pin_notes::ui::ViewLayout layout =
        renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, md_nul, 600.0f);
    REQUIRE(!layout.blocks.empty());
    IDWriteTextLayout* tl = layout.blocks[0].text_layout.get();
    REQUIRE(tl != nullptr);

    BOOL has_strike = FALSE;
    CHECK(SUCCEEDED(tl->GetStrikethrough(9u, &has_strike, nullptr)));
    CHECK(has_strike != FALSE);

    BOOL has_underline = TRUE;
    CHECK(SUCCEEDED(tl->GetUnderline(10u, &has_underline, nullptr)));
    CHECK(has_underline == FALSE);

    has_underline = FALSE;
    CHECK(SUCCEEDED(tl->GetUnderline(12u, &has_underline, nullptr)));
    CHECK(has_underline != FALSE);

    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    CHECK(SUCCEEDED(tl->GetFontWeight(12u, &weight, nullptr)));
    CHECK_EQ(weight, DWRITE_FONT_WEIGHT_BOLD);

    DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL;
    CHECK(SUCCEEDED(tl->GetFontStyle(12u, &style, nullptr)));
    CHECK_EQ(style, DWRITE_FONT_STYLE_ITALIC);

    UINT32 family_len = 0u;
    CHECK(SUCCEEDED(tl->GetFontFamilyNameLength(12u, &family_len, nullptr)));
    std::wstring family_name(static_cast<std::size_t>(family_len) + 1u, L'\0');
    CHECK(SUCCEEDED(tl->GetFontFamilyName(12u, family_name.data(), family_len + 1u, nullptr)));
    family_name.resize(static_cast<std::size_t>(family_len));
    CHECK(family_name == fonts.mono_family_name());

    bool found_combo_link = false;
    for (const pin_notes::ui::LinkHitTarget& target : layout.link_targets) {
        if (target.href == "https://example.org/combo") {
            found_combo_link = true;
            break;
        }
    }
    CHECK(found_combo_link);

    // Case B: Synthetic RenderBlock with invalid UTF-8 span followed by Bold+Link span.
    pin_notes::core::ParsedDocument bad_doc{};
    bad_doc.ok = true;
    pin_notes::core::RenderBlock bad_block{};
    bad_block.kind = pin_notes::core::BlockKind::Paragraph;
    bad_block.inlines.push_back(pin_notes::core::InlineSpan{
        std::string("\xFF\xFE", 2u), pin_notes::core::InlineStyle::None, ""});
    bad_block.inlines.push_back(pin_notes::core::InlineSpan{
        "OK", pin_notes::core::InlineStyle::Bold | pin_notes::core::InlineStyle::Link,
        "https://example.org/ok"});
    bad_doc.blocks.push_back(std::move(bad_block));

    const pin_notes::ui::ViewLayout bad_layout =
        renderer.build_layout(bad_doc, pin_notes::core::NoteFormat::Markdown, "", 400.0f);
    REQUIRE(bad_layout.blocks.size() == 1u);
    IDWriteTextLayout* bad_tl = bad_layout.blocks[0].text_layout.get();
    REQUIRE(bad_tl != nullptr);

    BOOL bad_ul_0 = TRUE;
    CHECK(SUCCEEDED(bad_tl->GetUnderline(0u, &bad_ul_0, nullptr)));
    CHECK(bad_ul_0 == FALSE);

    BOOL bad_ul_1 = FALSE;
    CHECK(SUCCEEDED(bad_tl->GetUnderline(1u, &bad_ul_1, nullptr)));
    CHECK(bad_ul_1 != FALSE);

    DWRITE_FONT_WEIGHT bad_weight = DWRITE_FONT_WEIGHT_NORMAL;
    CHECK(SUCCEEDED(bad_tl->GetFontWeight(1u, &bad_weight, nullptr)));
    CHECK_EQ(bad_weight, DWRITE_FONT_WEIGHT_BOLD);

    bool found_ok_link = false;
    for (const pin_notes::ui::LinkHitTarget& target : bad_layout.link_targets) {
        if (target.href == "https://example.org/ok") {
            found_ok_link = true;
            break;
        }
    }
    CHECK(found_ok_link);

    // Case C: PlainText containing an embedded NUL byte.
    static constexpr char kPlainRaw[] = "top\0bottom";
    const std::string_view plain_sv(kPlainRaw, sizeof(kPlainRaw) - 1u);
    const pin_notes::core::ParsedDocument plain_doc =
        pin_notes::core::parse_markdown(plain_sv, pin_notes::core::NoteFormat::PlainText);
    REQUIRE(plain_doc.ok);

    const pin_notes::ui::ViewLayout plain_layout =
        renderer.build_layout(plain_doc, pin_notes::core::NoteFormat::PlainText, plain_sv, 400.0f);
    CHECK_EQ(plain_layout.blocks.size(), std::size_t{1});
    if (!plain_layout.blocks.empty()) {
        CHECK(static_cast<bool>(plain_layout.blocks[0].text_layout));
    }
    CHECK(std::isfinite(plain_layout.content_height_dip) &&
          plain_layout.content_height_dip > 0.0f);
}

TEST(Slice32_Boundaries, HyperlinkAllowlist_ExactLength32767ControlsInvalidUtf8AndHostlessPrefixes) {
    const auto make_padded = [](std::string_view prefix, char pad, std::size_t total_len) {
        std::string out(prefix);
        if (total_len > out.size()) {
            out.append(total_len - out.size(), pad);
        }
        return out;
    };

    // Exact length crossings 32766 -> 32767 -> 32768 for all three allowed schemes.
    struct SchemeSample {
        std::string_view prefix;
        char pad;
    };
    constexpr SchemeSample kSchemes[] = {
        {"http://a/", 'x'},
        {"https://example.com/", 'a'},
        {"mailto:a@b.co?s=", 'm'},
    };
    for (const SchemeSample& s : kSchemes) {
        const std::string len_32766 = make_padded(s.prefix, s.pad, 32766u);
        const std::string len_32767 = make_padded(s.prefix, s.pad, 32767u);
        const std::string len_32768 = make_padded(s.prefix, s.pad, 32768u);
        CHECK_EQ(len_32766.size(), std::size_t{32766});
        CHECK_EQ(len_32767.size(), std::size_t{32767});
        CHECK_EQ(len_32768.size(), std::size_t{32768});
        CHECK(pin_notes::ui::is_safe_hyperlink_url(len_32766));
        CHECK(pin_notes::ui::is_safe_hyperlink_url(len_32767));
        CHECK(!pin_notes::ui::is_safe_hyperlink_url(len_32768));
    }

    // Multi-byte UTF-8 boundary at 32767 bytes.
    std::string utf8_32767("https://example.com/");
    for (std::size_t i = 0u; i < 16373u; ++i) {
        utf8_32767.append("\xC3\xA9", 2u);
    }
    utf8_32767.push_back('a');
    CHECK_EQ(utf8_32767.size(), std::size_t{32767});
    CHECK(pin_notes::ui::is_safe_hyperlink_url(utf8_32767));

    std::string utf8_32768("https://example.com/");
    for (std::size_t i = 0u; i < 16374u; ++i) {
        utf8_32768.append("\xC3\xA9", 2u);
    }
    CHECK_EQ(utf8_32768.size(), std::size_t{32768});
    CHECK(!pin_notes::ui::is_safe_hyperlink_url(utf8_32768));

    std::string utf8_truncated("https://example.com/");
    for (std::size_t i = 0u; i < 16373u; ++i) {
        utf8_truncated.append("\xC3\xA9", 2u);
    }
    utf8_truncated.push_back('\xC3');
    CHECK_EQ(utf8_truncated.size(), std::size_t{32767});
    CHECK(!pin_notes::ui::is_safe_hyperlink_url(utf8_truncated));

    // Control bytes placed at the final index 32766 of a 32767-byte URL.
    constexpr char kFinalControls[] = {'\0', '\x01', '\x1F', '\x7F'};
    for (char ctrl : kFinalControls) {
        std::string with_ctrl = make_padded("https://example.com/", 'a', 32767u);
        CHECK_EQ(with_ctrl.size(), std::size_t{32767});
        with_ctrl[32766u] = ctrl;
        CHECK(!pin_notes::ui::is_safe_hyperlink_url(with_ctrl));
    }

    // Shortest valid URLs and mailto: space rules.
    CHECK(pin_notes::ui::is_safe_hyperlink_url("http://a"));
    CHECK(pin_notes::ui::is_safe_hyperlink_url("https://a"));
    CHECK(pin_notes::ui::is_safe_hyperlink_url("mailto:a"));
    CHECK(pin_notes::ui::is_safe_hyperlink_url("mailto:a@b.com?subject=Hi There"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("mailto: a@b.com"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("mailto:a@b.com "));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://example.com/a b"));

    // 1-char-short prefixes, hostless/backslash bypasses, controls, and invalid UTF-8.
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("http:/example.com"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https:/example.com"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("mailt:a@b.com"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("http:///path"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://\\server\\share"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url(std::string_view("http://\0a", 9u)));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://example.com/\x01"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://example.com/\x1F"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("mailto:a@b.com\x1F"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("mailto:a@b.com\x7F"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url(std::string_view("mailto:a@b.com\0bad", 18u)));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://example.com/\xFF"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://example.com/\xC0\xAF"));
    CHECK(!pin_notes::ui::is_safe_hyperlink_url("https://example.com/\xED\xA0\x80"));

    // open_hyperlink is invoked STRICTLY ONLY on rejected payloads (never invokes ShellExecuteW).
    const std::string too_long_https = make_padded("https://example.com/", 'a', 32768u);
    CHECK(!pin_notes::ui::open_hyperlink(too_long_https));
    CHECK(!pin_notes::ui::open_hyperlink("http:///path"));
    CHECK(!pin_notes::ui::open_hyperlink("https://\\server\\share"));
    CHECK(!pin_notes::ui::open_hyperlink("https://example.com/\xFF"));
    CHECK(!pin_notes::ui::open_hyperlink("https://example.com/a b"));
    CHECK(!pin_notes::ui::open_hyperlink("mailto: a@b.com"));
    CHECK(!pin_notes::ui::open_hyperlink("mailto:a@b.com\x1F"));
}

TEST(Slice32_Boundaries, BuildLayout_NarrowAndDeepNonTaskListMarkersNoOverlapOrBleed) {
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    constexpr std::string_view kMd =
        "- bullet item\n"
        "999999999. wide ordered item\n";
    const pin_notes::core::ParsedDocument doc =
        pin_notes::core::parse_markdown(kMd, pin_notes::core::NoteFormat::Markdown);
    REQUIRE(doc.ok);

    constexpr float kNarrowWidths[] = {64.0f, 96.0f};
    for (float vp_width : kNarrowWidths) {
        const pin_notes::ui::ViewLayout layout =
            renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, kMd, vp_width);
        REQUIRE(layout.blocks.size() == 2u);
        for (const pin_notes::ui::LaidOutBlock& blk : layout.blocks) {
            REQUIRE(blk.kind == pin_notes::core::BlockKind::ListItem);
            REQUIRE(static_cast<bool>(blk.marker_layout));
            CHECK(blk.text_origin_x > blk.marker_origin_x);
            CHECK(blk.marker_origin_x + blk.marker_layout->GetMaxWidth() <= blk.text_origin_x);

            DWRITE_TEXT_METRICS m_metrics{};
            REQUIRE(SUCCEEDED(blk.marker_layout->GetMetrics(&m_metrics)));
            CHECK(blk.bounds.height >= m_metrics.height);
        }
    }

    // Deeply nested non-task list items (list_depth >= 10) at 280 DIPs must also never overlap.
    pin_notes::core::ParsedDocument deep_doc{};
    deep_doc.ok = true;
    for (bool ordered : {false, true}) {
        pin_notes::core::RenderBlock item{};
        item.kind = pin_notes::core::BlockKind::ListItem;
        item.list_depth = 12u;
        item.enclosing_list_count = 13u;
        item.list_ordered = ordered;
        item.list_number = ordered ? 999999999u : 0u;
        item.inlines.push_back(
            pin_notes::core::InlineSpan{"deep text", pin_notes::core::InlineStyle::None, ""});
        deep_doc.blocks.push_back(std::move(item));
    }

    const pin_notes::ui::ViewLayout deep_layout =
        renderer.build_layout(deep_doc, pin_notes::core::NoteFormat::Markdown, "", 280.0f);
    REQUIRE(deep_layout.blocks.size() == 2u);
    for (const pin_notes::ui::LaidOutBlock& blk : deep_layout.blocks) {
        REQUIRE(static_cast<bool>(blk.marker_layout));
        CHECK(blk.text_origin_x > blk.marker_origin_x);
        CHECK(blk.marker_origin_x + blk.marker_layout->GetMaxWidth() <= blk.text_origin_x);

        DWRITE_TEXT_METRICS m_metrics{};
        REQUIRE(SUCCEEDED(blk.marker_layout->GetMetrics(&m_metrics)));
        CHECK(blk.bounds.height >= m_metrics.height);
    }
}

TEST(Slice32_Boundaries, Render_NonFiniteViewportGuardAndOutOfRangeHeadingIndex) {
    auto d2d = pin_notes::test_platform::create_d2d_factory();
    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const pin_notes::ui::MarkdownRenderer renderer(dwrite.get(), &fonts);

    // Out-of-range ChapterHeading::block_index yields layout.content_height_dip safely.
    pin_notes::core::ParsedDocument doc{};
    doc.ok = true;
    pin_notes::core::RenderBlock para{};
    para.kind = pin_notes::core::BlockKind::Paragraph;
    para.inlines.push_back(
        pin_notes::core::InlineSpan{"Hello", pin_notes::core::InlineStyle::None, ""});
    doc.blocks.push_back(std::move(para));
    doc.headings.push_back(pin_notes::core::ChapterHeading{1u, "Orphan", 99u});

    const pin_notes::ui::ViewLayout layout =
        renderer.build_layout(doc, pin_notes::core::NoteFormat::Markdown, "", 320.0f);
    const auto h0 = pin_notes::ui::heading_scroll_y(layout, 0u);
    REQUIRE(h0.has_value());
    CHECK_EQ(*h0, layout.content_height_dip);

    // Non-finite viewport_dip must be a complete no-op (zero pixel or transform mutation).
    constexpr int kW = 64;
    constexpr int kH = 48;
    pin_notes::platform::UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
    REQUIRE(static_cast<bool>(dc));
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kW;
    bmi.bmiHeader.biHeight = -kH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* raw_bits = nullptr;
    pin_notes::platform::UniqueGdiObject<HBITMAP> bmp(
        ::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
    REQUIRE(static_cast<bool>(bmp));
    REQUIRE(raw_bits != nullptr);
    const HGDIOBJ prev_bmp = ::SelectObject(dc.get(), bmp.get());
    REQUIRE(prev_bmp != nullptr && prev_bmp != HGDI_ERROR);

    auto* pixels = static_cast<std::uint8_t*>(raw_bits);
    for (int i = 0; i < kW * kH; ++i) {
        pixels[i * 4 + 0] = 0x5Au;  // B
        pixels[i * 4 + 1] = 0xA5u;  // G
        pixels[i * 4 + 2] = 0x3Cu;  // R
        pixels[i * 4 + 3] = 0xFFu;  // A
    }

    auto rt = pin_notes::ui::create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    const RECT bind_rc{0, 0, kW, kH};
    REQUIRE(SUCCEEDED(rt->BindDC(dc.get(), &bind_rc)));

    const D2D1_MATRIX_3X2_F sentinel_xform = D2D1::Matrix3x2F::Translation(7.0f, 11.0f);
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    const pin_notes::core::RectDip bad_viewports[] = {
        {qnan, 0.0f, 64.0f, 48.0f},
        {0.0f, pinf, 64.0f, 48.0f},
        {0.0f, 0.0f, ninf, 48.0f},
        {0.0f, 0.0f, 64.0f, qnan},
        {0.0f, 0.0f, pinf, 48.0f},
    };

    rt->BeginDraw();
    rt->SetTransform(sentinel_xform);
    for (const pin_notes::core::RectDip& vp : bad_viewports) {
        renderer.render(rt.get(), layout, vp, 0.0f);
        D2D1_MATRIX_3X2_F after{};
        rt->GetTransform(&after);
        CHECK_EQ(after._11, sentinel_xform._11);
        CHECK_EQ(after._12, sentinel_xform._12);
        CHECK_EQ(after._21, sentinel_xform._21);
        CHECK_EQ(after._22, sentinel_xform._22);
        CHECK_EQ(after._31, sentinel_xform._31);
        CHECK_EQ(after._32, sentinel_xform._32);
    }
    REQUIRE(SUCCEEDED(rt->EndDraw()));

    for (int i = 0; i < kW * kH; ++i) {
        CHECK_EQ(pixels[i * 4 + 0], static_cast<std::uint8_t>(0x5Au));
        CHECK_EQ(pixels[i * 4 + 1], static_cast<std::uint8_t>(0xA5u));
        CHECK_EQ(pixels[i * 4 + 2], static_cast<std::uint8_t>(0x3Cu));
    }

    ::SelectObject(dc.get(), prev_bmp);
}
