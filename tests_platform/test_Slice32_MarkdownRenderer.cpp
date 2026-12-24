#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {

using pin_notes::core::BlockKind;
using pin_notes::core::NoteFormat;
using pin_notes::core::ParsedDocument;
using pin_notes::core::RectDip;
using pin_notes::core::parse_markdown;
using pin_notes::core::patch_task_checkbox;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::ui::CheckboxHitTarget;
using pin_notes::ui::FontLoader;
using pin_notes::ui::LinkHitTarget;
using pin_notes::ui::MarkdownRenderer;
using pin_notes::ui::Theme;
using pin_notes::ui::ViewLayout;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::heading_scroll_y;
using pin_notes::ui::hit_test_checkbox;
using pin_notes::ui::hit_test_link;
using pin_notes::ui::is_safe_hyperlink_url;
using pin_notes::ui::open_hyperlink;

UniqueComPtr<ID2D1Factory> create_d2d_factory() noexcept {
    UniqueComPtr<ID2D1Factory> factory{};
    const HRESULT hr = ::D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, factory.put_void());
    if (FAILED(hr)) {
        return {};
    }
    return factory;
}

struct OffscreenBgraCanvas {
    int width = 0;
    int height = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> dib{};
    HGDIOBJ old_bmp = nullptr;
    const std::uint8_t* pixels = nullptr;

    OffscreenBgraCanvas(int w, int h) noexcept : width(w), height(h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;  // Top-down BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        dib.reset(::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!dib || bits == nullptr) {
            dib.reset();
            return;
        }
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc) {
            dib.reset();
            return;
        }
        const HGDIOBJ prev = ::SelectObject(dc.get(), dib.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            dc.reset();
            dib.reset();
            return;
        }
        old_bmp = prev;
        pixels = static_cast<const std::uint8_t*>(bits);
    }

    ~OffscreenBgraCanvas() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
            old_bmp = nullptr;
        }
    }

    OffscreenBgraCanvas(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas& operator=(const OffscreenBgraCanvas&) = delete;

    bool valid() const noexcept { return dc && dib && pixels != nullptr; }

    struct Rgb {
        std::uint8_t r = 0;
        std::uint8_t g = 0;
        std::uint8_t b = 0;
    };

    Rgb pixel_at(int x, int y) const noexcept {
        if (!valid() || x < 0 || y < 0 || x >= width || y >= height) {
            return {};
        }
        const std::size_t off =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
             static_cast<std::size_t>(x)) *
            4u;
        return Rgb{pixels[off + 2u], pixels[off + 1u], pixels[off + 0u]};
    }
};

struct PixelStats {
    std::size_t white_bg = 0;
    std::size_t dark_ink = 0;
    std::size_t code_well = 0;
    std::size_t hyperlink_blue = 0;
    std::size_t checkbox_navy = 0;
    std::size_t quote_bg_or_bar = 0;
};

PixelStats inspect_canvas(const OffscreenBgraCanvas& canvas,
                          int x0,
                          int y0,
                          int x1,
                          int y1) noexcept {
    PixelStats s{};
    const int cx0 = std::max(0, x0);
    const int cy0 = std::max(0, y0);
    const int cx1 = std::min(canvas.width, x1);
    const int cy1 = std::min(canvas.height, y1);
    for (int y = cy0; y < cy1; ++y) {
        for (int x = cx0; x < cx1; ++x) {
            const auto p = canvas.pixel_at(x, y);
            if (p.r == 255 && p.g == 255 && p.b == 255) {
                ++s.white_bg;
            }
            if (p.r < 70 && p.g < 70 && p.b < 70) {
                ++s.dark_ink;
            }
            // Code well bg is RGB(244, 242, 236)
            if (p.r >= 240 && p.r <= 248 && p.g >= 238 && p.g <= 246 && p.b >= 232 &&
                p.b <= 240) {
                ++s.code_well;
            }
            // Hyperlink blue is RGB(0, 0, 238) (allow ClearType antialiasing fringe)
            if (p.b >= 170 && p.r < 90 && p.g < 90) {
                ++s.hyperlink_blue;
            }
            // Checkbox checkmark navy is RGB(0, 0, 128)
            if (p.b >= 95 && p.b <= 165 && p.r < 45 && p.g < 45) {
                ++s.checkbox_navy;
            }
            // Blockquote bg RGB(247, 245, 240) or bar RGB(128, 128, 128)
            if ((p.r >= 244 && p.r <= 250 && p.g >= 242 && p.g <= 248 && p.b >= 237 &&
                 p.b <= 243) ||
                (p.r >= 120 && p.r <= 136 && p.g >= 120 && p.g <= 136 && p.b >= 120 &&
                 p.b <= 136)) {
                ++s.quote_bg_or_bar;
            }
        }
    }
    return s;
}

}  // namespace

