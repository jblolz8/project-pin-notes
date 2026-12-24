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

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::NoteFormat;
using pin_notes::core::ParsedDocument;
using pin_notes::core::RectDip;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::ScopedTempDir;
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

UniqueComPtr<ID2D1Factory> create_d2d_factory() noexcept {
    UniqueComPtr<ID2D1Factory> factory{};
    const HRESULT hr = ::D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, factory.put_void());
    if (FAILED(hr) || !factory) {
        return {};
    }
    return factory;
}

struct BgraPixel {
    std::uint8_t b = 0;
    std::uint8_t g = 0;
    std::uint8_t r = 0;
    std::uint8_t a = 0;
};

class OffscreenBgraCanvas {
public:
    OffscreenBgraCanvas(int width, int height) noexcept {
        if (width <= 0 || height <= 0) {
            return;
        }
        dc_.reset(::CreateCompatibleDC(nullptr));
        if (!dc_) {
            return;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;  // Top-down 32bpp BGRA DIB.
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        bitmap_.reset(
            ::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        if (!bitmap_ || raw_bits == nullptr) {
            bitmap_.reset();
            dc_.reset();
            return;
        }

        const HGDIOBJ prev = ::SelectObject(dc_.get(), bitmap_.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            bitmap_.reset();
            dc_.reset();
            return;
        }
        old_obj_ = prev;
        width_ = width;
        height_ = height;
        bits_ = static_cast<std::uint8_t*>(raw_bits);
    }

    ~OffscreenBgraCanvas() noexcept {
        if (dc_ && old_obj_ != nullptr) {
            ::SelectObject(dc_.get(), old_obj_);
            old_obj_ = nullptr;
        }
    }

    OffscreenBgraCanvas(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas& operator=(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas(OffscreenBgraCanvas&&) = delete;
    OffscreenBgraCanvas& operator=(OffscreenBgraCanvas&&) = delete;

    bool valid() const noexcept {
        return dc_ && bitmap_ && bits_ != nullptr && width_ > 0 && height_ > 0;
    }

    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    std::uint8_t* mutable_pixels() noexcept { return bits_; }
    const std::uint8_t* pixels() const noexcept { return bits_; }

    std::size_t byte_size() const noexcept {
        return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4u;
    }

    void fill_rgb(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
        if (!valid()) {
            return;
        }
        const std::size_t pixel_count =
            static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
        for (std::size_t i = 0; i < pixel_count; ++i) {
            const std::size_t off = i * 4u;
            bits_[off + 0u] = b;
            bits_[off + 1u] = g;
            bits_[off + 2u] = r;
            bits_[off + 3u] = 0xFFu;
        }
    }

    BgraPixel pixel_at(int x, int y) const noexcept {
        if (!valid() || x < 0 || y < 0 || x >= width_ || y >= height_) {
            return BgraPixel{};
        }
        const std::size_t off =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
             static_cast<std::size_t>(x)) *
            4u;
        return BgraPixel{bits_[off + 0u], bits_[off + 1u], bits_[off + 2u], bits_[off + 3u]};
    }

private:
    UniqueMemoryDc dc_{};
    UniqueGdiObject<HBITMAP> bitmap_{};
    HGDIOBJ old_obj_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    std::uint8_t* bits_ = nullptr;
};

bool is_file_present(const std::wstring& path) noexcept {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring parent_dir_of(std::wstring_view path) {
    if (path.empty()) {
        return {};
    }
    std::wstring norm(path);
    for (wchar_t& ch : norm) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    while (norm.size() > 1u && norm.back() == L'\\') {
        norm.pop_back();
    }
    const std::size_t sep = norm.find_last_of(L'\\');
    if (sep == std::wstring::npos || sep == 0u) {
        return {};
    }
    return norm.substr(0u, sep);
}

std::wstring resolve_bundled_fonts_dir() {
    std::wstring buf(MAX_PATH, L'\0');
    while (buf.size() <= 32768u) {
        const DWORD cap = static_cast<DWORD>(buf.size());
        const DWORD written = ::GetModuleFileNameW(nullptr, buf.data(), cap);
        if (written == 0u) {
            return {};
        }
        if (written < cap) {
            buf.resize(static_cast<std::size_t>(written));
            break;
        }
        if (buf.size() == 32768u) {
            return {};
        }
        buf.resize(std::min<std::size_t>(buf.size() * 2u, 32768u), L'\0');
    }

    const std::wstring exe_dir = parent_dir_of(buf);
    if (exe_dir.empty()) {
        return {};
    }

    const std::wstring primary_dir = exe_dir + L"\\assets\\fonts";
    if (is_file_present(primary_dir + L"\\IBMPlexSans-Medium.ttf")) {
        return primary_dir;
    }

    const std::wstring fallback_dir = exe_dir + L"\\..\\assets\\fonts";
    if (is_file_present(fallback_dir + L"\\IBMPlexSans-Medium.ttf")) {
        return fallback_dir;
    }

    return {};
}

std::wstring query_family_name(IDWriteTextLayout* layout, UINT32 pos) {
    if (layout == nullptr) {
        return {};
    }
    UINT32 len = 0u;
    DWRITE_TEXT_RANGE range{};
    if (FAILED(layout->GetFontFamilyNameLength(pos, &len, &range))) {
        return {};
    }
    std::wstring name(static_cast<std::size_t>(len) + 1u, L'\0');
    if (FAILED(layout->GetFontFamilyName(pos, name.data(), len + 1u, &range))) {
        return {};
    }
    name.resize(static_cast<std::size_t>(len));
    return name;
}

float query_font_size(IDWriteTextLayout* layout, UINT32 pos) noexcept {
    if (layout == nullptr) {
        return 0.0f;
    }
    float size = 0.0f;
    DWRITE_TEXT_RANGE range{};
    if (FAILED(layout->GetFontSize(pos, &size, &range))) {
        return 0.0f;
    }
    return size;
}

UniqueComPtr<IDWriteFontCollection> query_font_collection(IDWriteTextLayout* layout,
                                                          UINT32 pos) noexcept {
    UniqueComPtr<IDWriteFontCollection> collection{};
    if (layout == nullptr) {
        return collection;
    }
    DWRITE_TEXT_RANGE range{};
    if (FAILED(layout->GetFontCollection(pos, collection.put(), &range))) {
        collection.reset();
    }
    return collection;
}

bool collection_contains_family(IDWriteFontCollection* collection,
                                const wchar_t* family_name) noexcept {
    if (collection == nullptr || family_name == nullptr) {
        return false;
    }
    UINT32 index = 0u;
    BOOL exists = FALSE;
    return SUCCEEDED(collection->FindFamilyName(family_name, &index, &exists)) && exists != FALSE;
}

bool floats_bit_equal(float a, float b) noexcept {
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

bool matrices_equal_exact(const D2D1_MATRIX_3X2_F& a, const D2D1_MATRIX_3X2_F& b) noexcept {
    return floats_bit_equal(a._11, b._11) && floats_bit_equal(a._12, b._12) &&
           floats_bit_equal(a._21, b._21) && floats_bit_equal(a._22, b._22) &&
           floats_bit_equal(a._31, b._31) && floats_bit_equal(a._32, b._32);
}

bool is_classic_blue(const BgraPixel& p) noexcept {
    return p.b >= 170u && p.r < 90u && p.g < 90u;
}

bool is_strong_green(const BgraPixel& p) noexcept {
    return p.g >= 140u && p.r < 70u && p.b < 70u;
}

bool is_dark_ink(const BgraPixel& p) noexcept {
    return p.r < 80u && p.g < 80u && p.b < 80u;
}

bool is_sentinel_magenta(const BgraPixel& p) noexcept {
    return p.r == 255u && p.g == 0u && p.b == 255u;
}

template <typename Predicate>
std::size_t count_pixels_in_rect(const OffscreenBgraCanvas& canvas,
                                 const RectDip& rect,
                                 Predicate&& pred) {
    const int x0 = std::clamp(static_cast<int>(std::floor(rect.x)), 0, canvas.width());
    const int y0 = std::clamp(static_cast<int>(std::floor(rect.y)), 0, canvas.height());
    const int x1 =
        std::clamp(static_cast<int>(std::ceil(rect.x + rect.width)), 0, canvas.width());
    const int y1 =
        std::clamp(static_cast<int>(std::ceil(rect.y + rect.height)), 0, canvas.height());
    std::size_t count = 0u;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            if (pred(canvas.pixel_at(x, y))) {
                ++count;
            }
        }
    }
    return count;
}

template <typename Predicate>
std::size_t count_pixels_in_link_targets(const OffscreenBgraCanvas& canvas,
                                         const std::vector<LinkHitTarget>& targets,
                                         Predicate&& pred) {
    const std::size_t w = static_cast<std::size_t>(canvas.width());
    const std::size_t h = static_cast<std::size_t>(canvas.height());
    std::vector<std::uint8_t> visited(w * h, 0u);
    std::size_t count = 0u;

    for (const LinkHitTarget& target : targets) {
        const int x0 = std::clamp(static_cast<int>(std::floor(target.rect.x)), 0, canvas.width());
        const int y0 = std::clamp(static_cast<int>(std::floor(target.rect.y)), 0, canvas.height());
        const int x1 = std::clamp(static_cast<int>(std::ceil(target.rect.x + target.rect.width)),
                                  0, canvas.width());
        const int y1 = std::clamp(static_cast<int>(std::ceil(target.rect.y + target.rect.height)),
                                  0, canvas.height());
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const std::size_t idx =
                    static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x);
                if (visited[idx] != 0u) {
                    continue;
                }
                visited[idx] = 1u;
                if (pred(canvas.pixel_at(x, y))) {
                    ++count;
                }
            }
        }
    }
    return count;
}