TEST(Slice32_MarkdownRenderer, ViewLayoutIsMoveOnlyAndDcRenderTargetUsesBgraClearType) {
    static_assert(!std::is_copy_constructible_v<ViewLayout>);
    static_assert(!std::is_copy_assignable_v<ViewLayout>);
    static_assert(std::is_move_constructible_v<ViewLayout>);
    static_assert(std::is_move_assignable_v<ViewLayout>);

    CHECK(!static_cast<bool>(create_dc_render_target(nullptr)));

    UniqueComPtr<ID2D1Factory> d2d = create_d2d_factory();
    REQUIRE(static_cast<bool>(d2d));

    UniqueComPtr<ID2D1DCRenderTarget> rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));

    const D2D1_PIXEL_FORMAT pf = rt->GetPixelFormat();
    CHECK_EQ(pf.format, DXGI_FORMAT_B8G8R8A8_UNORM);
    CHECK_EQ(pf.alphaMode, D2D1_ALPHA_MODE_IGNORE);
    CHECK_EQ(rt->GetTextAntialiasMode(), D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
}

TEST(Slice32_MarkdownRenderer, FullMarkdownLayoutBuildsAllV1ElementsAndAlignsHeadings) {
    UniqueComPtr<IDWriteFactory> dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    const std::string md =
        "# Title One\n\n"
        "Paragraph with **bold**, *italic*, ~~strike~~, `inline_code()`, and "
        "[Example](https://example.com/docs).\n\n"
        "## Section Two\n\n"
        "> Quoted text\n"
        ">> Nested quote\n\n"
        "- Unordered A\n"
        "  - Nested B\n"
        "1. Ordered First\n"
        "2. Ordered Second\n\n"
        "- [ ] Unchecked Task\n"
        "- [x] Checked Task\n\n"
        "```cpp\n"
        "int main() { return 0; }\n"
        "```\n\n"
        "---\n\n"
        "### Subsection Three\n";

    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.headings.size() == 3u);
    REQUIRE(doc.checkboxes.size() == 2u);

    ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 640.0f);
    CHECK_EQ(layout.format, NoteFormat::Markdown);
    CHECK_EQ(layout.viewport_width_dip, 640.0f);
    CHECK(layout.content_height_dip > 100.0f);
    CHECK_EQ(layout.blocks.size(), doc.blocks.size());

    // Headings aligned 1:1 with doc.headings and strictly increasing Y offsets.
    REQUIRE(layout.heading_y_offsets.size() == 3u);
    const auto h0 = heading_scroll_y(layout, 0);
    const auto h1 = heading_scroll_y(layout, 1);
    const auto h2 = heading_scroll_y(layout, 2);
    REQUIRE(h0.has_value());
    REQUIRE(h1.has_value());
    REQUIRE(h2.has_value());
    CHECK(*h0 >= 0.0f);
    CHECK(*h1 > *h0);
    CHECK(*h2 > *h1);
    CHECK(!heading_scroll_y(layout, 3).has_value());
    CHECK(!heading_scroll_y(layout, 999).has_value());

    // Checkboxes match exact parser mark_offsets and checked states.
    REQUIRE(layout.checkbox_targets.size() == 2u);
    CHECK_EQ(layout.checkbox_targets[0].mark_offset, doc.checkboxes[0].mark_offset);
    CHECK(!layout.checkbox_targets[0].checked);
    CHECK(!layout.checkbox_targets[0].rect.empty());
    CHECK_EQ(layout.checkbox_targets[1].mark_offset, doc.checkboxes[1].mark_offset);
    CHECK(layout.checkbox_targets[1].checked);
    CHECK(!layout.checkbox_targets[1].rect.empty());

    // Link target present and points to https://example.com/docs.
    REQUIRE(!layout.link_targets.empty());
    CHECK_EQ(layout.link_targets[0].href, std::string("https://example.com/docs"));
    CHECK(!layout.link_targets[0].rect.empty());

    // Move transfer preserves all layout geometry and targets.
    ViewLayout moved{std::move(layout)};
    CHECK_EQ(moved.heading_y_offsets.size(), std::size_t{3});
    CHECK_EQ(moved.checkbox_targets.size(), std::size_t{2});
    CHECK(!moved.link_targets.empty());
}