HRESULT render_to_canvas(ID2D1DCRenderTarget* rt,
                         OffscreenBgraCanvas& canvas,
                         const MarkdownRenderer& renderer,
                         const ViewLayout& layout,
                         const RectDip& viewport,
                         float scroll_y) noexcept {
    if (rt == nullptr || !canvas.valid()) {
        return E_INVALIDARG;
    }
    const RECT bind_rc{0, 0, canvas.width(), canvas.height()};
    const HRESULT bind_hr = rt->BindDC(canvas.dc(), &bind_rc);
    if (FAILED(bind_hr)) {
        return bind_hr;
    }
    rt->BeginDraw();
    renderer.render(rt, layout, viewport, scroll_y);
    const HRESULT end_hr = rt->EndDraw();
    ::GdiFlush();
    return end_hr;
}

}  // namespace

TEST(Slice32_Stateful, CachedViewLayout_SurvivesDeviceLossThemeSwapClipAndTransformRestore) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d);
    REQUIRE(dwrite);

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));

    const std::string md =
        "# Heading One\n\n"
        "[alpha **beta** `code`](https://example.org/multi)\n\n"
        "Spacer 1\n\n"
        "Spacer 2\n\n"
        "Spacer 3\n\n"
        "Spacer 4\n\n"
        "Spacer 5\n\n"
        "Spacer 6\n\n"
        "## Heading Two\n";
    const ParsedDocument doc = pin_notes::core::parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.headings.size() == 2u);

    const Theme theme_a = default_win98_theme();
    MarkdownRenderer renderer_a(dwrite.get(), &fonts, &theme_a);

    const ViewLayout layout = renderer_a.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(!layout.link_targets.empty());
    REQUIRE(layout.heading_y_offsets.size() == 2u);

    std::size_t total_link_ranges = 0u;
    for (const auto& block : layout.blocks) {
        total_link_ranges += block.link_ranges.size();
    }
    REQUIRE(total_link_ranges >= 3u);

    const RectDip vp_full{0.0f, 0.0f, 500.0f, 360.0f};
    OffscreenBgraCanvas canvas1(500, 360);
    OffscreenBgraCanvas canvas1_dup(500, 360);
    OffscreenBgraCanvas canvas2(500, 360);
    OffscreenBgraCanvas canvas3(400, 260);
    OffscreenBgraCanvas canvas4(400, 260);
    REQUIRE(canvas1.valid());
    REQUIRE(canvas1_dup.valid());
    REQUIRE(canvas2.valid());
    REQUIRE(canvas3.valid());
    REQUIRE(canvas4.valid());

    // Step 1: Initial render on rt1 with theme_a (#0000EE hyperlink).
    canvas1.fill_rgb(0x11u, 0x22u, 0x33u);
    auto rt1 = create_dc_render_target(d2d.get());
    REQUIRE(rt1);
    REQUIRE(SUCCEEDED(render_to_canvas(rt1.get(), canvas1, renderer_a, layout, vp_full, 0.0f)));

    for (const auto& block : layout.blocks) {
        if (block.link_ranges.empty()) {
            continue;
        }
        REQUIRE(block.text_layout);
        for (const DWRITE_TEXT_RANGE& r : block.link_ranges) {
            UniqueComPtr<IUnknown> eff{};
            DWRITE_TEXT_RANGE out_range{};
            const HRESULT eff_hr =
                block.text_layout->GetDrawingEffect(r.startPosition, eff.put(), &out_range);
            CHECK(SUCCEEDED(eff_hr));
            CHECK(eff.get() == nullptr);
        }
    }

    const std::size_t blue_c1 =
        count_pixels_in_link_targets(canvas1, layout.link_targets, is_classic_blue);
    const std::size_t green_c1 =
        count_pixels_in_link_targets(canvas1, layout.link_targets, is_strong_green);
    CHECK(blue_c1 > 10u);
    CHECK(green_c1 == 0u);

    // Step 2: Simulate device loss by destroying rt1 and re-rendering same cached layout on rt2.
    rt1.reset();
    canvas1_dup.fill_rgb(0x11u, 0x22u, 0x33u);
    auto rt2 = create_dc_render_target(d2d.get());
    REQUIRE(rt2);
    REQUIRE(SUCCEEDED(render_to_canvas(rt2.get(), canvas1_dup, renderer_a, layout, vp_full, 0.0f)));
    CHECK(std::memcmp(canvas1.pixels(), canvas1_dup.pixels(), canvas1.byte_size()) == 0);

    // Step 3: Swap theme to green hyperlinks and render the same cached layout on rt2.
    Theme theme_b = default_win98_theme();
    theme_b.palette.hyperlink = RGB(0, 170, 0);
    MarkdownRenderer renderer_b(dwrite.get(), &fonts, &theme_b);

    canvas2.fill_rgb(0x11u, 0x22u, 0x33u);
    REQUIRE(SUCCEEDED(render_to_canvas(rt2.get(), canvas2, renderer_b, layout, vp_full, 0.0f)));

    const std::size_t green_c2 =
        count_pixels_in_link_targets(canvas2, layout.link_targets, is_strong_green);
    const std::size_t blue_c2 =
        count_pixels_in_link_targets(canvas2, layout.link_targets, is_classic_blue);
    CHECK(green_c2 > 10u);
    CHECK(blue_c2 == 0u);

    for (const auto& block : layout.blocks) {
        if (block.link_ranges.empty()) {
            continue;
        }
        REQUIRE(block.text_layout);
        for (const DWRITE_TEXT_RANGE& r : block.link_ranges) {
            UniqueComPtr<IUnknown> eff{};
            DWRITE_TEXT_RANGE out_range{};
            const HRESULT eff_hr =
                block.text_layout->GetDrawingEffect(r.startPosition, eff.put(), &out_range);
            CHECK(SUCCEEDED(eff_hr));
            CHECK(eff.get() == nullptr);
        }
    }

    // Step 4: Verify clip bounds and exact transform restoration across active, empty, and culled renders.
    const auto h2_scroll = heading_scroll_y(layout, 1u);
    REQUIRE(h2_scroll.has_value());

    const D2D1_MATRIX_3X2_F prev = D2D1::Matrix3x2F::Translation(24.0f, 12.0f);
    const RectDip sub_vp{32.0f, 24.0f, 260.0f, 110.0f};

    canvas3.fill_rgb(255u, 0u, 255u);
    const RECT rc3{0, 0, canvas3.width(), canvas3.height()};
    REQUIRE(SUCCEEDED(rt2->BindDC(canvas3.dc(), &rc3)));
    rt2->BeginDraw();
    rt2->SetTransform(prev);
    renderer_b.render(rt2.get(), layout, sub_vp, *h2_scroll);
    D2D1_MATRIX_3X2_F after1{};
    rt2->GetTransform(&after1);
    REQUIRE(SUCCEEDED(rt2->EndDraw()));
    ::GdiFlush();

    CHECK(matrices_equal_exact(after1, prev));

    // Transformed clip rect: [32+24, 32+260+24) x [24+12, 24+110+12) = [56, 316) x [36, 146).
    std::size_t outside_corrupted = 0u;
    std::size_t inside_dark_ink = 0u;
    std::size_t inside_magenta = 0u;
    for (int y = 0; y < canvas3.height(); ++y) {
        for (int x = 0; x < canvas3.width(); ++x) {
            const BgraPixel p = canvas3.pixel_at(x, y);
            const bool inside = (x >= 56 && x < 316 && y >= 36 && y < 146);
            if (inside) {
                if (is_dark_ink(p)) {
                    ++inside_dark_ink;
                }
                if (is_sentinel_magenta(p)) {
                    ++inside_magenta;
                }
            } else {
                if (!is_sentinel_magenta(p)) {
                    ++outside_corrupted;
                }
            }
        }
    }
    CHECK(outside_corrupted == 0u);
    CHECK(inside_dark_ink > 20u);
    CHECK(inside_magenta == 0u);

    // Separate canvas for empty-layout and fully-culled renders so canvas3 heading ink stays intact.
    canvas4.fill_rgb(255u, 0u, 255u);
    const RECT rc4{0, 0, canvas4.width(), canvas4.height()};
    REQUIRE(SUCCEEDED(rt2->BindDC(canvas4.dc(), &rc4)));
    rt2->BeginDraw();
    rt2->SetTransform(prev);
    const ViewLayout empty_layout{};
    renderer_b.render(rt2.get(), empty_layout, sub_vp, 0.0f);
    D2D1_MATRIX_3X2_F after_empty{};
    rt2->GetTransform(&after_empty);
    renderer_b.render(rt2.get(), layout, sub_vp, 1.0e6f);
    D2D1_MATRIX_3X2_F after2{};
    rt2->GetTransform(&after2);
    REQUIRE(SUCCEEDED(rt2->EndDraw()));
    ::GdiFlush();

    CHECK(matrices_equal_exact(after_empty, prev));
    CHECK(matrices_equal_exact(after2, prev));
}

TEST(Slice32_Stateful, CheckboxPatchFormatSwitchAndMoveAssign_LeavesNoStaleTargetsOrPixels) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d);
    REQUIRE(dwrite);

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts);

    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);

    const std::string raw =
        "\xEF\xBB\xBF# Tasks \xF0\x9F\x93\x8C\n\n"
        "[Docs](https://example.com)\n\n"
        "- [X] Zero\n"
        "- [ ] One\n"
        "- [ ] Two\n";
    const auto split = pin_notes::core::split_utf8_bom(raw);
    REQUIRE(split.has_bom);
    std::string body(split.body);

    const ParsedDocument doc1 = pin_notes::core::parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(doc1.ok);

    ViewLayout active = renderer.build_layout(doc1, NoteFormat::Markdown, body, 520.0f);
    REQUIRE(active.checkbox_targets.size() == 3u);
    REQUIRE(!active.link_targets.empty());
    REQUIRE(active.heading_y_offsets.size() == 1u);

    const float base_height = active.content_height_dip;
    const std::vector<float> base_headings = active.heading_y_offsets;
    const std::vector<LinkHitTarget> base_links = active.link_targets;
    const CheckboxHitTarget cb0 = active.checkbox_targets[0];
    const CheckboxHitTarget cb1 = active.checkbox_targets[1];
    const CheckboxHitTarget cb2 = active.checkbox_targets[2];
    const LinkHitTarget link0 = active.link_targets[0];

    const RectDip vp{0.0f, 0.0f, 520.0f, 320.0f};
    OffscreenBgraCanvas canvas_a(520, 320);
    OffscreenBgraCanvas canvas_b(520, 320);
    OffscreenBgraCanvas canvas_c(520, 320);
    REQUIRE(canvas_a.valid());
    REQUIRE(canvas_b.valid());
    REQUIRE(canvas_c.valid());

    auto inset_inner = [](const RectDip& r) noexcept {
        // Hit target expands ~2px around the 14px box + 2px Win98 sunken border => 4.5px inset reaches interior.
        return RectDip{r.x + 4.5f, r.y + 4.5f, std::max(0.0f, r.width - 9.0f),
                       std::max(0.0f, r.height - 9.0f)};
    };
    auto is_checked_mark = [](const BgraPixel& p) noexcept {
        // Dimmed checked task mark (#7A7A7A) or classic navy (#000080), never white interior.
        return p.r < 190u && p.g < 190u && p.b < 190u;
    };

    // Step 1: Baseline states {true, false, false}.
    canvas_a.fill_rgb(0x11u, 0x22u, 0x33u);
    REQUIRE(SUCCEEDED(render_to_canvas(rt.get(), canvas_a, renderer, active, vp, 0.0f)));
    CHECK(cb0.checked);
    CHECK(!cb1.checked);
    CHECK(!cb2.checked);
    CHECK(count_pixels_in_rect(canvas_a, inset_inner(cb0.rect), is_checked_mark) > 5u);
    CHECK(count_pixels_in_rect(canvas_a, inset_inner(cb1.rect), is_checked_mark) == 0u);
    CHECK(count_pixels_in_rect(canvas_a, inset_inner(cb2.rect), is_checked_mark) == 0u);

    // Step 2: Hit-test cb1 with scroll_y = 30, patch, re-parse, and move-assign over active.
    const float cb1_cx = cb1.rect.x + cb1.rect.width * 0.5f;
    const float cb1_cy = cb1.rect.y + cb1.rect.height * 0.5f;
    const auto hit1 = hit_test_checkbox(active, cb1_cx, cb1_cy - 30.0f, 30.0f);
    REQUIRE(hit1.has_value());
    CHECK(*hit1 == cb1.mark_offset);
    REQUIRE(pin_notes::core::patch_task_checkbox(body, *hit1));

    const ParsedDocument doc2 = pin_notes::core::parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(doc2.ok);
    active = renderer.build_layout(doc2, NoteFormat::Markdown, body, 520.0f);
    REQUIRE(active.checkbox_targets.size() == 3u);

    CHECK(active.checkbox_targets[0].checked);
    CHECK(active.checkbox_targets[1].checked);
    CHECK(!active.checkbox_targets[2].checked);
    CHECK(active.content_height_dip == base_height);
    CHECK(active.heading_y_offsets == base_headings);
    CHECK(active.link_targets == base_links);
    CHECK(active.checkbox_targets[0].mark_offset == cb0.mark_offset);
    CHECK(active.checkbox_targets[0].rect == cb0.rect);
    CHECK(active.checkbox_targets[1].mark_offset == cb1.mark_offset);
    CHECK(active.checkbox_targets[1].rect == cb1.rect);
    CHECK(active.checkbox_targets[2].mark_offset == cb2.mark_offset);
    CHECK(active.checkbox_targets[2].rect == cb2.rect);

    canvas_b.fill_rgb(0x11u, 0x22u, 0x33u);
    REQUIRE(SUCCEEDED(render_to_canvas(rt.get(), canvas_b, renderer, active, vp, 0.0f)));
    CHECK(count_pixels_in_rect(canvas_b, inset_inner(cb0.rect), is_checked_mark) > 5u);
    CHECK(count_pixels_in_rect(canvas_b, inset_inner(cb1.rect), is_checked_mark) > 5u);
    CHECK(count_pixels_in_rect(canvas_b, inset_inner(cb2.rect), is_checked_mark) == 0u);

    // Step 3: Hit-test cb0 at scroll_y = 0, patch [X] -> [ ], re-parse, and move-assign.
    const float cb0_cx = cb0.rect.x + cb0.rect.width * 0.5f;
    const float cb0_cy = cb0.rect.y + cb0.rect.height * 0.5f;
    const auto hit0 = hit_test_checkbox(active, cb0_cx, cb0_cy, 0.0f);
    REQUIRE(hit0.has_value());
    CHECK(*hit0 == cb0.mark_offset);
    REQUIRE(pin_notes::core::patch_task_checkbox(body, *hit0));

    const ParsedDocument doc3 = pin_notes::core::parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(doc3.ok);
    active = renderer.build_layout(doc3, NoteFormat::Markdown, body, 520.0f);
    REQUIRE(active.checkbox_targets.size() == 3u);

    CHECK(!active.checkbox_targets[0].checked);
    CHECK(active.checkbox_targets[1].checked);
    CHECK(!active.checkbox_targets[2].checked);

    canvas_c.fill_rgb(0x11u, 0x22u, 0x33u);
    REQUIRE(SUCCEEDED(render_to_canvas(rt.get(), canvas_c, renderer, active, vp, 0.0f)));
    CHECK(count_pixels_in_rect(canvas_c, inset_inner(cb0.rect), is_checked_mark) == 0u);
    CHECK(count_pixels_in_rect(canvas_c, inset_inner(cb1.rect), is_checked_mark) > 5u);
    CHECK(count_pixels_in_rect(canvas_c, inset_inner(cb2.rect), is_checked_mark) == 0u);

    // Step 4: Switch to PlainText while passing populated Markdown doc3; no stale targets survive.
    active = renderer.build_layout(doc3, NoteFormat::PlainText, body, 520.0f);
    CHECK(active.format == NoteFormat::PlainText);
    CHECK(active.checkbox_targets.empty());
    CHECK(active.link_targets.empty());
    CHECK(active.heading_y_offsets.empty());

    const float link_cx = link0.rect.x + link0.rect.width * 0.5f;
    const float link_cy = link0.rect.y + link0.rect.height * 0.5f;
    CHECK(!hit_test_checkbox(active, cb1_cx, cb1_cy, 0.0f).has_value());
    CHECK(!hit_test_link(active, link_cx, link_cy, 0.0f).has_value());
    CHECK(!heading_scroll_y(active, 0u).has_value());

    // Step 5: Switch back to Markdown, then move-assign an empty Markdown layout.
    active = renderer.build_layout(doc3, NoteFormat::Markdown, body, 520.0f);
    CHECK(active.format == NoteFormat::Markdown);
    REQUIRE(active.checkbox_targets.size() == 3u);
    CHECK(!active.checkbox_targets[0].checked);
    CHECK(active.checkbox_targets[1].checked);
    CHECK(!active.checkbox_targets[2].checked);

    const ParsedDocument empty_doc = pin_notes::core::parse_markdown("", NoteFormat::Markdown);
    REQUIRE(empty_doc.ok);
    active = renderer.build_layout(empty_doc, NoteFormat::Markdown, "", 520.0f);
    CHECK(active.blocks.empty());
    CHECK(active.content_height_dip == 0.0f);
    CHECK(active.checkbox_targets.empty());
    CHECK(active.link_targets.empty());
    CHECK(active.heading_y_offsets.empty());
    CHECK(!hit_test_checkbox(active, cb1_cx, cb1_cy, 0.0f).has_value());
    CHECK(!hit_test_link(active, link_cx, link_cy, 0.0f).has_value());
    CHECK(!heading_scroll_y(active, 0u).has_value());

    // Verify BOM preservation and surgical 2-byte diff.
    const std::string rejoined = pin_notes::core::join_utf8_bom(body, split.has_bom);
    REQUIRE(rejoined.size() == raw.size());
    CHECK(static_cast<unsigned char>(rejoined[0]) == 0xEFu);
    CHECK(static_cast<unsigned char>(rejoined[1]) == 0xBBu);
    CHECK(static_cast<unsigned char>(rejoined[2]) == 0xBFu);

    std::vector<std::size_t> diff_indices;
    for (std::size_t i = 0u; i < raw.size(); ++i) {
        if (rejoined[i] != raw[i]) {
            diff_indices.push_back(i);
        }
    }
    const std::vector<std::size_t> expected_diffs{
        3u + cb0.mark_offset,
        3u + cb1.mark_offset,
    };
    CHECK(diff_indices == expected_diffs);
}