TEST(Slice32_MarkdownRenderer, PlainTextIgnoresMarkdownDocumentAndUsesMonospace16DipPlus) {
    UniqueComPtr<IDWriteFactory> dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    const std::string body =
        "# Not a heading\n"
        "- [x] Not a checkbox\n"
        "[Not a link](https://example.com)\n"
        "`Not inline code`\n";

    // Even if a caller mistakenly hands in a Markdown-parsed doc, PlainText MUST ignore doc.
    const ParsedDocument md_doc = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(md_doc.ok);
    REQUIRE(!md_doc.headings.empty());
    REQUIRE(!md_doc.checkboxes.empty());

    const ViewLayout layout = renderer.build_layout(md_doc, NoteFormat::PlainText, body, 500.0f);
    CHECK_EQ(layout.format, NoteFormat::PlainText);
    CHECK(layout.heading_y_offsets.empty());
    CHECK(layout.checkbox_targets.empty());
    CHECK(layout.link_targets.empty());
    CHECK(layout.content_height_dip > 40.0f);
    REQUIRE(layout.blocks.size() == 1u);
    REQUIRE(static_cast<bool>(layout.blocks[0].text_layout));
    CHECK(layout.blocks[0].is_plain_text);

    FLOAT font_size = 0.0f;
    DWRITE_TEXT_RANGE text_range{};
    REQUIRE(SUCCEEDED(layout.blocks[0].text_layout->GetFontSize(0, &font_size, &text_range)));
    CHECK(font_size >= 12.0f);

    // Verify monospace family name on the PlainText layout.
    UINT32 family_len = 0;
    REQUIRE(SUCCEEDED(
        layout.blocks[0].text_layout->GetFontFamilyNameLength(0, &family_len, &text_range)));
    std::wstring family_name(static_cast<std::size_t>(family_len) + 1u, L'\0');
    REQUIRE(SUCCEEDED(layout.blocks[0].text_layout->GetFontFamilyName(
        0, family_name.data(), static_cast<UINT32>(family_name.size()), &text_range)));
    family_name.resize(family_len);
    CHECK(family_name == fonts.mono_family_name());
}

TEST(Slice32_HitTesting, CheckboxHitTestRespectsScrollOffsetAndPatchesExactSourceByte) {
    UniqueComPtr<IDWriteFactory> dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    std::string md =
        "# Tasks\n\n"
        "Intro paragraph to push list down.\n\n"
        "- [ ] Alpha task\n"
        "- [x] Beta task\n";

    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.checkboxes.size() == 2u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 480.0f);
    REQUIRE(layout.checkbox_targets.size() == 2u);

    const CheckboxHitTarget& cb0 = layout.checkbox_targets[0];
    const CheckboxHitTarget& cb1 = layout.checkbox_targets[1];

    // Hit at scroll_y = 0.
    const float cx0 = cb0.rect.x + cb0.rect.width * 0.5f;
    const float cy0 = cb0.rect.y + cb0.rect.height * 0.5f;
    const auto hit0 = hit_test_checkbox(layout, cx0, cy0, 0.0f);
    REQUIRE(hit0.has_value());
    CHECK_EQ(*hit0, doc.checkboxes[0].mark_offset);

    // Miss outside checkbox rect.
    CHECK(!hit_test_checkbox(layout, cb0.rect.x - 5.0f, cy0, 0.0f).has_value());
    CHECK(!hit_test_checkbox(layout, cb0.rect.x + cb0.rect.width + 5.0f, cy0, 0.0f).has_value());

    // Hit second checkbox with scroll_y > 0.
    const float scroll_y = 40.0f;
    const float cx1 = cb1.rect.x + cb1.rect.width * 0.5f;
    const float cy1_viewport = (cb1.rect.y + cb1.rect.height * 0.5f) - scroll_y;
    const auto hit1 = hit_test_checkbox(layout, cx1, cy1_viewport, scroll_y);
    REQUIRE(hit1.has_value());
    CHECK_EQ(*hit1, doc.checkboxes[1].mark_offset);

    // Patching source body at returned mark_offset flips Alpha from unchecked to checked.
    REQUIRE(patch_task_checkbox(md, *hit0));
    const ParsedDocument doc_after = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc_after.ok);
    REQUIRE(doc_after.checkboxes.size() == 2u);
    CHECK(doc_after.checkboxes[0].checked);
    CHECK(doc_after.checkboxes[1].checked);

    // Non-finite coordinates never crash or false-hit.
    const float nan_val = std::numeric_limits<float>::quiet_NaN();
    const float inf_val = std::numeric_limits<float>::infinity();
    CHECK(!hit_test_checkbox(layout, nan_val, cy0, 0.0f).has_value());
    CHECK(!hit_test_checkbox(layout, cx0, inf_val, 0.0f).has_value());
    CHECK(!hit_test_checkbox(layout, cx0, cy0, nan_val).has_value());
}

TEST(Slice32_HitTesting, LinkHitTestHandlesUtf16SurrogatePairsAndMultiLineWrappedLinks) {
    UniqueComPtr<IDWriteFactory> dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    // Astral-plane emojis (4-byte UTF-8 -> 2 UTF-16 code units each) precede bold + link spans,
    // followed by a long wrapped link across multiple lines in a narrow viewport.
    const std::string md =
        "\xF0\x9F\x98\x80\xF0\x9F\x9A\x80 **caf\xC3\xA9** "
        "[EmojiLink](https://example.org/emoji)\n\n"
        "See [this very long hyperlink label that definitely wraps onto multiple lines inside a "
        "narrow viewport](https://example.org/wrapped) for details.\n";

    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);

    // Narrow viewport forces the second link to wrap across at least 2 lines.
    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 220.0f);
    REQUIRE(layout.blocks.size() >= 2u);

    // Verify UTF-16 underline range on block 0 starts strictly on "EmojiLink", NOT inside emojis!
    // Block 0 UTF-16 text:
    //   😀 (2) + 🚀 (2) + " " (1) + "café" (4) + " " (1) = 10 UTF-16 units before "EmojiLink" (9).
    // If UTF-8 byte offsets had been mistakenly used, offset would be 4+4+1+5+1 = 15 (wrong!).
    REQUIRE(static_cast<bool>(layout.blocks[0].text_layout));
    BOOL ul_before = FALSE;
    BOOL ul_on_link = FALSE;
    DWRITE_TEXT_RANGE dummy_range{};
    REQUIRE(SUCCEEDED(layout.blocks[0].text_layout->GetUnderline(9, &ul_before, &dummy_range)));
    REQUIRE(SUCCEEDED(layout.blocks[0].text_layout->GetUnderline(10, &ul_on_link, &dummy_range)));
    CHECK(ul_before == FALSE);
    CHECK(ul_on_link != FALSE);

    // Count hit rects for each link.
    std::size_t emoji_hits = 0;
    std::size_t wrapped_hits = 0;
    for (const LinkHitTarget& t : layout.link_targets) {
        const float cx = t.rect.x + t.rect.width * 0.5f;
        const float cy = t.rect.y + t.rect.height * 0.5f;
        const auto hit = hit_test_link(layout, cx, cy, 0.0f);
        REQUIRE(hit.has_value());
        CHECK_EQ(*hit, std::string_view{t.href});

        // Also test with non-zero scroll offset.
        const float scroll = 25.0f;
        const auto scrolled_hit = hit_test_link(layout, cx, cy - scroll, scroll);
        REQUIRE(scrolled_hit.has_value());
        CHECK_EQ(*scrolled_hit, std::string_view{t.href});

        if (t.href == "https://example.org/emoji") {
            ++emoji_hits;
        } else if (t.href == "https://example.org/wrapped") {
            ++wrapped_hits;
        }
    }
    CHECK(emoji_hits >= 1u);
    CHECK(wrapped_hits >= 2u);  // Wrapped link must produce multiple hit rects!

    // Clicking far away misses.
    CHECK(!hit_test_link(layout, 0.0f, 0.0f, 0.0f).has_value());
    CHECK(!hit_test_link(layout, 200.0f, 9999.0f, 0.0f).has_value());
}