TEST(Slice32_Stateful, ViewportResizeReflowRoundTrip_PreservesCanonicalLayoutAndClampsQuotes) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d);
    REQUIRE(dwrite);

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts);

    const std::string md =
        ">>>> Deeply nested quote text\n\n"
        "[this very long hyperlink label wraps cleanly across narrow columns](https://example.org/reflow)\n\n"
        "- [ ] Reflow task\n\n"
        "## After Reflow\n";
    const ParsedDocument doc = pin_notes::core::parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(!doc.blocks.empty());
    REQUIRE(doc.checkboxes.size() == 1u);
    REQUIRE(doc.headings.size() == 1u);

    const auto blocks_snapshot = doc.blocks;

    // Act
    const ViewLayout wide1 = renderer.build_layout(doc, NoteFormat::Markdown, md, 680.0f);
    const ViewLayout tiny = renderer.build_layout(doc, NoteFormat::Markdown, md, 40.0f);
    const ViewLayout mid = renderer.build_layout(doc, NoteFormat::Markdown, md, 96.0f);
    const ViewLayout wide2 = renderer.build_layout(doc, NoteFormat::Markdown, md, 680.0f);

    // Assert: parsed source document is completely untouched.
    CHECK(doc.blocks == blocks_snapshot);

    REQUIRE(!wide1.blocks.empty());
    REQUIRE(!tiny.blocks.empty());
    REQUIRE(!mid.blocks.empty());
    REQUIRE(!wide2.blocks.empty());
    CHECK(wide1.blocks[0].quote_depth == 4u);
    CHECK(tiny.blocks[0].quote_depth == 0u);
    CHECK(mid.blocks[0].quote_depth == 2u);
    CHECK(wide2.blocks[0].quote_depth == 4u);

    CHECK(tiny.viewport_width_dip == 64.0f);
    CHECK(wide1.content_height_dip <= mid.content_height_dip);
    CHECK(mid.content_height_dip <= tiny.content_height_dip);
    CHECK(tiny.content_height_dip > wide1.content_height_dip);

    REQUIRE(!wide1.heading_y_offsets.empty());
    REQUIRE(!tiny.heading_y_offsets.empty());
    CHECK(tiny.heading_y_offsets[0] > wide1.heading_y_offsets[0]);
    CHECK(tiny.link_targets.size() > wide1.link_targets.size());

    // Scrolled checkbox hit-test and heading render on clamped 64px viewport.
    REQUIRE(!tiny.checkbox_targets.empty());
    const CheckboxHitTarget& tiny_cb = tiny.checkbox_targets[0];
    const float tiny_cb_cx = tiny_cb.rect.x + tiny_cb.rect.width * 0.5f;
    const float tiny_cb_cy = tiny_cb.rect.y + tiny_cb.rect.height * 0.5f;
    const auto tiny_hit = hit_test_checkbox(tiny, tiny_cb_cx, tiny_cb_cy - 60.0f, 60.0f);
    REQUIRE(tiny_hit.has_value());
    CHECK(*tiny_hit == doc.checkboxes[0].mark_offset);

    const auto tiny_h_scroll = heading_scroll_y(tiny, 0u);
    REQUIRE(tiny_h_scroll.has_value());
    OffscreenBgraCanvas tiny_canvas(64, 120);
    REQUIRE(tiny_canvas.valid());
    tiny_canvas.fill_rgb(0x11u, 0x22u, 0x33u);
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    const RectDip tiny_vp{0.0f, 0.0f, 64.0f, 120.0f};
    REQUIRE(SUCCEEDED(
        render_to_canvas(rt.get(), tiny_canvas, renderer, tiny, tiny_vp, *tiny_h_scroll)));
    CHECK(count_pixels_in_rect(tiny_canvas, tiny_vp, is_dark_ink) > 20u);

    // Exact canonical round-trip parity: wide2 == wide1.
    CHECK(wide2.viewport_width_dip == wide1.viewport_width_dip);
    CHECK(wide2.content_height_dip == wide1.content_height_dip);
    CHECK(wide2.heading_y_offsets == wide1.heading_y_offsets);
    CHECK(wide2.checkbox_targets == wide1.checkbox_targets);
    CHECK(wide2.link_targets == wide1.link_targets);

    REQUIRE(wide2.blocks.size() == wide1.blocks.size());
    for (std::size_t i = 0u; i < wide1.blocks.size(); ++i) {
        const auto& a = wide1.blocks[i];
        const auto& b = wide2.blocks[i];
        CHECK(b.quote_depth == a.quote_depth);
        CHECK(b.bounds == a.bounds);
        CHECK(b.well_rect == a.well_rect);
        CHECK(b.checkbox_rect == a.checkbox_rect);
        CHECK(b.rule_rect == a.rule_rect);
        CHECK(b.inline_code_rects == a.inline_code_rects);
        CHECK(b.text_origin_x == a.text_origin_x);
        CHECK(b.text_origin_y == a.text_origin_y);
        CHECK(b.marker_origin_x == a.marker_origin_x);
        CHECK(b.marker_origin_y == a.marker_origin_y);
    }
}