TEST(Slice32_Hyperlinks, AllowlistPermitsHttpHttpsMailtoAndRejectsDangerousSchemesAndControls) {
    // Allowed URLs (including mixed-case schemes).
    CHECK(is_safe_hyperlink_url("http://example.com"));
    CHECK(is_safe_hyperlink_url("https://example.com/path?x=1&y=2#top"));
    CHECK(is_safe_hyperlink_url("HTTP://EXAMPLE.COM"));
    CHECK(is_safe_hyperlink_url("HtTpS://sub.domain.org:8443/a"));
    CHECK(is_safe_hyperlink_url("mailto:hello@example.com"));
    CHECK(is_safe_hyperlink_url("MAILTO:user+tag@example.org?subject=Hi"));

    // Rejected URLs: dangerous schemes, paths, empty/whitespace, incomplete schemes, controls.
    CHECK(!is_safe_hyperlink_url(""));
    CHECK(!is_safe_hyperlink_url("   "));
    CHECK(!is_safe_hyperlink_url("http://"));
    CHECK(!is_safe_hyperlink_url("https://"));
    CHECK(!is_safe_hyperlink_url("https://   "));
    CHECK(!is_safe_hyperlink_url("mailto:"));
    CHECK(!is_safe_hyperlink_url("mailto:   "));
    CHECK(!is_safe_hyperlink_url("file:///C:/Windows/win.ini"));
    CHECK(!is_safe_hyperlink_url("FILE://server/share"));
    CHECK(!is_safe_hyperlink_url("javascript:alert(1)"));
    CHECK(!is_safe_hyperlink_url("JavaScript:void(0)"));
    CHECK(!is_safe_hyperlink_url("cmd:/c calc.exe"));
    CHECK(!is_safe_hyperlink_url("ms-msdt:/id"));
    CHECK(!is_safe_hyperlink_url("\\\\server\\share\\file.exe"));
    CHECK(!is_safe_hyperlink_url("C:\\Windows\\System32\\calc.exe"));
    CHECK(!is_safe_hyperlink_url(" https://example.com"));
    CHECK(!is_safe_hyperlink_url("https://example.com\n"));
    CHECK(!is_safe_hyperlink_url("https://example.com\r\n"));
    CHECK(!is_safe_hyperlink_url("https://example.com\tfoo"));
    CHECK(!is_safe_hyperlink_url(std::string_view("https://example.com\0evil", 24)));
    CHECK(!is_safe_hyperlink_url(std::string_view("https://example.com\x7F", 20)));

    // open_hyperlink safely returns false on rejected URLs without spawning ShellExecuteW.
    CHECK(!open_hyperlink(""));
    CHECK(!open_hyperlink("file:///C:/Windows/System32/notepad.exe"));
    CHECK(!open_hyperlink("javascript:alert(1)"));
    CHECK(!open_hyperlink("cmd:/c echo hi"));
    CHECK(!open_hyperlink("\\\\server\\share"));
    CHECK(!open_hyperlink(std::string_view("https://example.com\0bad", 23)));
}

TEST(Slice32_OffscreenRender, RendersMarkdownAndPlainTextTo32bppDibWithoutVisibleWindow) {
    UniqueComPtr<ID2D1Factory> d2d = create_d2d_factory();
    UniqueComPtr<IDWriteFactory> dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    UniqueComPtr<ID2D1DCRenderTarget> rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));

    constexpr int kWidth = 600;
    constexpr int kHeight = 520;
    const RectDip viewport{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight)};
    const RECT bind_rc{0, 0, kWidth, kHeight};

    // 1. Full Markdown offscreen render.
    {
        const std::string md =
            "# Pin Notes Heading\n\n"
            "Body with **bold**, *italic*, ~~strike~~, `code()`, and "
            "[Click Here](https://example.com).\n\n"
            "> Quoted highlight block\n\n"
            "- [ ] Unchecked item\n"
            "- [x] Checked item\n\n"
            "```cpp\n"
            "return 42;\n"
            "```\n\n"
            "---\n";
        const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
        REQUIRE(doc.ok);
        const ViewLayout layout =
            renderer.build_layout(doc, NoteFormat::Markdown, md, viewport.width);
        REQUIRE(layout.checkbox_targets.size() == 2u);

        OffscreenBgraCanvas canvas(kWidth, kHeight);
        REQUIRE(canvas.valid());

        REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));
        rt->BeginDraw();
        renderer.render(rt.get(), layout, viewport, 0.0f);
        REQUIRE(SUCCEEDED(rt->EndDraw()));

        const PixelStats stats = inspect_canvas(canvas, 0, 0, kWidth, kHeight);
        CHECK(stats.white_bg > 5000u);
        CHECK(stats.dark_ink > 200u);
        CHECK(stats.code_well > 500u);
        CHECK(stats.hyperlink_blue > 20u);
        CHECK(stats.quote_bg_or_bar > 100u);

        // Verify checked checkbox contains muted checkmark pixels inside its interior while unchecked does not.
        const auto& cb_unchecked = layout.checkbox_targets[0].rect;
        const auto& cb_checked = layout.checkbox_targets[1].rect;
        auto count_interior_marks = [&](const RectDip& box) -> std::size_t {
            std::size_t count = 0;
            const int x0 = std::max(0, static_cast<int>(std::ceil(box.x + 2.0f)));
            const int y0 = std::max(0, static_cast<int>(std::ceil(box.y + 2.0f)));
            const int x1 = std::min(kWidth, static_cast<int>(std::floor(box.x + box.width - 2.0f)));
            const int y1 = std::min(kHeight, static_cast<int>(std::floor(box.y + box.height - 2.0f)));
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const auto p = canvas.pixel_at(x, y);
                    if (p.r < 180 && p.g < 180 && p.b < 180) {
                        ++count;
                    }
                }
            }
            return count;
        };
        CHECK_EQ(count_interior_marks(cb_unchecked), std::size_t{0});
        CHECK(count_interior_marks(cb_checked) > 5u);
    }

    // 2. PlainText offscreen render (must render ink on white, zero Markdown accents).
    {
        const std::string txt =
            "# Plain Text Heading Syntax\n"
            "- [x] Plain Text Checkbox Syntax\n"
            "[Plain Link](https://example.com)\n"
            "`Plain Code`\n";
        const ParsedDocument doc = parse_markdown(txt, NoteFormat::PlainText);
        REQUIRE(doc.ok);
        const ViewLayout layout =
            renderer.build_layout(doc, NoteFormat::PlainText, txt, viewport.width);

        OffscreenBgraCanvas canvas(kWidth, kHeight);
        REQUIRE(canvas.valid());

        REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));
        rt->BeginDraw();
        renderer.render(rt.get(), layout, viewport, 0.0f);
        REQUIRE(SUCCEEDED(rt->EndDraw()));

        const PixelStats stats = inspect_canvas(canvas, 0, 0, kWidth, kHeight);
        CHECK(stats.white_bg > 5000u);
        CHECK(stats.dark_ink > 100u);
        CHECK_EQ(stats.code_well, std::size_t{0});
        CHECK_EQ(stats.hyperlink_blue, std::size_t{0});

        // Also render PlainText with grayscale AA to prove zero chromatic Markdown accents
        // (no hyperlink blue, no checkbox navy, no warm code/blockquote tint) anywhere on canvas.
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        OffscreenBgraCanvas gray_canvas(kWidth, kHeight);
        REQUIRE(gray_canvas.valid());
        REQUIRE(SUCCEEDED(rt->BindDC(gray_canvas.dc.get(), &bind_rc)));
        rt->BeginDraw();
        renderer.render(rt.get(), layout, viewport, 0.0f);
        REQUIRE(SUCCEEDED(rt->EndDraw()));
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);

        std::size_t chromatic_pixels = 0;
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const auto p = gray_canvas.pixel_at(x, y);
                if (p.r != p.g || p.g != p.b) {
                    ++chromatic_pixels;
                }
            }
        }
        CHECK_EQ(chromatic_pixels, std::size_t{0});
    }
}