TEST(Slice32_Stateful, FontLoaderLifecycleTransitions_RebindInlineCodeCollectionAndPreserveScale) {
    // Arrange: declare sans_only_dir BEFORE fonts so FontLoader unloads before temp dir removal.
    ScopedTempDir sans_only_dir(L"S32SansOnly");
    REQUIRE(sans_only_dir.valid());

    const std::wstring bundled_dir = resolve_bundled_fonts_dir();
    REQUIRE(!bundled_dir.empty());
    const std::wstring src_sans = bundled_dir + L"\\IBMPlexSans-Medium.ttf";
    const std::wstring dst_sans = sans_only_dir.path() + L"\\IBMPlexSans-Medium.ttf";
    REQUIRE(::CopyFileW(src_sans.c_str(), dst_sans.c_str(), FALSE) != FALSE);

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d);
    REQUIRE(dwrite);

    FontLoader fonts{};
    MarkdownRenderer renderer(dwrite.get(), &fonts);

    const std::string md = "Body `code` tail\n\n```\nfenced\n```\n";
    const ParsedDocument doc = pin_notes::core::parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 2u);

    // Step 1: Bundled default fonts @ 16.0f.
    REQUIRE(fonts.load_default(dwrite.get()));
    REQUIRE(fonts.dwrite_collection() != nullptr);

    const ViewLayout l1 = renderer.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(l1.blocks.size() == 2u);
    REQUIRE(l1.blocks[0].text_layout);
    REQUIRE(l1.blocks[1].text_layout);

    const auto col1 = query_font_collection(l1.blocks[0].text_layout.get(), 0u);
    const auto l1_inline_col = query_font_collection(l1.blocks[0].text_layout.get(), 6u);
    const auto l1_fenced_col = query_font_collection(l1.blocks[1].text_layout.get(), 0u);
    REQUIRE(col1);
    CHECK(col1.get() == fonts.dwrite_collection());
    CHECK(l1_inline_col.get() == col1.get());
    CHECK(l1_fenced_col.get() == col1.get());
    CHECK(query_family_name(l1.blocks[0].text_layout.get(), 0u) == L"IBM Plex Sans");
    CHECK(query_font_size(l1.blocks[0].text_layout.get(), 0u) == 12.0f);
    CHECK(query_family_name(l1.blocks[0].text_layout.get(), 6u) == L"IBM Plex Mono");
    CHECK(query_font_size(l1.blocks[0].text_layout.get(), 6u) == 11.0f);
    CHECK(query_family_name(l1.blocks[1].text_layout.get(), 0u) == L"IBM Plex Mono");
    CHECK(query_font_size(l1.blocks[1].text_layout.get(), 0u) == 12.0f);

    // Step 2: Raise base body font scale to 22.0f; l1 remains immutable at 16.0f (inline 14.0f -> 19.25f).
    fonts.set_base_body_font_dip(22.0f);
    CHECK(fonts.base_body_font_dip() == 22.0f);

    const ViewLayout l2 = renderer.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(l2.blocks.size() == 2u);
    REQUIRE(l2.blocks[0].text_layout);
    REQUIRE(l2.blocks[1].text_layout);
    CHECK(query_font_size(l2.blocks[0].text_layout.get(), 0u) == 22.0f);
    CHECK(query_font_size(l2.blocks[0].text_layout.get(), 6u) == 19.25f);
    CHECK(query_font_size(l2.blocks[1].text_layout.get(), 0u) == 22.0f);
    CHECK(l2.content_height_dip > l1.content_height_dip);
    CHECK(query_font_size(l1.blocks[0].text_layout.get(), 0u) == 12.0f);
    CHECK(query_font_size(l1.blocks[0].text_layout.get(), 6u) == 11.0f);
    CHECK(query_font_size(l1.blocks[1].text_layout.get(), 0u) == 12.0f);

    // Step 3: Unload fonts; new layouts fall back to Segoe UI / Consolas @ 22.0f (inline 19.25f), while cached l1 still renders.
    fonts.unload();
    CHECK(fonts.dwrite_collection() == nullptr);

    const ViewLayout l3 = renderer.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(l3.blocks.size() == 2u);
    REQUIRE(l3.blocks[0].text_layout);
    REQUIRE(l3.blocks[1].text_layout);

    const auto l3_body_col = query_font_collection(l3.blocks[0].text_layout.get(), 0u);
    const auto l3_inline_col = query_font_collection(l3.blocks[0].text_layout.get(), 6u);
    const auto l3_fenced_col = query_font_collection(l3.blocks[1].text_layout.get(), 0u);
    CHECK(query_family_name(l3.blocks[0].text_layout.get(), 0u) == L"Segoe UI");
    CHECK(query_font_size(l3.blocks[0].text_layout.get(), 0u) == 22.0f);
    CHECK(query_family_name(l3.blocks[0].text_layout.get(), 6u) == L"Consolas");
    CHECK(query_font_size(l3.blocks[0].text_layout.get(), 6u) == 19.25f);
    CHECK(query_family_name(l3.blocks[1].text_layout.get(), 0u) == L"Consolas");
    CHECK(query_font_size(l3.blocks[1].text_layout.get(), 0u) == 22.0f);
    CHECK(l3_body_col.get() != nullptr);
    CHECK(l3_body_col.get() != col1.get());
    CHECK(l3_inline_col.get() != nullptr);
    CHECK(l3_inline_col.get() != col1.get());
    CHECK(collection_contains_family(l3_inline_col.get(), L"Consolas"));
    CHECK(l3_fenced_col.get() != nullptr);
    CHECK(l3_fenced_col.get() != col1.get());
    CHECK(collection_contains_family(l3_fenced_col.get(), L"Consolas"));

    OffscreenBgraCanvas unloaded_canvas(500, 200);
    REQUIRE(unloaded_canvas.valid());
    unloaded_canvas.fill_rgb(0x11u, 0x22u, 0x33u);
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    const RectDip unloaded_vp{0.0f, 0.0f, 500.0f, 200.0f};
    REQUIRE(SUCCEEDED(render_to_canvas(rt.get(), unloaded_canvas, renderer, l1, unloaded_vp, 0.0f)));
    CHECK(count_pixels_in_rect(unloaded_canvas, unloaded_vp, is_dark_ink) > 50u);

    // Step 4: Partial Sans-only bundle rebinds body to private collection while Mono uses system Consolas.
    REQUIRE(fonts.load_from_dir(dwrite.get(), sans_only_dir.path()));
    REQUIRE(fonts.dwrite_collection() != nullptr);
    CHECK(fonts.sans_family_name() == L"IBM Plex Sans");
    CHECK(fonts.mono_family_name() == L"Consolas");

    const ViewLayout l4 = renderer.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(l4.blocks.size() == 2u);
    REQUIRE(l4.blocks[0].text_layout);
    REQUIRE(l4.blocks[1].text_layout);

    const auto l4_body_col = query_font_collection(l4.blocks[0].text_layout.get(), 0u);
    const auto l4_inline_col = query_font_collection(l4.blocks[0].text_layout.get(), 6u);
    const auto l4_fenced_col = query_font_collection(l4.blocks[1].text_layout.get(), 0u);
    CHECK(query_family_name(l4.blocks[0].text_layout.get(), 0u) == L"IBM Plex Sans");
    CHECK(l4_body_col.get() == fonts.dwrite_collection());
    CHECK(query_font_size(l4.blocks[0].text_layout.get(), 0u) == 22.0f);

    CHECK(query_family_name(l4.blocks[0].text_layout.get(), 6u) == L"Consolas");
    CHECK(l4_inline_col.get() != nullptr);
    CHECK(l4_inline_col.get() != fonts.dwrite_collection());
    CHECK(collection_contains_family(l4_inline_col.get(), L"Consolas"));
    CHECK(query_font_size(l4.blocks[0].text_layout.get(), 6u) == 19.25f);

    CHECK(query_family_name(l4.blocks[1].text_layout.get(), 0u) == L"Consolas");
    CHECK(l4_fenced_col.get() != nullptr);
    CHECK(l4_fenced_col.get() != fonts.dwrite_collection());
    CHECK(collection_contains_family(l4_fenced_col.get(), L"Consolas"));
    CHECK(query_font_size(l4.blocks[1].text_layout.get(), 0u) == 22.0f);

    // Step 5: Reload full bundled fonts; layout matches l2 geometry exactly at preserved 22.0f scale.
    REQUIRE(fonts.load_default(dwrite.get()));
    REQUIRE(fonts.dwrite_collection() != nullptr);

    const ViewLayout l5 = renderer.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(l5.blocks.size() == 2u);
    REQUIRE(l5.blocks[0].text_layout);
    REQUIRE(l5.blocks[1].text_layout);

    const auto l5_body_col = query_font_collection(l5.blocks[0].text_layout.get(), 0u);
    const auto l5_inline_col = query_font_collection(l5.blocks[0].text_layout.get(), 6u);
    const auto l5_fenced_col = query_font_collection(l5.blocks[1].text_layout.get(), 0u);
    CHECK(query_family_name(l5.blocks[0].text_layout.get(), 0u) == L"IBM Plex Sans");
    CHECK(l5_body_col.get() == fonts.dwrite_collection());
    CHECK(query_font_size(l5.blocks[0].text_layout.get(), 0u) == 22.0f);
    CHECK(query_family_name(l5.blocks[0].text_layout.get(), 6u) == L"IBM Plex Mono");
    CHECK(l5_inline_col.get() == fonts.dwrite_collection());
    CHECK(query_font_size(l5.blocks[0].text_layout.get(), 6u) == 19.25f);
    CHECK(query_family_name(l5.blocks[1].text_layout.get(), 0u) == L"IBM Plex Mono");
    CHECK(l5_fenced_col.get() == fonts.dwrite_collection());
    CHECK(query_font_size(l5.blocks[1].text_layout.get(), 0u) == 22.0f);

    CHECK(l5.content_height_dip == l2.content_height_dip);
    CHECK(l5.blocks[0].inline_code_rects == l2.blocks[0].inline_code_rects);
    CHECK(l5.blocks[1].well_rect == l2.blocks[1].well_rect);
}