TEST(Slice32_MarkdownRenderer, BoundaryInputsAndHighDpiRenderSafelyWithoutCrashing) {
    UniqueComPtr<ID2D1Factory> d2d = create_d2d_factory();
    UniqueComPtr<IDWriteFactory> dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    const ParsedDocument empty_doc = parse_markdown("", NoteFormat::Markdown);
    REQUIRE(empty_doc.ok);

    // Empty doc & empty plain text.
    const ViewLayout empty_md = renderer.build_layout(empty_doc, NoteFormat::Markdown, "", 500.0f);
    CHECK_EQ(empty_md.content_height_dip, 0.0f);
    CHECK(empty_md.blocks.empty());

    const ViewLayout empty_txt = renderer.build_layout(empty_doc, NoteFormat::PlainText, "", 500.0f);
    CHECK_EQ(empty_txt.content_height_dip, 0.0f);
    CHECK(empty_txt.blocks.empty());

    // Non-finite, negative, zero, and tiny widths sanitize safely.
    const std::string md = "# Heading\n\nSome text with [link](https://example.com) and - [ ] item.";
    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);

    const float bad_widths[] = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -250.0f,
        0.0f,
        1.0f,
        12.0f,
    };
    for (float w : bad_widths) {
        const ViewLayout l = renderer.build_layout(doc, NoteFormat::Markdown, md, w);
        CHECK(std::isfinite(l.viewport_width_dip));
        CHECK(l.viewport_width_dip > 0.0f);
        CHECK(std::isfinite(l.content_height_dip));
        CHECK(l.content_height_dip > 0.0f);
    }

    // Null renderer dependencies fail safely.
    MarkdownRenderer null_renderer(nullptr, nullptr, nullptr);
    const ViewLayout null_layout =
        null_renderer.build_layout(doc, NoteFormat::Markdown, md, 400.0f);
    CHECK(null_layout.blocks.empty());

    // render() with nullptr rt, empty viewport, huge scroll offset, and 150% DPI scale.
    const ViewLayout valid_layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 400.0f);
    renderer.render(nullptr, valid_layout, RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 0.0f);

    UniqueComPtr<ID2D1DCRenderTarget> rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetDpi(144.0f, 144.0f);  // 150% DPI scale

    OffscreenBgraCanvas hi_dpi_canvas(600, 450);  // 400x300 DIPs at 150% DPI
    REQUIRE(hi_dpi_canvas.valid());
    const RECT rc{0, 0, 600, 450};
    REQUIRE(SUCCEEDED(rt->BindDC(hi_dpi_canvas.dc.get(), &rc)));
    rt->BeginDraw();
    renderer.render(rt.get(), valid_layout, RectDip{0.0f, 0.0f, 0.0f, 0.0f}, 0.0f);  // Empty vp
    renderer.render(rt.get(), valid_layout, RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 1e7f);  // Huge scroll
    renderer.render(rt.get(), valid_layout, RectDip{0.0f, 0.0f, 400.0f, 300.0f}, 0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));

    const PixelStats stats = inspect_canvas(hi_dpi_canvas, 0, 0, 600, 450);
    CHECK(stats.white_bg > 5000u);
    CHECK(stats.dark_ink > 100u);
}
